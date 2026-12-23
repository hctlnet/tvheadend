/*
 *  Tvheadend - MPEG-TS: what the PIDs of a mux carry, live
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

#include <ctype.h>

#include "tvheadend.h"
#include "input.h"
#include "subscriptions.h"
#include "streaming.h"
#include "profile.h"
#include "descrambler/descrambler.h"
#include "input/mpegts/mpegts_dvb.h"
#include "input/mpegts/mpegts_pidstats.h"

/*
 * A live view of the PIDs of a mux or sub-mux for the page: a subscription
 * of the whole mux at the weight of a user scan - it takes no tuner from a
 * viewer, and moves a dish as a scan does - and the statistics of its PIDs
 * (fed in mpegts_input_process(), mm_pidstats_live). The page asks every
 * second; a view no page asked for in PIDLIVE_IDLE seconds ends. One per
 * mux: pages that look at the same mux share it. All under global_lock.
 */

#define PIDLIVE_WEIGHT  SUBSCRIPTION_PRIO_SCAN_USER
#define PIDLIVE_FLAGS   SUBSCRIPTION_MINIMAL
#define PIDLIVE_IDLE    10
#define PIDLIVE_MAX     4

/* a section a view keeps, as it came: by its table, its sub-table and its
 * number (pidlive_section_cb) */
typedef struct pidlive_sec {
  TAILQ_ENTRY(pidlive_sec) link;
  uint64_t             key;
  uint32_t             gen;    /* pl_sec_gen when it came or changed */
  uint16_t             len;
  uint8_t              data[];
} pidlive_sec_t;

typedef struct pidlive {
  LIST_ENTRY(pidlive)  pl_link;
  mpegts_mux_t        *pl_mux;
  mpegts_pidstats_t   *pl_ps;
  th_subscription_t   *pl_sub;
  profile_chain_t      pl_prch;
  streaming_target_t   pl_input;
  int64_t              pl_asked;    /* mclk() of the last question */
  int64_t              pl_started;
  /* why the subscription does not run (SMT_NOSTART, SMT_STOP), 0 none;
   * set by the streaming callback */
  int                  pl_code;
  /* the flags of its subscription: with SUBSCRIPTION_NOMOVE until the page
   * tells that a dish may be turned for it */
  int                  pl_flags;
  /* the sections of the tables it keeps for the page (pidlive_tables),
   * their bytes, and one more each time one came or changed; its number
   * among the views (the page tells both with its question: it gets what
   * came since) */
  TAILQ_HEAD(, pidlive_sec) pl_secs;
  size_t               pl_sec_bytes;
  uint32_t             pl_sec_gen;
  uint32_t             pl_id;
#if ENABLE_DECAP
  /* the streams inside the mux (mpegts_pidlive_sub.c), from the first
   * question for them on; why there are none, and when that was tried */
  mpegts_pidlive_sub_t *pl_inside;
  const char          *pl_inside_err;
  int64_t              pl_inside_tried;
#endif
} pidlive_t;

/* the most of them a view keeps (the tables of other networks and
 * transport streams may be big) */
#define PIDLIVE_SEC_BYTES (2 * 1024 * 1024)

/* the tables a view keeps the sections of: the PAT, the CAT, the NIT
 * (actual, other), the SDT (actual 0x42, other 0x46) and the BAT (0x4A),
 * the EIT of what runs now and next on this transport stream (0x4E), the
 * TDT (no CRC) and the TOT */
static const struct {
  const char *name;
  int         table;
  int         mask;
  int         pid;
  int         flags;
  int         weight;
} pidlive_tables[] = {
  { "pidlive-pat", DVB_PAT_BASE, 0xff, DVB_PAT_PID, MT_CRC, MPS_WEIGHT_PAT },
  { "pidlive-cat", DVB_CAT_BASE, 0xff, DVB_CAT_PID, MT_CRC, MPS_WEIGHT_CAT },
  { "pidlive-nit", 0x40,         0xfe, DVB_NIT_PID, MT_CRC, MPS_WEIGHT_NIT },
  { "pidlive-sdt", 0x40,         0xf0, DVB_SDT_PID, MT_CRC, MPS_WEIGHT_SDT },
  { "pidlive-eit", 0x4e,         0xff, DVB_EIT_PID, MT_CRC, MPS_WEIGHT_EIT },
  { "pidlive-tdt", DVB_TDT_BASE, 0xff, DVB_TDT_PID, 0,      MPS_WEIGHT_TDT },
  { "pidlive-tot", DVB_TOT_BASE, 0xff, DVB_TDT_PID, MT_CRC, MPS_WEIGHT_TDT },
};

