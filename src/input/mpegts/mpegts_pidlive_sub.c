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
 *
 * A stream of a service that is scrambled shows nothing in the mux as it
 * is. As the second look of a scan does, the view looks at it through the
 * service: for each stream a service of the mux announces (s_announced),
 * and for each sub-mux tvheadend takes from the mux through a service, the
 * service is subscribed while the PIDs of the stream are scrambled in the
 * mux - it carries them, its descrambler asks the CA clients for the key -
 * and what comes descrambled goes to the probe of the stage of that stream
 * (a pass). A find of it is a find as the others are, below its PID. No
 * descrambled packet in PLSUB_LOOK seconds, or a service that does not
 * start: the subscription ends, and is tried again after PLSUB_REST - a
 * key may have come (one given by hand for the service: BISS). The page
 * is told what each pass does ("through"). Descrambling costs: four
 * streams of 64 Mbit/s in all took a third of a core. So the subscription
 * rests with the probes - it ends when they have looked, their finds stay,
 * and it comes back for the next look - unless a stream found through it
 * is unpacked: it stays for as long as the page asks for that one, and
 * comes back at once when the page asks for one.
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
 * this many programmes; the sections kept, bytes and number of all streams
 * (every incoming section is compared with the stored ones of its stream) */
#define PLSUB_PSI_MAX     66
#define PLSUB_SEC_BYTES   (512 * 1024)
#define PLSUB_SEC_MAX     4096
/* the queue of the subscription: a whole transponder for some seconds */
#define PLSUB_QUEUE_SIZE  (16 * 1024 * 1024)
/* services of the mux that are subscribed for scrambled streams of theirs,
 * such streams (passes) in all, the PIDs of one; the queue of a service */
#define PLSUB_VIA_MAX     16
#define PLSUB_PASS_MAX    32   /* (the bits of pv_mask) */
#define PLSUB_PASS_PIDS   8
#define PLSUB_VIA_QUEUE   (8 * 1024 * 1024)
/* seconds between two looks for streams the services announce, and how
 * old the last scrambled packet of a stream in the mux may be for it to
 * count as scrambled now */
#define PLSUB_VIA_CHECK   5
#define PLSUB_VIA_FRESH   3

typedef struct mpegts_pidlive_sub plsub_t;
typedef struct plsub_node         plsub_node_t;
typedef struct plsub_find         plsub_find_t;
typedef struct plsub_via          plsub_via_t;
typedef struct plsub_pass         plsub_pass_t;

typedef struct plsub_slot {
  plsub_node_t *node;
  int           index;
} plsub_slot_t;

/* the probes of all stages that take one kind of stream: of the mux, or of
 * the output of a find (the thread) */
