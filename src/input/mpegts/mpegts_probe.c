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
#define PROBE_PMTS_MAX     512   /* the program maps of a TS that are kept, each with its PID */
#define PROBE_STAGES_MAX   32
#define PROBE_CARRIERS_MAX 64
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
/* streams of services looked into at once (one subscription per service,
 * the streams of a service one after the other): a feed transponder has
 * many services with a TS piped in a stream, each looked at through it */
#define PROBE_PASSES_MAX   32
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
  int                  pn_pass;       /* of the second look (a pass and the nodes after it) */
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
  char                *pf_content;    /* what it carries for the most part ("tellicast"), NULL not told */
  char                *pf_chain;      /* from the mux to here */
  probe_find_t        *pf_parent;     /* the find whose output it was found in, NULL: in the mux */
  int                  pf_depth;      /* of its node (which may be freed before the find) */
  uint16_t             pf_sid;        /* the service of the mux it came through, 0: none */
  int                  pf_pass;       /* found by the second look */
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
  tvh_uuid_t           pp_svc;        /* the service that carries pp_pids for it */
  uint16_t             pp_pids[PROBE_PASS_PIDS];
  int                  pp_npids;
  int                  pp_carried;    /* the service carries them (global lock) */
  profile_chain_t      pp_prch;
  th_subscription_t   *pp_sub;        /* on the service: the first pass of a service has it,
                                       * for all of them */
  probe_node_t        *pp_root;
};

struct mpegts_probe {
  mpegts_mux_t        *pr_mm;
  char                 pr_name[256];  /* of the mux at the start, for the thread */
  decap_kind_t         pr_kind;
  int                  pr_apply;      /* make the sub-muxes of what is found */
  int                  pr_result;     /* it decides the scan result of the mux (probe_result) */
  int                  pr_held;       /* it holds the mux for its sub-muxes (probe_hold) */
  int                  pr_queued;     /* sub-muxes it put in the scan queue */
  int                  pr_scan_weight; /* and scan them so */
  int                  pr_scan_flags;
  int                  pr_path_flags; /* the way the mux was tuned through at the start
                                         (SUBSCRIPTION_PATH_*): its subscriptions keep it */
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
  int64_t              pr_waits;      /* when its mux was tuned and the wait for data began */
  int                  pr_dead;       /* it ends because the mux has no signal */
  /* with pr_lock: what the thread found and got, for the timer */
  tvh_mutex_t          pr_lock;
  int64_t              pr_first_data; /* mono, 0 none yet */
  int64_t              pr_first_data2; /* ... of the second look */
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
  /* (pr_lock) the program map tables seen in the PIDs of a TS: where the
   * map of which program is. For the services a PAT leaves out
   * (probe_apply_pmts) */
  int                  pr_pmt_find;   /* (set at the start) the network asks for it */
  int                  pr_npmts;
  struct {
    uint16_t           pid;
    uint16_t           sid;
    uint8_t            done;    /* given to its service */
  }                    pr_pmts[PROBE_PMTS_MAX];
  /* (pr_lock) the names a stage read for other streams of the mux
   * (DECAP_FOUND_NAME): where the stream is, what it is called */
  int                  pr_nnames;
  char                *pr_name_at[PROBE_FINDS_MAX];
  char                *pr_name_is[PROBE_FINDS_MAX];
  /* (pr_lock) the carriers of the broadcast network a stage read
   * (DECAP_FOUND_CARRIER: the NIF of DVB-NIP, as a NIT describes them) */
  int                  pr_ncarriers;
  struct probe_carrier *pr_carriers[PROBE_CARRIERS_MAX];
};

/* a carrier a stage told, kept until the probe applies what it found (a
 * tvh-decap before 0.6 has no carriers: DECAP_FOUND_CARRIER says it) */
#ifdef DECAP_FOUND_CARRIER
typedef struct probe_carrier {
  decap_carrier_t      c;
  char                 key[64];
  char                 provider[64];
  char                 system[16];
  char                 modulation[16];
  char                 fec[16];
} probe_carrier_t;
#endif

static void probe_node_feed ( probe_node_t *n, const decap_unit_t *u );
static void probe_found ( void *opaque, const decap_found_t *f );
static void probe_timer_cb ( void *aux );
static void probe_end ( mpegts_probe_t *pr, const char *why );
#ifdef DECAP_FOUND_CARRIER
static void probe_apply_network ( mpegts_probe_t *pr );
#endif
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
  n->pn_pass = 1;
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

/* A copy of a text that a stage reports, which may come straight out of the
 * stream: valid UTF-8 (RFC 3629), with a "?" for each byte that is not part of
 * a character. The names of the muxes go to the web interface in the frames of
 * a WebSocket, and a browser closes the connection if one of them is not valid
 * (RFC 6455 8.1). NULL if there is no text */
static char *
probe_text_dup ( const char *text )
{
  unsigned char *p, lo, hi;
  char *r;
  int i, n;

  if (text == NULL || text[0] == '\0')
    return NULL;
  r = strdup(text);
  for (p = (unsigned char *)r; *p; ) {
    /* the bytes that follow the first one, and the range of the next */
    n = *p < 0x80 ? 0 : *p < 0xc2 ? -1 : *p < 0xe0 ? 1 : *p < 0xf0 ? 2 : *p < 0xf5 ? 3 : -1;
    lo = *p == 0xe0 ? 0xa0 : *p == 0xf0 ? 0x90 : 0x80;
    hi = *p == 0xed ? 0x9f : *p == 0xf4 ? 0x8f : 0xbf;
    for (i = 1; i <= n && p[i] >= lo && p[i] <= hi; i++) {
      lo = 0x80;
      hi = 0xbf;
    }
    if (n < 0 || i <= n)
      *p++ = '?';
    else
      p += n + 1;
  }
  return r;
}

/* a text of a find that its probe tells anew */
static void
probe_find_text ( char **text, const char *now )
{
  char *t = probe_text_dup(now);

  if (t == NULL)
    return;
  if (strcmp(*text ?: "", t)) {
    free(*text);
    *text = t;
  } else {
    free(t);
  }
}

/* the content a find tells (DECAP_FOUND_CONTENT): one word as it is to be,
 * a name made of letters, digits and "-"; another is not taken (it comes
 * from a plugin) */
static const char *
probe_found_content ( const decap_found_t *f )
{
  const char *c;

  if (!(f->flags & DECAP_FOUND_CONTENT) || f->content == NULL || !f->content[0] ||
      strlen(f->content) > 32)
    return NULL;
  for (c = f->content; *c; c++)
    if (!((*c >= 'a' && *c <= 'z') || (*c >= '0' && *c <= '9') || *c == '-'))
      return NULL;
  return f->content;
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
      probe_find_text(&pf->pf_content, probe_found_content(f));
      return pf;
    }
  }
  return NULL;
}

/* a name a probe read for another stream of the mux: kept for the sub-mux
 * of that stream (the last one told for a stream holds) */
static void
probe_named ( mpegts_probe_t *pr, const decap_stage_t *st, const char *at, const char *told )
{
  char *name;
  int i;

  if (told == NULL || strpbrk(told, "\t\n\r") || (name = probe_text_dup(told)) == NULL)
    return;
  tvh_mutex_lock(&pr->pr_lock);
  for (i = 0; i < pr->pr_nnames; i++)
    if (!strcmp(pr->pr_name_at[i], at))
      break;
  if (i < pr->pr_nnames ? !strcmp(pr->pr_name_is[i], name) : i == PROBE_FINDS_MAX) {
    tvh_mutex_unlock(&pr->pr_lock);
    free(name);
    return;
  }
  if (i == pr->pr_nnames)
    pr->pr_name_at[pr->pr_nnames++] = strdup(at);
  else
    free(pr->pr_name_is[i]);
  pr->pr_name_is[i] = name;
  /* (as a find: the probe goes on for what may come after it) */
  pr->pr_last_find = mclk();
  tvh_mutex_unlock(&pr->pr_lock);
  tvhdebug(LS_DECAP, "%s - %s names \"%s\": %s", pr->pr_name, st->name, at, name);
}