static LIST_HEAD(, pidlive) pidlive_all;
static mtimer_t pidlive_timer;
static mpegts_listener_t pidlive_listener;
static int pidlive_listening;
static uint32_t pidlive_ids;

/* the PID statistics go from the mux under the lock its input thread feeds
 * them with (a mux that does not run is fed by none) */
static void
pidlive_stats_set ( mpegts_mux_t *mm, mpegts_pidstats_t *ps )
{
  mpegts_input_t *mi = mm->mm_active ? mm->mm_active->mmi_input : NULL;

  if (mi)
    tvh_mutex_lock(&mi->mi_output_lock);
  mm->mm_pidstats_live = ps;
  if (mi)
    tvh_mutex_unlock(&mi->mi_output_lock);
}

static void
pidlive_sec_free ( pidlive_t *pl, pidlive_sec_t *s )
{
  TAILQ_REMOVE(&pl->pl_secs, s, link);
  pl->pl_sec_bytes -= s->len;
  free(s);
}

/* a section of one of the tables of the view (its CRC was right, where it
 * has one): kept as it came - another version of its sub-table drops the
 * sections of the one before, as the page does with what it has. Its key:
 * the table, its extension (the network, bouquet, transport stream or
 * service), what else tells its sub-table (SDT: the original network;
 * EIT: the transport stream and the original network) and its number.
 * Under global_lock, as the questions are */
static int
pidlive_section_cb ( mpegts_table_t *mt, const uint8_t *buf, int len, int tableid )
{
  pidlive_t *pl = mt->mt_opaque;
  pidlive_sec_t *s, *next, *old = NULL;
  uint64_t key = (uint64_t)(tableid & 0xff) << 56;
  int ver = -1;

  if (len < 3 || len > 4096 || buf[0] != tableid)
    return 0;
  switch (tableid) {
  case DVB_TDT_BASE:
  case DVB_TOT_BASE:
    /* (short sections: the last of each) */
    break;
  case 0x42:
  case 0x46:
    if (len < 11)
      return 0;
    key |= (uint64_t)((buf[8] << 8) | buf[9]) << 24;
    break;
  case 0x4e:
    if (len < 14)
      return 0;
    key |= (uint64_t)((buf[8] << 8) | buf[9]) << 24;
    key |= (uint64_t)((buf[10] << 8) | buf[11]) << 8;
    break;
  case DVB_PAT_BASE:
  case DVB_CAT_BASE:
  case 0x40:
  case 0x41:
  case 0x4a:
    break;
  default:
    return 0;
  }
  if (tableid != DVB_TDT_BASE && tableid != DVB_TOT_BASE) {
    /* (a section to apply next: not yet) */
    if (len < 8 || (buf[5] & 1) == 0)
      return 0;
    key |= (uint64_t)((buf[3] << 8) | buf[4]) << 40 | buf[6];
    ver = (buf[5] >> 1) & 0x1f;
  }
  for (s = TAILQ_FIRST(&pl->pl_secs); s; s = next) {
    next = TAILQ_NEXT(s, link);
    if ((s->key ^ key) >> 8)
      continue;
    if (ver >= 0 && ((s->data[5] >> 1) & 0x1f) != ver)
      pidlive_sec_free(pl, s);
    else if (s->key == key)
      old = s;
  }
  if (old && old->len == len && memcmp(old->data, buf, len) == 0)
    return 0;
  if (old)
    pidlive_sec_free(pl, old);
  if (pl->pl_sec_bytes + len > PIDLIVE_SEC_BYTES)
    return 0;
  if ((s = malloc(sizeof(*s) + len)) == NULL)
    return 0;
  s->key = key;
  s->gen = ++pl->pl_sec_gen;
  s->len = len;
  memcpy(s->data, buf, len);
  TAILQ_INSERT_TAIL(&pl->pl_secs, s, link);
  pl->pl_sec_bytes += len;
  return 0;
}

/* the tables of the view: on a mux that runs (stopping it ends its
 * tables) */
