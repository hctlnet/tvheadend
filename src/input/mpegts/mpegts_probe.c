/*
 *  Tvheadend - what the stages find in a mux: the sub-muxes of a scan
 *
 *  When a mux is scanned, the probes of all stages whose input is what the
 *  mux gives - its transport stream, its BBFrames, the samples of a radio -
 *  look at it. A find is opened at its address and its output goes to the
 *  probes of the stages that take it, until a transport stream comes out:
 *  there is a sub-mux, with the mux as its parent and the stages and
 *  addresses that led there as its chain. A known one is found again, a new
 *  one made and scanned; one of the mux that is not found again is scanned
 *  and ends as its scan does. The probes of a sub-mux run when it is
 *  scanned, so a chain grows a TS at a time.
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation, either version 3 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#include "tvheadend.h"
#include "input.h"
#include "subscriptions.h"
#include "streaming.h"
#include "profile.h"
#include "input/mpegts/mpegts_dvb.h"
#include "input/mpegts/mpegts_decap.h"
#include "input/mpegts/mpegts_network_scan.h"

/* stages a probe follows below the mux (a TS ends it before) */
#define PROBE_DEPTH_MAX    4
#define PROBE_FINDS_MAX    256
#define PROBE_STAGES_MAX   32
/* how long a probe looks, from the first data on: at least this long, this
 * long after the last new find (what is found is opened, and the stages
 * after it need time too: a DAB ensemble in a multicast group of an MPE
 * PID), at most this; and how long it waits for the first data (a tune,
 * a lock, a search for a narrow carrier); seconds */
#define PROBE_TIME_MIN     8
#define PROBE_TIME_AFTER   6
#define PROBE_TIME_MAX     30
#define PROBE_TIME_NODATA  25
/* the second look, through services: how long it waits for its first find
 * (the key of the service has to come first; packets that are not
 * scrambled may come before), and at most */
#define PROBE_TIME_SERVICE      20
#define PROBE_TIME_SERVICE_MAX  40
/* streams of services looked into at once */
#define PROBE_PASSES_MAX   8
#define PROBE_PASS_PIDS    8
/* the queue of the subscription: a whole transponder for some seconds */
#define PROBE_QUEUE_SIZE   (16 * 1024 * 1024)

typedef struct mpegts_probe mpegts_probe_t;
typedef struct probe_node   probe_node_t;
typedef struct probe_find   probe_find_t;
typedef struct probe_pass   probe_pass_t;

/* a probe of a node: what found() is told of */
typedef struct probe_slot {
  probe_node_t *ps_node;
  int           ps_index;
} probe_slot_t;

/* the probes of all stages that take one kind of stream: of the mux, or of
 * the output of a find */
struct probe_node {
  mpegts_probe_t      *pn_probe;
  probe_find_t        *pn_parent;     /* NULL: the mux itself */
  decap_kind_t         pn_kind;
  int                  pn_depth;
  uint16_t             pn_sid;        /* its units come through this service of the mux, 0: as they are */
  int                  pn_opened;     /* the probes are open (with the first unit) */
  int                  pn_count;
  const decap_stage_t *pn_stage[PROBE_STAGES_MAX];
  void                *pn_inst[PROBE_STAGES_MAX];
  probe_slot_t         pn_slot[PROBE_STAGES_MAX];
  /* the finds of these probes that are opened: they get the same units */
  int                  pn_nopen;
  probe_find_t        *pn_open[PROBE_FINDS_MAX];
};

/* what a probe found: a stage at an address */
struct probe_find {
  probe_node_t        *pf_node;
  const decap_stage_t *pf_stage;
  char                *pf_address;
  char                *pf_label;
  char                *pf_info;
  char                *pf_chain;      /* from the mux to here */
  probe_find_t        *pf_parent;     /* the find whose output it was found in, NULL: in the mux */
  int                  pf_depth;      /* of its node (which may be freed before the find) */
  uint16_t             pf_sid;        /* the service of the mux it came through, 0: none */
  int64_t              pf_time;       /* mono, when it was found */
  int                  pf_told;       /* told only (DECAP_FOUND_TOLD): the stage would make
                                       * nothing of it here - it is listed, no sub-mux of it */
  int                  pf_wrap;       /* a TS that only wraps what a stage after it unpacks
                                       * (DECAP_FOUND_WRAP): looked into like what is no TS,
                                       * no sub-mux of its own */
  void                *pf_inst;       /* the stage at the address: not for a TS */
  probe_node_t        *pf_child;      /* the probes of its output */
};

/* a stream of a service of the mux that its PMT announces - a stage tells it
 * as its own - and that was not found in the PIDs as they are: the service
 * is scrambled. The probe of that stage looks at it through the service */
struct probe_pass {
  uint16_t             pp_sid;
  uint16_t             pp_pids[PROBE_PASS_PIDS];
  int                  pp_npids;
  profile_chain_t      pp_prch;
  th_subscription_t   *pp_sub;
  probe_node_t        *pp_root;
};

struct mpegts_probe {
  mpegts_mux_t        *pr_mm;
  char                 pr_name[256];  /* of the mux at the start, for the thread */
  decap_kind_t         pr_kind;
  int                  pr_apply;      /* make the sub-muxes of what is found */
  int                  pr_scan_weight; /* and scan them so */
  int                  pr_scan_flags;
  profile_chain_t      pr_prch;
  streaming_queue_t    pr_sq;
  th_subscription_t   *pr_sub;
  pthread_t            pr_thread;
  int                  pr_run;        /* atomic */
  int                  pr_closing;    /* the probes close: nothing is opened any more */
  decap_gs_source_t   *pr_gs;
  decap_iq_source_t   *pr_iq;
  probe_node_t        *pr_root;
  mtimer_t             pr_timer;
  int64_t              pr_start;
  /* with pr_lock: what the thread found and got, for the timer */
  tvh_mutex_t          pr_lock;
  int64_t              pr_first_data; /* mono, 0 none yet */
  int64_t              pr_last_find;
  uint64_t             pr_packets;
  int                  pr_failed;     /* the mux did not start */
  /* the second look, through services: from then on the thread gets their
   * packets (pr_npasses with pr_lock too) */
  int                  pr_npasses;
  probe_pass_t        *pr_pass[PROBE_PASSES_MAX];
  int64_t              pr_start2;
  uint64_t             pr_packets2;
  uint64_t             pr_frame_packets; /* (thread) those that held BBFrames or samples */
  uint64_t             pr_gs_frames;  /* (thread) the BBFrames with a valid header */
  uint64_t             pr_gs_plain;   /* ... of them those of a single plain TS */
  int                  pr_nfinds;
  probe_find_t        *pr_finds[PROBE_FINDS_MAX];
};

static void probe_node_feed ( probe_node_t *n, const decap_unit_t *u );
static void probe_found ( void *opaque, const decap_found_t *f );
static void probe_timer_cb ( void *aux );
static void probe_end ( mpegts_probe_t *pr, const char *why );
static int probe_frames_verdict ( mpegts_probe_t *pr );

/* **************************************************************************
 * The probes
 * *************************************************************************/

static probe_node_t *
probe_node_create ( mpegts_probe_t *pr, probe_find_t *parent, decap_kind_t kind, int depth )
{
  probe_node_t *n = calloc(1, sizeof(*n));
  const decap_stage_t *const *s;
  int i;

  n->pn_probe = pr;
  n->pn_parent = parent;
  n->pn_kind = kind;
  n->pn_depth = depth;
  for (s = decap_stages(); *s && n->pn_count < PROBE_STAGES_MAX; s++) {
    if ((*s)->in != kind)
      continue;
    i = n->pn_count++;
    n->pn_stage[i] = *s;
    n->pn_slot[i].ps_node = n;
    n->pn_slot[i].ps_index = i;
  }
  return n;
}

/* the probe of one stage alone, for a stream that stage told by a PMT */
static probe_node_t *
probe_node_create_one ( mpegts_probe_t *pr, const decap_stage_t *st, uint16_t sid )
{
  probe_node_t *n = calloc(1, sizeof(*n));

  n->pn_probe = pr;
  n->pn_kind = st->in;
  n->pn_sid = sid;
  n->pn_count = 1;
  n->pn_stage[0] = st;
  n->pn_slot[0].ps_node = n;
  return n;
}

