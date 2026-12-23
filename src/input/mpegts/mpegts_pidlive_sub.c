/*
 *  Tvheadend - MPEG-TS: the streams inside a mux, live
 *
 *  Copyright (C) 2026 L-S-D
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
 *  along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#include "tvheadend.h"
#include "input.h"
#include "subscriptions.h"
#include "streaming.h"
#include "profile.h"
#include "input/mpegts/mpegts_dvb.h"
#include "input/mpegts/mpegts_decap.h"
#include "input/mpegts/mpegts_pidstats.h"

/*
 * What a live view of the PIDs of a mux (mpegts_pidlive.c) shows of the
 * streams inside it: as a scan does (mpegts_probe.c), the probes of all
 * stages that take what the mux gives look at it, a find that gives no
 * transport stream is opened and the probes of the stages after it look at
 * its output. Other than a scan it goes on while the view is asked for -
 * the probes look for a while, tell what they found as they close, and
 * look again after a rest: looking all the time at the multicast groups of
 * an MPE PID with 15 DAB ensembles took a seventh of a core -, and a find
 * that gives a transport stream is unpacked too - when the page asks for
 * it (its row is open), no longer than it does: its PIDs are counted as
 * those of the mux are, its PAT, SDT and programme maps kept for the page,
 * and the probes look at it in turn. DAB+ audio stays as it is sent
 * ("aac=latm"): made AAC-LC of, an ensemble costs half a core.
 *
 * A subscription of its own delivers the mux to a thread; the page asks
 * under global_lock, ss_lock is between the two.
 */

/* stages below the mux that are followed, finds in all, stages of a kind */
#define PLSUB_DEPTH_MAX   4
#define PLSUB_FINDS_MAX   256
#define PLSUB_STAGES_MAX  32
/* transport streams unpacked at once */
#define PLSUB_OPEN_MAX    16
/* seconds the probes of a stream look at it (as those of a scan: what is
 * found is opened, and the stages after it take their own time), and rest
 * before they look again */
#define PLSUB_LOOK        20
#define PLSUB_REST        60
/* seconds a stream stays unpacked after the last question for it */
#define PLSUB_IDLE        10
/* the tables of a stream that are read: its PAT, its SDT and the maps of
 * this many programmes; the sections kept, bytes of all streams */
#define PLSUB_PSI_MAX     66
#define PLSUB_SEC_BYTES   (512 * 1024)
/* the queue of the subscription: a whole transponder for some seconds */
#define PLSUB_QUEUE_SIZE  (16 * 1024 * 1024)

typedef struct mpegts_pidlive_sub plsub_t;
typedef struct plsub_node         plsub_node_t;
typedef struct plsub_find         plsub_find_t;

typedef struct plsub_slot {
  plsub_node_t *node;
  int           index;
} plsub_slot_t;

/* the probes of all stages that take one kind of stream: of the mux, or of
 * the output of a find (the thread) */
struct plsub_node {
  plsub_t             *sn_top;
  plsub_find_t        *sn_parent;     /* NULL: the mux itself */
  decap_kind_t         sn_kind;
  int                  sn_depth;
  int                  sn_opened;     /* the probes are open: they look */
  int64_t              sn_until;      /* ... until then (mclk()) */
  int64_t              sn_next;       /* they rest: until then */
  int                  sn_closing;    /* they close: what they tell now is opened no more */
  int                  sn_count;
  const decap_stage_t *sn_stage[PLSUB_STAGES_MAX];
  void                *sn_inst[PLSUB_STAGES_MAX];
  plsub_slot_t         sn_slot[PLSUB_STAGES_MAX];
  /* the finds of these probes that are opened: they get the same units */
  int                  sn_nfed;
  plsub_find_t        *sn_fed[PLSUB_FINDS_MAX];
};

/* a section of a stream, as it came */
typedef struct plsub_sec {
  TAILQ_ENTRY(plsub_sec) link;
  uint64_t             key;
  uint32_t             gen;           /* ss_gen when it came or changed */
  uint16_t             len;
  uint8_t              data[];
} plsub_sec_t;

/* the sections of one PID of a stream */
typedef struct plsub_psi {
  plsub_find_t        *find;
  mpegts_psi_table_t   mt;
} plsub_psi_t;