static void
pidlive_tables_add ( pidlive_t *pl )
{
  mpegts_mux_t *mm = pl->pl_mux;
  int i;

  if (mm->mm_active == NULL)
    return;
  for (i = 0; i < ARRAY_SIZE(pidlive_tables); i++)
    if (!mpegts_table_find(mm, pidlive_tables[i].name, pl))
      mpegts_table_add(mm, pidlive_tables[i].table, pidlive_tables[i].mask,
                       pidlive_section_cb, pl, pidlive_tables[i].name,
                       LS_TBL_BASE, pidlive_tables[i].flags | MT_FULL,
                       pidlive_tables[i].pid, pidlive_tables[i].weight);
}

static void
pidlive_destroy ( pidlive_t *pl )
{
  mpegts_table_t *mt;
  pidlive_sec_t *s;
  int i;

  LIST_REMOVE(pl, pl_link);
#if ENABLE_DECAP
  if (pl->pl_inside)
    mpegts_pidlive_sub_stop(pl->pl_inside);
#endif
  for (i = 0; i < ARRAY_SIZE(pidlive_tables); i++)
    if ((mt = mpegts_table_find(pl->pl_mux, pidlive_tables[i].name, pl)) != NULL)
      mpegts_table_destroy(mt);
  if (pl->pl_sub)
    subscription_unsubscribe(pl->pl_sub, UNSUBSCRIBE_FINAL);
  if (pl->pl_mux->mm_pidstats_live == pl->pl_ps)
    pidlive_stats_set(pl->pl_mux, NULL);
  mpegts_pidstats_destroy(pl->pl_ps);
  while ((s = TAILQ_FIRST(&pl->pl_secs)) != NULL)
    pidlive_sec_free(pl, s);
  free(pl);
}

static pidlive_t *
pidlive_find ( mpegts_mux_t *mm )
{
  pidlive_t *pl;

  LIST_FOREACH(pl, &pidlive_all, pl_link)
    if (pl->pl_mux == mm)
      break;
  return pl;
}

static void
pidlive_mux_delete ( mpegts_mux_t *mm, void *p )
{
  pidlive_t *pl = pidlive_find(mm);

  if (pl)
    pidlive_destroy(pl);
}

/* the views no page asks for any more end */
static void
pidlive_timer_cb ( void *p )
{
  pidlive_t *pl, *next;

  for (pl = LIST_FIRST(&pidlive_all); pl; pl = next) {
    next = LIST_NEXT(pl, pl_link);
    if (mclk() - pl->pl_asked > sec2mono(PIDLIVE_IDLE)) {
      tvhinfo(LS_MPEGTS, "%s - live view of the PIDs ended", pl->pl_mux->mm_nicename);
      pidlive_destroy(pl);
    }
  }
  if (LIST_FIRST(&pidlive_all))
    mtimer_arm_rel(&pidlive_timer, pidlive_timer_cb, NULL, sec2mono(2));
}

/* the data itself is taken in mpegts_input_process(): only why it does not run */
static void
pidlive_input ( void *opaque, streaming_message_t *sm )
{
  pidlive_t *pl = opaque;

  if (sm->sm_type == SMT_NOSTART || sm->sm_type == SMT_STOP)
    atomic_set(&pl->pl_code, sm->sm_code ?: SM_CODE_UNDEFINED_ERROR);
  else if (sm->sm_type == SMT_START)
    atomic_set(&pl->pl_code, 0);
  streaming_msg_free(sm);
}

static htsmsg_t *
pidlive_input_info ( void *opaque, htsmsg_t *list )
{
  htsmsg_add_str(list, NULL, "live view of the PIDs");
  return list;
}

static streaming_ops_t pidlive_input_ops = {
  .st_cb   = pidlive_input,
  .st_info = pidlive_input_info
};