/* the output of a find, for the probes after it */
static void
probe_find_out ( void *opaque, const decap_unit_t *u )
{
  probe_find_t *pf = opaque;

  if (pf->pf_child)
    probe_node_feed(pf->pf_child, u);
}

/* the probes are opened with the first unit: a node of a find that never
 * gives anything costs nothing */
static void
probe_node_feed ( probe_node_t *n, const decap_unit_t *u )
{
  int i;

  if (!n->pn_opened) {
    n->pn_opened = 1;
    for (i = 0; i < n->pn_count; i++)
      n->pn_inst[i] = n->pn_stage[i]->probe_open(&mpegts_decap_host, probe_found, &n->pn_slot[i]);
  }
  for (i = 0; i < n->pn_count; i++)
    if (n->pn_inst[i])
      n->pn_stage[i]->probe_feed(n->pn_inst[i], u);
  /* (a find opened by a probe of this node from within that feed gets the
   * units after the one it was found in; a closed one gets none) */
  for (i = 0; i < n->pn_nopen; i++)
    if (n->pn_open[i]->pf_inst)
      n->pn_open[i]->pf_stage->feed(n->pn_open[i]->pf_inst, u);
}

/* a text of a find that its probe tells anew */
static void
probe_find_text ( char **text, const char *now )
{
  if (now && now[0] && strcmp(*text ?: "", now)) {
    free(*text);
    *text = strdup(now);
  }
}

/* a find of this stage of a node at this address that is known: it gets
 * the label and info line its probe tells now; NULL a new one (pr_lock) */
static probe_find_t *
probe_find_again ( mpegts_probe_t *pr, const probe_node_t *n, const decap_stage_t *st,
                   const char *address, const decap_found_t *f )
{
  probe_find_t *pf;
  int i;

  for (i = 0; i < pr->pr_nfinds; i++) {
    pf = pr->pr_finds[i];
    if (pf->pf_node == n && pf->pf_stage == st && !strcmp(pf->pf_address, address)) {
      probe_find_text(&pf->pf_label, f->label);
      probe_find_text(&pf->pf_info, f->info);
      return pf;
    }
  }
  return NULL;
}

/* found() of a probe: a new find is opened (but a TS, which ends a chain);
 * one found again gets its label and info line */
static void
probe_found ( void *opaque, const decap_found_t *f )
{
  const probe_slot_t *sl = opaque;
  probe_node_t *n = sl->ps_node;
  mpegts_probe_t *pr = n->pn_probe;
  const decap_stage_t *st = n->pn_stage[sl->ps_index];
  const char *address = f->address ? f->address : "";
  probe_find_t *pf;
  char chain[1024];

  /* the address goes into a chain ("stage address / stage address"): one
   * with the separator, or a line break or tab, is no address (it comes
   * from a plugin, made of what it read) */
  if (strpbrk(address, "/\t\n\r")) {
    tvhwarn(LS_DECAP, "%s - %s found something at an address it may not have: \"%s\"",
            pr->pr_name, st->name, address);
    return;
  }
  tvh_mutex_lock(&pr->pr_lock);
  if (probe_find_again(pr, n, st, address, f) != NULL) {
    tvh_mutex_unlock(&pr->pr_lock);
    return;
  }
  if (pr->pr_nfinds == PROBE_FINDS_MAX) {
    tvh_mutex_unlock(&pr->pr_lock);
    return;
  }
  pf = calloc(1, sizeof(*pf));
  pf->pf_node = n;
  pf->pf_stage = st;
  pf->pf_address = strdup(address);
  pf->pf_label = f->label && f->label[0] ? strdup(f->label) : NULL;
  pf->pf_info = f->info && f->info[0] ? strdup(f->info) : NULL;
  pf->pf_told = (f->flags & DECAP_FOUND_TOLD) != 0;
  pf->pf_wrap = (f->flags & DECAP_FOUND_WRAP) != 0 && st->out == DECAP_TS;
  snprintf(chain, sizeof(chain), "%s%s%s%s%s",
           n->pn_parent ? n->pn_parent->pf_chain : "", n->pn_parent ? " / " : "",
           st->name, address[0] ? " " : "", address);
  pf->pf_chain = strdup(chain);
  pf->pf_parent = n->pn_parent;
  pf->pf_depth = n->pn_depth;
  pf->pf_sid = n->pn_sid;
  pf->pf_time = mclk();
  pr->pr_finds[pr->pr_nfinds++] = pf;
  pr->pr_last_find = pf->pf_time;
  tvh_mutex_unlock(&pr->pr_lock);

  /* what is no TS is opened, and its output goes to the next probes - also
   * a TS that only wraps what the next stage unpacks */
  if ((st->out == DECAP_TS && !pf->pf_wrap) || pf->pf_told || pr->pr_closing ||
      n->pn_depth + 1 >= PROBE_DEPTH_MAX)
    return;
  pf->pf_child = probe_node_create(pr, pf, st->out, n->pn_depth + 1);
  pf->pf_child->pn_sid = n->pn_sid;
  pf->pf_inst = st->open(&mpegts_decap_host, address, probe_find_out, pf);
  if (pf->pf_inst == NULL)
    tvhwarn(LS_DECAP, "%s - the stage %s does not open at '%s', which its probe found",
            pr->pr_name, st->name, address);
  else if (n->pn_nopen < PROBE_FINDS_MAX)
    n->pn_open[n->pn_nopen++] = pf;
}

/* the probes of a node close (and tell their info lines), then the
 * stages of its finds and the nodes after them; the thread has ended */
static void
probe_node_close ( probe_node_t *n )
{
  mpegts_probe_t *pr = n->pn_probe;
  probe_find_t *pf;
  int i;

  for (i = 0; i < n->pn_count; i++)
    if (n->pn_inst[i]) {
      n->pn_stage[i]->probe_close(n->pn_inst[i]);
      n->pn_inst[i] = NULL;
    }
  for (i = 0; i < pr->pr_nfinds; i++) {
    pf = pr->pr_finds[i];
    if (pf->pf_node != n)
      continue;
    if (pf->pf_child) {
      probe_node_close(pf->pf_child);
      free(pf->pf_child);
      pf->pf_child = NULL;
    }
    if (pf->pf_inst) {
      pf->pf_stage->close(pf->pf_inst);
      pf->pf_inst = NULL;
    }
  }
}

/* **************************************************************************
 * The thread: what the mux gives, to the probes
 * *************************************************************************/

/* a frame or samples of the mux, out of its packets */
static void
probe_source_out ( void *opaque, const decap_unit_t *u )
{
  mpegts_probe_t *pr = opaque;
  int plain;

  /* (what the frames themselves tell they are: probe_frames_verdict) */
  if (pr->pr_kind == DECAP_GS && (plain = decap_gs_frame_plain_ts(u->data, u->len)) >= 0) {
    pr->pr_gs_frames++;
    pr->pr_gs_plain += plain;
  }
  if (pr->pr_root)
    probe_node_feed(pr->pr_root, u);
}

/* packets through the services of the second look: those of an announced
 * PID that are descrambled, each to the probe of its stream */
static void
probe_pass_packets ( mpegts_probe_t *pr, const uint8_t *data, size_t n, int passes )
{
  decap_unit_t u = { .stream = 0, .flags = 0, .len = 188 };
  const probe_pass_t *pp;
  uint64_t got = 0;
  uint16_t pid;
  int i, j;

  for ( ; n >= 188; data += 188, n -= 188) {
    if (data[0] != 0x47 || (data[3] & 0xc0) != 0)
      continue;
    pid = ((data[1] & 0x1f) << 8) | data[2];
    for (i = 0; i < passes; i++) {
      pp = pr->pr_pass[i];
      for (j = 0; j < pp->pp_npids; j++)
        if (pp->pp_pids[j] == pid) {
          u.data = data;
          probe_node_feed(pp->pp_root, &u);
          got++;
          break;
        }
    }
  }
  if (got) {
    tvh_mutex_lock(&pr->pr_lock);
    if (pr->pr_first_data == 0)
      pr->pr_first_data = mclk();
    pr->pr_packets2 += got;
    tvh_mutex_unlock(&pr->pr_lock);
  }
}