/* what a probe found: a stage at an address */
struct plsub_find {
  int                  sf_id;
  plsub_t             *sf_top;
  const decap_stage_t *sf_stage;
  char                *sf_address;
  char                *sf_chain;      /* from the mux - or the stream it is in - to here */
  plsub_find_t        *sf_parent;     /* the find whose output it was found in, NULL: in the mux */
  plsub_find_t        *sf_base;       /* the stream it is in, NULL: the mux */
  int                  sf_depth;
  int                  sf_told;       /* told only: nothing here unpacks it */
  int                  sf_wrap;       /* a TS that only wraps what a stage after it unpacks */
  int                  sf_stream;     /* a transport stream of its own: unpacked when asked for */
  /* the thread */
  plsub_node_t        *sf_node;       /* the probes that tell of it, NULL: they are closed */
  void                *sf_inst;       /* the stage at the address */
  plsub_node_t        *sf_child;      /* the probes of its output */
  int                  sf_npsi;
  plsub_psi_t         *sf_psi[PLSUB_PSI_MAX];
  uint8_t             *sf_psi_of;     /* PID -> its place in sf_psi + 1, 0 none */
  /* with ss_lock */
  char                *sf_label;
  char                *sf_info;
  char                *sf_content;
  int                  sf_live;       /* the probes that tell of it run */
  int                  sf_open;       /* its stage runs */
  int                  sf_failed;     /* its stage did not open */
  int                  sf_busy;       /* asked for, and too many are unpacked */
  uint32_t             sf_run;        /* how often it was opened */
  int64_t              sf_asked;      /* mclk() of the last question for it, 0 none */
  uint64_t             sf_units;      /* its output since it was opened */
  uint64_t             sf_bytes;
  mpegts_pidstats_t   *sf_ps;         /* the PIDs of its stream */
  TAILQ_HEAD(, plsub_sec) sf_secs;
};

struct mpegts_pidlive_sub {
  char                 ss_name[256];  /* of the mux at the start, for the thread */
  decap_kind_t         ss_kind;
  profile_chain_t      ss_prch;
  streaming_queue_t    ss_sq;
  th_subscription_t   *ss_sub;
  pthread_t            ss_thread;
  int                  ss_run;        /* atomic */
  int                  ss_threaded;
  decap_gs_source_t   *ss_gs;
  decap_iq_source_t   *ss_iq;
  plsub_node_t        *ss_root;
  int64_t              ss_checked;    /* (thread) when it last looked what is asked for */
  int                  ss_nopen;      /* (thread) streams unpacked */
  tvh_mutex_t          ss_lock;
  int                  ss_nfinds;     /* (the thread adds: it reads without the lock) */
  plsub_find_t        *ss_finds[PLSUB_FINDS_MAX];
  size_t               ss_sec_bytes;
  uint32_t             ss_gen;        /* one more each time a section came or changed */
  uint64_t             ss_packets;
  int                  ss_failed;     /* the mux did not start */
};

static void plsub_node_feed ( plsub_node_t *n, const decap_unit_t *u );
static void plsub_node_close ( plsub_node_t *n );
static void plsub_found ( void *opaque, const decap_found_t *f );

/* **************************************************************************
 * The sections of a stream
 * *************************************************************************/

static void
plsub_sec_free ( plsub_find_t *sf, plsub_sec_t *s )
{
  TAILQ_REMOVE(&sf->sf_secs, s, link);
  sf->sf_top->ss_sec_bytes -= s->len;
  free(s);
}

/* a section of a stream (its CRC was right, len with it): kept as it came -
 * another version of its sub-table drops the sections of the one before,
 * as the page does with what it has (ss_lock) */
static void
plsub_sec_store ( plsub_find_t *sf, const uint8_t *buf, int len )
{
  plsub_t *ss = sf->sf_top;
  plsub_sec_t *s, *next, *old = NULL;
  const int ver = (buf[5] >> 1) & 0x1f;
  uint64_t key = (uint64_t)buf[0] << 56 | (uint64_t)((buf[3] << 8) | buf[4]) << 40 | buf[6];

  if (buf[0] == 0x42)
    key |= (uint64_t)((buf[8] << 8) | buf[9]) << 24;
  for (s = TAILQ_FIRST(&sf->sf_secs); s; s = next) {
    next = TAILQ_NEXT(s, link);
    if ((s->key ^ key) >> 8)
      continue;
    if (((s->data[5] >> 1) & 0x1f) != ver)
      plsub_sec_free(sf, s);
    else if (s->key == key)
      old = s;
  }
  if (old && old->len == len && memcmp(old->data, buf, len) == 0)
    return;
  if (old)
    plsub_sec_free(sf, old);
  if (ss->ss_sec_bytes + len > PLSUB_SEC_BYTES || (s = malloc(sizeof(*s) + len)) == NULL)
    return;
  s->key = key;
  s->gen = ++ss->ss_gen;
  s->len = len;
  memcpy(s->data, buf, len);
  TAILQ_INSERT_TAIL(&sf->sf_secs, s, link);
  ss->ss_sec_bytes += len;
}