static pidlive_t *
pidlive_create ( mpegts_mux_t *mm, int move, const char **err )
{
  pidlive_t *pl;
  mpegts_service_t *ms;
  mpegts_apids_t pids;
  int n = 0, error = 0;

  LIST_FOREACH(pl, &pidlive_all, pl_link)
    n++;
  if (n >= PIDLIVE_MAX) {
    *err = "too many live views";
    return NULL;
  }
  if (mm->mm_pidstats_live) {
    *err = "busy";
    return NULL;
  }
  if ((pl = calloc(1, sizeof(*pl))) == NULL ||
      (pl->pl_ps = mpegts_pidstats_create()) == NULL) {
    free(pl);
    *err = "no memory";
    return NULL;
  }
#if ENABLE_MPEGTS_DVB
  /* a transponder tuned for its BBFrames: the driver passes them in a PID */
  if (idnode_is_instance(&mm->mm_id, &dvb_mux_dvbs_class) && ((dvb_mux_t *)mm)->lm_frames)
    mpegts_pidstats_bbframes(pl->pl_ps, DVB_BBFRAMES_PID);
#endif
  pl->pl_mux = mm;
  pl->pl_flags = PIDLIVE_FLAGS | (move ? 0 : SUBSCRIPTION_NOMOVE);
  TAILQ_INIT(&pl->pl_secs);
  pl->pl_id = ++pidlive_ids;
  pl->pl_asked = pl->pl_started = mclk();
  streaming_target_init(&pl->pl_input, &pidlive_input_ops, pl, 0);
  pl->pl_prch.prch_id = mm;
  pl->pl_prch.prch_st = &pl->pl_input;
  LIST_INSERT_HEAD(&pidlive_all, pl, pl_link);
  /* (before the subscription: a mux that starts at once is fed from its
   * first packet) */
  pidlive_stats_set(mm, pl->pl_ps);

  pl->pl_sub = subscription_create_from_mux(&pl->pl_prch, NULL, PIDLIVE_WEIGHT,
                                            "pidlive", pl->pl_flags,
                                            NULL, NULL, NULL, &error);
  if (pl->pl_sub == NULL) {
    *err = streaming_code2txt(error ?: SM_CODE_UNDEFINED_ERROR);
    pidlive_destroy(pl);
    return NULL;
  }
  /* the whole transport stream; no copy of it for the subscription */
  ms = (mpegts_service_t *)pl->pl_sub->ths_service;
  tvh_mutex_lock(&ms->s_stream_mutex);
  streaming_target_set_reject_filter(&pl->pl_sub->ths_input,
                                     SMT_TO_MASK(SMT_MPEGTS) | SMT_TO_MASK(SMT_PACKET));
  tvh_mutex_unlock(&ms->s_stream_mutex);
  mpegts_pid_init(&pids);
  pids.all = 1;
  ms->s_update_pids(ms, &pids);
  mpegts_pid_done(&pids);

  if (!pidlive_listening) {
    pidlive_listener.ml_mux_delete = pidlive_mux_delete;
    mpegts_add_listener(&pidlive_listener);
    pidlive_listening = 1;
  }
  mtimer_arm_rel(&pidlive_timer, pidlive_timer_cb, NULL, sec2mono(2));
  tvhinfo(LS_MPEGTS, "%s - live view of the PIDs started", mm->mm_nicename);
  return pl;
}

/* what a PID of a service of the mux is to it: the service (its name, ""
 * none) and its SID; for a stream tvheadend makes nothing of ("what":
 * what the PMT notes of it, "" nothing) its stream type (type, -1: a
 * component) and the tables its RCS content descriptor names where that
 * holds (rcs: taken, NULL none) */
static void
pidlive_use ( htsmsg_t *pids, int pid, const char *svc, int sid, const char *what,
              int type, htsmsg_t *rcs )
{
  char key[8];
  htsmsg_t *l, *e;

  if (pid <= 0 || pid >= 0x1fff) {
    htsmsg_destroy(rcs);
    return;
  }
  snprintf(key, sizeof(key), "%d", pid);
  if ((l = htsmsg_get_list(pids, key)) == NULL) {
    htsmsg_add_msg(pids, key, htsmsg_create_list());
    l = htsmsg_get_list(pids, key);
  }
  e = htsmsg_create_map();
  htsmsg_add_str(e, "service", svc);
  htsmsg_add_u32(e, "sid", sid);
  htsmsg_add_str(e, "what", what);
  if (type >= 0)
    htsmsg_add_u32(e, "type", type);
  if (rcs)
    htsmsg_add_msg(e, "rcs", rcs);
  htsmsg_add_msg(l, NULL, e);
}

static int
pidlive_hex ( char c )
{
  return c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10;
}

/* a stream of the PMT of a service as the service keeps the list
 * (s_pmt_streams: "pid:type" and its notes, a comma between; ":r" and the
 * table ids behind one with an RCS content descriptor) */
typedef struct pidlive_es {
  uint16_t    pid;
  uint8_t     type;
  uint8_t     nrcs;      /* the tables of its RCS content descriptor ... */
  uint8_t     rcs[8];
  int         has_rcs;   /* ... it has one */
  const char *notes;     /* its notes in the list (":b...", ...) */
} pidlive_es_t;

#define PIDLIVE_ES_MAX 256