static void
probe_packets ( mpegts_probe_t *pr, const uint8_t *data, size_t len )
{
  decap_unit_t u = { .stream = 0, .flags = 0 };
  size_t n = len - len % 188;
  int passes;

  tvh_mutex_lock(&pr->pr_lock);
  passes = pr->pr_npasses;
  if (!passes) {
    if (pr->pr_first_data == 0 && n)
      pr->pr_first_data = mclk();
    pr->pr_packets += n / 188;
  }
  tvh_mutex_unlock(&pr->pr_lock);
  if (passes) {
    probe_pass_packets(pr, data, n, passes);
    return;
  }
  if (pr->pr_gs) {
    for ( ; n >= 188; data += 188, n -= 188)
      if (data[0] == 0x47 && (((data[1] & 0x1f) << 8) | data[2]) == DVB_BBFRAMES_PID) {
        decap_gs_source_packet(pr->pr_gs, data);
        pr->pr_frame_packets++;
      }
  } else if (pr->pr_iq) {
    for ( ; n >= 188; data += 188, n -= 188) {
      decap_iq_source_packet(pr->pr_iq, data);
      pr->pr_frame_packets++;
    }
  } else if (n) {
    u.data = data;
    u.len = n;
    probe_node_feed(pr->pr_root, &u);
  }
}

static void *
probe_thread ( void *aux )
{
  mpegts_probe_t *pr = aux;
  streaming_queue_t *sq = &pr->pr_sq;
  streaming_message_t *msg;

  tvh_mutex_lock(&sq->sq_mutex);
  while (atomic_get(&pr->pr_run)) {
    msg = TAILQ_FIRST(&sq->sq_queue);
    if (msg == NULL) {
      tvh_cond_wait(&sq->sq_cond, &sq->sq_mutex);
      continue;
    }
    streaming_queue_remove(sq, msg);
    tvh_mutex_unlock(&sq->sq_mutex);
    if (msg->sm_type == SMT_MPEGTS)
      probe_packets(pr, pktbuf_ptr(msg->sm_data), pktbuf_len(msg->sm_data));
    else if (msg->sm_type == SMT_NOSTART || msg->sm_type == SMT_NOSTART_WARN) {
      /* (a service of the second look that does not start: nothing comes
       * through it, what was found before stands) */
      tvh_mutex_lock(&pr->pr_lock);
      if (!pr->pr_npasses)
        pr->pr_failed = 1;
      tvh_mutex_unlock(&pr->pr_lock);
    }
    streaming_msg_free(msg);
    tvh_mutex_lock(&sq->sq_mutex);
  }
  tvh_mutex_unlock(&sq->sq_mutex);
  return NULL;
}

/* **************************************************************************
 * The sub-muxes of what was found
 * *************************************************************************/

/* the labels of the finds that lead to a TS, one for each stage of its
 * chain, a tab between ("PID 301\tMetropolitain 2", "T2MI 4096\t"; "": none
 * of them has one) - what its sub-mux is called is made of them
 * (mpegts_submux_label) */
static void
probe_find_name ( const probe_find_t *pf, char *buf, size_t len )
{
  const probe_find_t *path[PROBE_DEPTH_MAX + 1];
  size_t o = 0;
  int any = 0;
  int n = 0;
  int k;

  for ( ; pf && n < (int)ARRAY_SIZE(path); pf = pf->pf_parent)
    path[n++] = pf;
  buf[0] = '\0';
  for (k = n; k-- > 0 && o + 1 < len; ) {
    if (path[k]->pf_label && path[k]->pf_label[0])
      any = 1;
    o += snprintf(buf + o, len - o, "%s%s", k == n - 1 ? "" : "\t", path[k]->pf_label ?: "");
  }
  if (!any || o >= len)
    buf[0] = '\0';
}

/* the sub-mux of a TS that was found: made, or found again (its label, if
 * the probe tells another now); scanned as its parent was, new or known -
 * its services, and its probe looks into it. 1 when it is new */
/* the service of the mux a find is carried in: that of the stream of the mux
 * it was found in */
static uint16_t
probe_find_sid ( const probe_find_t *pf )
{
  while (pf->pf_sid == 0 && pf->pf_parent)
    pf = pf->pf_parent;
  return pf->pf_sid;
}

static int
probe_apply_find ( mpegts_probe_t *pr, const probe_find_t *pf )
{
  mpegts_mux_t *sub = mpegts_submux_find(pr->pr_mm, pf->pf_chain);
  const uint16_t sid = probe_find_sid(pf);
  char name[256];
  char was[256];
  int made = 0;

  probe_find_name(pf, name, sizeof(name));
  if (sub == NULL) {
    sub = mpegts_submux_create(pr->pr_mm, pf->pf_chain, name[0] ? name : NULL);
    if (sub == NULL) {
      tvherror(LS_DECAP, "%s - the sub-mux \"%s\" cannot be made", pr->pr_name, pf->pf_chain);
      return 0;
    }
    made = 1;
    tvhinfo(LS_DECAP, "%s - new sub-mux \"%s\"", pr->pr_name, pf->pf_chain);
  } else if (name[0] && strcmp(sub->mm_sub_label ?: "", name)) {
    free(sub->mm_sub_label);
    sub->mm_sub_label = strdup(name);
    idnode_changed(&sub->mm_id);
  }
  /* in a stream a service of the mux has: its PIDs are taken through it */
  if (sid && sub->mm_sub_service != sid) {
    tvhinfo(LS_DECAP, "%s - the sub-mux \"%s\" is carried in the service %d", pr->pr_name,
            pf->pf_chain, sid);
    sub->mm_sub_service = sid;
    idnode_changed(&sub->mm_id);
  }
  /* (it is called by its labels and by that service: anew when one is new,
   * or the service has another name now) */
  snprintf(was, sizeof(was), "%s", sub->mm_nicename ?: "");
  mpegts_mux_update_nice_name(sub);
  if (strcmp(was, sub->mm_nicename ?: "")) {
    tvhinfo(LS_DECAP, "%s - its sub-mux \"%s\" is called %s", pr->pr_name, pf->pf_chain,
            sub->mm_nicename);
    mpegts_mux_update_names(sub);
    idnode_changed(&sub->mm_id);
  }
  if (sub->mm_enabled == MM_ENABLE)
    mpegts_network_scan_queue_add(sub, pr->pr_scan_weight, pr->pr_scan_flags, 5);
  return made;
}

/* whether the probe found a TS at this chain */
static int
probe_found_chain ( const mpegts_probe_t *pr, const char *chain )
{
  int i;

  for (i = 0; i < pr->pr_nfinds; i++)
    if (pr->pr_finds[i]->pf_stage->out == DECAP_TS && !pr->pr_finds[i]->pf_told &&
        !pr->pr_finds[i]->pf_wrap && !strcmp(pr->pr_finds[i]->pf_chain, chain))
      return 1;
  return 0;
}

/* a sub-mux of the mux that was not found: scanned, it ends as its own scan
 * does (gone, it fails; only missed by the probe, it is read) */
static void
probe_apply_missed ( mpegts_probe_t *pr )
{
  mpegts_mux_t *mm = pr->pr_mm;
  mpegts_mux_t *sub;
  char ubuf[UUID_HEX_SIZE];

  idnode_uuid_as_str(&mm->mm_id, ubuf);
  LIST_FOREACH(sub, &mm->mm_network->mn_muxes, mm_network_link) {
    if (!sub->mm_sub_parent || strcmp(sub->mm_sub_parent, ubuf) || !mpegts_mux_is_submux(sub) ||
        sub->mm_enabled != MM_ENABLE || probe_found_chain(pr, sub->mm_sub_chain))
      continue;
    tvhinfo(LS_DECAP, "%s - the sub-mux \"%s\" was not found: it is scanned", pr->pr_name,
            sub->mm_sub_chain);
    mpegts_network_scan_queue_add(sub, pr->pr_scan_weight, pr->pr_scan_flags, 5);
  }
}

#if ENABLE_SDR
/* The window of a radio: a carrier of its network that was made by hand is a
 * frequency alone, with the window as its parent and no chain yet
 * (dvb_mux_sdr_scan_through). What the probe found at its frequency is what
 * it is: it takes that chain, and is then a sub-mux as any carrier found
 * here. after: those the probe found nothing for - their scan failed. */