/* the sections of the table in this PID of the stream are read from now on */
static void
plsub_psi_add ( plsub_find_t *sf, int pid, int table )
{
  plsub_psi_t *p;

  if (pid < 0 || pid >= 0x1fff || sf->sf_psi_of == NULL || sf->sf_psi_of[pid] ||
      sf->sf_npsi >= PLSUB_PSI_MAX || (p = calloc(1, sizeof(*p))) == NULL)
    return;
  p->find = sf;
  p->mt.mt_subsys = LS_DECAP;
  p->mt.mt_name = (char *)"pidlive";
  p->mt.mt_sect.ps_table = table;
  p->mt.mt_sect.ps_mask = 0xff;
  p->mt.mt_sect.ps_cc = -1;
  sf->sf_psi[sf->sf_npsi++] = p;
  sf->sf_psi_of[pid] = sf->sf_npsi;
}

/* a whole section of a stream (len without its CRC, which follows): one
 * that applies now is kept; a PAT tells where the programme maps are */
static void
plsub_section_cb ( const uint8_t *buf, size_t len, void *opaque )
{
  const plsub_psi_t *p = opaque;
  plsub_find_t *sf = p->find;
  plsub_t *ss = sf->sf_top;
  size_t o;

  if (len < (buf[0] == 0x42 ? 11 : 8) || len + 4 > 4096 || (buf[5] & 1) == 0)
    return;
  if (buf[0] == DVB_PAT_BASE)
    for (o = 8; o + 4 <= len; o += 4)
      if (buf[o] || buf[o + 1])
        plsub_psi_add(sf, ((buf[o + 2] & 0x1f) << 8) | buf[o + 3], DVB_PMT_BASE);
  tvh_mutex_lock(&ss->ss_lock);
  plsub_sec_store(sf, buf, len + 4);
  tvh_mutex_unlock(&ss->ss_lock);
}

/* the packets of a stream, for its tables */
static void
plsub_psi_packets ( plsub_find_t *sf, const uint8_t *data, size_t len )
{
  int k;

  if (sf->sf_psi_of == NULL)
    return;
  for ( ; len >= 188; data += 188, len -= 188) {
    if (data[0] != 0x47 || (data[1] & 0x80) || (data[3] & 0xc0))
      continue;
    if ((k = sf->sf_psi_of[((data[1] & 0x1f) << 8) | data[2]]) != 0)
      mpegts_psi_section_reassemble(&sf->sf_psi[k - 1]->mt, sf->sf_top->ss_name, data, 1,
                                    plsub_section_cb, sf->sf_psi[k - 1]);
  }
}

static void
plsub_psi_free ( plsub_find_t *sf )
{
  int i;

  for (i = 0; i < sf->sf_npsi; i++)
    free(sf->sf_psi[i]);
  sf->sf_npsi = 0;
  free(sf->sf_psi_of);
  sf->sf_psi_of = NULL;
}

/* **************************************************************************
 * The probes and what they find (the thread)
 * *************************************************************************/

static plsub_node_t *
plsub_node_create ( plsub_t *ss, plsub_find_t *parent, decap_kind_t kind, int depth )
{
  plsub_node_t *n = calloc(1, sizeof(*n));
  const decap_stage_t *const *s;
  int i;

  if (n == NULL)
    return NULL;
  n->sn_top = ss;
  n->sn_parent = parent;
  n->sn_kind = kind;
  n->sn_depth = depth;
  for (s = decap_stages(); *s && n->sn_count < PLSUB_STAGES_MAX; s++) {
    if ((*s)->in != kind)
      continue;
    i = n->sn_count++;
    n->sn_stage[i] = *s;
    n->sn_slot[i].node = n;
    n->sn_slot[i].index = i;
  }
  return n;
}

/* the output of a find: counted - the PIDs and tables of a stream -, and
 * for the probes after it */
static void
plsub_find_out ( void *opaque, const decap_unit_t *u )
{
  plsub_find_t *sf = opaque;
  plsub_t *ss = sf->sf_top;

  tvh_mutex_lock(&ss->ss_lock);
  sf->sf_units++;
  sf->sf_bytes += u->len;
  if (sf->sf_ps && u->len >= 188)
    mpegts_pidstats_feed(sf->sf_ps, u->data, u->len - u->len % 188, mclk());
  tvh_mutex_unlock(&ss->ss_lock);
  if (sf->sf_stream)
    plsub_psi_packets(sf, u->data, u->len);
  if (sf->sf_child)
    plsub_node_feed(sf->sf_child, u);
}

/* the probes are opened with the first unit, look for a while, close -
 * they tell what they found then - and rest */