/* the streams of the list (at most max); their number */
static int
pidlive_pmt_streams ( const char *list, pidlive_es_t *out, int max )
{
  const char *p, *next, *q;
  char *end;
  unsigned long pid, type;
  int n = 0, h;

  for (p = list; p && *p && n < max; p = next) {
    next = p + strcspn(p, ",");
    pid = strtoul(p, &end, 10);
    if (end == p || *end != ':')
      break;
    p = end + 1;
    type = strtoul(p, &end, 10);
    if (end == p)
      break;
    out[n].pid = pid < 0x1fff ? pid : 0x1fff;
    out[n].type = type;
    out[n].notes = end;
    out[n].nrcs = 0;
    out[n].has_rcs = 0;
    /* (the notes: ":b<hex>", ".<OUI>", ":a<hex>", ":r<hex>", ":h" - a
     * letter that is no hex digit behind each colon) */
    for (q = end; q + 1 < next; q++)
      if (q[0] == ':' && q[1] == 'r') {
        out[n].has_rcs = 1;
        for (q += 2; q + 1 < next && isxdigit((unsigned char)q[0]) &&
                     isxdigit((unsigned char)q[1]); q += 2) {
          h = (pidlive_hex(q[0]) << 4) | pidlive_hex(q[1]);
          if (out[n].nrcs < ARRAY_SIZE(out[n].rcs))
            out[n].rcs[out[n].nrcs++] = h;
        }
        break;
      }
    n++;
    if (*next == ',')
      next++;
  }
  return n;
}

/* whether the list has a stream on the PID */
static int
pidlive_pmt_lists ( const pidlive_es_t *es, int n, int pid )
{
  int i;

  for (i = 0; i < n; i++)
    if (es[i].pid == pid)
      return 1;
  return 0;
}

/* the PIDs of the services of the mux: PID -> [{ service, sid, what,
 * type, rcs }]; *rcs: the PIDs of the signalling of a return channel
 * (DVB-RCS) - those with an RCS content descriptor on a mux with an RCS
 * map (a service of type 0x0E), NULL none; uuids: SID -> the UUID of its
 * service */
static htsmsg_t *
pidlive_services ( mpegts_mux_t *mm, htsmsg_t **rcs, htsmsg_t *uuids )
{
  htsmsg_t *pids = htsmsg_create_map(), *cand = htsmsg_create_list(), *t;
  mpegts_service_t *ms;
  elementary_stream_t *st;
  caid_t *c;
  char svc[160], what[64], note[256], ubuf[UUID_HEX_SIZE];
  const char *end;
  uint8_t seen[0x2000 / 8];
  pidlive_es_t es[PIDLIVE_ES_MAX];
  int n, nes, i, k, sid, rcs_map = 0;

  /* (whether the RCS content descriptors hold: an RCS map on the mux) */
  LIST_FOREACH(ms, &mm->mm_services, s_dvb_mux_link)
    if (ms->s_dvb_servicetype == 0x0e)
      rcs_map = 1;
  LIST_FOREACH(ms, &mm->mm_services, s_dvb_mux_link) {
    snprintf(svc, sizeof(svc), "%s", ms->s_dvb_svcname ?: "");
    sid = service_id16(ms);
    snprintf(what, sizeof(what), "%d", sid);
    htsmsg_set_str(uuids, what, idnode_uuid_as_str(&ms->s_id, ubuf));
    memset(seen, 0, sizeof(seen));
    tvh_mutex_lock(&ms->s_stream_mutex);
    nes = pidlive_pmt_streams(ms->s_pmt_streams, es, PIDLIVE_ES_MAX);
    pidlive_use(pids, ms->s_components.set_pmt_pid, svc, sid, "PMT", -1, NULL);
    TAILQ_FOREACH(st, &ms->s_components.set_all, es_link) {
      /* (the PCR on the PID of a stream the PMT lists: that stream, told
       * below - as the PCR on the PID of a picture is not told either) */
      if (st->es_type == SCT_PCR && pidlive_pmt_lists(es, nes, st->es_pid))
        continue;
      if (st->es_pid > 0 && st->es_pid < 0x1fff)
        seen[st->es_pid >> 3] |= 1 << (st->es_pid & 7);
      if (st->es_type == SCT_CA) {
        n = snprintf(what, sizeof(what), "ECM");
        LIST_FOREACH(c, &st->es_caids, link)
          if (n < (int)sizeof(what))
            n += snprintf(what + n, sizeof(what) - n, " %04X", c->caid);
      } else if (st->es_lang[0]) {
        snprintf(what, sizeof(what), "%s %s",
                 streaming_component_type2txt(st->es_type), st->es_lang);
      } else {
        snprintf(what, sizeof(what), "%s", streaming_component_type2txt(st->es_type));
      }
      pidlive_use(pids, st->es_pid, svc, sid, what, -1, NULL);
    }
    /* a PCR of its own */
    if (ms->s_components.set_pcr_pid) {
      TAILQ_FOREACH(st, &ms->s_components.set_all, es_link)
        if (st->es_pid == ms->s_components.set_pcr_pid)
          break;
      if (st == NULL)
        pidlive_use(pids, ms->s_components.set_pcr_pid, svc, sid, "PCR", -1, NULL);
    }
    /* the streams that are none of its components: those tvheadend makes
     * nothing of - by their stream type and what the PMT notes of them
     * (a software update and whose, another data broadcast id; the tables
     * of the signalling of a return channel) */
    for (i = 0; i < nes; i++) {
      if (es[i].has_rcs && rcs_map && es[i].pid < 0x1fff)
        htsmsg_add_u32(cand, NULL, es[i].pid);
      if (es[i].pid >= 0x1fff || (seen[es[i].pid >> 3] & (1 << (es[i].pid & 7))))
        continue;
      if (!mpegts_service_stream_note(es[i].notes, &end, note, sizeof(note), NULL, NULL))
        note[0] = '\0';
      t = NULL;
      if (es[i].has_rcs && rcs_map) {
        t = htsmsg_create_list();
        for (k = 0; k < es[i].nrcs; k++)
          htsmsg_add_u32(t, NULL, es[i].rcs[k]);
      }
      pidlive_use(pids, es[i].pid, svc, sid, note, es[i].type, t);
    }
    tvh_mutex_unlock(&ms->s_stream_mutex);
  }
  if (!htsmsg_is_empty(cand))
    *rcs = cand;
  else
    htsmsg_destroy(cand);
  return pids;
}