static void
probe_apply_carriers ( mpegts_probe_t *pr, int after )
{
  mpegts_mux_t *mm = pr->pr_mm;
  uint32_t centre;
  const probe_find_t *pf;
  mpegts_mux_t *sub;
  int i;

  /* (a dvb_mux only then: an IPTV mux has no lm_tuning) */
  if (!mm->mm_hidden || !idnode_is_instance(&mm->mm_id, &dvb_mux_sdr_class))
    return;
  centre = ((dvb_mux_t *)mm)->lm_tuning.dmc_fe_freq;
  LIST_FOREACH(sub, &mm->mm_network->mn_muxes, mm_network_link) {
    if (dvb_mux_sdr_scan_through(sub) != mm)
      continue;
    if (after) {
      tvhinfo(LS_DECAP, "%s - nothing found at the carrier %s", pr->pr_name, sub->mm_nicename);
      sub->mm_scan_tried = gclk();
      sub->mm_scan_result = MM_SCAN_FAIL;
      idnode_changed(&sub->mm_id);
      continue;
    }
    for (i = 0; i < pr->pr_nfinds; i++) {
      pf = pr->pr_finds[i];
      if (pf->pf_stage->out != DECAP_TS || pf->pf_told || pf->pf_wrap ||
          dvb_mux_sdr_chain_freq(pf->pf_chain, centre) != ((dvb_mux_t *)sub)->lm_tuning.dmc_fe_freq ||
          mpegts_submux_find(mm, pf->pf_chain) != NULL)
        continue;
      tvhinfo(LS_DECAP, "%s - the carrier %s is \"%s\"", pr->pr_name, sub->mm_nicename, pf->pf_chain);
      free(sub->mm_sub_chain);
      sub->mm_sub_chain = strdup(pf->pf_chain);
      mpegts_mux_update_names(sub);
      idnode_changed(&sub->mm_id);
      break;
    }
  }
}
#endif

#if ENABLE_SDR
/* a find in the window of a radio that is at a frequency of another window */
static int
probe_carrier_elsewhere ( const mpegts_probe_t *pr, const probe_find_t *pf )
{
  mpegts_mux_t *mm = pr->pr_mm;
  uint32_t centre;

  if (!mm->mm_hidden || !idnode_is_instance(&mm->mm_id, &dvb_mux_sdr_class))
    return 0;
  centre = ((dvb_mux_t *)mm)->lm_tuning.dmc_fe_freq;
  return dvb_network_sdr_centre(dvb_mux_sdr_chain_freq(pf->pf_chain, centre)) != centre;
}
#endif

/* what was found: sub-muxes made, found again, missed; how many TS */
static int
probe_apply ( mpegts_probe_t *pr )
{
  int found = 0;
  int made = 0;
  int i;

#if ENABLE_SDR
  probe_apply_carriers(pr, 0);
#endif
  for (i = 0; i < pr->pr_nfinds; i++) {
    /* (what a stage only tells - nothing here unpacks it - makes no sub-mux:
     * it stays a line of the finds; nor does a TS that only wraps what is
     * found in it) */
    if (pr->pr_finds[i]->pf_stage->out != DECAP_TS || pr->pr_finds[i]->pf_told ||
        pr->pr_finds[i]->pf_wrap)
      continue;
#if ENABLE_SDR
    /* (a carrier seen at the edge of the window of a radio is of the window
     * next to it: found and made there) */
    if (probe_carrier_elsewhere(pr, pr->pr_finds[i]))
      continue;
#endif
    found++;
    made += probe_apply_find(pr, pr->pr_finds[i]);
  }
  probe_apply_missed(pr);
#if ENABLE_SDR
  probe_apply_carriers(pr, 1);
#endif
  tvhdebug(LS_DECAP, "%s - probed: %d finds, %d sub-muxes, %d of them new", pr->pr_name,
           pr->pr_nfinds, found, made);
  return found;
}

/* a mux that gives no TS as it is tuned (BBFrames, the samples of a radio)
 * has no services: what a scan left there while it was tuned as a TS - the
 * services of the input stream the tuner picked - goes; they are those of
 * its sub-mux */
static void
probe_drop_services ( mpegts_probe_t *pr )
{
  mpegts_mux_t *mm = pr->pr_mm;
  mpegts_service_t *s;
  int n = 0;

  /* (the thread has ended. A tuner that puts out no BBFrames gives the TS
   * of an input stream it picks: the services are there then) */
  if (pr->pr_kind == DECAP_TS || pr->pr_frame_packets == 0)
    return;
  while ((s = LIST_FIRST(&mm->mm_services)) != NULL) {
    service_destroy((service_t *)s, 1);
    n++;
  }
  if (n == 0)
    return;
  tvhinfo(LS_DECAP, "%s - %d service(s) removed: as it is tuned it gives no TS", pr->pr_name, n);
  idnode_changed(&mm->mm_id);
}

/* the scan result of the mux, with what was found: what the stages found
 * makes a mux readable, also one without tables (BBFrames, the samples of a
 * radio, a TS of data alone) and one whose finds lead to no TS (an input
 * stream of IP alone: its content is told by the info line of the find);
 * one in which nothing was found failed if it gives no TS as it is tuned,
 * or if its scan failed while the probe looked */
static void
probe_result ( mpegts_probe_t *pr, int found )
{
  mpegts_mux_t *mm = pr->pr_mm;
  const int scan_failed = mm->mm_probe_scan_fail;

  mm->mm_probe_scan_fail = 0;
  /* (a mux ignored or disabled meanwhile keeps the result that says so) */
  if (mm->mm_enabled != MM_ENABLE)
    return;
  if (found) {
    mm->mm_scan_last_seen = mm->mm_scan_tried = gclk();
    if (mm->mm_scan_first == 0)
      mm->mm_scan_first = mm->mm_scan_last_seen;
    mm->mm_scan_result = MM_SCAN_OK;
    mpegts_mux_scan_signal_done(mm);
    idnode_changed(&mm->mm_id);
  } else if (scan_failed || pr->pr_kind != DECAP_TS) {
    /* (failed again: tried again) */
    mm->mm_scan_tried = gclk();
    mm->mm_scan_result = MM_SCAN_FAIL;
    mpegts_mux_scan_signal_done(mm);
    idnode_changed(&mm->mm_id);
  }
}

/* **************************************************************************
 * A probe
 * *************************************************************************/

/* what a mux gives its probes */
static decap_kind_t
probe_kind ( mpegts_mux_t *mm )
{
  /* a sub-mux is the TS at the end of its chain, of whatever kind its
   * carrier is */
  if (mpegts_mux_is_submux(mm))
    return DECAP_TS;
  if (idnode_is_instance(&mm->mm_id, &dvb_mux_dvbs_class) && ((dvb_mux_t *)mm)->lm_frames)
    return DECAP_GS;
#if ENABLE_SDR
  if (idnode_is_instance(&mm->mm_id, &dvb_mux_sdr_class))
    return DECAP_IQ;
#endif
  return DECAP_TS;
}

/* the finds, as the API gives them */
static htsmsg_t *
probe_finds_msg ( mpegts_probe_t *pr )
{
  htsmsg_t *l = htsmsg_create_list();
  htsmsg_t *e;
  const probe_find_t *pf;
  int i;

  for (i = 0; i < pr->pr_nfinds; i++) {
    pf = pr->pr_finds[i];
    e = htsmsg_create_map();
    htsmsg_add_str(e, "chain", pf->pf_chain);
    htsmsg_add_str(e, "stage", pf->pf_stage->name);
    htsmsg_add_str(e, "address", pf->pf_address);
    htsmsg_add_str(e, "out", mpegts_decap_kind_name(pf->pf_stage->out));
    if (pf->pf_label)
      htsmsg_add_str(e, "label", pf->pf_label);
    if (pf->pf_info)
      htsmsg_add_str(e, "info", pf->pf_info);
    if (pf->pf_told)
      htsmsg_add_bool(e, "told", 1);
    if (pf->pf_wrap)
      htsmsg_add_bool(e, "wrap", 1);
    htsmsg_add_s32(e, "depth", pf->pf_depth);
    if (probe_find_sid(pf))
      htsmsg_add_u32(e, "service", probe_find_sid(pf));
    htsmsg_add_s64(e, "after_ms", mono2ms(pf->pf_time - (pr->pr_first_data ?: pr->pr_start)));
    htsmsg_add_msg(l, NULL, e);
  }
  return l;
}