struct plsub_node {
  plsub_t             *sn_top;
  plsub_find_t        *sn_parent;     /* NULL: the mux itself */
  plsub_pass_t        *sn_pass;       /* the stream of a service it looks at, NULL: the mux */
  decap_kind_t         sn_kind;
  int                  sn_depth;
  int                  sn_opened;     /* the probes are open: they look */
  int64_t              sn_until;      /* ... until then (mclk()) */
  int64_t              sn_next;       /* they rest: until then */
  int                  sn_closing;    /* they close: what they tell now is opened no more */
  int                  sn_looks;      /* how often they looked and closed */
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
  plsub_pass_t        *sf_pass;       /* found through a service: in that stream of it */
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

/* a pass: a stream a service of the mux announces - or a sub-mux is taken
 * from through it -, the PIDs of one stage at an address. Looked at as the
 * descrambler of the service gives them, while they are scrambled in the
 * mux */
struct plsub_pass {
  plsub_via_t         *sp_via;
  int                  sp_index;      /* its place in ss_pass, its bit in the masks */
  const decap_stage_t *sp_stage;
  char                 sp_address[48];
  uint16_t             sp_pids[PLSUB_PASS_PIDS];
  int                  sp_npids;
  int                  sp_carried;    /* (global_lock) the service carries its PIDs for it */
  int                  sp_in_use;     /* (global_lock) not carried: the service is in use
                                       * and would have to restart */
  /* the thread */
  plsub_node_t        *sp_node;       /* the probe of its stage, NULL: not open */
  uint32_t             sp_run;        /* ... of this subscription of the service (pv_run) */
  /* with ss_lock */
  int64_t              sp_scr_at;     /* mclk() of its last packet in the mux: scrambled, */
  int64_t              sp_clear_at;   /* ... clear */
  int                  sp_looks;      /* looks of its probe that ended */
  int                  sp_looking;    /* its probe looks now */
};

enum {
  PLSUB_VIA_NONE = 0,                 /* not subscribed, nothing to tell */
  PLSUB_VIA_WAIT,                     /* subscribed: nothing descrambled so far */
  PLSUB_VIA_OPEN,                     /* descrambled packets come */
  PLSUB_VIA_NOKEY,                    /* none came (no key): it rests */
  PLSUB_VIA_FAILED,                   /* the service did not start: it rests */
};

/* a service of the mux, subscribed for its passes */
struct plsub_via {
  plsub_t             *pv_top;
  tvh_uuid_t           pv_svc;
  uint16_t             pv_sid;
  /* global_lock */
  profile_chain_t      pv_prch;
  int                  pv_prch_used;
  streaming_target_t   pv_st;         /* into pv_q */
  th_subscription_t   *pv_sub;
  int64_t              pv_since;      /* subscribed then */
  int64_t              pv_next;       /* not again before */
  int                  pv_state;
  int                  pv_code;       /* why it did not start (SM_CODE_), 0: not told */
  /* sq_mutex of the view */
  struct streaming_message_queue pv_q;
  size_t               pv_qsize;
  /* with ss_lock */
  uint32_t             pv_mask;       /* its passes */
  int                  pv_on;         /* subscribed; 0: the thread closes the probes of its
                                       * passes, unless ... */
  int                  pv_rest;       /* ... it only rests: they and their finds stay */
  uint32_t             pv_run;        /* one more with each subscription after none (no rest) */
  int                  pv_nostart;    /* the code of a NOSTART of this subscription */
  uint64_t             pv_clear;      /* packets of its passes through it: descrambled */
  int64_t              pv_clear_at;   /* mclk() of the last one */
};

struct mpegts_pidlive_sub {
  char                 ss_name[256];  /* of the mux at the start, for the thread */
  decap_kind_t         ss_kind;
  int                  ss_weight;     /* of the view: for the services too */
  int                  ss_flags;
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
  int                  ss_sec_count;
  uint32_t             ss_gen;        /* one more each time a section came or changed */
  uint64_t             ss_packets;
  int                  ss_failed;     /* the mux did not start */
  /* the services streams are looked at through: both are added only, a via
   * with sq_mutex and ss_lock, a pass with ss_lock */
  int                  ss_nvia;
  plsub_via_t         *ss_via[PLSUB_VIA_MAX];
  int                  ss_npass;
  plsub_pass_t        *ss_pass[PLSUB_PASS_MAX];
  int64_t              ss_via_checked; /* (global_lock) when the services were looked through last */
  int                  ss_via_full;   /* (global_lock) told once: more than it takes */
  int                  ss_via_more;   /* (global_lock) ... refused at the last search */
  int                  ss_turn;       /* (thread) the queue it took from last */
  uint32_t            *ss_pid_mask;   /* (thread) PID -> the passes it is of, */
  int                  ss_mask_n;     /* ... of the first so many passes */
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
  sf->sf_top->ss_sec_count--;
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
  if (ss->ss_sec_count >= PLSUB_SEC_MAX || ss->ss_sec_bytes + len > PLSUB_SEC_BYTES ||
      (s = malloc(sizeof(*s) + len)) == NULL)
    return;
  s->key = key;
  s->gen = ++ss->ss_gen;
  s->len = len;
  memcpy(s->data, buf, len);
  TAILQ_INSERT_TAIL(&sf->sf_secs, s, link);
  ss->ss_sec_bytes += len;
  ss->ss_sec_count++;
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

/* the probe of one stage alone, for the stream of a service (a pass) */
static plsub_node_t *
plsub_node_create_one ( plsub_t *ss, plsub_pass_t *sp )
{
  plsub_node_t *n = calloc(1, sizeof(*n));

  if (n == NULL)
    return NULL;
  n->sn_top = ss;
  n->sn_pass = sp;
  n->sn_kind = sp->sp_stage->in;
  n->sn_count = 1;
  n->sn_stage[0] = sp->sp_stage;
  n->sn_slot[0].node = n;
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
      n->sn_looks++;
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
    if (sf->sf_parent == n->sn_parent && sf->sf_pass == n->sn_pass && sf->sf_stage == st &&
        !strcmp(sf->sf_address, address))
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
    sf->sf_pass = n->sn_pass;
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

/* **************************************************************************
 * Streams looked at through a service (the thread)
 * *************************************************************************/

/* the probe of a pass closes: its finds are gone */
static void
plsub_pass_close ( plsub_pass_t *sp )
{
  plsub_t *ss = sp->sp_via->pv_top;

  if (sp->sp_node == NULL)
    return;
  plsub_node_close(sp->sp_node);
  free(sp->sp_node);
  sp->sp_node = NULL;
  tvh_mutex_lock(&ss->ss_lock);
  sp->sp_looks = 0;
  sp->sp_looking = 0;
  tvh_mutex_unlock(&ss->ss_lock);
}

/* the passes each PID is of, for the first npass of them: a table of the
 * thread, the passes that came since are added */
static void
plsub_pass_masks ( plsub_t *ss, int npass )
{
  const plsub_pass_t *sp;
  int i, k;

  if (npass <= ss->ss_mask_n)
    return;
  if (ss->ss_pid_mask == NULL &&
      (ss->ss_pid_mask = calloc(0x2000, sizeof(ss->ss_pid_mask[0]))) == NULL)
    return;
  for (i = ss->ss_mask_n; i < npass; i++) {
    sp = ss->ss_pass[i];
    for (k = 0; k < sp->sp_npids; k++)
      ss->ss_pid_mask[sp->sp_pids[k] & 0x1fff] |= 1u << i;
  }
  ss->ss_mask_n = npass;
}

/* the packets of the mux as it is: whether the PIDs of the passes are
 * scrambled in it now */
static void
plsub_pass_raw ( plsub_t *ss, const uint8_t *data, size_t len )
{
  uint32_t scr = 0, clear = 0, m;
  int64_t now;
  int i;

  if (ss->ss_mask_n == 0)
    return;
  for ( ; len >= 188; data += 188, len -= 188) {
    if (data[0] != 0x47 || (m = ss->ss_pid_mask[((data[1] & 0x1f) << 8) | data[2]]) == 0)
      continue;
    if (data[3] & 0xc0)
      scr |= m;
    else
      clear |= m;
  }
  if ((scr | clear) == 0)
    return;
  now = mclk();
  tvh_mutex_lock(&ss->ss_lock);
  for (i = 0; i < ss->ss_mask_n; i++) {
    if (scr & (1u << i))
      ss->ss_pass[i]->sp_scr_at = now;
    if (clear & (1u << i))
      ss->ss_pass[i]->sp_clear_at = now;
  }
  tvh_mutex_unlock(&ss->ss_lock);
}

/* packets of one PID run, descrambled, to the probes of the passes they
 * are of (a probe of an older subscription of the service closes first) */
static void
plsub_via_feed ( plsub_t *ss, uint32_t passes, uint32_t run, const uint8_t *data, size_t len )
{
  decap_unit_t u = { .stream = 0, .flags = 0 };
  plsub_pass_t *sp;
  int i;

  if (passes == 0 || len == 0)
    return;
  u.data = data;
  u.len = len;
  for (i = 0; i < ss->ss_mask_n; i++) {
    if ((passes & (1u << i)) == 0)
      continue;
    sp = ss->ss_pass[i];
    if (sp->sp_node && sp->sp_run != run)
      plsub_pass_close(sp);
    if (sp->sp_node == NULL) {
      sp->sp_node = plsub_node_create_one(ss, sp);
      sp->sp_run = run;
    }
    if (sp->sp_node)
      plsub_node_feed(sp->sp_node, &u);
  }
}

/* the packets of a service, as its descrambler gives them: those of the
 * PIDs of its passes that are clear now are for the probes of these (one
 * still scrambled - no key yet, or not for this PID - is for nobody) */
static void
plsub_via_packets ( plsub_t *ss, plsub_via_t *pv, const uint8_t *data, size_t len )
{
  const uint8_t *start = data;
  size_t run = 0;
  uint64_t clear = 0;
  uint32_t m, of = 0, mine, id;
  int on, npass, i;

  tvh_mutex_lock(&ss->ss_lock);
  on = pv->pv_on;
  id = pv->pv_run;
  mine = pv->pv_mask;
  npass = ss->ss_npass;
  tvh_mutex_unlock(&ss->ss_lock);
  if (!on)
    return;
  plsub_pass_masks(ss, npass);
  if (ss->ss_mask_n == 0)
    return;
  for ( ; len >= 188; data += 188, len -= 188) {
    m = data[0] == 0x47 ? ss->ss_pid_mask[((data[1] & 0x1f) << 8) | data[2]] & mine : 0;
    if (m && (data[3] & 0xc0))
      m = 0;
    else if (m)
      clear++;
    if (m != of) {
      plsub_via_feed(ss, of, id, start, run);
      of = m;
      start = data;
      run = 0;
    }
    run += 188;
  }
  plsub_via_feed(ss, of, id, start, run);
  tvh_mutex_lock(&ss->ss_lock);
  if (clear) {
    pv->pv_clear += clear;
    pv->pv_clear_at = mclk();
  }
  for (i = 0; i < ss->ss_mask_n; i++)
    if ((mine & (1u << i)) && ss->ss_pass[i]->sp_node) {
      ss->ss_pass[i]->sp_looks = ss->ss_pass[i]->sp_node->sn_looks;
      ss->ss_pass[i]->sp_looking = ss->ss_pass[i]->sp_node->sn_opened;
    }
  tvh_mutex_unlock(&ss->ss_lock);
}

/* a message of the service of a via */
static void
plsub_via_msg ( plsub_t *ss, plsub_via_t *pv, streaming_message_t *msg )
{
  if (msg->sm_type == SMT_MPEGTS) {
    plsub_via_packets(ss, pv, pktbuf_ptr(msg->sm_data), pktbuf_len(msg->sm_data));
  } else if (msg->sm_type == SMT_NOSTART || msg->sm_type == SMT_NOSTART_WARN) {
    tvh_mutex_lock(&ss->ss_lock);
    if (pv->pv_on)
      pv->pv_nostart = msg->sm_code ?: SM_CODE_TUNING_FAILED;
    tvh_mutex_unlock(&ss->ss_lock);
  } else if (msg->sm_type == SMT_START) {
    tvh_mutex_lock(&ss->ss_lock);
    pv->pv_nostart = 0;
    tvh_mutex_unlock(&ss->ss_lock);
  }
}

/* the probes of the passes of a service that is subscribed no more (or
 * anew) close - not those of one that only rests: looked at with what the
 * page asks for */
static void
plsub_via_asked ( plsub_t *ss )
{
  plsub_pass_t *sp;
  int i, stale;

  for (i = 0; i < ss->ss_mask_n; i++) {
    sp = ss->ss_pass[i];
    if (sp->sp_node == NULL)
      continue;
    tvh_mutex_lock(&ss->ss_lock);
    stale = (!sp->sp_via->pv_on && !sp->sp_via->pv_rest) || sp->sp_via->pv_run != sp->sp_run;
    tvh_mutex_unlock(&ss->ss_lock);
    if (stale)
      plsub_pass_close(sp);
  }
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
  plsub_via_asked(ss);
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
  int npass;

  tvh_mutex_lock(&ss->ss_lock);
  ss->ss_packets += n / 188;
  npass = ss->ss_npass;
  tvh_mutex_unlock(&ss->ss_lock);
  if (npass) {
    plsub_pass_masks(ss, npass);
    plsub_pass_raw(ss, data, n);
  }
  if (ss->ss_gs || ss->ss_iq) {
    mpegts_decap_source_packets(ss->ss_gs, ss->ss_iq, data, n);
  } else if (n) {
    u.data = data;
    u.len = n;
    plsub_node_feed(ss->ss_root, &u);
  }
}

/* the next message: of the mux and of the services in turn, so that none
 * waits for the others (sq_mutex); via: the service it is of, NULL: the mux */
static streaming_message_t *
plsub_next ( plsub_t *ss, plsub_via_t **via )
{
  streaming_queue_t *sq = &ss->ss_sq;
  streaming_message_t *msg;
  plsub_via_t *pv;
  const int n = ss->ss_nvia + 1;
  int i, k;

  for (i = 1; i <= n; i++) {
    k = (ss->ss_turn + i) % n;
    pv = k ? ss->ss_via[k - 1] : NULL;
    if ((msg = TAILQ_FIRST(pv ? &pv->pv_q : &sq->sq_queue)) == NULL)
      continue;
    if (pv) {
      TAILQ_REMOVE(&pv->pv_q, msg, sm_link);
      if (msg->sm_type == SMT_MPEGTS)
        pv->pv_qsize -= pktbuf_len(msg->sm_data);
    } else {
      streaming_queue_remove(sq, msg);
    }
    ss->ss_turn = k;
    *via = pv;
    return msg;
  }
  return NULL;
}

static void *
plsub_thread ( void *aux )
{
  plsub_t *ss = aux;
  streaming_queue_t *sq = &ss->ss_sq;
  streaming_message_t *msg;
  plsub_via_t *pv = NULL;

  tvh_mutex_lock(&sq->sq_mutex);
  while (atomic_get(&ss->ss_run)) {
    msg = plsub_next(ss, &pv);
    if (msg == NULL) {
      tvh_cond_wait(&sq->sq_cond, &sq->sq_mutex);
      continue;
    }
    tvh_mutex_unlock(&sq->sq_mutex);
    if (pv) {
      plsub_via_msg(ss, pv, msg);
    } else if (msg->sm_type == SMT_MPEGTS) {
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

/* **************************************************************************
 * Streams looked at through a service (global_lock)
 * *************************************************************************/

/* a message of the service of a via: what the thread makes something of
 * goes into the queue of the via (a full one takes no packets) */
static void
plsub_via_input ( void *opaque, streaming_message_t *sm )
{
  plsub_via_t *pv = opaque;
  streaming_queue_t *sq = &pv->pv_top->ss_sq;
  size_t size = 0;
  int keep = 0;

  if (sm->sm_type == SMT_MPEGTS) {
    size = pktbuf_len(sm->sm_data);
    keep = 1;
  } else if (sm->sm_type == SMT_START || sm->sm_type == SMT_NOSTART ||
             sm->sm_type == SMT_NOSTART_WARN) {
    keep = 1;
  }
  if (keep) {
    tvh_mutex_lock(&sq->sq_mutex);
    if (size && pv->pv_qsize > PLSUB_VIA_QUEUE) {
      keep = 0;
    } else {
      TAILQ_INSERT_TAIL(&pv->pv_q, sm, sm_link);
      pv->pv_qsize += size;
      tvh_cond_signal(&sq->sq_cond, 0);
    }
    tvh_mutex_unlock(&sq->sq_mutex);
  }
  if (!keep)
    streaming_msg_free(sm);
}

static htsmsg_t *
plsub_via_info ( void *opaque, htsmsg_t *list )
{
  const plsub_via_t *pv = opaque;
  char buf[64];

  snprintf(buf, sizeof(buf), "live view: the streams of service %d", pv->pv_sid);
  htsmsg_add_str(list, NULL, buf);
  return list;
}

/* Whether carrying these PIDs would restart the service while someone else
 * uses it. mpegts_service_carry() restarts a running service for a PID of
 * its PMT that is not one of its streams yet. That is fine while the view
 * is the only subscriber (own; NULL if it is not subscribed), but the view
 * must not interrupt a viewer or a recording */
static int
plsub_carry_disturbs
  ( mpegts_service_t *svc, const th_subscription_t *own, const uint16_t *pids, int n )
{
  const th_subscription_t *ths;
  const elementary_stream_t *st;
  int i, r = 0;

  if (svc->s_status != SERVICE_RUNNING)
    return 0;
  LIST_FOREACH(ths, &svc->s_subscriptions, ths_service_link)
    if (ths != own)
      break;
  if (ths == NULL)
    return 0;
  tvh_mutex_lock(&svc->s_stream_mutex);
  for (i = 0; i < n && !r; i++) {
    if (!mpegts_service_pmt_lists(svc, pids[i]))
      continue;
    st = elementary_stream_find(&svc->s_components, pids[i]);
    r = st == NULL || st->es_type != SCT_PRIVATE;
  }
  tvh_mutex_unlock(&svc->s_stream_mutex);
  return r;
}

/* Lets the service carry the PIDs of the pass, so that they arrive
 * descrambled as streams of the service. If that would disturb another
 * user of the service, the pass is skipped and reported to the page; it is
 * tried again the next time the service is subscribed for the view.
 * Returns 1 if the pass is carried */
static int
plsub_pass_carry ( plsub_t *ss, mpegts_service_t *svc, plsub_via_t *pv, plsub_pass_t *sp )
{
  if (plsub_carry_disturbs(svc, pv->pv_sub, sp->sp_pids, sp->sp_npids)) {
    if (!sp->sp_in_use)
      tvhinfo(LS_DECAP, "%s - live view: not reading %s %s through service %d, because the "
              "service is in use and would have to restart", ss->ss_name,
              sp->sp_stage->name, sp->sp_address, pv->pv_sid);
    sp->sp_in_use = 1;
    return 0;
  }
  mpegts_service_carry(svc, sp->sp_pids, sp->sp_npids);
  sp->sp_carried = 1;
  sp->sp_in_use = 0;
  return 1;
}

/* a stream of the service svc of the mux, of the stage st at address: a
 * pass, unless there is one of it (a stream two services announce, or a
 * service and a sub-mux: once, through the first) */
static void
plsub_pass_add
  ( plsub_t *ss, mpegts_service_t *svc, const decap_stage_t *st, const char *address )
{
  static streaming_ops_t ops = {
    .st_cb   = plsub_via_input,
    .st_info = plsub_via_info
  };
  plsub_via_t *pv = NULL;
  plsub_pass_t *sp;
  uint16_t pids[PLSUB_PASS_PIDS];
  int i, n;

  if (st == NULL || st->in != DECAP_TS || !DECAP_STAGE_HAS(st, in_pids))
    return;
  n = st->in_pids(address, pids, PLSUB_PASS_PIDS);
  n = MIN(n, PLSUB_PASS_PIDS);
  if (n <= 0)
    return;
  for (i = 0; i < ss->ss_npass; i++) {
    sp = ss->ss_pass[i];
    if (sp->sp_stage == st &&
        (!strcmp(sp->sp_address, address) ||
         (sp->sp_npids == n && !memcmp(sp->sp_pids, pids, n * sizeof(pids[0])))))
      return;
  }
  for (i = 0; i < ss->ss_nvia; i++)
    if (!uuid_cmp(&ss->ss_via[i]->pv_svc, &svc->s_id.in_uuid)) {
      pv = ss->ss_via[i];
      break;
    }
  if (ss->ss_npass >= PLSUB_PASS_MAX || (pv == NULL && ss->ss_nvia >= PLSUB_VIA_MAX)) {
    if (!ss->ss_via_full)
      tvhwarn(LS_DECAP, "%s - live view: more streams to look at through a service than the "
              "%d (of %d services) it takes: not %s %s of service %d", ss->ss_name,
              PLSUB_PASS_MAX, PLSUB_VIA_MAX, st->name, address, service_id16(svc));
    ss->ss_via_full = 1;
    ss->ss_via_more++;
    return;
  }
  if ((sp = calloc(1, sizeof(*sp))) == NULL)
    return;
  if (pv == NULL) {
    if ((pv = calloc(1, sizeof(*pv))) == NULL) {
      free(sp);
      return;
    }
    pv->pv_top = ss;
    pv->pv_sid = service_id16(svc);
    uuid_duplicate(&pv->pv_svc, &svc->s_id.in_uuid);
    TAILQ_INIT(&pv->pv_q);
    streaming_target_init(&pv->pv_st, &ops, pv, 0);
    tvh_mutex_lock(&ss->ss_sq.sq_mutex);
    tvh_mutex_lock(&ss->ss_lock);
    ss->ss_via[ss->ss_nvia++] = pv;
    tvh_mutex_unlock(&ss->ss_lock);
    tvh_mutex_unlock(&ss->ss_sq.sq_mutex);
  }
  sp->sp_via = pv;
  sp->sp_stage = st;
  strlcpy(sp->sp_address, address, sizeof(sp->sp_address));
  memcpy(sp->sp_pids, pids, n * sizeof(pids[0]));
  sp->sp_npids = n;
  /* (the service is subscribed already: it carries these too) */
  if (pv->pv_sub)
    plsub_pass_carry(ss, svc, pv, sp);
  tvh_mutex_lock(&ss->ss_lock);
  sp->sp_index = ss->ss_npass;
  pv->pv_mask |= 1u << sp->sp_index;
  ss->ss_pass[ss->ss_npass++] = sp;
  tvh_mutex_unlock(&ss->ss_lock);
  tvhdebug(LS_DECAP, "%s - live view: %s %s of its service %d is looked at through the "
           "service while it is scrambled", ss->ss_name, st->name, address, pv->pv_sid);
}

/* the streams to look at through a service: what the services of the mux
 * announce (a PMT read since tvheadend started tells), and the sub-muxes
 * tvheadend takes from the mux through a service of it */
static void
plsub_via_find ( plsub_t *ss, mpegts_mux_t *mm )
{
  mpegts_service_t *svc;
  mpegts_mux_t *sub;
  const decap_stage_t *st;
  struct {
    const decap_stage_t *stage;
    char                 address[sizeof(svc->s_announced[0].address)];
  } an[MPEGTS_SERVICE_ANNOUNCED];
  char address[sizeof(an[0].address)];
  int i, n;

  ss->ss_via_more = 0;
  LIST_FOREACH(svc, &mm->mm_services, s_dvb_mux_link) {
    /* (one that is switched off starts for nobody) */
    if (!svc->s_enabled)
      continue;
    tvh_mutex_lock(&svc->s_stream_mutex);
    n = svc->s_announced_count;
    for (i = 0; i < n; i++) {
      an[i].stage = svc->s_announced[i].stage;
      strlcpy(an[i].address, svc->s_announced[i].address, sizeof(an[i].address));
    }
    tvh_mutex_unlock(&svc->s_stream_mutex);
    for (i = 0; i < n; i++)
      plsub_pass_add(ss, svc, an[i].stage, an[i].address);
  }
  MPEGTS_SUBMUX_FOREACH(sub, mm) {
    if ((svc = mpegts_submux_carrier(sub)) == NULL || !svc->s_enabled)
      continue;
    if ((st = mpegts_submux_first_stage(sub, address, sizeof(address))) != NULL)
      plsub_pass_add(ss, svc, st, address);
  }
}

/* the subscription of a via ends: its service carries the PIDs of its
 * passes no more, what it sent is dropped. 1 when there was one */
static int
plsub_via_unsubscribe ( plsub_t *ss, plsub_via_t *pv )
{
  service_t *t = service_find_by_uuid0(&pv->pv_svc);
  plsub_pass_t *sp;
  const int had = pv->pv_sub != NULL;
  int i;

  if (pv->pv_sub) {
    subscription_unsubscribe(pv->pv_sub, UNSUBSCRIBE_FINAL);
    pv->pv_sub = NULL;
  }
  if (pv->pv_prch_used) {
    profile_chain_close(&pv->pv_prch);
    pv->pv_prch_used = 0;
  }
  for (i = 0; i < ss->ss_npass; i++) {
    sp = ss->ss_pass[i];
    if (sp->sp_via != pv || !sp->sp_carried)
      continue;
    if (t)
      mpegts_service_uncarry((mpegts_service_t *)t, sp->sp_pids, sp->sp_npids);
    sp->sp_carried = 0;
  }
  tvh_mutex_lock(&ss->ss_sq.sq_mutex);
  streaming_queue_clear(&pv->pv_q);
  pv->pv_qsize = 0;
  tvh_mutex_unlock(&ss->ss_sq.sq_mutex);
  pv->pv_next = mclk() + sec2mono(PLSUB_REST);
  return had;
}

/* a via is looked through no more - what it is then (state), and why it
 * did not start (code): the thread closes the probes of its passes */
static void
plsub_via_off ( plsub_t *ss, plsub_via_t *pv, int state, int code )
{
  const int had = plsub_via_unsubscribe(ss, pv);

  tvh_mutex_lock(&ss->ss_lock);
  pv->pv_on = 0;
  pv->pv_rest = 0;
  tvh_mutex_unlock(&ss->ss_lock);
  if (had && (pv->pv_state != state || pv->pv_code != code))
    tvhdebug(LS_DECAP, "%s - live view: the look through its service %d ends: %s%s%s",
             ss->ss_name, pv->pv_sid,
             state == PLSUB_VIA_NOKEY ? "nothing descrambled" :
             state == PLSUB_VIA_FAILED ? "the service did not start" : "no more to look at",
             code ? " - " : "", code ? streaming_code2txt(code) : "");
  pv->pv_state = state;
  pv->pv_code = code;
}

/* ... rests: its probes have looked and none of its streams is unpacked.
 * They and their finds stay, the service descrambles for nobody */
static void
plsub_via_rest ( plsub_t *ss, plsub_via_t *pv )
{
  plsub_via_unsubscribe(ss, pv);
  tvh_mutex_lock(&ss->ss_lock);
  pv->pv_on = 0;
  pv->pv_rest = 1;
  tvh_mutex_unlock(&ss->ss_lock);
}

/* ... is looked through: at the weight and through the way of the view */
static void
plsub_via_on ( plsub_t *ss, mpegts_mux_t *mm, plsub_via_t *pv )
{
  service_t *t = service_find_by_uuid0(&pv->pv_svc);
  mpegts_service_t *svc = (mpegts_service_t *)t;
  plsub_pass_t *sp;
  int i, n = 0, error = 0;

  if (t == NULL || !t->s_enabled || svc->s_dvb_mux != mm) {
    plsub_via_off(ss, pv, PLSUB_VIA_FAILED, SM_CODE_SVC_NOT_ENABLED);
    return;
  }
  /* the service carries the PIDs from now on: streams of it, descrambled.
   * If it can carry none of them (plsub_pass_carry()) there is nothing to
   * read through it, and it is tried again after the usual rest */
  for (i = 0; i < ss->ss_npass; i++) {
    sp = ss->ss_pass[i];
    if (sp->sp_via == pv && (sp->sp_carried || plsub_pass_carry(ss, svc, pv, sp)))
      n++;
  }
  if (n == 0) {
    plsub_via_off(ss, pv, PLSUB_VIA_FAILED, 0);
    return;
  }
  tvh_mutex_lock(&ss->ss_lock);
  /* (after a rest the probes of before go on) */
  if (!pv->pv_rest)
    pv->pv_run++;
  pv->pv_rest = 0;
  pv->pv_on = 1;
  pv->pv_nostart = 0;
  pv->pv_clear = 0;
  pv->pv_clear_at = 0;
  tvh_mutex_unlock(&ss->ss_lock);
  pv->pv_since = mclk();
  pv->pv_prch_used = 1;
#if ENABLE_DVBBUFFER
  /* (live, not the content of the ring of a warm mux first) */
  mm->mm_backlog_off++;
#endif
  pv->pv_sub = mpegts_decap_subscribe(&pv->pv_prch, &pv->pv_st, mm, svc, NULL, ss->ss_weight,
                                      ss->ss_flags | mpegts_mux_path_tuned_flags(mm), "pidlive",
                                      ss->ss_name, &error);
#if ENABLE_DVBBUFFER
  mm->mm_backlog_off--;
#endif
  if (pv->pv_sub == NULL) {
    plsub_via_off(ss, pv, PLSUB_VIA_FAILED, error ?: SM_CODE_TUNING_FAILED);
    return;
  }
  if (pv->pv_state == PLSUB_VIA_NONE) {
    pv->pv_state = PLSUB_VIA_WAIT;
    tvhdebug(LS_DECAP, "%s - live view: looking through its service %d", ss->ss_name,
             pv->pv_sid);
  }
}

/* what the vias do now, each time the page asks: a service is subscribed
 * while a stream of its passes is scrambled in the mux. One that gives
 * nothing descrambled for PLSUB_LOOK seconds, or does not start, is let go
 * of, and tried again after a rest; one whose probes have looked rests
 * until they look again, unless a stream found through it is unpacked or
 * asked for */
static void
plsub_via_run ( plsub_t *ss, mpegts_mux_t *mm )
{
  const int64_t now = mclk();
  plsub_via_t *pv;
  const plsub_pass_t *sp;
  const plsub_find_t *sf;
  int64_t scr_at, clear_at;
  uint64_t clear;
  int i, k, nostart, looking, used, rest;

  if (ss->ss_kind != DECAP_TS)
    return;
  if (ss->ss_via_checked == 0 || now - ss->ss_via_checked >= sec2mono(PLSUB_VIA_CHECK)) {
    ss->ss_via_checked = now;
    plsub_via_find(ss, mm);
  }
  for (i = 0; i < ss->ss_nvia; i++) {
    pv = ss->ss_via[i];
    scr_at = 0;
    looking = used = 0;
    tvh_mutex_lock(&ss->ss_lock);
    for (k = 0; k < ss->ss_npass; k++) {
      sp = ss->ss_pass[k];
      if (sp->sp_via != pv)
        continue;
      if (sp->sp_scr_at > scr_at)
        scr_at = sp->sp_scr_at;
      looking |= sp->sp_looking;
    }
    for (k = 0; k < ss->ss_nfinds; k++) {
      sf = ss->ss_finds[k];
      if (sf->sf_pass && sf->sf_pass->sp_via == pv &&
          (sf->sf_open || (sf->sf_asked && now - sf->sf_asked < sec2mono(PLSUB_IDLE))))
        used = 1;
    }
    nostart = pv->pv_nostart;
    clear = pv->pv_clear;
    clear_at = pv->pv_clear_at;
    rest = pv->pv_rest;
    tvh_mutex_unlock(&ss->ss_lock);
    if (pv->pv_sub == NULL) {
      if (scr_at && now - scr_at < sec2mono(PLSUB_VIA_FRESH)) {
        if (now >= pv->pv_next || (rest && used))
          plsub_via_on(ss, mm, pv);
      } else if ((rest || pv->pv_state != PLSUB_VIA_NONE) &&
                 (scr_at == 0 || now - scr_at >= sec2mono(PLSUB_LOOK))) {
        /* (scrambled no more, or gone: nothing to tell of it) */
        plsub_via_off(ss, pv, PLSUB_VIA_NONE, 0);
      }
      continue;
    }
    if (nostart)
      plsub_via_off(ss, pv,
                    nostart == SM_CODE_NO_DESCRAMBLER || nostart == SM_CODE_NO_ACCESS
                      ? PLSUB_VIA_NOKEY : PLSUB_VIA_FAILED, nostart);
    else if (now - scr_at >= sec2mono(PLSUB_LOOK))
      /* (its streams are scrambled no more - the look at the mux as it is
       * finds them -, or the mux gives nothing: no matter of a key) */
      plsub_via_off(ss, pv, PLSUB_VIA_NONE, 0);
    else if (now - (clear ? clear_at : pv->pv_since) >= sec2mono(PLSUB_LOOK))
      plsub_via_off(ss, pv, PLSUB_VIA_NOKEY, 0);
    else if (clear) {
      pv->pv_state = PLSUB_VIA_OPEN;
      pv->pv_code = 0;
      /* (the probes open with the first packet and look PLSUB_LOOK seconds) */
      if (!looking && !used && now - pv->pv_since >= sec2mono(PLSUB_LOOK + 5))
        plsub_via_rest(ss, pv);
    }
  }
}

static void
plsub_flags ( th_subscription_t *s, int flags )
{
  if (s)
    s->ths_flags = (s->ths_flags & ~SUBSCRIPTION_NOMOVE) | (flags & SUBSCRIPTION_NOMOVE);
}

/* The view got or lost the permission to turn a dish: its running subscriptions
 * follow, and later ones start with the new flags */
void
mpegts_pidlive_sub_flags ( mpegts_pidlive_sub_t *ss, int flags )
{
  int i;

  lock_assert(&global_lock);
  ss->ss_flags = flags;
  plsub_flags(ss->ss_sub, flags);
  for (i = 0; i < ss->ss_nvia; i++)
    plsub_flags(ss->ss_via[i]->pv_sub, flags);
}

void
mpegts_pidlive_sub_stop ( mpegts_pidlive_sub_t *ss )
{
  plsub_find_t *sf;
  int i;

  lock_assert(&global_lock);
  if (ss->ss_sub)
    subscription_unsubscribe(ss->ss_sub, UNSUBSCRIBE_FINAL);
  for (i = 0; i < ss->ss_nvia; i++)
    plsub_via_off(ss, ss->ss_via[i], PLSUB_VIA_NONE, 0);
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
  for (i = 0; i < ss->ss_npass; i++)
    plsub_pass_close(ss->ss_pass[i]);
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
  for (i = 0; i < ss->ss_npass; i++)
    free(ss->ss_pass[i]);
  for (i = 0; i < ss->ss_nvia; i++) {
    streaming_queue_clear(&ss->ss_via[i]->pv_q);
    free(ss->ss_via[i]);
  }
  free(ss->ss_pid_mask);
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
  ss->ss_weight = weight;
  ss->ss_flags = flags;
  tvh_mutex_init(&ss->ss_lock, NULL);
  streaming_queue_init_ctrl(&ss->ss_sq, 0, PLSUB_QUEUE_SIZE);
  mpegts_pid_init(&pids);
  mpegts_decap_kind_pids(ss->ss_kind, &pids);
  ss->ss_sub = mpegts_decap_subscribe(&ss->ss_prch, &ss->ss_sq.sq_st, mm, NULL, &pids, weight,
                                      flags | mpegts_mux_path_tuned_flags(mm), "pidlive", ss->ss_name,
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
 * new), and what tvheadend has of it: its sub-mux ("mux", "name": what
 * that is called by itself, "network": the network its NIT named at its
 * last scan) and the services of that ("uuids", "names" by SID). A find
 * that came through the descrambler of a service tells the SID of that
 * ("via"). "through_full": there are more streams to look at so than the
 * view takes. "through": the streams that are looked at
 * so, or were - each with the service ("sid"), its first PID ("pid"),
 * "stage", "title" and "address", what the look does ("state": "wait" for
 * the first descrambled packet, "open" - they come -, "nokey" - none came,
 * it is tried again after a rest - or "failed" - the service did not
 * start; "why": what tvheadend said of it), the finds of it now ("finds")
 * and how often its probe looked and closed ("looks")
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
  static const char *const states[] = { "", "wait", "open", "nokey", "failed" };
  htsmsg_t *through = NULL;
  const plsub_pass_t *sp;
  const plsub_via_t *pv;
  char buf[256], sid[16], ubuf[UUID_HEX_SIZE], *hex, *end;
  long id;
  int i, k, n;

  lock_assert(&global_lock);
  tvh_mutex_lock(&ss->ss_lock);
  for ( ; open && *open; open = *end == ',' ? end + 1 : end) {
    id = strtol(open, &end, 10);
    if (end == open)
      break;
    if (id >= 0 && id < ss->ss_nfinds && ss->ss_finds[id]->sf_stream)
      ss->ss_finds[id]->sf_asked = now;
  }
  tvh_mutex_unlock(&ss->ss_lock);
  /* (the services follow what is asked for) */
  plsub_via_run(ss, mm);
  tvh_mutex_lock(&ss->ss_lock);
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
    if (sf->sf_pass)
      htsmsg_add_u32(e, "via", sf->sf_pass->sp_via->pv_sid);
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
      if (sub->mm_provider_network_name && sub->mm_provider_network_name[0])
        htsmsg_add_str(e, "network", sub->mm_provider_network_name);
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
  for (i = 0; i < ss->ss_npass; i++) {
    sp = ss->ss_pass[i];
    pv = sp->sp_via;
    if (pv->pv_state == PLSUB_VIA_NONE)
      continue;
    for (k = n = 0; k < ss->ss_nfinds; k++)
      n += ss->ss_finds[k]->sf_live && ss->ss_finds[k]->sf_pass == sp;
    e = htsmsg_create_map();
    htsmsg_add_u32(e, "sid", pv->pv_sid);
    htsmsg_add_u32(e, "pid", sp->sp_pids[0]);
    htsmsg_add_str(e, "stage", sp->sp_stage->name);
    htsmsg_add_str(e, "title", sp->sp_stage->title);
    htsmsg_add_str(e, "address", sp->sp_address);
    if (sp->sp_in_use) {
      /* (not carried, whatever the other streams of the service do: for
       * the page this is a look that did not start, with the reason;
       * "in_use" lets it tell the case apart) */
      htsmsg_add_str(e, "state", states[PLSUB_VIA_FAILED]);
      htsmsg_add_str(e, "why", "the service is in use and would have to restart");
      htsmsg_add_bool(e, "in_use", 1);
    } else {
      htsmsg_add_str(e, "state", states[pv->pv_state]);
      if (pv->pv_code && pv->pv_state != PLSUB_VIA_OPEN && pv->pv_state != PLSUB_VIA_WAIT)
        htsmsg_add_str(e, "why", streaming_code2txt(pv->pv_code));
    }
    htsmsg_add_u32(e, "finds", n);
    htsmsg_add_u32(e, "looks", sp->sp_looks);
    if (through == NULL)
      through = htsmsg_create_list();
    htsmsg_add_msg(through, NULL, e);
  }
  tvh_mutex_unlock(&ss->ss_lock);
  htsmsg_add_msg(m, "finds", l);
  if (through)
    htsmsg_add_msg(m, "through", through);
  if (ss->ss_via_more)
    htsmsg_add_bool(m, "through_full", 1);
  return m;
}