/* What the programmes of the mux carry that tvheadend has a sub-mux of:
 * SID -> the networks the NITs of those sub-muxes named at their last
 * scan, each once - what the tree shows beside such a sub-mux. NULL none */
static htsmsg_t *
pidlive_carried ( mpegts_mux_t *mm )
{
  htsmsg_t *m = NULL, *l;
  htsmsg_field_t *f;
  mpegts_mux_t *sub;
  mpegts_service_t *svc;
  const char *name;
  char sid[8];

  MPEGTS_SUBMUX_FOREACH(sub, mm) {
    name = sub->mm_provider_network_name;
    if (name == NULL || name[0] == '\0' || (svc = mpegts_submux_carrier(sub)) == NULL)
      continue;
    snprintf(sid, sizeof(sid), "%d", service_id16(svc));
    if (m == NULL)
      m = htsmsg_create_map();
    if ((l = htsmsg_get_list(m, sid)) == NULL) {
      htsmsg_add_msg(m, sid, htsmsg_create_list());
      l = htsmsg_get_list(m, sid);
    }
    HTSMSG_FOREACH(f, l)
      if (!strcmp(htsmsg_field_get_str(f) ?: "", name))
        break;
    if (f == NULL)
      htsmsg_add_str(l, NULL, name);
  }
  return m;
}

/* the mux a tuner is tuned to for mm: the top one of a sub-mux */
static mpegts_mux_t *
pidlive_top ( mpegts_mux_t *mm )
{
  while (mpegts_mux_is_submux(mm) && mpegts_submux_parent(mm))
    mm = mpegts_submux_parent(mm);
  return mm;
}

/* The inputs that reach top (it does not run) and take it now for a view:
 * how many, and of them *still those that do without moving a dish. list:
 * an entry each, its name and both answers (MI_IS_ENABLED_*); NULL none */