/* the subscriptions of the second look end */
static void
probe_pass_unsubscribe ( mpegts_probe_t *pr )
{
  int i;

  for (i = 0; i < pr->pr_npasses; i++)
    if (pr->pr_pass[i]->pp_sub) {
      subscription_unsubscribe(pr->pr_pass[i]->pp_sub, UNSUBSCRIBE_FINAL);
      pr->pr_pass[i]->pp_sub = NULL;
    }
}

static void
probe_free ( mpegts_probe_t *pr )
{
  int i;

  mtimer_disarm(&pr->pr_timer);
  pr->pr_closing = 1;
  if (pr->pr_sub) {
    subscription_unsubscribe(pr->pr_sub, UNSUBSCRIBE_FINAL);
    pr->pr_sub = NULL;
  }
  probe_pass_unsubscribe(pr);
  profile_chain_close(&pr->pr_prch);
  if (atomic_get(&pr->pr_run)) {
    tvh_mutex_lock(&pr->pr_sq.sq_mutex);
    atomic_set(&pr->pr_run, 0);
    tvh_cond_signal(&pr->pr_sq.sq_cond, 0);
    tvh_mutex_unlock(&pr->pr_sq.sq_mutex);
    pthread_join(pr->pr_thread, NULL);
  }
  if (pr->pr_sq.sq_dropped)
    tvhdebug(LS_DECAP, "%s - %zu message(s) dropped: the queue of the probe was full",
             pr->pr_name, pr->pr_sq.sq_dropped);
  streaming_queue_deinit(&pr->pr_sq);
  if (pr->pr_root) {
    probe_node_close(pr->pr_root);
    free(pr->pr_root);
  }
  for (i = 0; i < pr->pr_npasses; i++) {
    probe_pass_t *pp = pr->pr_pass[i];
    profile_chain_close(&pp->pp_prch);
    if (pp->pp_root) {
      probe_node_close(pp->pp_root);
      free(pp->pp_root);
    }
    free(pp);
  }
  decap_gs_source_destroy(pr->pr_gs);
  decap_iq_source_destroy(pr->pr_iq);
  for (i = 0; i < pr->pr_nfinds; i++) {
    free(pr->pr_finds[i]->pf_address);
    free(pr->pr_finds[i]->pf_label);
    free(pr->pr_finds[i]->pf_info);
    free(pr->pr_finds[i]->pf_chain);
    free(pr->pr_finds[i]);
  }
  tvh_mutex_destroy(&pr->pr_lock);
  free(pr);
}

/* the end of a probe: its probes close (and tell their last info lines),
 * what they found is kept with the mux and made sub-muxes */
static void
probe_end ( mpegts_probe_t *pr, const char *why )
{
  mpegts_mux_t *mm = pr->pr_mm;
  const probe_find_t *pf;
  int i;

  lock_assert(&global_lock);

  mm->mm_probe = NULL;
  mtimer_disarm(&pr->pr_timer);
  pr->pr_closing = 1;
  if (pr->pr_sub) {
    subscription_unsubscribe(pr->pr_sub, UNSUBSCRIBE_FINAL);
    pr->pr_sub = NULL;
  }
  probe_pass_unsubscribe(pr);
  if (atomic_get(&pr->pr_run)) {
    tvh_mutex_lock(&pr->pr_sq.sq_mutex);
    atomic_set(&pr->pr_run, 0);
    tvh_cond_signal(&pr->pr_sq.sq_cond, 0);
    tvh_mutex_unlock(&pr->pr_sq.sq_mutex);
    pthread_join(pr->pr_thread, NULL);
  }
  if (pr->pr_root)
    probe_node_close(pr->pr_root);
  for (i = 0; i < pr->pr_npasses; i++)
    probe_node_close(pr->pr_pass[i]->pp_root);
  if (pr->pr_npasses)
    tvhinfo(LS_DECAP, "%s - probe ended (%s) after %.1f s, %"PRIu64" packets; through %d service(s) "
            "(data after %.1f s) %"PRIu64" packets: %d finds",
            pr->pr_name, why, mono2ms(mclk() - pr->pr_start) / 1000.0, pr->pr_packets,
            pr->pr_npasses,
            pr->pr_first_data ? mono2ms(pr->pr_first_data - pr->pr_start2) / 1000.0 : -1.0,
            pr->pr_packets2, pr->pr_nfinds);
  else
    tvhinfo(LS_DECAP, "%s - probe ended (%s) after %.1f s (data after %.1f s), %"PRIu64" packets: %d finds",
            pr->pr_name, why, mono2ms(mclk() - pr->pr_start) / 1000.0,
            pr->pr_first_data ? mono2ms(pr->pr_first_data - pr->pr_start) / 1000.0 : -1.0,
            pr->pr_packets, pr->pr_nfinds);
  for (i = 0; i < pr->pr_nfinds; i++) {
    pf = pr->pr_finds[i];
    tvhdebug(LS_DECAP, "%s -   %s%s%s%s%s%s", pr->pr_name, pf->pf_chain,
             pf->pf_label ? " \"" : "", pf->pf_label ?: "", pf->pf_label ? "\"" : "",
             probe_find_sid(pf) ? " (in a service)" : "",
             pf->pf_told ? " (told only)" : pf->pf_wrap ? " (a wrapper)" : "");
    if (pf->pf_info)
      tvhdebug(LS_DECAP, "%s -     %s", pr->pr_name, pf->pf_info);
  }
  htsmsg_destroy(mm->mm_probe_finds);
  if (probe_frames_verdict(pr)) {
    /* tuned as a TS again and scanned so: what was found in its frames is
     * nothing to keep, its services stay, its result comes from that scan */
    mm->mm_probe_finds = NULL;
    mm->mm_probe_scan_fail = 0;
    idnode_changed(&mm->mm_id);
  } else {
    mm->mm_probe_finds = probe_finds_msg(pr);
    mm->mm_probe_fresh = 1;
    idnode_changed(&mm->mm_id);
    if (pr->pr_apply) {
      /* (nothing is made of a mux disabled or ignored meanwhile, as it gets
       * no result: probe_result()) */
      if (!pr->pr_failed && mm->mm_enabled == MM_ENABLE) {
        probe_apply(pr);
        probe_drop_services(pr);
      }
      probe_result(pr, pr->pr_failed ? 0 : pr->pr_nfinds);
      /* a blindscan that waits for what the tune found */
      mpegts_network_scan_blind_probed(mm, !pr->pr_failed && pr->pr_nfinds);
    }
    else
      mm->mm_probe_scan_fail = 0;
  }
  if (pr->pr_root) {
    free(pr->pr_root);
    pr->pr_root = NULL;
  }
  probe_free(pr);
  /* its tuner may be free now */
  mpegts_network_scan_kick(NULL);
}

/*
 * The second look. A stream of a service that tvheadend makes nothing of
 * may be one a stage unpacks, and the stage may tell so by the PMT
 * (pmt_stream) - T2-MI is announced so. In a scrambled service the probes
 * saw only scrambled packets of it: now the probe of that stage alone
 * looks at the stream through the service, descrambled as a client gets
 * it. What it finds is carried in that service (parent_service).
 */

/* whether the first look found this stream of the mux, which a service of
 * it announces: it is a stream of that service then - what is found in it
 * is carried in the service, clear as it may be now */
static int
probe_found_at ( mpegts_probe_t *pr, const decap_stage_t *st, const char *address, uint16_t sid )
{
  probe_find_t *pf;
  int i, r = 0;

  tvh_mutex_lock(&pr->pr_lock);
  for (i = 0; i < pr->pr_nfinds && !r; i++) {
    pf = pr->pr_finds[i];
    r = pf->pf_node == pr->pr_root && pf->pf_stage == st && !strcmp(pf->pf_address, address);
    if (r && pf->pf_sid == 0)
      pf->pf_sid = sid;
  }
  tvh_mutex_unlock(&pr->pr_lock);
  return r;
}