static void
plsub_node_feed ( plsub_node_t *n, const decap_unit_t *u )
{
  const int64_t now = mclk();
  int i;

  if (!n->sn_opened && now >= n->sn_next) {
    n->sn_opened = 1;
    n->sn_until = now + sec2mono(PLSUB_LOOK);
    for (i = 0; i < n->sn_count; i++)
      n->sn_inst[i] = n->sn_stage[i]->probe_open(&mpegts_decap_host, plsub_found, &n->sn_slot[i]);
  }
  if (n->sn_opened) {
    for (i = 0; i < n->sn_count; i++)
      if (n->sn_inst[i])
        n->sn_stage[i]->probe_feed(n->sn_inst[i], u);
    if (now >= n->sn_until) {
      for (i = 0; i < n->sn_count; i++)
        if (n->sn_inst[i]) {
          n->sn_stage[i]->probe_close(n->sn_inst[i]);
          n->sn_inst[i] = NULL;
        }
      n->sn_opened = 0;
      n->sn_next = now + sec2mono(PLSUB_REST);
    }
  }
  /* (a find opened by a probe of this node from within that feed gets the
   * units after the one it was found in) */
  for (i = 0; i < n->sn_nfed; i++)
    if (n->sn_fed[i]->sf_inst)
      n->sn_fed[i]->sf_stage->feed(n->sn_fed[i]->sf_inst, u);
}

/* key is an option of the stage (decap_stage_t.options: keys with ","
 * between them) */
static int
plsub_stage_option ( const decap_stage_t *st, const char *key )
{
  const size_t n = strlen(key);
  size_t k;
  const char *o;

  if (!DECAP_STAGE_HAS(st, options))
    return 0;
  for (o = st->options; *o; o += k + (o[k] == ',')) {
    k = strcspn(o, ",");
    if (k == n && !strncmp(o, key, n))
      return 1;
  }
  return 0;
}

/* the address a find is opened at: DAB+ audio as it is sent, where the
 * stage can be told (free it) */
static char *
plsub_address ( const decap_stage_t *st, const char *address )
{
  static const char field[] = "aac=latm";
  const char *f = address;
  size_t len = strlen(address) + sizeof(field) + 1;
  char *s;

  if (!plsub_stage_option(st, "aac"))
    return strdup(address);
  while (f) {
    if (!strncmp(f, "aac=", 4))
      return strdup(address);
    if ((f = strchr(f, ';')) != NULL)
      f++;
  }
  if ((s = malloc(len)) != NULL)
    snprintf(s, len, "%s%s%s", address, address[0] ? ";" : "", field);
  return s;
}

/* the stage of a find starts, and the probes of its output */
static void
plsub_find_start ( plsub_find_t *sf )
{
  plsub_t *ss = sf->sf_top;
  plsub_node_t *n = sf->sf_node;
  const decap_stage_t *st = sf->sf_stage;
  mpegts_pidstats_t *ps = NULL;
  char *address;

  if (n == NULL || sf->sf_inst || n->sn_nfed >= PLSUB_FINDS_MAX ||
      (address = plsub_address(st, sf->sf_address)) == NULL)
    return;
  if (sf->sf_depth + 1 < PLSUB_DEPTH_MAX)
    sf->sf_child = plsub_node_create(ss, sf, st->out, sf->sf_depth + 1);
  if (sf->sf_stream) {
    ps = mpegts_pidstats_create();
    if ((sf->sf_psi_of = calloc(1, 0x2000)) != NULL) {
      plsub_psi_add(sf, DVB_PAT_PID, DVB_PAT_BASE);
      plsub_psi_add(sf, DVB_SDT_PID, 0x42);
    }
  }
  tvh_mutex_lock(&ss->ss_lock);
  sf->sf_units = sf->sf_bytes = 0;
  sf->sf_ps = ps;
  sf->sf_run++;
  tvh_mutex_unlock(&ss->ss_lock);
  sf->sf_inst = st->open(&mpegts_decap_host, address, plsub_find_out, sf);
  if (sf->sf_inst == NULL)
    tvhwarn(LS_DECAP, "%s - live view: the stage %s does not open at '%s'", ss->ss_name,
            st->name, address);
  free(address);
  tvh_mutex_lock(&ss->ss_lock);
  if (sf->sf_inst) {
    sf->sf_open = 1;
  } else {
    sf->sf_failed = 1;
    sf->sf_ps = NULL;
  }
  tvh_mutex_unlock(&ss->ss_lock);
  if (sf->sf_inst == NULL) {
    mpegts_pidstats_destroy(ps);
    plsub_psi_free(sf);
    free(sf->sf_child);
    sf->sf_child = NULL;
    return;
  }
  n->sn_fed[n->sn_nfed++] = sf;
  if (sf->sf_stream)
    ss->ss_nopen++;
}