static int
pidlive_tuners ( mpegts_mux_t *top, int *still, htsmsg_t *list )
{
  mpegts_mux_instance_t *mmi;
  mpegts_input_t *mi;
  htsmsg_t *e;
  char buf[256];
  int can = 0, r1, r2;

  *still = 0;
  /* (as a start does: the instances come with the first one) */
  top->mm_create_instances(top);
  LIST_FOREACH(mmi, &top->mm_instances, mmi_mux_link) {
    mi = mmi->mmi_input;
    r1 = mi->mi_is_enabled(mi, top, PIDLIVE_FLAGS, PIDLIVE_WEIGHT);
    r2 = mi->mi_is_enabled(mi, top, PIDLIVE_FLAGS | SUBSCRIPTION_NOMOVE, PIDLIVE_WEIGHT);
    if (list) {
      mi->mi_display_name(mi, buf, sizeof(buf));
      e = htsmsg_create_map();
      htsmsg_add_str(e, "name", buf);
      htsmsg_add_s32(e, "enabled", r1);
      htsmsg_add_s32(e, "nomove", r2);
      htsmsg_add_msg(list, NULL, e);
    }
    if (r1 != MI_IS_ENABLED_OK)
      continue;
    can++;
    if (r2 == MI_IS_ENABLED_OK)
      (*still)++;
  }
  return can;
}

/*
 * The live view of the PIDs of the mux uuid: started by the first question,
 * kept on by those that follow (stop: ended). It turns no dish by itself
 * (SUBSCRIPTION_NOMOVE: not at its start, not where its tune goes on to
 * another way or tuner) until a question has move - the page asked the
 * user; "dish_held" then tells that it does not run and that a tuner would
 * take the mux by turning one. The statistics since it
 * started (mpegts_pidstats_msg(), all PIDs) - the page takes the rates from
 * one answer to the next - with "services" (the PIDs of the services of
 * the mux), "tuner" (the input it runs on), "running" (data came),
 * "error" (why it does not run), "rcs" (the PIDs of the signalling of a
 * return channel), "uuids" (SID -> the UUID of its service), "carried"
 * (pidlive_carried(): what the sub-muxes carried in its programmes are
 * called) and
 * "sections": the sections of the tables the view keeps (pidlive_tables),
 * in hex, that came or changed since the answer the page has (view, gen:
 * "view" and "gen" of that answer; -1 none - all of them). inside: with
 * the streams inside the mux ("inside", mpegts_pidlive_sub_msg(): open
 * names those the page has open, igen is the "gen" of the "inside" it has;
 * "inside_error": why there are none)
 */