static probe_pass_t *
probe_pass_create ( mpegts_probe_t *pr, mpegts_service_t *svc, const decap_stage_t *st,
                    const char *address )
{
  probe_pass_t *pp;
  int error = 0;
  int n;

  if (!DECAP_STAGE_HAS(st, in_pids))
    return NULL;
  pp = calloc(1, sizeof(*pp));
  n = st->in_pids(address, pp->pp_pids, PROBE_PASS_PIDS);
  /* (a stage gives max PIDs at most) */
  n = MIN(n, PROBE_PASS_PIDS);
  if (n <= 0) {
    free(pp);
    return NULL;
  }
  pp->pp_npids = n;
  pp->pp_sid = service_id16(svc);
  /* the service carries the PIDs from now on: streams of it, descrambled */
  mpegts_service_carry(svc, pp->pp_pids, n);
  pp->pp_root = probe_node_create_one(pr, st, pp->pp_sid);
  profile_chain_init(&pp->pp_prch, NULL, svc, 0);
  pp->pp_prch.prch_st = &pr->pr_sq.sq_st;
  pp->pp_prch.prch_flags = SUBSCRIPTION_MPEGTS;
  pp->pp_sub = subscription_create_from_service(&pp->pp_prch, NULL, pr->pr_scan_weight, "probe",
                                                SUBSCRIPTION_MPEGTS | SUBSCRIPTION_ONESHOT |
                                                SUBSCRIPTION_CONTACCESS,
                                                NULL, NULL, pr->pr_name, &error);
  if (pp->pp_sub == NULL) {
    tvhdebug(LS_DECAP, "%s - no look through the service %d for %s %s (%s)", pr->pr_name,
             pp->pp_sid, st->name, address, streaming_code2txt(error ?: SM_CODE_TUNING_FAILED));
    profile_chain_close(&pp->pp_prch);
    free(pp->pp_root);
    free(pp);
    return NULL;
  }
  pp->pp_sub->ths_flags &= ~SUBSCRIPTION_ONESHOT;
  tvhinfo(LS_DECAP, "%s - its service %d announces %s %s, not found as it is: "
          "looking through the service", pr->pr_name, pp->pp_sid, st->name, address);
  return pp;
}

/* what the first look found in PIDs that the PMT of a service lists as its
 * streams is carried in that service, clear as it is now: a T2-MI stream, a
 * DAB ensemble, IP in MPE in the one stream of a "radio" service */
#define PROBE_FIND_PIDS 8

static void
probe_finds_services ( mpegts_probe_t *pr )
{
  struct {
    probe_find_t *pf;
    uint16_t      pids[PROBE_FIND_PIDS];
    int           n;
  } *fp;
  probe_find_t *pf;
  uint16_t sid;
  int i, k = 0, n;

  if (pr->pr_kind != DECAP_TS)
    return;
  /* the thread may still add finds: as many as there are at most */
  fp = calloc(PROBE_FINDS_MAX, sizeof(*fp));
  if (fp == NULL)
    return;
  tvh_mutex_lock(&pr->pr_lock);
  n = MIN(pr->pr_nfinds, PROBE_FINDS_MAX);
  for (i = 0; i < n; i++) {
    pf = pr->pr_finds[i];
    if (pf->pf_node != pr->pr_root || pf->pf_sid || !DECAP_STAGE_HAS(pf->pf_stage, in_pids))
      continue;
    fp[k].n = pf->pf_stage->in_pids(pf->pf_address, fp[k].pids, PROBE_FIND_PIDS);
    /* (a stage gives max PIDs at most) */
    fp[k].n = MIN(fp[k].n, PROBE_FIND_PIDS);
    if (fp[k].n > 0)
      fp[k++].pf = pf;
  }
  tvh_mutex_unlock(&pr->pr_lock);
  for (i = 0; i < k; i++) {
    sid = mpegts_decap_service_of_pids(pr->pr_mm, fp[i].pids, fp[i].n);
    if (sid == 0)
      continue;
    tvh_mutex_lock(&pr->pr_lock);
    fp[i].pf->pf_sid = sid;
    tvh_mutex_unlock(&pr->pr_lock);
  }
  free(fp);
}

/* how many streams the second look takes up, 0: there is none */
static int
probe_pass_start ( mpegts_probe_t *pr )
{
  mpegts_mux_t *mm = pr->pr_mm;
  mpegts_service_t *svc;
  probe_pass_t *made[PROBE_PASSES_MAX];
  struct {
    const decap_stage_t *stage;
    char                 address[sizeof(svc->s_announced[0].address)];
  } an[MPEGTS_SERVICE_ANNOUNCED];
  int i, n, k = 0;

  if (pr->pr_kind != DECAP_TS || pr->pr_npasses)
    return 0;
  probe_finds_services(pr);
  LIST_FOREACH(svc, &mm->mm_services, s_dvb_mux_link) {
    tvh_mutex_lock(&svc->s_stream_mutex);
    n = svc->s_announced_count;
    for (i = 0; i < n; i++) {
      an[i].stage = svc->s_announced[i].stage;
      strlcpy(an[i].address, svc->s_announced[i].address, sizeof(an[i].address));
    }
    tvh_mutex_unlock(&svc->s_stream_mutex);
    for (i = 0; i < n && k < PROBE_PASSES_MAX; i++) {
      if (probe_found_at(pr, an[i].stage, an[i].address, service_id16(svc)))
        continue;
      made[k] = probe_pass_create(pr, svc, an[i].stage, an[i].address);
      if (made[k])
        k++;
    }
  }
  if (k == 0)
    return 0;
  /* from here on the thread gets the packets of the services, and the times
   * count anew; the mux as it is has been looked at */
  tvh_mutex_lock(&pr->pr_lock);
  for (i = 0; i < k; i++)
    pr->pr_pass[i] = made[i];
  pr->pr_npasses = k;
  pr->pr_first_data = 0;
  pr->pr_last_find = 0;
  tvh_mutex_unlock(&pr->pr_lock);
  pr->pr_start2 = mclk();
  if (pr->pr_sub) {
    subscription_unsubscribe(pr->pr_sub, UNSUBSCRIBE_FINAL);
    pr->pr_sub = NULL;
  }
  return k;
}

/* the look so far has been long enough: the second one begins, or the probe
 * ends */
static void
probe_next ( mpegts_probe_t *pr, const char *why )
{
  if (probe_pass_start(pr))
    mtimer_arm_rel(&pr->pr_timer, probe_timer_cb, pr, sec2mono(1));
  else
    probe_end(pr, why);
}

/* once a second: whether the probe has looked long enough */
static void
probe_timer_cb ( void *aux )
{
  mpegts_probe_t *pr = aux;
  const int64_t now = mclk();
  int64_t last;
  int64_t first;
  int failed;

  tvh_mutex_lock(&pr->pr_lock);
  last = pr->pr_last_find;
  first = pr->pr_first_data;
  failed = pr->pr_failed;
  tvh_mutex_unlock(&pr->pr_lock);
  if (failed) {
    probe_end(pr, "the mux did not start");
    return;
  }
  if (pr->pr_npasses) {
    /* the second look: until nothing new comes after a find, or none came */
    if (last ? now - last >= sec2mono(PROBE_TIME_AFTER) ||
               now - pr->pr_start2 >= sec2mono(PROBE_TIME_SERVICE_MAX)
             : now - pr->pr_start2 >= sec2mono(PROBE_TIME_SERVICE))
      probe_end(pr, last ? "nothing new" : first ? "nothing found through the services"
                                                 : "nothing came through the services");
    else
      mtimer_arm_rel(&pr->pr_timer, probe_timer_cb, pr, sec2mono(1));
    return;
  }
  if (first == 0) {
    if (now - pr->pr_start >= sec2mono(PROBE_TIME_NODATA)) {
      probe_end(pr, "no data");
      return;
    }
    mtimer_arm_rel(&pr->pr_timer, probe_timer_cb, pr, sec2mono(1));
    return;
  }
  if (now - first >= sec2mono(PROBE_TIME_MAX)) {
    probe_next(pr, "the longest time");
    return;
  }
  if (now - first >= sec2mono(PROBE_TIME_MIN) &&
      (last == 0 || now - last >= sec2mono(PROBE_TIME_AFTER))) {
    probe_next(pr, last ? "nothing new" : "nothing found");
    return;
  }
  mtimer_arm_rel(&pr->pr_timer, probe_timer_cb, pr, sec2mono(1));
}