/* ... and ends: the probes of its output and what they opened first */
static void
plsub_find_stop ( plsub_find_t *sf )
{
  plsub_t *ss = sf->sf_top;
  plsub_node_t *n = sf->sf_node;
  mpegts_pidstats_t *ps;
  plsub_sec_t *s;
  int i;

  if (sf->sf_child) {
    plsub_node_close(sf->sf_child);
    free(sf->sf_child);
    sf->sf_child = NULL;
  }
  if (sf->sf_inst == NULL)
    return;
  sf->sf_stage->close(sf->sf_inst);
  sf->sf_inst = NULL;
  for (i = 0; n && i < n->sn_nfed; i++)
    if (n->sn_fed[i] == sf) {
      n->sn_fed[i] = n->sn_fed[--n->sn_nfed];
      break;
    }
  plsub_psi_free(sf);
  if (sf->sf_stream)
    ss->ss_nopen--;
  tvh_mutex_lock(&ss->ss_lock);
  sf->sf_open = 0;
  ps = sf->sf_ps;
  sf->sf_ps = NULL;
  while ((s = TAILQ_FIRST(&sf->sf_secs)) != NULL)
    plsub_sec_free(sf, s);
  tvh_mutex_unlock(&ss->ss_lock);
  mpegts_pidstats_destroy(ps);
}

/* the probes of a node close, then the stages of its finds and the nodes
 * after them: its finds are gone until probes tell of them again */
static void
plsub_node_close ( plsub_node_t *n )
{
  plsub_t *ss = n->sn_top;
  plsub_find_t *sf;
  int i;

  /* (a probe may tell its last info line as it closes) */
  n->sn_closing = 1;
  for (i = 0; i < n->sn_count; i++)
    if (n->sn_inst[i]) {
      n->sn_stage[i]->probe_close(n->sn_inst[i]);
      n->sn_inst[i] = NULL;
    }
  for (i = 0; i < ss->ss_nfinds; i++) {
    sf = ss->ss_finds[i];
    if (sf->sf_node != n)
      continue;
    plsub_find_stop(sf);
    tvh_mutex_lock(&ss->ss_lock);
    sf->sf_live = 0;
    sf->sf_asked = 0;
    tvh_mutex_unlock(&ss->ss_lock);
    sf->sf_node = NULL;
  }
}

/* a text of a find that its probe tells anew (ss_lock) */
static void
plsub_text ( char **text, const char *now )
{
  if (now && now[0] && strcmp(*text ?: "", now)) {
    free(*text);
    *text = strdup(now);
  }
}

/* the content a find tells: one word of letters, digits and "-" */
static const char *
plsub_content ( const decap_found_t *f )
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

/* found() of a probe: a find that gives no transport stream is opened; a
 * known one gets the label and info line its probe tells now */
static void
plsub_found ( void *opaque, const decap_found_t *f )
{
  const plsub_slot_t *sl = opaque;
  plsub_node_t *n = sl->node;
  plsub_t *ss = n->sn_top;
  const decap_stage_t *st = n->sn_stage[sl->index];
  const char *address = f->address ? f->address : "";
  plsub_find_t *sf = NULL, *base;
  char chain[1024];
  int i;

  /* (an address goes into a chain: one with its separator is none; names
   * for other streams and the carriers of a network are for a scan) */
  if (strpbrk(address, "/\t\n\r") || (f->flags & DECAP_FOUND_NAME))
    return;
#ifdef DECAP_FOUND_CARRIER
  if (f->flags & DECAP_FOUND_CARRIER)
    return;
#endif
  tvh_mutex_lock(&ss->ss_lock);
  for (i = 0; i < ss->ss_nfinds; i++) {
    sf = ss->ss_finds[i];
    if (sf->sf_parent == n->sn_parent && sf->sf_stage == st && !strcmp(sf->sf_address, address))
      break;
  }
  if (i == ss->ss_nfinds) {
    if (n->sn_closing || i == PLSUB_FINDS_MAX || (sf = calloc(1, sizeof(*sf))) == NULL) {
      tvh_mutex_unlock(&ss->ss_lock);
      return;
    }
    /* the stream it is in: the find above when that is one, else that of
     * the find above */
    base = n->sn_parent;
    if (base && !base->sf_stream)
      base = base->sf_base;
    sf->sf_id = i;
    sf->sf_top = ss;
    sf->sf_stage = st;
    sf->sf_address = strdup(address);
    sf->sf_parent = n->sn_parent;
    sf->sf_base = base;
    sf->sf_depth = n->sn_depth;
    sf->sf_told = (f->flags & DECAP_FOUND_TOLD) != 0;
    sf->sf_wrap = (f->flags & DECAP_FOUND_WRAP) != 0 && st->out == DECAP_TS;
    sf->sf_stream = st->out == DECAP_TS && !sf->sf_wrap && !sf->sf_told;
    snprintf(chain, sizeof(chain), "%s%s%s%s%s",
             n->sn_parent && n->sn_parent != base ? n->sn_parent->sf_chain : "",
             n->sn_parent && n->sn_parent != base ? " / " : "",
             st->name, address[0] ? " " : "", address);
    sf->sf_chain = mpegts_submux_chain_canon(chain);
    TAILQ_INIT(&sf->sf_secs);
    ss->ss_finds[i] = sf;
    ss->ss_nfinds = i + 1;
  }
  plsub_text(&sf->sf_label, f->label);
  plsub_text(&sf->sf_info, f->info);
  plsub_text(&sf->sf_content, plsub_content(f));
  if (!n->sn_closing) {
    sf->sf_live = 1;
    sf->sf_node = n;
  }
  tvh_mutex_unlock(&ss->ss_lock);

  /* what is no stream of its own is opened, and its output goes to the
   * next probes; a stream when the page asks for it (plsub_asked) */
  if (!n->sn_closing && !sf->sf_stream && !sf->sf_told && !sf->sf_inst && !sf->sf_failed &&
      sf->sf_depth + 1 < PLSUB_DEPTH_MAX)
    plsub_find_start(sf);
}