htsmsg_t *
mpegts_pidlive_poll ( const char *uuid, int stop, int move, int64_t view, int64_t gen,
                      int inside, const char *open, int64_t igen )
{
  mpegts_mux_t *mm = mpegts_mux_find(uuid), *top;
  mpegts_input_t *mi;
  pidlive_t *pl;
  htsmsg_t *m;
  const char *err = NULL;
  char buf[256];
  htsmsg_t *rcs = NULL, *l = NULL, *uuids, *carried;
  pidlive_sec_t *s;
  char *hex;
  int code, still;

  if (mm == NULL)
    return NULL;
  pl = pidlive_find(mm);
  if (stop) {
    if (pl) {
      tvhinfo(LS_MPEGTS, "%s - live view of the PIDs stopped", mm->mm_nicename);
      pidlive_destroy(pl);
    }
    return htsmsg_create_map();
  }
  if (pl == NULL && (pl = pidlive_create(mm, move, &err)) == NULL) {
    m = htsmsg_create_map();
    htsmsg_add_str(m, "error", err);
    return m;
  }
  pl->pl_asked = mclk();
  /* a dish may be turned from now on: its subscription, which tries again
   * by itself while it does not run, is free to */
  if (move && (pl->pl_flags & SUBSCRIPTION_NOMOVE)) {
    pl->pl_flags &= ~SUBSCRIPTION_NOMOVE;
    pl->pl_sub->ths_flags &= ~SUBSCRIPTION_NOMOVE;
    tvhinfo(LS_MPEGTS, "%s - live view of the PIDs: a dish may be turned for it", mm->mm_nicename);
  }

  mi = mm->mm_active ? mm->mm_active->mmi_input : NULL;
  if (mi)
    tvh_mutex_lock(&mi->mi_output_lock);
  m = mpegts_pidstats_msg(pl->pl_ps, 0);
  if (mi)
    tvh_mutex_unlock(&mi->mi_output_lock);

  htsmsg_add_s64(m, "age", mono2ms(mclk() - pl->pl_started));
  htsmsg_add_bool(m, "running", htsmsg_get_s64_or_default(m, "packets", 0) > 0);
  if (mi) {
    mi->mi_display_name(mi, buf, sizeof(buf));
    htsmsg_add_str(m, "tuner", buf);
  }
  if ((code = atomic_get(&pl->pl_code)) != 0) {
    htsmsg_add_str(m, "error", streaming_code2txt(code));
    /* (it holds every dish still: whether a tuner would take the mux by
     * turning one) */
    top = pidlive_top(mm);
    if ((pl->pl_flags & SUBSCRIPTION_NOMOVE) && top->mm_active == NULL &&
        pidlive_tuners(top, &still, NULL) > still)
      htsmsg_add_bool(m, "dish_held", 1);
  }
  uuids = htsmsg_create_map();
  htsmsg_add_msg(m, "services", pidlive_services(mm, &rcs, uuids));
  htsmsg_add_msg(m, "uuids", uuids);
  if ((carried = pidlive_carried(mm)) != NULL)
    htsmsg_add_msg(m, "carried", carried);
  if (rcs)
    htsmsg_add_msg(m, "rcs", rcs);
  /* the tables: the sections the page has not got (another view than the
   * one it asked last: all of them) */
  pidlive_tables_add(pl);
  if (view != (int64_t)pl->pl_id)
    gen = -1;
  htsmsg_add_u32(m, "view", pl->pl_id);
  htsmsg_add_u32(m, "gen", pl->pl_sec_gen);
  TAILQ_FOREACH(s, &pl->pl_secs, link) {
    if (gen >= (int64_t)s->gen || (hex = malloc(2 * s->len + 1)) == NULL)
      continue;
    bin2hex(hex, 2 * s->len + 1, s->data, s->len);
    if (l == NULL)
      l = htsmsg_create_list();
    htsmsg_add_str(l, NULL, hex);
    free(hex);
  }
  if (l)
    htsmsg_add_msg(m, "sections", l);
#if ENABLE_DECAP
  if (inside) {
    /* (one that did not start is tried again after a while) */
    if (pl->pl_inside == NULL &&
        (pl->pl_inside_tried == 0 || mclk() - pl->pl_inside_tried > sec2mono(PIDLIVE_IDLE))) {
      pl->pl_inside_tried = mclk();
      pl->pl_inside_err = NULL;
      pl->pl_inside = mpegts_pidlive_sub_start(mm, PIDLIVE_WEIGHT, pl->pl_flags,
                                               &pl->pl_inside_err);
    }
    if (pl->pl_inside)
      htsmsg_add_msg(m, "inside",
                     mpegts_pidlive_sub_msg(pl->pl_inside, mm, open,
                                            view == (int64_t)pl->pl_id ? igen : -1));
    else if (pl->pl_inside_err)
      htsmsg_add_str(m, "inside_error", pl->pl_inside_err);
  }
#endif
  return m;
}

/*
 * Before a live view of the mux uuid: whether it runs already (a tune
 * moves nothing then); "tuners", how many inputs that reach the mux (the
 * top one of a sub-mux) take it now, and of them "still" those that do
 * without moving a dish - "moves_dish": none does, the view can only begin
 * by moving one (the page asks first). That is the tune it would begin
 * with: where that one does not lock a subscription goes on to another way
 * or tuner, which may move a dish then - a view does not, see
 * mpegts_pidlive_poll(). Per input in "inputs": its name and both answers
 * (MI_IS_ENABLED_*)
 */
htsmsg_t *
mpegts_pidlive_check ( const char *uuid )
{
  mpegts_mux_t *mm = mpegts_mux_find(uuid), *top;
  htsmsg_t *m, *l;
  int can = 0, still = 0;

  if (mm == NULL)
    return NULL;
  top = pidlive_top(mm);
  m = htsmsg_create_map();
  htsmsg_add_bool(m, "live", pidlive_find(mm) != NULL);
  htsmsg_add_bool(m, "active", top->mm_active != NULL);
  if (top->mm_active == NULL) {
    l = htsmsg_create_list();
    can = pidlive_tuners(top, &still, l);
    htsmsg_add_msg(m, "inputs", l);
    htsmsg_add_s32(m, "tuners", can);
    htsmsg_add_s32(m, "still", still);
  }
  htsmsg_add_bool(m, "moves_dish", can && !still);
  return m;
}

void
mpegts_pidlive_done ( void )
{
  pidlive_t *pl;

  tvh_mutex_lock(&global_lock);
  while ((pl = LIST_FIRST(&pidlive_all)) != NULL)
    pidlive_destroy(pl);
  mtimer_disarm(&pidlive_timer);
  if (pidlive_listening) {
    mpegts_rem_listener(&pidlive_listener);
    pidlive_listening = 0;
  }
  tvh_mutex_unlock(&global_lock);
}