/* a probe of a mux: 0 started (or already running), else why not */
int
mpegts_probe_start ( mpegts_mux_t *mm, int weight, int apply )
{
  mpegts_probe_t *pr;
  mpegts_service_t *ms;
  mpegts_apids_t pids;
  int error = 0;

  lock_assert(&global_lock);

  if (mm->mm_probe)
    return 0;
  pr = calloc(1, sizeof(*pr));
  pr->pr_mm = mm;
  strlcpy(pr->pr_name, mm->mm_nicename ?: "", sizeof(pr->pr_name));
  pr->pr_kind = probe_kind(mm);
  pr->pr_apply = apply;
  /* the sub-muxes are scanned as the mux is, or by hand */
  if (mm->mm_scan_state == MM_SCAN_STATE_ACTIVE) {
    pr->pr_scan_weight = mm->mm_scan_weight ?: SUBSCRIPTION_PRIO_SCAN_INIT;
    pr->pr_scan_flags = mm->mm_scan_flags ?: SUBSCRIPTION_INITSCAN;
  } else {
    pr->pr_scan_weight = SUBSCRIPTION_PRIO_SCAN_USER;
    pr->pr_scan_flags = SUBSCRIPTION_USERSCAN;
  }
  mm->mm_probe_scan_fail = 0;
  pr->pr_start = mclk();
  tvh_mutex_init(&pr->pr_lock, NULL);
  streaming_queue_init_ctrl(&pr->pr_sq, 0, PROBE_QUEUE_SIZE);
  if (pr->pr_kind == DECAP_GS)
    pr->pr_gs = decap_gs_source_create(probe_source_out, pr);
  if (pr->pr_kind == DECAP_IQ)
    pr->pr_iq = decap_iq_source_create(probe_source_out, pr);
  pr->pr_root = probe_node_create(pr, NULL, pr->pr_kind, 0);
  atomic_set(&pr->pr_run, 1);
  if (tvh_thread_create(&pr->pr_thread, NULL, probe_thread, pr, "probe")) {
    atomic_set(&pr->pr_run, 0);
    probe_free(pr);
    return SM_CODE_TUNING_FAILED;
  }

  /* the whole mux: all its PIDs, its BBFrames, its samples */
  profile_chain_init(&pr->pr_prch, NULL, mm, 0);
  pr->pr_prch.prch_st = &pr->pr_sq.sq_st;
  pr->pr_prch.prch_flags = SUBSCRIPTION_MPEGTS;
  pr->pr_sub = subscription_create_from_mux(&pr->pr_prch, NULL, weight > 0 ? weight : 10, "probe",
                                            SUBSCRIPTION_MPEGTS | SUBSCRIPTION_ONESHOT,
                                            NULL, NULL, pr->pr_name, &error);
  if (pr->pr_sub == NULL) {
    tvhdebug(LS_DECAP, "%s - no probe (%s)", pr->pr_name,
             streaming_code2txt(error ?: SM_CODE_TUNING_FAILED));
    probe_free(pr);
    return error ?: SM_CODE_TUNING_FAILED;
  }
  pr->pr_sub->ths_flags &= ~SUBSCRIPTION_ONESHOT;
  ms = (mpegts_service_t *)pr->pr_sub->ths_service;
  mpegts_pid_init(&pids);
  if (pr->pr_kind == DECAP_GS)
    mpegts_pid_add(&pids, DVB_BBFRAMES_PID, MPS_WEIGHT_RAW);
  else if (pr->pr_kind == DECAP_IQ)
    mpegts_pid_add(&pids, DECAP_IQ_PID, MPS_WEIGHT_RAW);
  else
    pids.all = 1;
  ms->s_update_pids(ms, &pids);
  mpegts_pid_done(&pids);
  mm->mm_probe = pr;
  tvhdebug(LS_DECAP, "%s - probe of its %s started, %d stages", pr->pr_name,
           mpegts_decap_kind_name(pr->pr_kind), pr->pr_root->pn_count);
  mtimer_arm_rel(&pr->pr_timer, probe_timer_cb, pr, sec2mono(1));
  return 0;
}

/* the mux goes away: its probe ends without making anything */
void
mpegts_probe_stop ( mpegts_mux_t *mm )
{
  mpegts_probe_t *pr = mm->mm_probe;

  if (pr == NULL)
    return;
  mm->mm_probe = NULL;
  probe_free(pr);
  /* a blindscan that waits for it: what there is */
  mpegts_network_scan_blind_probed(mm, -1);
}

/* whether a probe looks at a mux alongside its scan (and makes its sub-muxes) */
int
mpegts_probe_scanning ( mpegts_mux_t *mm )
{
  return mm->mm_probe != NULL && mm->mm_probe->pr_apply;
}

/*
 * A scan: the probes of a mux look at it alongside, where its network
 * finds sub-muxes. Not at once: the scan has just started its
 * subscription.
 */
static void
probe_scan_cb ( void *aux )
{
  mpegts_mux_t *mm = aux;

  mm->mm_probe_scan_pending = 0;
  if (mm->mm_scan_state != MM_SCAN_STATE_ACTIVE)
    return;
  /* (where the network finds no sub-muxes only for the verdict on its
   * frames: nothing is made) */
  if (mpegts_probe_start(mm, mm->mm_scan_weight, mm->mm_network->mn_submux_find) !=
      SM_CODE_NO_FREE_ADAPTER)
    return;
  /* the tuner of the scan is still being set up (a rotor command, a switch
   * that takes its time) and lets nothing join: again, as long as the scan
   * runs */
  mm->mm_probe_scan_pending = 1;
  mtimer_arm_rel(&mm->mm_probe_scan_timer, probe_scan_cb, mm, ms2mono(500));
}

/* a transponder tuned for its BBFrames on trial: its probe decides */
static int
probe_frames_on_trial ( mpegts_mux_t *mm )
{
  return idnode_is_instance(&mm->mm_id, &dvb_mux_dvbs_class) &&
         ((dvb_mux_t *)mm)->lm_frames_trial != 0;
}

/* a stage takes what a mux of this kind gives (none: an SDR window without
 * the plugin of its demodulators, a TS without plugins) */
static int
probe_has_stages ( decap_kind_t kind )
{
  const decap_stage_t *const *s;

  for (s = decap_stages(); *s; s++)
    if ((*s)->in == kind)
      return 1;
  return 0;
}

void
mpegts_probe_scan ( mpegts_mux_t *mm )
{
  if ((!mm->mm_network->mn_submux_find && !probe_frames_on_trial(mm)) ||
      mm->mm_probe || mm->mm_probe_scan_pending)
    return;
  /* (a probe with no stage would only hold the input; one of frames on
   * trial gives its verdict with none too) */
  if (!probe_frames_on_trial(mm) && !probe_has_stages(probe_kind(mm)))
    return;
  mm->mm_probe_scan_pending = 1;
  mtimer_arm_rel(&mm->mm_probe_scan_timer, probe_scan_cb, mm, ms2mono(500));
}

/* whether the last probe of a mux found something */
static int
probe_found_any ( mpegts_mux_t *mm )
{
  /* (finds of an older probe, saved with the mux, tell nothing about the
   * scan now: the transponder may be gone) */
  return mm->mm_probe_fresh && mm->mm_probe_finds != NULL &&
         !htsmsg_is_empty(mm->mm_probe_finds);
}

/*
 * A transponder that is tuned for its BBFrames from now on (MATYPE-1, EN
 * 302 307-1 5.1.6): one with several input streams, or a single one that is
 * no TS and gave no tables as it was tuned. The stages read what it carries
 * from the frames - the input streams by bbf-ts and gse, whose probes look
 * at the frame headers. Only a mux of the transponder itself (no input
 * stream chosen), scanned on a tuner that delivers the frames, its MATYPE
 * read at this tune.
 */
static int
probe_frames_wanted ( mpegts_mux_t *mm, int result )
{
  const dvb_mux_t *lm = (dvb_mux_t *)mm;
  const mpegts_input_t *mi = mm->mm_active ? mm->mm_active->mmi_input : NULL;

  const mpegts_service_t *s;
  const th_subscription_t *ths;

  if (mi == NULL || !mi->mi_frames || mpegts_mux_is_submux(mm) ||
      !idnode_is_instance(&mm->mm_id, &dvb_mux_dvbs_class) || lm->lm_frames ||
      lm->lm_tuning.dmc_fe_stream_id != DVB_NO_STREAM_ID_FILTER || lm->lm_matype < 0)
    return 0;
  if ((lm->lm_matype & 0x20) &&
      ((lm->lm_matype >> 6) == 3 || result != MM_SCAN_FAIL))
    return 0;
  /* a client reads its TS (SAT>IP, a stream of the whole mux): it would get
   * none from the frames */
  LIST_FOREACH(ths, &mm->mm_raw_subs, ths_mux_link)
    if (ths->ths_flags & SUBSCRIPTION_STREAMING) {
      tvhinfo(LS_DECAP, "%s - %s reads its TS: not tuned for its BBFrames (MATYPE 0x%02x)",
              mm->mm_nicename, ths->ths_title, lm->lm_matype & 0xff);
      return 0;
    }
  /* the services of a mux tuned for its frames go (probe_drop_services),
   * their copies come anew in the sub-muxes of the input streams, with new
   * uuids: a mux whose services are mapped to channels (a configuration
   * that had no BBFrames, of upstream for one) keeps them - and is tuned as
   * before - until the user turns "Frames" on */
  LIST_FOREACH(s, &mm->mm_services, s_dvb_mux_link)
    if (LIST_FIRST(&s->s_channels) != NULL) {
      tvhinfo(LS_DECAP, "%s - its services are mapped to channels: not tuned for its "
              "BBFrames by itself (MATYPE 0x%02x)", mm->mm_nicename, lm->lm_matype & 0xff);
      return 0;
    }
  return 1;
}