/* the streams the page asks for are unpacked, those it asks for no more
 * are not: looked at a few times a second */
static void
plsub_asked ( plsub_t *ss )
{
  const int64_t now = mclk();
  plsub_find_t *sf;
  int i, want;

  if (now - ss->ss_checked < ms2mono(250))
    return;
  ss->ss_checked = now;
  for (i = 0; i < ss->ss_nfinds; i++) {
    sf = ss->ss_finds[i];
    if (!sf->sf_stream)
      continue;
    tvh_mutex_lock(&ss->ss_lock);
    want = sf->sf_live && sf->sf_asked && now - sf->sf_asked < sec2mono(PLSUB_IDLE);
    if (!want)
      sf->sf_failed = 0;
    sf->sf_busy = want && !sf->sf_inst && !sf->sf_failed && ss->ss_nopen >= PLSUB_OPEN_MAX;
    want = want && !sf->sf_failed && !sf->sf_busy;
    tvh_mutex_unlock(&ss->ss_lock);
    if (want && !sf->sf_inst)
      plsub_find_start(sf);
    else if (!want && sf->sf_inst)
      plsub_find_stop(sf);
  }
}

/* a frame or samples of the mux, out of its packets */
static void
plsub_source_out ( void *opaque, const decap_unit_t *u )
{
  plsub_t *ss = opaque;

  plsub_node_feed(ss->ss_root, u);
}

static void
plsub_packets ( plsub_t *ss, const uint8_t *data, size_t len )
{
  decap_unit_t u = { .stream = 0, .flags = 0 };
  const size_t n = len - len % 188;

  tvh_mutex_lock(&ss->ss_lock);
  ss->ss_packets += n / 188;
  tvh_mutex_unlock(&ss->ss_lock);
  if (ss->ss_gs || ss->ss_iq) {
    mpegts_decap_source_packets(ss->ss_gs, ss->ss_iq, data, n);
  } else if (n) {
    u.data = data;
    u.len = n;
    plsub_node_feed(ss->ss_root, &u);
  }
}

static void *
plsub_thread ( void *aux )
{
  plsub_t *ss = aux;
  streaming_queue_t *sq = &ss->ss_sq;
  streaming_message_t *msg;

  tvh_mutex_lock(&sq->sq_mutex);
  while (atomic_get(&ss->ss_run)) {
    msg = TAILQ_FIRST(&sq->sq_queue);
    if (msg == NULL) {
      tvh_cond_wait(&sq->sq_cond, &sq->sq_mutex);
      continue;
    }
    streaming_queue_remove(sq, msg);
    tvh_mutex_unlock(&sq->sq_mutex);
    if (msg->sm_type == SMT_MPEGTS) {
      plsub_asked(ss);
      plsub_packets(ss, pktbuf_ptr(msg->sm_data), pktbuf_len(msg->sm_data));
    } else if (msg->sm_type == SMT_NOSTART || msg->sm_type == SMT_NOSTART_WARN) {
      tvh_mutex_lock(&ss->ss_lock);
      ss->ss_failed = 1;
      tvh_mutex_unlock(&ss->ss_lock);
    } else if (msg->sm_type == SMT_START) {
      tvh_mutex_lock(&ss->ss_lock);
      ss->ss_failed = 0;
      tvh_mutex_unlock(&ss->ss_lock);
    }
    streaming_msg_free(msg);
    tvh_mutex_lock(&sq->sq_mutex);
  }
  tvh_mutex_unlock(&sq->sq_mutex);
  return NULL;
}

/* **************************************************************************
 * For the view (global_lock)
 * *************************************************************************/