/* the name the mux gives a find beside its stream: told for the addresses
 * of the stages that lead to it from the mux, a space between; NULL none */
static const char *
probe_find_given ( const mpegts_probe_t *pr, const probe_find_t *pf )
{
  const probe_find_t *path[PROBE_DEPTH_MAX + 1];
  char at[512];
  size_t o = 0;
  int n = 0;
  int k;

  for ( ; pf && n < (int)ARRAY_SIZE(path); pf = pf->pf_parent)
    path[n++] = pf;
  if (pf)
    return NULL;
  at[0] = '\0';
  for (k = n; k-- > 0; ) {
    o += snprintf(at + o, sizeof(at) - o, "%s%s", o ? " " : "", path[k]->pf_address);
    if (o >= sizeof(at))
      return NULL;
  }
  for (k = 0; k < pr->pr_nnames; k++)
    if (!strcmp(pr->pr_name_at[k], at))
      return pr->pr_name_is[k];
  return NULL;
}

#ifdef DECAP_FOUND_CARRIER
/* a carrier a stage told (DECAP_FOUND_CARRIER), by its key: kept - again
 * as it is told now - for probe_apply_network() */
static void
probe_carrier ( mpegts_probe_t *pr, const decap_stage_t *st, const char *key, const decap_found_t *f )
{
  const decap_carrier_t *c = f->carrier;
  probe_carrier_t *pc;
  char *provider;
  int i;

  if (c == NULL || key[0] == '\0' || strlen(key) >= sizeof(pc->key) || c->system == NULL ||
      !c->frequency)
    return;
  tvh_mutex_lock(&pr->pr_lock);
  for (i = 0; i < pr->pr_ncarriers && strcmp(pr->pr_carriers[i]->key, key); i++)
    ;
  if (i == pr->pr_ncarriers) {
    if (i == PROBE_CARRIERS_MAX) {
      tvh_mutex_unlock(&pr->pr_lock);
      return;
    }
    pr->pr_carriers[pr->pr_ncarriers++] = calloc(1, sizeof(probe_carrier_t));
  }
  pc = pr->pr_carriers[i];
  pc->c = *c;
  strlcpy(pc->key, key, sizeof(pc->key));
  provider = probe_text_dup(f->label);
  strlcpy(pc->provider, provider ?: "", sizeof(pc->provider));
  utf8_validate_inplace(pc->provider);
  free(provider);
  strlcpy(pc->system, c->system, sizeof(pc->system));
  strlcpy(pc->modulation, c->modulation ? c->modulation : "", sizeof(pc->modulation));
  strlcpy(pc->fec, c->fec ? c->fec : "", sizeof(pc->fec));
  pc->c.system = pc->system;
  pc->c.modulation = pc->modulation[0] ? pc->modulation : NULL;
  pc->c.fec = pc->fec[0] ? pc->fec : NULL;
  tvh_mutex_unlock(&pr->pr_lock);
  tvhdebug(LS_DECAP, "%s - %s tells a carrier of the network: %s%s%s", pr->pr_name, st->name, key,
           f->info ? ": " : "", f->info ? f->info : "");
}
#endif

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
  if (f->flags & DECAP_FOUND_NAME) {
    probe_named(pr, st, address, f->label);
    return;
  }
#ifdef DECAP_FOUND_CARRIER
  if (f->flags & DECAP_FOUND_CARRIER) {
    probe_carrier(pr, st, address, f);
    return;
  }
#endif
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
  pf->pf_label = probe_text_dup(f->label);
  pf->pf_info = probe_text_dup(f->info);
  pf->pf_content = probe_found_content(f) ? strdup(probe_found_content(f)) : NULL;
  pf->pf_told = (f->flags & DECAP_FOUND_TOLD) != 0;
  pf->pf_wrap = (f->flags & DECAP_FOUND_WRAP) != 0 && st->out == DECAP_TS;
  snprintf(chain, sizeof(chain), "%s%s%s%s%s",
           n->pn_parent ? n->pn_parent->pf_chain : "", n->pn_parent ? " / " : "",
           st->name, address[0] ? " " : "", address);
  /* (as a chain is stored: an address the stage gave with spaces around
   * it is found again) */
  pf->pf_chain = mpegts_submux_chain_canon(chain);
  pf->pf_parent = n->pn_parent;
  pf->pf_depth = n->pn_depth;
  pf->pf_sid = n->pn_sid;
  pf->pf_pass = n->pn_pass;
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
  pf->pf_child->pn_pass = n->pn_pass;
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
    if (pr->pr_first_data2 == 0)
      pr->pr_first_data2 = mclk();
    pr->pr_packets2 += got;
    tvh_mutex_unlock(&pr->pr_lock);
  }
}

/* the program map sections in the packets of a TS: one that begins a
 * packet's payload and ends within it (a map of a few streams does), whole
 * by its CRC, tells its program - kept with the PID it came in, once */