typedef struct probe_retune {
  char uuid[UUID_HEX_SIZE];
  int  weight;
  int  flags;
} probe_retune_t;

/* tuned anew, for the frames, and scanned so */
static void
probe_retune_cb ( void *aux, int disarmed )
{
  probe_retune_t *rt = aux;
  mpegts_mux_t *mm;

  if (!disarmed) {
    tvh_mutex_lock(&global_lock);
    mm = mpegts_mux_find(rt->uuid);
    if (mm != NULL) {
      if (mm->mm_active)
        mm->mm_stop(mm, 1, SM_CODE_SOURCE_RECONFIGURED);
      mpegts_network_scan_queue_add(mm, rt->weight, rt->flags, 2);
    }
    tvh_mutex_unlock(&global_lock);
  }
  free(rt);
}

/*
 * A transponder that a scan tuned for its BBFrames on the MATYPE its tuner
 * told, now that its frames were looked at. The tuner reads the MATYPE once,
 * as it locks, and may read it before a frame came (seen: 0x00 for a narrow
 * carrier whose frames say 0xF2); every frame has it in its header. Frames
 * that tell something a tuner does not give as a TS - input streams, GSE, a
 * generic stream - confirm it: kept, and saved from now on. Frames of a
 * single transport stream, or none at all: it is taken back - tuned as a TS
 * again and scanned so, without a look at the MATYPE of the tuner this
 * time; its services and what was made of it stay as they are.
 * Returns 1 when it was taken back.
 */
#define PROBE_VERDICT_FRAMES 8  /* the frames that tell what the transponder is */

static int
probe_frames_verdict ( mpegts_probe_t *pr )
{
  mpegts_mux_t *mm = pr->pr_mm;
  dvb_mux_t *lm = (dvb_mux_t *)mm;
  probe_retune_t *rt;

  int matype;

  /* (the probe of its frames: one that looked at it as a TS says nothing) */
  if (pr->pr_kind != DECAP_GS || !idnode_is_instance(&mm->mm_id, &dvb_mux_dvbs_class) ||
      !lm->lm_frames_trial)
    return 0;
  /* (a probe that could not look - its subscription did not start, or
   * was overridden - tells nothing: the trial waits for the next one) */
  if (pr->pr_failed)
    return 0;
  matype = lm->lm_frames_trial & 0xff;
  lm->lm_frames_trial = 0;
  /* (most of them, as the probes of the stages take it: a frame that is
   * none may pass the CRC of its header) */
  if (pr->pr_gs_frames >= PROBE_VERDICT_FRAMES && pr->pr_gs_plain * 2 <= pr->pr_gs_frames) {
    tvhinfo(LS_DECAP, "%s - its BBFrames confirm it (%"PRIu64" frames, %"PRIu64" of a single TS)",
            pr->pr_name, pr->pr_gs_frames, pr->pr_gs_plain);
    return 0;
  }
  if (pr->pr_gs_frames >= PROBE_VERDICT_FRAMES)
    tvhwarn(LS_DECAP, "%s - MATYPE 0x%02X of the tuner, but its BBFrames are those of a single TS "
            "(%"PRIu64" of %"PRIu64"): tuned as a TS again",
            pr->pr_name, matype, pr->pr_gs_plain, pr->pr_gs_frames);
  else
    tvhinfo(LS_DECAP, "%s - no BBFrames to confirm MATYPE 0x%02X of the tuner (%"PRIu64" frames): "
            "tuned as a TS again", pr->pr_name, matype, pr->pr_gs_frames);
  lm->lm_frames = 0;
  lm->lm_frames_refuted = 1;
  rt = calloc(1, sizeof(*rt));
  idnode_uuid_as_str(&mm->mm_id, rt->uuid);
  rt->weight = pr->pr_scan_weight ?: SUBSCRIPTION_PRIO_SCAN_INIT;
  rt->flags = pr->pr_scan_flags ?: SUBSCRIPTION_INITSCAN;
  tasklet_arm_alloc(probe_retune_cb, rt);
  return 1;
}

/*
 * The end of the scan of a mux. A transponder whose MATYPE tells input
 * streams, or a stream that is no TS, is tuned for its BBFrames from now on
 * and scanned again: its result comes from that scan. One whose tables
 * could not be read is readable all the same where the stages find
 * something in it - BBFrames, the samples of a radio, a TS of data alone.
 * While its probe looks, the result is left to it.
 */
int
mpegts_probe_scan_result ( mpegts_mux_t *mm, int result )
{
  probe_retune_t *rt;
  int refuted = 0;

  /* (its frames took it back, this is the scan after that: not again) */
  if (!mpegts_mux_is_submux(mm) && idnode_is_instance(&mm->mm_id, &dvb_mux_dvbs_class)) {
    refuted = ((dvb_mux_t *)mm)->lm_frames_refuted;
    /* (used up by a scan that ended - one that was only stopped, as the
     * scan of the frames is for the new tune, comes here with no result) */
    if (result != MM_SCAN_NONE)
      ((dvb_mux_t *)mm)->lm_frames_refuted = 0;
  }
  /* a scan that was only stopped (by the user) tells nothing about the
   * transponder: it is not tuned for its frames from that */
  if (result == MM_SCAN_NONE)
    return result;
  /* (a scan that ran on its tuner: one that failed while it waited may
   * see the tuner of a viewer in mm_active) */
  if (!refuted && mm->mm_scan_state == MM_SCAN_STATE_ACTIVE && probe_frames_wanted(mm, result)) {
    dvb_mux_t *lm = (dvb_mux_t *)mm;
    tvhinfo(LS_DECAP, "%s - MATYPE 0x%02X, %s: tuned for its BBFrames, to see what they tell",
            mm->mm_nicename, lm->lm_matype,
            !(lm->lm_matype & 0x20) ? "several input streams" : "a single stream that is no TS");
    lm->lm_frames = 1;
    /* on trial until the probe of the frames saw them (in a network that
     * finds no sub-muxes a probe looks for this alone - a MATYPE the driver
     * read wrong would else be kept for good): the MATYPE that started it
     * is kept for its report */
    lm->lm_frames_trial = 0x100 | (lm->lm_matype & 0xff);
    idnode_changed(&mm->mm_id);
    /* what the probe looks at is the TS of the tuner */
    mtimer_disarm(&mm->mm_probe_scan_timer);
    mm->mm_probe_scan_pending = 0;
    mpegts_probe_stop(mm);
    mm->mm_probe_scan_fail = 0;
    rt = calloc(1, sizeof(*rt));
    idnode_uuid_as_str(&mm->mm_id, rt->uuid);
    rt->weight = mm->mm_scan_weight ?: SUBSCRIPTION_PRIO_SCAN_INIT;
    /* (with the flags the scan ran with: a scan that ended has none left) */
    rt->flags = mm->mm_scan_flags ?: mm->mm_scan_start_flags ?: SUBSCRIPTION_INITSCAN;
    tasklet_arm_alloc(probe_retune_cb, rt);
    return MM_SCAN_NONE;
  }
  if (result != MM_SCAN_FAIL)
    return result;
  if (mpegts_probe_scanning(mm)) {
    /* (it keeps looking: a narrow carrier may lock only after the scan
     * gave up - the probe waits for data longer) */
    mm->mm_probe_scan_fail = 1;
    return MM_SCAN_NONE;
  }
  return probe_found_any(mm) ? MM_SCAN_OK : result;
}