void
mpegts_pidlive_sub_stop ( mpegts_pidlive_sub_t *ss )
{
  plsub_find_t *sf;
  int i;

  lock_assert(&global_lock);
  if (ss->ss_sub)
    subscription_unsubscribe(ss->ss_sub, UNSUBSCRIBE_FINAL);
  if (ss->ss_threaded) {
    tvh_mutex_lock(&ss->ss_sq.sq_mutex);
    atomic_set(&ss->ss_run, 0);
    tvh_cond_signal(&ss->ss_sq.sq_cond, 0);
    tvh_mutex_unlock(&ss->ss_sq.sq_mutex);
    pthread_join(ss->ss_thread, NULL);
  }
  if (ss->ss_root) {
    plsub_node_close(ss->ss_root);
    free(ss->ss_root);
  }
  profile_chain_close(&ss->ss_prch);
  streaming_queue_deinit(&ss->ss_sq);
  decap_gs_source_destroy(ss->ss_gs);
  decap_iq_source_destroy(ss->ss_iq);
  for (i = 0; i < ss->ss_nfinds; i++) {
    sf = ss->ss_finds[i];
    free(sf->sf_address);
    free(sf->sf_chain);
    free(sf->sf_label);
    free(sf->sf_info);
    free(sf->sf_content);
    free(sf);
  }
  tvh_mutex_destroy(&ss->ss_lock);
  free(ss);
}

/* the streams inside mm from now on, at the weight and with the flags of
 * its view; NULL: none, *err why */
mpegts_pidlive_sub_t *
mpegts_pidlive_sub_start ( mpegts_mux_t *mm, int weight, int flags, const char **err )
{
  plsub_t *ss;
  mpegts_apids_t pids;
  int error = 0;

  lock_assert(&global_lock);
  if ((ss = calloc(1, sizeof(*ss))) == NULL) {
    *err = "no memory";
    return NULL;
  }
  strlcpy(ss->ss_name, mm->mm_nicename ?: "", sizeof(ss->ss_name));
  ss->ss_kind = mpegts_decap_mux_kind(mm);
  tvh_mutex_init(&ss->ss_lock, NULL);
  streaming_queue_init_ctrl(&ss->ss_sq, 0, PLSUB_QUEUE_SIZE);
  mpegts_pid_init(&pids);
  mpegts_decap_kind_pids(ss->ss_kind, &pids);
  ss->ss_sub = mpegts_decap_subscribe(&ss->ss_prch, &ss->ss_sq.sq_st, mm, NULL, &pids, weight,
                                      flags, "pidlive", ss->ss_name,
                                      &error);
  mpegts_pid_done(&pids);
  if (ss->ss_sub == NULL) {
    *err = streaming_code2txt(error ?: SM_CODE_TUNING_FAILED);
    mpegts_pidlive_sub_stop(ss);
    return NULL;
  }
  if (ss->ss_kind == DECAP_GS)
    ss->ss_gs = decap_gs_source_create(plsub_source_out, ss);
  if (ss->ss_kind == DECAP_IQ)
    ss->ss_iq = decap_iq_source_create(plsub_source_out, ss);
  ss->ss_root = plsub_node_create(ss, NULL, ss->ss_kind, 0);
  atomic_set(&ss->ss_run, 1);
  if (ss->ss_root == NULL ||
      tvh_thread_create(&ss->ss_thread, NULL, plsub_thread, ss, "pidlive")) {
    atomic_set(&ss->ss_run, 0);
    *err = "no thread";
    mpegts_pidlive_sub_stop(ss);
    return NULL;
  }
  ss->ss_threaded = 1;
  tvhdebug(LS_DECAP, "%s - live view of the streams inside started, %d stages", ss->ss_name,
           ss->ss_root->sn_count);
  return ss;
}

/* the sub-mux tvheadend has of a stream (find) of the mux mm, NULL none */
static mpegts_mux_t *
plsub_find_mux ( const plsub_find_t *sf, mpegts_mux_t *mm )
{
  mpegts_mux_t *base = sf->sf_base ? plsub_find_mux(sf->sf_base, mm) : mm;

  return base && sf->sf_stream ? mpegts_submux_find(base, sf->sf_chain) : NULL;
}

/*
 * What is inside the mux mm of the view now: "finds", each with its "id",
 * the find it was found in ("parent", -1: in the mux), its stage ("stage",
 * "title"), "address", "label", "info" and "content", what its stage gives
 * ("out": "TS", "IP", ...), whether that is a transport stream of its own
 * ("stream"), whether its stage runs ("open") and its output since then
 * ("units", "bytes" at "us" of the answer). A stream that is unpacked -
 * the page asks for those in open, ids with "," between - has the
 * statistics of its PIDs ("ts", as the mux has them), the sections of its
 * PAT, SDT and programme maps that came or changed since the answer with
 * gen ("sections"; "run": how often it was opened - another one: all are
 * new), and what tvheadend has of it: its sub-mux ("mux", and "name":
 * what that is called by itself) and the services of that ("uuids",
 * "names" by SID)
 */