static void
probe_pmts ( mpegts_probe_t *pr, const uint8_t *data, size_t n )
{
  const uint8_t *k, *s;
  size_t o, slen;
  uint16_t pid, sid;
  int i;

  for (k = data; n >= 188 && pr->pr_npmts < PROBE_PMTS_MAX; k += 188, n -= 188) {
    /* a payload that begins something, not scrambled, in a PID of no fixed
     * table */
    if (k[0] != 0x47 || (k[1] & 0xc0) != 0x40 || (k[3] & 0xd0) != 0x10)
      continue;
    pid = ((k[1] & 0x1f) << 8) | k[2];
    if (pid < 0x20 || pid == 0x1fff)
      continue;
    o = 4 + ((k[3] & 0x20) ? 1 + (size_t)k[4] : 0);
    if (o >= 188 || o + 1 + k[o] + 12 > 188)
      continue;
    s = k + o + 1 + k[o];
    if (s[0] != DVB_PMT_BASE || (s[1] & 0xc0) != 0x80 || !(s[5] & 1))
      continue;
    slen = 3 + (((size_t)(s[1] & 0x0f) << 8) | s[2]);
    if (slen < 16 || slen > (size_t)(k + 188 - s) || tvh_crc32(s, slen, 0xffffffff))
      continue;
    sid = (s[3] << 8) | s[4];
    /* (only this thread adds: what is there is read without the lock) */
    for (i = 0; i < pr->pr_npmts; i++)
      if (pr->pr_pmts[i].pid == pid && pr->pr_pmts[i].sid == sid)
        break;
    if (i == pr->pr_npmts) {
      tvh_mutex_lock(&pr->pr_lock);
      pr->pr_pmts[i].pid = pid;
      pr->pr_pmts[i].sid = sid;
      pr->pr_pmts[i].done = 0;
      pr->pr_npmts++;
      tvh_mutex_unlock(&pr->pr_lock);
    }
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
  if (pr->pr_gs || pr->pr_iq) {
    pr->pr_frame_packets += mpegts_decap_source_packets(pr->pr_gs, pr->pr_iq, data, n);
  } else if (n) {
    if (pr->pr_pmt_find)
      probe_pmts(pr, data, n);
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

/* the service of the mux a find is carried in: that of the stream of the mux
 * it was found in */
static uint16_t
probe_find_sid ( const probe_find_t *pf )
{
  while (pf->pf_sid == 0 && pf->pf_parent)
    pf = pf->pf_parent;
  return pf->pf_sid;
}

/* a find that makes a sub-mux: a TS - not one a stage only told (nothing
 * here unpacks it), nor one that only wraps what is found in it */
static inline int
probe_find_makes_submux ( const probe_find_t *pf )
{
  return pf->pf_stage->out == DECAP_TS && !pf->pf_told && !pf->pf_wrap;
}

/* what the broadcast makes of a mux by itself: so many sub-muxes in one mux,
 * sub-muxes in sub-muxes so deep, and so many in all below one mux at the
 * top - each level may have as many as the one above, and every sub-mux
 * is saved and scanned (more are found and shown, not made) */
#define PROBE_SUBMUX_MAX    128
#define PROBE_SUBMUX_DEPTH  4
#define PROBE_SUBMUX_TREE   1024

static int
probe_submux_room ( mpegts_probe_t *pr )
{
  mpegts_mux_t *mm = pr->pr_mm, *p, *sub, *root;
  int depth = 0, n = 0;

  for (p = mm; mpegts_mux_is_submux(p) && (p = mpegts_submux_parent(p)) != NULL; )
    if (++depth >= PROBE_SUBMUX_DEPTH)
      return 0;
  MPEGTS_SUBMUX_FOREACH(sub, mm)
    if (++n >= PROBE_SUBMUX_MAX)
      return 0;
  /* (all of the tree: the sub-muxes of the network whose way up ends at
   * the same mux) */
  root = mpegts_submux_root(mm);
  n = 0;
  LIST_FOREACH(sub, &mm->mm_network->mn_muxes, mm_network_link)
    if (mpegts_mux_is_submux(sub) && mpegts_submux_root(sub) == root &&
        ++n >= PROBE_SUBMUX_TREE)
      return 0;
  return 1;
}

/* the sub-mux of a TS that was found: made, or found again (its label, if
 * the probe tells another now); scanned as its parent was, new or known -
 * its services, and its probe looks into it. 1 when it is new */
static int
probe_apply_find ( mpegts_probe_t *pr, const probe_find_t *pf )
{
  mpegts_mux_t *sub = mpegts_submux_find(pr->pr_mm, pf->pf_chain);
  const uint16_t sid = probe_find_sid(pf);
  const char *given = probe_find_given(pr, pf);
  char name[256];
  char was[256];
  int made = 0, anew = 0;

  probe_find_name(pf, name, sizeof(name));
  if (sub == NULL && !probe_submux_room(pr)) {
    tvhwarn(LS_DECAP, "%s - the sub-mux \"%s\" is not made: %d sub-muxes in a mux, %d levels "
            "of them, %d in all below a mux at most", pr->pr_name, pf->pf_chain,
            PROBE_SUBMUX_MAX, PROBE_SUBMUX_DEPTH, PROBE_SUBMUX_TREE);
    return 0;
  }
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
  /* what the mux calls it beside its stream (a probe that read no name for
   * it leaves the one it has: an announcement comes now and then) */
  if (given && strcmp(sub->mm_sub_given ?: "", given)) {
    tvhinfo(LS_DECAP, "%s - the mux calls its sub-mux \"%s\" %s", pr->pr_name, pf->pf_chain, given);
    free(sub->mm_sub_given);
    sub->mm_sub_given = strdup(given);
    idnode_changed(&sub->mm_id);
    /* One that runs was opened under the name it had, so its stages are opened
     * anew. Its clients are moved to the new start instead of being told that
     * the sub-mux ended, which would end their streams and recordings */
    if (sub->mm_active)
      mpegts_mux_restart(sub);
    anew = 1;
  }
  /* in a stream a service of the mux has: its PIDs are taken through it */
  if (sid && sub->mm_sub_service != sid) {
    tvhinfo(LS_DECAP, "%s - the sub-mux \"%s\" is carried in the service %d", pr->pr_name,
            pf->pf_chain, sid);
    sub->mm_sub_service = sid;
    idnode_changed(&sub->mm_id);
    anew = 1;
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
  /* at once: the mux is held for them (probe_hold). Not a known one that
   * was scanned while the probe looked - it started with the lock of its
   * parent - unless it is to be read anew (another name, another service) */
  if (sub->mm_enabled == MM_ENABLE &&
      (made || anew || sub->mm_scan_ended < pr->pr_start)) {
    mpegts_network_scan_queue_add(sub, pr->pr_scan_weight, pr->pr_scan_flags, 0);
    pr->pr_queued++;
  }
  return made;
}

/* whether the probe found a TS at this chain */
static int
probe_found_chain ( const mpegts_probe_t *pr, const char *chain )
{
  int i;

  for (i = 0; i < pr->pr_nfinds; i++)
    if (probe_find_makes_submux(pr->pr_finds[i]) && mpegts_submux_chain_same(pr->pr_finds[i]->pf_chain, chain))
      return 1;
  return 0;
}

/* a sub-mux of the mux that was not found: scanned, it ends as its own scan
 * does (gone, it fails; only missed by the probe, it is read). Its scan may
 * have run while the probe looked, as in probe_apply_find(): then its result is
 * known already */
static void
probe_apply_missed ( mpegts_probe_t *pr )
{
  mpegts_mux_t *mm = pr->pr_mm;
  mpegts_mux_t *sub;

  MPEGTS_SUBMUX_FOREACH(sub, mm) {
    if (!mpegts_mux_is_submux(sub) || sub->mm_enabled != MM_ENABLE ||
        sub->mm_scan_ended >= pr->pr_start || probe_found_chain(pr, sub->mm_sub_chain))
      continue;
    tvhinfo(LS_DECAP, "%s - the sub-mux \"%s\" was not found: it is scanned", pr->pr_name,
            sub->mm_sub_chain);
    mpegts_network_scan_queue_add(sub, pr->pr_scan_weight, pr->pr_scan_flags, 0);
    pr->pr_queued++;
  }
}

/* the mux has no signal through any of its ways: its sub-muxes have failed
 * with it, and it is not tuned once more for each of them to find that out */
static void
probe_submuxes_failed ( mpegts_mux_t *mm )
{
  mpegts_mux_t *sub;

  MPEGTS_SUBMUX_FOREACH(sub, mm) {
    if (!mpegts_mux_is_submux(sub) || sub->mm_enabled != MM_ENABLE || sub->mm_active ||
        sub->mm_scan_state != MM_SCAN_STATE_IDLE)
      continue;
    sub->mm_scan_tried = gclk();
    sub->mm_scan_result = MM_SCAN_FAIL;
    idnode_changed(&sub->mm_id);
    probe_submuxes_failed(sub);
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
      if (!probe_find_makes_submux(pf) ||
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

/* a find of a chain another find has too (two services that announce one
 * stream, a stream found in the clear while it was looked at through its
 * service): its sub-mux is made of one of them - the one through a
 * service, else the first */
static int
probe_find_doubled ( const mpegts_probe_t *pr, int i )
{
  const probe_find_t *pf = pr->pr_finds[i];
  const int sid = probe_find_sid(pf) != 0;
  const probe_find_t *o;
  int j;

  for (j = 0; j < pr->pr_nfinds; j++) {
    o = pr->pr_finds[j];
    if (j == i || !probe_find_makes_submux(o) || strcmp(o->pf_chain, pf->pf_chain))
      continue;
    if ((probe_find_sid(o) != 0) != sid) {
      if (!sid)
        return 1;
      continue;
    }
    if (j < i)
      return 1;
  }
  return 0;
}

/*
 * A TS may name services in its SDT that its PAT leaves out, and send
 * their program maps all the same (feeds to transmitters whose receivers
 * are told the PID: 30W 11382 H, 57 radio services with their maps in the
 * PID of their service id). A map says which program it is of, so the
 * probe - it sees every PID - knows where the map of such a service is:
 * the service gets that PID, and the scan reads the map as if the PAT had
 * named it. Only with a PAT read whole that does not list the service, an
 * SDT that does, and one PID alone with a map of that program. Looked at
 * while the probe runs (the scan beside it may be done before the probe
 * is) and when it ends.
 */
static void
probe_apply_pmts ( mpegts_probe_t *pr )
{
  mpegts_mux_t *mm = pr->pr_mm;
  mpegts_service_t *s;
  int i, j, n = 0, save, npmts;

  if (!pr->pr_pmt_find || !(mm->mm_own_tables & MM_OWN_PAT))
    return;
  tvh_mutex_lock(&pr->pr_lock);
  npmts = pr->pr_npmts;
  tvh_mutex_unlock(&pr->pr_lock);
  for (i = 0; i < npmts; i++) {
    if (pr->pr_pmts[i].done)
      continue;
    LIST_FOREACH(s, &mm->mm_services, s_dvb_mux_link)
      if (service_id16(s) == pr->pr_pmts[i].sid)
        break;
    if (s == NULL || (s->s_dvb_own_listed & (MM_OWN_PAT | MM_OWN_SDT)) != MM_OWN_SDT)
      continue;
    for (j = 0; j < npmts; j++)
      if (j != i && pr->pr_pmts[j].sid == pr->pr_pmts[i].sid)
        break;
    if (j < npmts) {
      /* (this is checked once a second, but only logged once) */
      if (!pr->pr_pmts[j].done)
        tvhwarn(LS_DECAP, "%s - maps of the service %d, which the PAT does not list, are "
                "in more than one PID (%d, %d): none is taken", pr->pr_name,
                pr->pr_pmts[i].sid, pr->pr_pmts[i].pid, pr->pr_pmts[j].pid);
      pr->pr_pmts[i].done = pr->pr_pmts[j].done = 1;
      continue;
    }
    save = 0;
    if (mpegts_service_find(mm, pr->pr_pmts[i].sid, pr->pr_pmts[i].pid, 0, &save) == NULL)
      continue;
    if (save) {
      tvhinfo(LS_DECAP, "%s - the map of the service %d (%s), which the PAT does not list, "
              "is in the PID %d", pr->pr_name, pr->pr_pmts[i].sid, s->s_dvb_svcname ?: "",
              pr->pr_pmts[i].pid);
      service_request_save((service_t *)s);
    }
    /* (read with the scan that runs, as the maps the PAT names) */
    if (mm->mm_scan_state == MM_SCAN_STATE_ACTIVE && mm->mm_active)
      mpegts_table_add(mm, DVB_PMT_BASE, DVB_PMT_MASK, dvb_pmt_callback,
                       NULL, "pmt", LS_TBL_BASE,
                       MT_CRC | MT_QUICKREQ | MT_ONESHOT | MT_SCANSUBS,
                       pr->pr_pmts[i].pid, MPS_WEIGHT_PMT_SCAN);
    pr->pr_pmts[i].done = 1;
    n++;
  }
  if (n)
    tvhinfo(LS_DECAP, "%s - %d services the PAT does not list have their maps: found by "
            "the program each map is of", pr->pr_name, n);
}

/* what was found: sub-muxes made, found again, missed */
static void
probe_apply ( mpegts_probe_t *pr )
{
  int found = 0;
  int made = 0;
  int i;

  probe_apply_pmts(pr);
#if ENABLE_SDR
  probe_apply_carriers(pr, 0);
#endif
  for (i = 0; i < pr->pr_nfinds; i++) {
    /* (the others stay lines of the finds) */
    if (!probe_find_makes_submux(pr->pr_finds[i]) || probe_find_doubled(pr, i))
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
  /* (a mux without a signal says nothing about its sub-muxes) */
  if (!pr->pr_dead)
    probe_apply_missed(pr);
#if ENABLE_SDR
  probe_apply_carriers(pr, 1);
#endif
#ifdef DECAP_FOUND_CARRIER
  probe_apply_network(pr);
#endif
  tvhdebug(LS_DECAP, "%s - probed: %d finds, %d sub-muxes, %d of them new", pr->pr_name,
           pr->pr_nfinds, found, made);
}

#ifdef DECAP_FOUND_CARRIER
/* the delivery system of a carrier told by its name, DVB_SYS_NONE for one
 * not taken here */
static int
probe_carrier_delsys ( const char *system )
{
  if (!strcmp(system, "DVB-S"))
    return DVB_SYS_DVBS;
  if (!strcmp(system, "DVB-S2") || !strcmp(system, "DVB-S2X"))
    return DVB_SYS_DVBS2;
  return DVB_SYS_NONE;
}

static int
probe_carrier_pol ( char pol )
{
  switch (pol) {
  case 'H': return DVB_POLARISATION_HORIZONTAL;
  case 'V': return DVB_POLARISATION_VERTICAL;
  case 'L': return DVB_POLARISATION_CIRCULAR_LEFT;
  default:  return DVB_POLARISATION_CIRCULAR_RIGHT;
  }
}

/* a carrier is of the satellite of the network (satpos; INT_MAX: the network
 * has none): its position is the network's - or, for a network without one,
 * it is of the network the stream is part of (the information describes
 * carriers of other satellites too) */
static int
probe_carrier_here ( const decap_carrier_t *c, int satpos )
{
  if (satpos == INT_MAX)
    return c->actual;
  return c->orbital != DECAP_ORBITAL_NONE && abs(satpos - c->orbital) <= 2;
}

/* the carriers of the broadcast network that a stage told (the NIF of
 * DVB-NIP describes the NIP streams of a network as a NIT describes its
 * transport streams): each goes to the network of the mux as a carrier of
 * a NIT does - a new mux when the network discovers muxes and has none
 * there, by the position of the satellite only when that is the one of the
 * network (or, for one of a network without a position, the network the
 * stream is part of). An input stream of a transponder becomes the
 * transponder: what the stream is - no TS, as a rule - its probe finds;
 * input stream 0 is the single stream of a carrier (the NIF names one for
 * every stream) */
static void
probe_apply_network ( mpegts_probe_t *pr )
{
  mpegts_network_t *mn = pr->pr_mm->mm_network;
  const probe_carrier_t *pc;
  const decap_carrier_t *c;
  mpegts_mux_t *mm, *newest;
  dvb_mux_conf_t dmc;
  char buf[128];
  int satpos;
  int delsys;
  int i;

  if (pr->pr_ncarriers == 0 || !idnode_is_instance(&mn->mn_id, &dvb_network_dvbs_class))
    return;
  satpos = dvb_network_get_orbital_pos(mn);
  for (i = 0; i < pr->pr_ncarriers; i++) {
    pc = pr->pr_carriers[i];
    c = &pc->c;
    delsys = probe_carrier_delsys(c->system);
    if (delsys == DVB_SYS_NONE || !c->symbol_rate || !c->polarisation)
      continue;
    if (!probe_carrier_here(c, satpos)) {
      tvhdebug(LS_DECAP, "%s - carrier %s (%s): of another satellite, not of network %s", pr->pr_name,
               pc->key, pc->provider, mn->mn_network_name);
      continue;
    }
    dvb_mux_conf_init(mn, &dmc, delsys);
    dmc.dmc_fe_freq = c->frequency;
    dmc.u.dmc_fe_qpsk.orbital_pos = c->orbital != DECAP_ORBITAL_NONE ? c->orbital : INT_MAX;
    dmc.u.dmc_fe_qpsk.polarisation = probe_carrier_pol(c->polarisation);
    dmc.u.dmc_fe_qpsk.symbol_rate = c->symbol_rate;
    dmc.u.dmc_fe_qpsk.fec_inner = c->fec ? dvb_str2fec(c->fec) : DVB_FEC_AUTO;
    if (dmc.u.dmc_fe_qpsk.fec_inner < 0)
      dmc.u.dmc_fe_qpsk.fec_inner = DVB_FEC_AUTO;
    dmc.dmc_fe_modulation = c->modulation ? dvb_str2qam(c->modulation) : DVB_MOD_AUTO;
    if (dmc.dmc_fe_modulation < 0)
      dmc.dmc_fe_modulation = DVB_MOD_AUTO;
    if (c->rolloff) {
      snprintf(buf, sizeof(buf), "%d", c->rolloff);
      dmc.dmc_fe_rolloff = dvb_str2rolloff(buf);
      if (dmc.dmc_fe_rolloff < 0)
        dmc.dmc_fe_rolloff = DVB_ROLLOFF_AUTO;
    }
    if (delsys == DVB_SYS_DVBS2 && c->pls_code > 0) {
      dmc.dmc_fe_pls_mode = DVB_PLS_GOLD;
      dmc.dmc_fe_pls_code = (uint32_t)c->pls_code;
    }
    dvb_mux_conf_str(&dmc, buf, sizeof(buf));
    newest = LIST_FIRST(&mn->mn_muxes);
#if ENABLE_DECAP
    if (delsys == DVB_SYS_DVBS2 && c->stream > 0) {
      dmc.dmc_fe_stream_id = c->stream;
      dvb_network_create_isi_mux(mn, pr->pr_mm, MPEGTS_ONID_NONE, MPEGTS_TSID_NONE, &dmc, 0, 0, &mm);
    } else
#endif
      mm = mn->mn_create_mux(mn, pr->pr_mm, c->ts_ids ? c->onid : MPEGTS_ONID_NONE,
                             c->ts_ids ? c->tsid : MPEGTS_TSID_NONE, &dmc, 0);
    tvhlog(mm && newest != LIST_FIRST(&mn->mn_muxes) ? LOG_INFO : LOG_DEBUG, LS_DECAP,
           "%s - the network information of DVB-NIP (%s) describes %s, input stream %d: %s",
           pr->pr_name, pc->provider[0] ? pc->provider : "no provider", buf, c->stream,
           mm ? mm->mm_nicename : "no mux of it (the network discovers none)");
  }
}
#endif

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
 * or if its scan failed while the probe looked. found < 0: the probe could
 * not look - it tells nothing itself, only the failure of a scan that was
 * left to it is passed on */
static void
probe_result ( mpegts_probe_t *pr, int found )
{
  mpegts_mux_t *mm = pr->pr_mm;
  const int scan_failed = mm->mm_probe_scan_fail;
  int moved;

  mm->mm_probe_scan_fail = 0;
  /* (a mux ignored or disabled meanwhile keeps the result that says so) */
  if (mm->mm_enabled != MM_ENABLE)
    return;
  if (found > 0) {
    mm->mm_scan_last_seen = mm->mm_scan_tried = gclk();
    if (mm->mm_scan_first == 0)
      mm->mm_scan_first = mm->mm_scan_last_seen;
    mm->mm_scan_result = MM_SCAN_OK;
    mpegts_mux_scan_signal_done(mm);
    mpegts_mux_scan_path_result(mm, MM_SCAN_OK);
    mpegts_network_scan_next_way(mm);
    idnode_changed(&mm->mm_id);
  } else if (scan_failed || (found == 0 && pr->pr_kind != DECAP_TS)) {
    /* (a blind tune at another frequency than that of the mux has found
     * nothing. The mux goes back to its own frequency and keeps its last
     * result) */
    moved = idnode_is_instance(&mm->mm_id, &dvb_mux_dvbs_class) &&
            dvb_mux_blind_moved((dvb_mux_t *)mm);
    if (!moved) {
      /* (failed again: tried again) */
      mm->mm_scan_tried = gclk();
      mm->mm_scan_result = MM_SCAN_FAIL;
      mpegts_mux_scan_signal_done(mm);
      idnode_changed(&mm->mm_id);
    }
    mpegts_mux_scan_path_result(mm, MM_SCAN_FAIL);
    mpegts_network_scan_next_way(mm);
    /* the failure of the scan it waited for: what one leads to (frames
     * without a find had a lock - that scan did not fail) */
    if (scan_failed)
      mpegts_network_scan_mux_failed(mm);
  }
}

/* **************************************************************************
 * A probe
 * *************************************************************************/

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
    if (pf->pf_content)
      htsmsg_add_str(e, "content", pf->pf_content);
    if (pf->pf_told)
      htsmsg_add_bool(e, "told", 1);
    if (pf->pf_wrap)
      htsmsg_add_bool(e, "wrap", 1);
    htsmsg_add_s32(e, "depth", pf->pf_depth);
    if (probe_find_sid(pf))
      htsmsg_add_u32(e, "service", probe_find_sid(pf));
    /* (from the first data of the look that found it) */
    htsmsg_add_s64(e, "after_ms", mono2ms(pf->pf_time -
                                          (pf->pf_pass ? pr->pr_first_data2 ?: pr->pr_start2
                                                       : pr->pr_first_data ?: pr->pr_start)));
    htsmsg_add_msg(l, NULL, e);
  }
  return l;
}

/* the subscriptions of the second look end */
static void
probe_pass_unsubscribe ( mpegts_probe_t *pr )
{
  probe_pass_t *pp;
  service_t *t;
  int i;

  for (i = 0; i < pr->pr_npasses; i++) {
    pp = pr->pr_pass[i];
    if (pp->pp_sub) {
      subscription_unsubscribe(pp->pp_sub, UNSUBSCRIBE_FINAL);
      pp->pp_sub = NULL;
    }
  }
  /* (and the services carry their PIDs for them no more) */
  for (i = 0; i < pr->pr_npasses; i++) {
    pp = pr->pr_pass[i];
    if (pp->pp_carried && (t = service_find_by_uuid0(&pp->pp_svc)) != NULL)
      mpegts_service_uncarry((mpegts_service_t *)t, pp->pp_pids, pp->pp_npids);
    pp->pp_carried = 0;
  }
}

/* the subscriptions of a probe end, then its thread (once: a second call
 * does nothing) */
static void
probe_stop ( mpegts_probe_t *pr )
{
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
}

/* its probes close (and tell their last info lines), and the stages of
 * their finds; the thread has ended (once: what is closed is forgotten) */
static void
probe_close ( mpegts_probe_t *pr )
{
  int i;

  if (pr->pr_root)
    probe_node_close(pr->pr_root);
  for (i = 0; i < pr->pr_npasses; i++)
    if (pr->pr_pass[i]->pp_root)
      probe_node_close(pr->pr_pass[i]->pp_root);
}

static void
probe_free ( mpegts_probe_t *pr )
{
  int i;

  probe_stop(pr);
  probe_close(pr);
  profile_chain_close(&pr->pr_prch);
  if (pr->pr_sq.sq_dropped)
    tvhdebug(LS_DECAP, "%s - %zu message(s) dropped: the queue of the probe was full",
             pr->pr_name, pr->pr_sq.sq_dropped);
  streaming_queue_deinit(&pr->pr_sq);
  free(pr->pr_root);
  for (i = 0; i < pr->pr_npasses; i++) {
    probe_pass_t *pp = pr->pr_pass[i];
    profile_chain_close(&pp->pp_prch);
    free(pp->pp_root);
    free(pp);
  }
  decap_gs_source_destroy(pr->pr_gs);
  decap_iq_source_destroy(pr->pr_iq);
  for (i = 0; i < pr->pr_nnames; i++) {
    free(pr->pr_name_at[i]);
    free(pr->pr_name_is[i]);
  }
  for (i = 0; i < pr->pr_ncarriers; i++)
    free(pr->pr_carriers[i]);
  for (i = 0; i < pr->pr_nfinds; i++) {
    free(pr->pr_finds[i]->pf_address);
    free(pr->pr_finds[i]->pf_label);
    free(pr->pr_finds[i]->pf_info);
    free(pr->pr_finds[i]->pf_content);
    free(pr->pr_finds[i]->pf_chain);
    free(pr->pr_finds[i]);
  }
  tvh_mutex_destroy(&pr->pr_lock);
  free(pr);
}

/*
 * The sub-muxes a probe makes or scans start after it, on the tuner of the
 * mux - which its probe let go of, and which stopped then when nothing else
 * held it: the sub-muxes tuned it once more. So the mux is held a moment
 * longer, by a subscription of its own (a mux that is tuned: no other tuner),
 * until they subscribe to it themselves. Taken before the probe lets go,
 * when it may make some; let go at once when it put none in the queue
 * (probe_hold_drop): those scanned with the lock of the parent need none.
 */
#define PROBE_HOLD_NAME "sub-mux start"
#define PROBE_HOLD_TIME 2

static void
probe_hold_end ( void *aux )
{
  mpegts_mux_unsubscribe_by_name((mpegts_mux_t *)aux, PROBE_HOLD_NAME);
}

static void
probe_hold ( mpegts_probe_t *pr )
{
  mpegts_mux_t *mm = pr->pr_mm, *sub;
  int i, any = 0;

  if (!pr->pr_apply || pr->pr_failed || mm->mm_active == NULL || mm->mm_enabled != MM_ENABLE)
    return;
  for (i = 0; i < pr->pr_nfinds && !any; i++)
    any = probe_find_makes_submux(pr->pr_finds[i]);
  if (!any)
    MPEGTS_SUBMUX_FOREACH(sub, mm)
      if (sub->mm_enabled == MM_ENABLE) {
        any = 1;
        break;
      }
  if (!any)
    return;
  if (mpegts_mux_find_subscription_by_name(mm, PROBE_HOLD_NAME) == NULL &&
      mpegts_mux_subscribe(mm, mm->mm_active->mmi_input, PROBE_HOLD_NAME,
                           pr->pr_scan_weight, SUBSCRIPTION_NONE) != 0)
    return;
  mtimer_arm_rel(&mm->mm_submux_hold_timer, probe_hold_end, mm, sec2mono(PROBE_HOLD_TIME));
  pr->pr_held = 1;
}

static void
probe_hold_drop ( mpegts_probe_t *pr )
{
  if (!pr->pr_held || pr->pr_queued)
    return;
  mpegts_probe_hold_release(pr->pr_mm);
}

/* the hold ends now. The stop of a mux for good (deleted, ignored) calls
 * it before it lets go of the subscriptions on the mux: it makes one that
 * is not of one try a zombie, which its owner frees - the timer of the
 * hold, which would find it no more */
void
mpegts_probe_hold_release ( mpegts_mux_t *mm )
{
  mtimer_disarm(&mm->mm_submux_hold_timer);
  probe_hold_end(mm);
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

  /* (before the probe lets go of it: the sub-muxes it starts take it on) */
  probe_hold(pr);
  mm->mm_probe = NULL;
  probe_stop(pr);
  probe_close(pr);
  if (pr->pr_npasses)
    tvhinfo(LS_DECAP, "%s - probe ended (%s) after %.1f s (data after %.1f s), %"PRIu64" packets; "
            "through %d service(s) (data after %.1f s) %"PRIu64" packets: %d finds",
            pr->pr_name, why, mono2ms(mclk() - pr->pr_start) / 1000.0,
            pr->pr_first_data ? mono2ms(pr->pr_first_data - pr->pr_start) / 1000.0 : -1.0,
            pr->pr_packets, pr->pr_npasses,
            pr->pr_first_data2 ? mono2ms(pr->pr_first_data2 - pr->pr_start2) / 1000.0 : -1.0,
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
  if (pr->pr_failed) {
    /* a probe that could not look - its subscription did not start, or was
     * taken away - is not one that looked and found nothing: what the last
     * one found stays, the frames on trial wait for the next one
     * (probe_frames_verdict), the mux gets no result of its own. A
     * blindscan that waits hears what the scan had */
    if (pr->pr_result) {
      probe_result(pr, -1);
      mpegts_network_scan_blind_probed(mm, -1);
    } else
      mm->mm_probe_scan_fail = 0;
  } else if (probe_frames_verdict(pr)) {
    /* tuned as a TS again and scanned so: what was found in its frames is
     * nothing to keep, its services stay, its result comes from that scan */
    htsmsg_destroy(mm->mm_probe_finds);
    mm->mm_probe_finds = NULL;
    mm->mm_probe_scan_fail = 0;
    idnode_changed(&mm->mm_id);
  } else {
    htsmsg_destroy(mm->mm_probe_finds);
    mm->mm_probe_finds = probe_finds_msg(pr);
    mm->mm_probe_fresh = 1;
    idnode_changed(&mm->mm_id);
    /* (nothing is made of a mux disabled or ignored meanwhile, as it gets
     * no result: probe_result()) */
    if (pr->pr_apply && mm->mm_enabled == MM_ENABLE) {
      probe_apply(pr);
      probe_drop_services(pr);
    }
    if (pr->pr_result) {
      probe_result(pr, pr->pr_nfinds);
      /* (the scan may go on through its other way) */
      if (pr->pr_dead && pr->pr_apply && mm->mm_scan_result == MM_SCAN_FAIL &&
          mm->mm_scan_state == MM_SCAN_STATE_IDLE)
        probe_submuxes_failed(mm);
      /* a blindscan that waits for what the tune found */
      mpegts_network_scan_blind_probed(mm, pr->pr_nfinds);
    } else {
      mm->mm_probe_scan_fail = 0;
    }
  }
  probe_hold_drop(pr);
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
  pp->pp_carried = 1;
  uuid_duplicate(&pp->pp_svc, &svc->s_id.in_uuid);
  pp->pp_root = probe_node_create_one(pr, st, pp->pp_sid);
  tvhinfo(LS_DECAP, "%s - its service %d announces %s %s, not found as it is: "
          "looking through the service", pr->pr_name, pp->pp_sid, st->name, address);
  return pp;
}

/* the subscription on the service of a pass, delivering to the thread; 0,
 * else its passes get nothing */
static int
probe_pass_subscribe ( mpegts_probe_t *pr, probe_pass_t *pp )
{
  service_t *t = service_find_by_uuid0(&pp->pp_svc);
  int error = 0;

  if (t != NULL)
    pp->pp_sub = mpegts_decap_subscribe(&pp->pp_prch, &pr->pr_sq.sq_st, pr->pr_mm,
                                        (mpegts_service_t *)t, NULL, pr->pr_scan_weight,
                                        pr->pr_path_flags, "probe", pr->pr_name, &error);
  if (pp->pp_sub != NULL)
    return 0;
  tvhdebug(LS_DECAP, "%s - no look through the service %d (%s)", pr->pr_name,
           pp->pp_sid, streaming_code2txt(error ?: SM_CODE_TUNING_FAILED));
  return -1;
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

/* how many streams the second look takes up, 0: there is none. More
 * streams to look at than one look takes (PROBE_PASSES_MAX): they take turns
 * from probe to probe of the mux (mm_probe_pass_from) */
#define PROBE_PASS_CANDIDATES (8 * PROBE_PASSES_MAX)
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
  struct {
    mpegts_service_t    *svc;
    const decap_stage_t *stage;
    char                 address[sizeof(svc->s_announced[0].address)];
  } *cand;
  int i, j, n, k = 0, c = 0, started = 0, from, take;

  if (pr->pr_kind != DECAP_TS || pr->pr_npasses)
    return 0;
  probe_finds_services(pr);
  if ((cand = malloc(PROBE_PASS_CANDIDATES * sizeof(*cand))) == NULL)
    return 0;
  LIST_FOREACH(svc, &mm->mm_services, s_dvb_mux_link) {
    tvh_mutex_lock(&svc->s_stream_mutex);
    n = svc->s_announced_count;
    for (i = 0; i < n; i++) {
      an[i].stage = svc->s_announced[i].stage;
      strlcpy(an[i].address, svc->s_announced[i].address, sizeof(an[i].address));
    }
    tvh_mutex_unlock(&svc->s_stream_mutex);
    for (i = 0; i < n && c < PROBE_PASS_CANDIDATES; i++) {
      if (probe_found_at(pr, an[i].stage, an[i].address, service_id16(svc)))
        continue;
      /* (a stream that two services announce is looked at once, through the
       * first one, as probe_found_at() gives it to the first: two passes
       * would get its packets twice, and their two finds of one chain would
       * each claim the sub-mux for their service) */
      for (j = 0; j < c && (cand[j].stage != an[i].stage || strcmp(cand[j].address, an[i].address)); j++)
        ;
      if (j < c)
        continue;
      cand[c].svc = svc;
      cand[c].stage = an[i].stage;
      strlcpy(cand[c].address, an[i].address, sizeof(cand[c].address));
      c++;
    }
  }
  /* the streams of this turn: PROBE_PASSES_MAX from mm_probe_pass_from on,
   * round the end to the start - taken in the order of the services, so
   * that the passes of one service stay next to each other */
  from = c > PROBE_PASSES_MAX ? mm->mm_probe_pass_from % c : 0;
  take = MIN(c, PROBE_PASSES_MAX);
  for (i = 0; i < c && k < PROBE_PASSES_MAX; i++) {
    if (c > PROBE_PASSES_MAX && (i - from + c) % c >= take)
      continue;
    made[k] = probe_pass_create(pr, cand[i].svc, cand[i].stage, cand[i].address);
    if (made[k])
      k++;
  }
  if (c > PROBE_PASSES_MAX) {
    mm->mm_probe_pass_from = (from + take) % c;
    tvhwarn(LS_DECAP, "%s - %d stream(s) to look at through a service, more than the %d of a "
            "scan: the rest is looked at in the next scan of the mux", pr->pr_name, c,
            PROBE_PASSES_MAX);
  }
  free(cand);
  if (k == 0)
    return 0;
  /* from here on the thread gets the packets of the services, and the times
   * count anew (from pr_first_data2); the mux as it is has been looked at.
   * Before the subscriptions start: what comes through them at once (and
   * a NOSTART) is of the second look, not taken for the mux as it is */
  tvh_mutex_lock(&pr->pr_lock);
  for (i = 0; i < k; i++)
    pr->pr_pass[i] = made[i];
  pr->pr_npasses = k;
  pr->pr_last_find = 0;
  tvh_mutex_unlock(&pr->pr_lock);
  pr->pr_start2 = mclk();
  /* one subscription for the passes of a service (they come one after the
   * other): all of them deliver into the one queue, two would bring each
   * packet of the service twice, to the probes of all its passes */
  for (i = 0; i < k; i++)
    if ((i == 0 || uuid_cmp(&made[i - 1]->pp_svc, &made[i]->pp_svc)) &&
        probe_pass_subscribe(pr, made[i]) == 0)
      started++;
  /* (the mux as it is after them: it stays tuned) */
  if (pr->pr_sub) {
    subscription_unsubscribe(pr->pr_sub, UNSUBSCRIBE_FINAL);
    pr->pr_sub = NULL;
  }
  return started ? k : 0;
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
  first = pr->pr_npasses ? pr->pr_first_data2 : pr->pr_first_data;
  failed = pr->pr_failed;
  tvh_mutex_unlock(&pr->pr_lock);
  if (failed) {
    probe_end(pr, "the mux did not start");
    return;
  }
  /* (the maps of services the PAT leaves out: while the scan still runs) */
  if (pr->pr_apply)
    probe_apply_pmts(pr);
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
    /* (the dish may be on its way for a minute. Nothing can come before the
     * mux is tuned, so the time does not count) */
    if (mpegts_mux_tune_waits(pr->pr_mm))
      pr->pr_waits = now;
    if (pr->pr_dead || now - pr->pr_waits >= sec2mono(PROBE_TIME_NODATA)) {
      if (mpegts_mux_tune_dead(pr->pr_mm))
        pr->pr_dead = 1;
      probe_end(pr, pr->pr_dead ? "no lock" : "no data");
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

/* A transponder that is tuned for its BBFrames, for good or on trial. It has no
 * tables, so only its probe can tell whether it is received. This also applies
 * to a network that does not look for sub-muxes, where nothing is made of the
 * finds */
static int
probe_of_frames ( mpegts_mux_t *mm )
{
  return idnode_is_instance(&mm->mm_id, &dvb_mux_dvbs_class) && ((dvb_mux_t *)mm)->lm_frames != 0;
}

/* a probe of a mux: 0 started (or already running), else why not */
int
mpegts_probe_start ( mpegts_mux_t *mm, int weight, int apply )
{
  mpegts_probe_t *pr;
  mpegts_apids_t pids;
  int error = 0;

  lock_assert(&global_lock);

  if (mm->mm_probe)
    return 0;
  pr = calloc(1, sizeof(*pr));
  pr->pr_mm = mm;
  strlcpy(pr->pr_name, mm->mm_nicename ?: "", sizeof(pr->pr_name));
  pr->pr_kind = mpegts_decap_mux_kind(mm);
  pr->pr_apply = apply;
  pr->pr_result = apply || (mm->mm_scan_state == MM_SCAN_STATE_ACTIVE && probe_of_frames(mm));
  pr->pr_pmt_find = apply && mm->mm_network->mn_pmt_find;
  /* the sub-muxes are scanned as the mux is, or by hand */
  if (mm->mm_scan_state == MM_SCAN_STATE_ACTIVE) {
    pr->pr_scan_weight = mm->mm_scan_weight ?: SUBSCRIPTION_PRIO_SCAN_INIT;
    pr->pr_scan_flags = mm->mm_scan_flags ?: SUBSCRIPTION_INITSCAN;
  } else {
    pr->pr_scan_weight = SUBSCRIPTION_PRIO_SCAN_USER;
    pr->pr_scan_flags = SUBSCRIPTION_USERSCAN;
  }
  mm->mm_probe_scan_fail = 0;
  /* the way the mux is tuned through now: a subscription that is let go of
   * by its tuner (the scan it came with ended) is not taken on through the
   * other way - a tune of the fixed dish after one of the rotor, or the
   * reverse */
  pr->pr_path_flags = mpegts_mux_path_tuned_flags(mm);
  pr->pr_start = pr->pr_waits = mclk();
  tvh_mutex_init(&pr->pr_lock, NULL);
  streaming_queue_init_ctrl(&pr->pr_sq, 0, PROBE_QUEUE_SIZE);

  /* the whole mux: all its PIDs, its BBFrames, its samples - first: a scan
   * tries again and again while its tuner is set up and lets nothing join
   * (probe_scan_cb), the stages and the thread are made only for a probe
   * that runs (what comes before waits in the queue) */
  mpegts_pid_init(&pids);
  mpegts_decap_kind_pids(pr->pr_kind, &pids);
  pr->pr_sub = mpegts_decap_subscribe(&pr->pr_prch, &pr->pr_sq.sq_st, mm, NULL, &pids,
                                      weight > 0 ? weight : 10, pr->pr_path_flags, "probe",
                                      pr->pr_name, &error);
  mpegts_pid_done(&pids);
  if (pr->pr_sub == NULL) {
    tvhdebug(LS_DECAP, "%s - no probe (%s)", pr->pr_name,
             streaming_code2txt(error ?: SM_CODE_TUNING_FAILED));
    probe_free(pr);
    return error ?: SM_CODE_TUNING_FAILED;
  }
  /* (without a scan, the result belongs to the way through which the mux is
   * tuned now, and how it is received is collected from here on) */
  if (mm->mm_scan_state != MM_SCAN_STATE_ACTIVE) {
    memset(&mm->mm_scan_rx, 0, sizeof(mm->mm_scan_rx));
    mm->mm_scan_rx.path = mpegts_mux_path_tuned(mm);
  }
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

/* whether a probe looks at a mux alongside its scan (and has a say in the
 * result) */
int
mpegts_probe_scanning ( mpegts_mux_t *mm )
{
  return mm->mm_probe != NULL && mm->mm_probe->pr_result;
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
  /* (if the network does not look for sub-muxes, only a transponder that is
   * tuned for its BBFrames is probed. That gives its scan a result and shows
   * whether it has BBFrames at all, but nothing is made of the finds) */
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
  if ((!mm->mm_network->mn_submux_find && !probe_of_frames(mm)) ||
      mm->mm_probe || mm->mm_probe_scan_pending)
    return;
  /* (a probe with no stage would only hold the input; one of frames on
   * trial gives its verdict with none too) */
  if (!probe_frames_on_trial(mm) && !probe_has_stages(mpegts_decap_mux_kind(mm)))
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

  const th_subscription_t *ths;

  if (mi == NULL || !mi->mi_frames || mpegts_mux_is_submux(mm) ||
      !idnode_is_instance(&mm->mm_id, &dvb_mux_dvbs_class) || lm->lm_frames ||
      lm->lm_tuning.dmc_fe_stream_id != DVB_NO_STREAM_ID_FILTER || lm->lm_matype < 0)
    return 0;
  if ((lm->lm_matype & 0x20) &&
      ((lm->lm_matype >> 6) == 3 || result != MM_SCAN_FAIL))
    return 0;
  /* In a network that does not look for sub-muxes, nothing is made of the input
   * streams. A transponder whose TS is or was readable stays tuned for it,
   * because its services would get nothing any more otherwise */
  if (!mm->mm_network->mn_submux_find &&
      (result != MM_SCAN_FAIL || LIST_FIRST(&mm->mm_services) != NULL))
    return 0;
  /* a client reads its TS (SAT>IP, a stream of the whole mux): it would get
   * none from the frames */
  LIST_FOREACH(ths, &mm->mm_raw_subs, ths_mux_link)
    if (ths->ths_flags & SUBSCRIPTION_STREAMING) {
      tvhinfo(LS_DECAP, "%s - %s reads its TS: not tuned for its BBFrames (MATYPE 0x%02x)",
              mm->mm_nicename, ths->ths_title, lm->lm_matype & 0xff);
      return 0;
    }
  /* When a mux is tuned for its BBFrames, its services are deleted
   * (probe_drop_services) and appear again with new uuids in the sub-muxes of
   * its input streams. The same goes for the sub-muxes that were found in its
   * TS ("t2mi pid=<n>"), because it no longer delivers a TS. If any of these
   * services is mapped to a channel, for example in a configuration from a
   * version without BBFrames, the mux is tuned as before until the user enables
   * "Frames". */
  if (mpegts_submux_ts_mapped(mm)) {
    tvhinfo(LS_DECAP, "%s - services of its TS are mapped to channels, so it is not tuned for "
            "its BBFrames automatically (MATYPE 0x%02x)", mm->mm_nicename, lm->lm_matype & 0xff);
    return 0;
  }
  return 1;
}

/*
 * The MATYPE of a transponder that is scanned was read. A single input
 * stream that is no TS (generic, GSE) has no TS packets and so no tables:
 * the scan waits for them until its time is up - 35 s for a narrow
 * carrier, whose lock is not even counted (the Neumo driver tells no
 * VITERBI without packets) - and fails, and only then is the transponder
 * tuned for its BBFrames (mpegts_probe_scan_result). That is known now: the
 * scan looks at its tables at once, has none, and goes the same way. Not a
 * stream that is a TS (of several input streams too: the one tuned is
 * scanned as it is first), nor one whose frames took the MATYPE back.
 */
void
mpegts_probe_matype ( mpegts_mux_t *mm )
{
  const dvb_mux_t *lm = (dvb_mux_t *)mm;

  if (mm->mm_scan_state != MM_SCAN_STATE_ACTIVE || mm->mm_scan_init ||
      !idnode_is_instance(&mm->mm_id, &dvb_mux_dvbs_class) || lm->lm_matype < 0 ||
      (lm->lm_matype >> 6) == 3 || lm->lm_frames_refuted ||
      !probe_frames_wanted(mm, MM_SCAN_FAIL))
    return;
  tvhinfo(LS_DECAP, "%s - MATYPE 0x%02X: no TS, no tables to wait for", mm->mm_nicename,
          lm->lm_matype & 0xff);
  mpegts_mux_scan_check_now(mm);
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
      mm->mm_scan_resume = 0;
      if (mm->mm_active)
        mm->mm_stop(mm, 1, SM_CODE_SOURCE_RECONFIGURED);
      mpegts_network_scan_queue_add(mm, rt->weight, rt->flags, 2);
      /* (not queued - disabled meanwhile: a blind tune of it ends here) */
      if (mm->mm_scan_state == MM_SCAN_STATE_IDLE)
        mpegts_network_scan_blind_end(mm, MM_SCAN_NONE);
    }
    tvh_mutex_unlock(&global_lock);
  }
  free(rt);
}

/* the mux is tuned anew - for its frames, or as a TS again - and scanned
 * with this weight and these flags (a tasklet: its scan is still ending).
 * Until then mm_scan_resume tells that the scan which ends without a
 * result is not over: who waits for its result - a blind tune - waits on */
static void
probe_retune_arm ( mpegts_mux_t *mm, int weight, int flags )
{
  probe_retune_t *rt = calloc(1, sizeof(*rt));

  if (rt == NULL)
    return;
  idnode_uuid_as_str(&mm->mm_id, rt->uuid);
  rt->weight = weight;
  rt->flags = flags;
  mm->mm_scan_resume = 1;
  tasklet_arm_alloc(probe_retune_cb, rt);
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
  probe_retune_arm(mm, pr->pr_scan_weight, pr->pr_scan_flags);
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
    /* (with the flags the scan ran with: a scan that ended has none left) */
    probe_retune_arm(mm, mm->mm_scan_weight ?: SUBSCRIPTION_PRIO_SCAN_INIT,
                     mm->mm_scan_flags ?: mm->mm_scan_start_flags ?: SUBSCRIPTION_INITSCAN);
    return MM_SCAN_NONE;
  }
  if (result != MM_SCAN_FAIL)
    return result;
  if (mpegts_probe_scanning(mm)) {
    /* (it keeps looking: the first data may come only after the scan gave
     * up, so the probe waits longer. That does not apply if the tuner found
     * no signal: the probe would only hold it, and then try the others) */
    mm->mm_probe_scan_fail = 1;
    if (mpegts_mux_tune_dead(mm)) {
      mm->mm_probe->pr_dead = 1;
      mtimer_arm_rel(&mm->mm_probe->pr_timer, probe_timer_cb, mm->mm_probe, 0);
    }
    return MM_SCAN_NONE;
  }
  return probe_found_any(mm) ? MM_SCAN_OK : result;
}