htsmsg_t *
mpegts_pidlive_sub_msg ( mpegts_pidlive_sub_t *ss, mpegts_mux_t *mm, const char *open,
                         int64_t gen )
{
  htsmsg_t *m = htsmsg_create_map(), *l = htsmsg_create_list(), *e, *secs, *uuids, *names;
  const int64_t now = mclk();
  plsub_find_t *sf;
  plsub_sec_t *s;
  mpegts_mux_t *sub;
  mpegts_service_t *ms;
  char buf[256], sid[16], ubuf[UUID_HEX_SIZE], *hex, *end;
  long id;
  int i;

  lock_assert(&global_lock);
  tvh_mutex_lock(&ss->ss_lock);
  for ( ; open && *open; open = *end == ',' ? end + 1 : end) {
    id = strtol(open, &end, 10);
    if (end == open)
      break;
    if (id >= 0 && id < ss->ss_nfinds && ss->ss_finds[id]->sf_stream)
      ss->ss_finds[id]->sf_asked = now;
  }
  htsmsg_add_s64(m, "us", getmonoclock());
  htsmsg_add_u32(m, "gen", ss->ss_gen);
  htsmsg_add_s64(m, "packets", ss->ss_packets);
  if (ss->ss_failed)
    htsmsg_add_bool(m, "failed", 1);
  for (i = 0; i < ss->ss_nfinds; i++) {
    sf = ss->ss_finds[i];
    if (!sf->sf_live)
      continue;
    e = htsmsg_create_map();
    htsmsg_add_s32(e, "id", sf->sf_id);
    htsmsg_add_s32(e, "parent", sf->sf_parent ? sf->sf_parent->sf_id : -1);
    htsmsg_add_str(e, "stage", sf->sf_stage->name);
    htsmsg_add_str(e, "title", sf->sf_stage->title);
    htsmsg_add_str(e, "address", sf->sf_address);
    if (sf->sf_label)
      htsmsg_add_str(e, "label", sf->sf_label);
    if (sf->sf_info)
      htsmsg_add_str(e, "info", sf->sf_info);
    if (sf->sf_content)
      htsmsg_add_str(e, "content", sf->sf_content);
    htsmsg_add_str(e, "out", mpegts_decap_kind_name(sf->sf_stage->out));
    if (sf->sf_stream)
      htsmsg_add_bool(e, "stream", 1);
    if (sf->sf_told)
      htsmsg_add_bool(e, "told", 1);
    if (sf->sf_failed)
      htsmsg_add_bool(e, "failed", 1);
    if (sf->sf_busy)
      htsmsg_add_bool(e, "busy", 1);
    if (sf->sf_open) {
      htsmsg_add_bool(e, "open", 1);
      htsmsg_add_u32(e, "run", sf->sf_run);
      htsmsg_add_s64(e, "units", sf->sf_units);
      htsmsg_add_s64(e, "bytes", sf->sf_bytes);
    }
    if (sf->sf_stream && (sub = plsub_find_mux(sf, mm)) != NULL) {
      htsmsg_add_str(e, "mux", idnode_uuid_as_str(&sub->mm_id, ubuf));
      mpegts_submux_own_label(sub, buf, sizeof(buf));
      if (buf[0])
        htsmsg_add_str(e, "name", buf);
      if (sf->sf_open) {
        uuids = htsmsg_create_map();
        names = htsmsg_create_map();
        LIST_FOREACH(ms, &sub->mm_services, s_dvb_mux_link) {
          snprintf(sid, sizeof(sid), "%d", service_id16(ms));
          htsmsg_set_str(uuids, sid, idnode_uuid_as_str(&ms->s_id, ubuf));
          if (ms->s_dvb_svcname && ms->s_dvb_svcname[0])
            htsmsg_set_str(names, sid, ms->s_dvb_svcname);
        }
        htsmsg_add_msg(e, "uuids", uuids);
        htsmsg_add_msg(e, "names", names);
      }
    }
    if (sf->sf_stream && sf->sf_open && sf->sf_ps) {
      htsmsg_add_msg(e, "ts", mpegts_pidstats_msg(sf->sf_ps, 0));
      secs = NULL;
      TAILQ_FOREACH(s, &sf->sf_secs, link) {
        if (gen >= (int64_t)s->gen || (hex = malloc(2 * s->len + 1)) == NULL)
          continue;
        bin2hex(hex, 2 * s->len + 1, s->data, s->len);
        if (secs == NULL)
          secs = htsmsg_create_list();
        htsmsg_add_str(secs, NULL, hex);
        free(hex);
      }
      if (secs)
        htsmsg_add_msg(e, "sections", secs);
    }
    htsmsg_add_msg(l, NULL, e);
  }
  tvh_mutex_unlock(&ss->ss_lock);
  htsmsg_add_msg(m, "finds", l);
  return m;
}
