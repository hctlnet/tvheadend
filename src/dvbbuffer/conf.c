/*
 *  Tvheadend - instant channel switching, configuration
 *  Copyright (C) 2026 L-S-D
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation, either version 3 of the License, or
 *  (at your option) any later version.
 */

#include "dvbbuffer_private.h"
#include "settings.h"
#include "api.h"

dvbbuffer_conf_t dvbbuffer_conf;

CLASS_DOC(dvbbuffer)

/* default backlog: live clients need the newest keyframe and the audio up to
 * it (3 s - 2 s misses the keyframe of 1.2-1.4 s GOPs behind the audio-video
 * offset of the mux) */
#define DVBBUFFER_BUFFER_SEC_DEFAULT 3

static void dvbbuffer_conf_slots_apply(void);
static void dvbbuffer_conf_ecm_apply(void);

/* without the blanks around it (a copy and paste): PO_TRIM of prop.c is
 * not safe for blanks in front */
static void
dvbbuffer_conf_trim(char *s)
{
  char *p, *e;

  if (s == NULL)
    return;
  for (p = s; *p && *p <= ' '; p++)
    ;
  e = p + strlen(p);
  while (e > p && e[-1] <= ' ')
    e--;
  memmove(s, p, e - p);
  s[e - p] = '\0';
}

static void
dvbbuffer_conf_fixup(void)
{
  if (dvbbuffer_conf.buffer_sec < 2)
    dvbbuffer_conf.buffer_sec = 2;
  if (dvbbuffer_conf.buffer_sec > 30)   /* the ring is sized from it: RAM per warm mux */
    dvbbuffer_conf.buffer_sec = 30;
  if (dvbbuffer_conf.max_bitrate_kbps < 1000)
    dvbbuffer_conf.max_bitrate_kbps = 1000;
  if (dvbbuffer_conf.max_bitrate_kbps > 250000)  /* above any DVB transponder */
    dvbbuffer_conf.max_bitrate_kbps = 250000;
  /* below the weights of viewers and recordings, whatever is configured */
  if (dvbbuffer_conf.warm_weight < 1)
    dvbbuffer_conf.warm_weight = 1;
  if (dvbbuffer_conf.warm_weight >= SUBSCRIPTION_PRIO_MIN)
    dvbbuffer_conf.warm_weight = SUBSCRIPTION_PRIO_MIN - 1;
  if (dvbbuffer_conf.lru_weight < 1)
    dvbbuffer_conf.lru_weight = 1;
  if (dvbbuffer_conf.lru_weight >= SUBSCRIPTION_PRIO_MIN)
    dvbbuffer_conf.lru_weight = SUBSCRIPTION_PRIO_MIN - 1;
  if (dvbbuffer_conf.warm_max > 16)     /* one field per warm mux on the page */
    dvbbuffer_conf.warm_max = 16;
  if (dvbbuffer_conf.lru_max > 16)      /* each holds a tuner (or waits for one) */
    dvbbuffer_conf.lru_max = 16;
  if (dvbbuffer_conf.start_lag_ms > 60000)
    dvbbuffer_conf.start_lag_ms = 60000;
  dvbbuffer_conf_trim(dvbbuffer_conf.camd35_host);
  if (dvbbuffer_conf.camd35_port > 65535) {
    tvherror(LS_DVBBUFFER, "ECM prefetch: camd35 port %u is no port, set to 0 (off)",
             dvbbuffer_conf.camd35_port);
    dvbbuffer_conf.camd35_port = 0;
  }
}

/* how long the first key of a service may take (the round trip to the CA
 * server, a slow card) */
#define DVBBUFFER_KEY_WAIT_SEC 3

/* How long a start from the ring waits for its first key: the key's way
 * and a second for the burst after it. One time for all who wait - the
 * live start filters (start.c, tsstart.c) hold a start that long at most,
 * counted from the first held packet of any stream (a clear one - tables,
 * teletext, AIT - comes at once, the scrambled lead only with the first
 * key); HTSP gives the burst room that long; the descrambler keeps its
 * queue big that long. (The backlog itself takes no time: it comes in one
 * pass. The descrambler waited buffer_sec longer, and a key that came
 * after the filters had given up released backlog and live packets in a
 * burst nothing cut any more) */
int64_t
dvbbuffer_hold_time(void)
{
  return sec2mono(DVBBUFFER_KEY_WAIT_SEC + 1);
}

/* the whole backlog of a clear service at most (bytes): a start without
 * the live start gets it in one go */
size_t
dvbbuffer_backlog_bytes(void)
{
  /* (25 Mbit/s is above any single service) */
  return dvbbuffer_running ? (size_t)dvbbuffer_conf.buffer_sec * (25000000u / 8) : 0;
}

/* the minimum size of a client's queue, so that no part of a start is lost */
size_t
dvbbuffer_queue_bytes(void)
{
  return MAX(dvbbuffer_backlog_bytes(), DVBBUFFER_START_BURST) + (2u << 20);
}

/* the packets the descrambler queues for a service started from the ring
 * until its first key, at most: the backlog a scrambled service gets (not
 * buffer_sec: DVBBUFFER_SCRAMBLED_MAX at most, dvbbuffer_mux_backlog) and
 * the live packets of the time above */
uint32_t
dvbbuffer_backlog_packets(void)
{
  uint32_t secs = MIN(dvbbuffer_conf.buffer_sec, DVBBUFFER_SCRAMBLED_MAX / 1000000);

  /* 25 Mbit/s is above any single service; 1504 bits per packet */
  return dvbbuffer_running ? (secs + DVBBUFFER_KEY_WAIT_SEC + 1) * (25000000u / 1504) : 0;
}

static void
dvbbuffer_conf_class_changed(idnode_t *self)
{
  dvbbuffer_conf_fixup();
  dvbbuffer_mux_conf_changed();
  dvbbuffer_conf_slots_apply();
  dvbbuffer_conf_ecm_apply();
  /* buffer size / bitrate apply to muxes started from now on */
  dvbbuffer_warm_reconcile();
  dvbbuffer_camd35_reconf();
}

/*
 * The muxes kept warm, chosen on this page: one field per warm mux (as
 * many as "Maximum warm muxes", more when more muxes are marked), each a
 * view of the mux property "prebuffer" (Configuration -> DVB Inputs ->
 * Muxes); nothing of it is stored here. The order of the fields is kept
 * while tvh runs, muxes marked elsewhere fill the free fields by name;
 * muxes marked beyond the 16 fields are not shown and keep their flag.
 * IPTV networks have thousands of muxes: their muxes are offered only
 * once marked at the mux. A sub-mux unpacked from its parent is never
 * kept warm (dvbbuffer_mux_own()): neither offered nor shown, also when
 * it is marked (a copy of its parent's flag from an older tvheadend).
 */
#define DVBBUFFER_MUX_SLOTS 16

static char dvbbuffer_conf_slot[DVBBUFFER_MUX_SLOTS][UUID_HEX_SIZE];
/* the fields written with another mux than they show, until
 * dvbbuffer_conf_class_changed(): the mux shown and the new one */
static char dvbbuffer_conf_slot_old[DVBBUFFER_MUX_SLOTS][UUID_HEX_SIZE];
static char dvbbuffer_conf_slot_new[DVBBUFFER_MUX_SLOTS][UUID_HEX_SIZE];
static uint32_t dvbbuffer_conf_slot_changed;    /* one bit per field */

/* offered: never a sub-mux unpacked from its parent, also when it is marked
 * (its transponder is kept warm, dvbbuffer_mux_prebuffer() says no to it;
 * its flag is removed at the mux). Not a mux shown nowhere (the windows of
 * an SDR) - unless marked already, so it can be removed */
static int
dvbbuffer_conf_mux_offered(mpegts_mux_t *mm, const idclass_t *iptv)
{
  if (!dvbbuffer_mux_own(mm))
    return 0;
  if (mm->mm_prebuffer)
    return 1;
  if (mm->mm_hidden)
    return 0;
  return iptv == NULL || !idnode_is_instance(&mm->mm_network->mn_id, iptv);
}

static mpegts_mux_t *
dvbbuffer_conf_slot_mux(const char *uuid)
{
  mpegts_mux_t *mm;

  if (uuid == NULL || uuid[0] == '\0')
    return NULL;
  mm = mpegts_mux_find(uuid);
  return mm && mm->mm_prebuffer && dvbbuffer_mux_own(mm) ? mm : NULL;
}

static int
dvbbuffer_conf_mux_name_cmp(const void *a, const void *b)
{
  return strcasecmp((*(mpegts_mux_t * const *)a)->mm_nicename ?: "",
                    (*(mpegts_mux_t * const *)b)->mm_nicename ?: "");
}

/* the fields as shown: the kept order of the marked muxes, then the
 * other marked muxes by name */
static void
dvbbuffer_conf_slots_view0(char view[DVBBUFFER_MUX_SLOTS][UUID_HEX_SIZE])
{
  mpegts_network_t *mn;
  mpegts_mux_t *mm, *rest[DVBBUFFER_MUX_SLOTS];
  int i, j, n = 0, nrest = 0;

  memset(view, 0, DVBBUFFER_MUX_SLOTS * UUID_HEX_SIZE);
  for (i = 0; i < DVBBUFFER_MUX_SLOTS; i++) {
    if (dvbbuffer_conf_slot_mux(dvbbuffer_conf_slot[i]) == NULL)
      continue;
    for (j = 0; j < i; j++)
      if (!strcmp(dvbbuffer_conf_slot[j], dvbbuffer_conf_slot[i]))
        break;
    if (j == i)
      strcpy(view[i], dvbbuffer_conf_slot[i]);
  }
  LIST_FOREACH(mn, &mpegts_network_all, mn_global_link)
    LIST_FOREACH(mm, &mn->mn_muxes, mm_network_link) {
      char ubuf[UUID_HEX_SIZE];
      if (!mm->mm_prebuffer || !dvbbuffer_mux_own(mm))
        continue;
      idnode_uuid_as_str(&mm->mm_id, ubuf);
      for (i = 0; i < DVBBUFFER_MUX_SLOTS; i++)
        if (!strcmp(view[i], ubuf))
          break;
      if (i == DVBBUFFER_MUX_SLOTS && nrest < DVBBUFFER_MUX_SLOTS)
        rest[nrest++] = mm;
    }
  qsort(rest, nrest, sizeof(rest[0]), dvbbuffer_conf_mux_name_cmp);
  for (i = 0; i < DVBBUFFER_MUX_SLOTS && n < nrest; i++)
    if (view[i][0] == '\0')
      idnode_uuid_as_str(&rest[n++]->mm_id, view[i]);
}

/*
 * The view is kept for a moment (global_lock): a load of the page asks for
 * it some 140 times (get, options and list of the 32 fields), each a walk
 * over all muxes of all networks. A change of a prebuffer flag or of the
 * fields and a mux deleted drop it at once (dvbbuffer_conf_view_changed()),
 * other changes (a mux renamed) show within a second.
 */
static char    dvbbuffer_conf_view[DVBBUFFER_MUX_SLOTS][UUID_HEX_SIZE];
static int     dvbbuffer_conf_view_valid;
static int64_t dvbbuffer_conf_view_at;

void
dvbbuffer_conf_view_changed(void)
{
  dvbbuffer_conf_view_valid = 0;
}

static void
dvbbuffer_conf_slots_view(char view[DVBBUFFER_MUX_SLOTS][UUID_HEX_SIZE])
{
  int64_t now = mclk();

  lock_assert(&global_lock);
  if (!dvbbuffer_conf_view_valid || now - dvbbuffer_conf_view_at >= sec2mono(1)) {
    dvbbuffer_conf_slots_view0(dvbbuffer_conf_view);
    dvbbuffer_conf_view_valid = 1;
    dvbbuffer_conf_view_at = now;
  }
  memcpy(view, dvbbuffer_conf_view, sizeof(dvbbuffer_conf_view));
}

static const void *
dvbbuffer_conf_slot_get(int slot)
{
  static char view[DVBBUFFER_MUX_SLOTS][UUID_HEX_SIZE];
  static const char *ret;

  dvbbuffer_conf_slots_view(view);
  ret = view[slot];
  return &ret;
}

/* a field with the mux it shows changes nothing (the classic form sends all
 * fields, a client may send unchanged ones); a field with another mux
 * changes the flags of these two muxes only, all other muxes keep theirs */
static int
dvbbuffer_conf_slot_set(int slot, const void *v)
{
  char view[DVBBUFFER_MUX_SLOTS][UUID_HEX_SIZE];
  const char *uuid = v ?: "";

  dvbbuffer_conf_slots_view(view);
  if (!strcmp(view[slot], uuid))
    return 0;
  strlcpy(dvbbuffer_conf_slot_old[slot], view[slot], UUID_HEX_SIZE);
  strlcpy(dvbbuffer_conf_slot_new[slot], uuid, UUID_HEX_SIZE);
  dvbbuffer_conf_slot_changed |= 1u << slot;
  return 1;
}

/* as many fields as warm muxes, and all fields up to the last one with a
 * mux: a mux in a field behind them (warm_max lowered) can still be removed */
static uint32_t
dvbbuffer_conf_slot_opts(int slot, uint32_t opts)
{
  char view[DVBBUFFER_MUX_SLOTS][UUID_HEX_SIZE];
  int i, n = dvbbuffer_conf.warm_max;

  dvbbuffer_conf_slots_view(view);
  for (i = n; i < DVBBUFFER_MUX_SLOTS; i++)
    if (view[i][0])
      n = i + 1;
  return slot < n ? opts : opts | PO_HIDDEN | PO_NOUI;
}

/* the mux property "prebuffer" of the mux uuid ("" = none) */
static void
dvbbuffer_conf_slot_mark(const char *uuid, int on)
{
  mpegts_mux_t *mm;

  if (uuid[0] == '\0' || (mm = mpegts_mux_find(uuid)) == NULL || !mm->mm_prebuffer == !on)
    return;
  mm->mm_prebuffer = on;
  idnode_changed(&mm->mm_id);
  dvbbuffer_mux_prebuffer_notify(mm, NULL);
}

/* the changed fields to their muxes (from dvbbuffer_conf_class_changed): the
 * mux a field showed loses its flag unless another changed field chose it,
 * the new one gets it; the fields keep their order */
static void
dvbbuffer_conf_slots_apply(void)
{
  char view[DVBBUFFER_MUX_SLOTS][UUID_HEX_SIZE];
  uint32_t changed = dvbbuffer_conf_slot_changed;
  int i, j;

  if (!changed)
    return;
  dvbbuffer_conf_slot_changed = 0;
  dvbbuffer_conf_slots_view(view);
  for (i = 0; i < DVBBUFFER_MUX_SLOTS; i++) {
    if (!(changed & (1u << i)))
      continue;
    strcpy(view[i], dvbbuffer_conf_slot_new[i]);
    for (j = 0; j < DVBBUFFER_MUX_SLOTS; j++)
      if ((changed & (1u << j)) &&
          !strcmp(dvbbuffer_conf_slot_new[j], dvbbuffer_conf_slot_old[i]))
        break;
    if (j == DVBBUFFER_MUX_SLOTS)
      dvbbuffer_conf_slot_mark(dvbbuffer_conf_slot_old[i], 0);
  }
  for (i = 0; i < DVBBUFFER_MUX_SLOTS; i++)
    if (changed & (1u << i))
      dvbbuffer_conf_slot_mark(dvbbuffer_conf_slot_new[i], 1);
  memcpy(dvbbuffer_conf_slot, view, sizeof(dvbbuffer_conf_slot));
  dvbbuffer_conf_view_changed();
}

#define DVBBUFFER_SLOT_FUNCS(i) \
  static const void *dvbbuffer_conf_slot_get_##i(void *o) \
    { return dvbbuffer_conf_slot_get(i); } \
  static int dvbbuffer_conf_slot_set_##i(void *o, const void *v) \
    { return dvbbuffer_conf_slot_set(i, v); } \
  static uint32_t dvbbuffer_conf_slot_opts_##i(void *o, uint32_t opts) \
    { return dvbbuffer_conf_slot_opts(i, opts); }
DVBBUFFER_SLOT_FUNCS(0)  DVBBUFFER_SLOT_FUNCS(1)  DVBBUFFER_SLOT_FUNCS(2)
DVBBUFFER_SLOT_FUNCS(3)  DVBBUFFER_SLOT_FUNCS(4)  DVBBUFFER_SLOT_FUNCS(5)
DVBBUFFER_SLOT_FUNCS(6)  DVBBUFFER_SLOT_FUNCS(7)  DVBBUFFER_SLOT_FUNCS(8)
DVBBUFFER_SLOT_FUNCS(9)  DVBBUFFER_SLOT_FUNCS(10) DVBBUFFER_SLOT_FUNCS(11)
DVBBUFFER_SLOT_FUNCS(12) DVBBUFFER_SLOT_FUNCS(13) DVBBUFFER_SLOT_FUNCS(14)
DVBBUFFER_SLOT_FUNCS(15)

/*
 * ECM prefetch per warm mux: one field below each warm mux, a choice of
 * the CA PIDs of its services; the same as "ECM prefetch PIDs" at the mux
 * (nothing stored here). The options are those of the mux shown when the
 * page was loaded: after choosing another mux, save and reload.
 */
static char dvbbuffer_conf_ecm_view[DVBBUFFER_MUX_SLOTS][UUID_HEX_SIZE];
static htsmsg_t *dvbbuffer_conf_ecm_new[DVBBUFFER_MUX_SLOTS];
static int  dvbbuffer_conf_ecm_dirty;

static mpegts_mux_t *
dvbbuffer_conf_ecm_mux(int slot)
{
  char view[DVBBUFFER_MUX_SLOTS][UUID_HEX_SIZE];

  dvbbuffer_conf_slots_view(view);
  return dvbbuffer_conf_slot_mux(view[slot]);
}

/* the PIDs of the mux property (those used) as a list of decimal strings */
static htsmsg_t *
dvbbuffer_conf_ecm_pids(const char *str)
{
  htsmsg_t *l = htsmsg_create_list();
  uint16_t pids[DVBBUFFER_PREFETCH_MAX];
  char buf[8];
  int i, n, more;

  n = dvbbuffer_ecm_pids_parse(str, pids, DVBBUFFER_PREFETCH_MAX, &more);
  for (i = 0; i < n; i++) {
    snprintf(buf, sizeof(buf), "%d", pids[i]);
    htsmsg_add_str(l, NULL, buf);
  }
  return l;
}

/* add a PID to the list pids (n of them) once, up to DVBBUFFER_PREFETCH_MAX;
 * 0 = no room for it */
static int
dvbbuffer_conf_ecm_add(uint16_t *pids, int *n, int pid)
{
  int i;

  for (i = 0; i < *n; i++)
    if (pids[i] == pid)
      return 1;
  if (*n >= DVBBUFFER_PREFETCH_MAX)
    return 0;
  pids[(*n)++] = pid;
  return 1;
}

/* "a,b,c" of the PIDs (decimal), NULL = none */
static char *
dvbbuffer_conf_ecm_str(const uint16_t *pids, int n)
{
  char buf[DVBBUFFER_PREFETCH_MAX * 6 + 1];
  size_t len = 0;
  int i;

  buf[0] = '\0';
  for (i = 0; i < n; i++)
    tvh_strlcatf(buf, sizeof(buf), len, "%s%d", i ? "," : "", pids[i]);
  return n ? strdup(buf) : NULL;
}

static const void *
dvbbuffer_conf_ecm_get(int slot)
{
  mpegts_mux_t *mm = dvbbuffer_conf_ecm_mux(slot);

  return dvbbuffer_conf_ecm_pids(mm ? mm->mm_ecm_prefetch : NULL);
}

static int
dvbbuffer_conf_ecm_set(int slot, const void *v)
{
  if (!dvbbuffer_conf_ecm_dirty) {
    dvbbuffer_conf_slots_view(dvbbuffer_conf_ecm_view);
    dvbbuffer_conf_ecm_dirty = 1;
  }
  htsmsg_destroy(dvbbuffer_conf_ecm_new[slot]);
  dvbbuffer_conf_ecm_new[slot] = v ? htsmsg_copy((htsmsg_t *)v) : htsmsg_create_list();
  return 1;
}

/* the CA PIDs of the services of the mux in this field, one entry per PID:
 * "CAID 0D98, PID 2501: ORF2W HD, ORF2N HD, ...", sorted by CAID and PID
 * (regional services usually share one ECM PID) */
#define DVBBUFFER_ECM_ENUM_MAX 64

typedef struct {
  uint16_t pid;
  uint16_t caid;     /* the first one, for the order */
  char     caids[48];
  char     names[200];
} dvbbuffer_conf_ecm_entry_t;

static int
dvbbuffer_conf_ecm_entry_cmp(const void *a, const void *b)
{
  const dvbbuffer_conf_ecm_entry_t *x = a, *y = b;

  if (x->caid != y->caid)
    return x->caid < y->caid ? -1 : 1;
  return (int)x->pid - (int)y->pid;
}

/* "a, b, c", ending with "..." when the next one does not fit */
static void
dvbbuffer_conf_ecm_append(char *buf, size_t size, const char *sep, const char *str)
{
  size_t len = strlen(buf), need = (len ? strlen(sep) : 0) + strlen(str);

  if (len >= 3 && !strcmp(buf + len - 3, "..."))
    return;
  if (len + need + 4 < size)
    snprintf(buf + len, size - len, "%s%s", len ? sep : "", str);
  else if (len + 5 < size)
    strcpy(buf + len, len ? ", ..." : "...");
}

static htsmsg_t *
dvbbuffer_conf_ecm_enum(int slot)
{
  mpegts_mux_t *mm = dvbbuffer_conf_ecm_mux(slot);
  mpegts_service_t *s;
  elementary_stream_t *st;
  caid_t *c;
  dvbbuffer_conf_ecm_entry_t *e = NULL;
  htsmsg_t *l = htsmsg_create_list();
  int i, n = 0;
  char key[8], val[300], buf[8];

  if (mm == NULL)
    return l;
  e = calloc(DVBBUFFER_ECM_ENUM_MAX, sizeof(*e));
  if (e == NULL)
    return l;
  LIST_FOREACH(s, &mm->mm_services, s_dvb_mux_link) {
    tvh_mutex_lock(&s->s_stream_mutex);
    TAILQ_FOREACH(st, &s->s_components.set_all, es_link) {
      if (st->es_type != SCT_CA)
        continue;
      for (i = 0; i < n; i++)
        if (e[i].pid == st->es_pid)
          break;
      if (i == n) {
        if (n == DVBBUFFER_ECM_ENUM_MAX)
          continue;
        n++;
        e[i].pid = st->es_pid;
        e[i].caid = 0xffff;
        LIST_FOREACH(c, &st->es_caids, link) {
          if (e[i].caid == 0xffff)
            e[i].caid = c->caid;
          snprintf(buf, sizeof(buf), "%04X", c->caid);
          dvbbuffer_conf_ecm_append(e[i].caids, sizeof(e[i].caids), "/", buf);
        }
      }
      if (s->s_dvb_svcname)
        dvbbuffer_conf_ecm_append(e[i].names, sizeof(e[i].names), ", ", s->s_dvb_svcname);
    }
    tvh_mutex_unlock(&s->s_stream_mutex);
  }
  qsort(e, n, sizeof(*e), dvbbuffer_conf_ecm_entry_cmp);
  for (i = 0; i < n; i++) {
    snprintf(key, sizeof(key), "%d", e[i].pid);
    snprintf(val, sizeof(val), "CAID %s, PID %d: %s",
             e[i].caids[0] ? e[i].caids : "?", e[i].pid, e[i].names[0] ? e[i].names : "?");
    htsmsg_add_msg(l, NULL, htsmsg_create_key_val(key, val));
  }
  free(e);
  return l;
}

static uint32_t
dvbbuffer_conf_ecm_opts(int slot, uint32_t opts)
{
  opts = dvbbuffer_conf_slot_opts(slot, opts);
  return dvbbuffer_conf_ecm_mux(slot) ? opts : opts | PO_HIDDEN | PO_NOUI;
}

/* the changed fields to the muxes, only where the field's mux is still
 * the one shown (from dvbbuffer_conf_class_changed) */
static void
dvbbuffer_conf_ecm_apply(void)
{
  char view[DVBBUFFER_MUX_SLOTS][UUID_HEX_SIZE];
  mpegts_mux_t *mm;
  htsmsg_field_t *f;
  char *str;
  int i;

  if (!dvbbuffer_conf_ecm_dirty)
    return;
  dvbbuffer_conf_ecm_dirty = 0;
  dvbbuffer_conf_slots_view(view);
  for (i = 0; i < DVBBUFFER_MUX_SLOTS; i++) {
    htsmsg_t *l = dvbbuffer_conf_ecm_new[i];
    dvbbuffer_conf_ecm_new[i] = NULL;
    if (l == NULL)
      continue;
    mm = dvbbuffer_conf_slot_mux(view[i]);
    if (mm && !strcmp(view[i], dvbbuffer_conf_ecm_view[i])) {
      /* the field offers the ECM PIDs of the services the mux has now: a
       * PID set before that it does not offer stays; each PID once, up to
       * the number the prefetch takes */
      htsmsg_t *offered = dvbbuffer_conf_ecm_enum(i), *e;
      htsmsg_field_t *f2;
      uint16_t pids[DVBBUFFER_PREFETCH_MAX], old[DVBBUFFER_PREFETCH_MAX], p;
      int n = 0, nold, k, more, room = 1;
      char *cur;

      HTSMSG_FOREACH(f, l) {
        const char *pid = htsmsg_field_get_str(f);
        if (dvbbuffer_ecm_pids_parse(pid, &p, 1, &more) == 1)
          room &= dvbbuffer_conf_ecm_add(pids, &n, p);
      }
      nold = dvbbuffer_ecm_pids_parse(mm->mm_ecm_prefetch, old, DVBBUFFER_PREFETCH_MAX, &more);
      for (k = 0; k < nold; k++) {
        int known = 0;
        HTSMSG_FOREACH(f2, offered)
          if ((e = htsmsg_field_get_map(f2)) != NULL &&
              atoi(htsmsg_get_str(e, "key") ?: "") == old[k])
            known = 1;
        if (!known)
          room &= dvbbuffer_conf_ecm_add(pids, &n, old[k]);
      }
      htsmsg_destroy(offered);
      if (!room)
        tvhwarn(LS_DVBBUFFER, "%s: ECM prefetch: more than %d PIDs chosen, the first %d "
                "are kept", mm->mm_nicename, DVBBUFFER_PREFETCH_MAX, DVBBUFFER_PREFETCH_MAX);
      str = dvbbuffer_conf_ecm_str(pids, n);
      /* the property as the prefetch reads it: written when that differs
       * (a list written by hand stays as it is while it means the same) */
      cur = dvbbuffer_conf_ecm_str(old, nold);
      if (more || strcmp(str ?: "", cur ?: "")) {
        free(mm->mm_ecm_prefetch);
        mm->mm_ecm_prefetch = str;
        str = NULL;
        idnode_changed(&mm->mm_id);
        dvbbuffer_mux_prefetch_notify(mm, NULL);
      }
      free(cur);
      free(str);
    }
    htsmsg_destroy(l);
  }
}

#define DVBBUFFER_ECM_FUNCS(i) \
  static const void *dvbbuffer_conf_ecm_get_##i(void *o) \
    { return dvbbuffer_conf_ecm_get(i); } \
  static int dvbbuffer_conf_ecm_set_##i(void *o, const void *v) \
    { return dvbbuffer_conf_ecm_set(i, v); } \
  static uint32_t dvbbuffer_conf_ecm_opts_##i(void *o, uint32_t opts) \
    { return dvbbuffer_conf_ecm_opts(i, opts); } \
  static htsmsg_t *dvbbuffer_conf_ecm_enum_##i(void *o, const char *lang) \
    { return dvbbuffer_conf_ecm_enum(i); }
DVBBUFFER_ECM_FUNCS(0)  DVBBUFFER_ECM_FUNCS(1)  DVBBUFFER_ECM_FUNCS(2)
DVBBUFFER_ECM_FUNCS(3)  DVBBUFFER_ECM_FUNCS(4)  DVBBUFFER_ECM_FUNCS(5)
DVBBUFFER_ECM_FUNCS(6)  DVBBUFFER_ECM_FUNCS(7)  DVBBUFFER_ECM_FUNCS(8)
DVBBUFFER_ECM_FUNCS(9)  DVBBUFFER_ECM_FUNCS(10) DVBBUFFER_ECM_FUNCS(11)
DVBBUFFER_ECM_FUNCS(12) DVBBUFFER_ECM_FUNCS(13) DVBBUFFER_ECM_FUNCS(14)
DVBBUFFER_ECM_FUNCS(15)

static htsmsg_t *
dvbbuffer_conf_class_muxes_enum(void *o, const char *lang)
{
  htsmsg_t *m = htsmsg_create_map();

  htsmsg_add_str(m, "type", "api");
  htsmsg_add_str(m, "uri",  "dvbbuffer/mux/list");
  htsmsg_add_str(m, "event", "mpegts_mux");
  return m;
}

typedef struct {
  char key[UUID_HEX_SIZE];
  char val[256];
} dvbbuffer_conf_mux_entry_t;

static int
dvbbuffer_conf_mux_entry_cmp(const void *a, const void *b)
{
  return strcasecmp(((const dvbbuffer_conf_mux_entry_t *)a)->val,
                    ((const dvbbuffer_conf_mux_entry_t *)b)->val);
}

/* the muxes to choose from, "network: mux" sorted by name */
static int
dvbbuffer_conf_api_mux_list
  ( access_t *perm, void *opaque, const char *op, htsmsg_t *args, htsmsg_t **resp )
{
  const idclass_t *iptv = idclass_find("iptv_network");
  mpegts_network_t *mn;
  mpegts_mux_t *mm;
  dvbbuffer_conf_mux_entry_t *e = NULL;
  htsmsg_t *l;
  size_t n = 0, size = 0, i, len;
  char nbuf[128];

  tvh_mutex_lock(&global_lock);
  LIST_FOREACH(mn, &mpegts_network_all, mn_global_link) {
    nbuf[0] = '\0';
    if (mn->mn_display_name)
      mn->mn_display_name(mn, nbuf, sizeof(nbuf));
    LIST_FOREACH(mm, &mn->mn_muxes, mm_network_link) {
      if (!dvbbuffer_conf_mux_offered(mm, iptv))
        continue;
      if (n == size) {
        void *e2;
        size = size ? size * 2 : 256;
        if ((e2 = realloc(e, size * sizeof(*e))) == NULL) {
          tvh_mutex_unlock(&global_lock);
          free(e);
          return ENOMEM;
        }
        e = e2;
      }
      idnode_uuid_as_str(&mm->mm_id, e[n].key);
      len = snprintf(e[n].val, sizeof(e[n].val), "%s: ", nbuf);
      if (len < sizeof(e[n].val) && mm->mm_display_name)
        mm->mm_display_name(mm, e[n].val + len, sizeof(e[n].val) - len);
      n++;
    }
  }
  tvh_mutex_unlock(&global_lock);

  if (n)
    qsort(e, n, sizeof(*e), dvbbuffer_conf_mux_entry_cmp);
  l = htsmsg_create_list();
  for (i = 0; i < n; i++)
    htsmsg_add_msg(l, NULL, htsmsg_create_key_val(e[i].key, e[i].val));
  free(e);
  *resp = htsmsg_create_map();
  htsmsg_add_msg(*resp, "entries", l);
  return 0;
}

static htsmsg_t *
dvbbuffer_conf_class_save(idnode_t *self, char *filename, size_t fsize)
{
  htsmsg_t *m = htsmsg_create_map();
  idnode_save(&dvbbuffer_conf.idnode, m);
  if (filename)
    snprintf(filename, fsize, "dvbbuffer/config");
  return m;
}

/* the 16 warm mux fields and the 16 ECM fields: one description each */
static const char dvbbuffer_conf_slot_desc[] =
  N_("A mux kept warm, the same as \"Prebuffer (instant zapping)\" at the "
     "mux (Configuration -> DVB Inputs -> Muxes). There is one field per "
     "warm mux (\"Maximum warm muxes\", save and reload for more). Muxes "
     "of IPTV networks are listed only when marked there.");
static const char dvbbuffer_conf_ecm_desc[] =
  N_("The CA PIDs of that warm mux whose ECMs are sent to the camd35 "
     "server, the same as \"ECM prefetch PIDs\" at the mux. After choosing "
     "another warm mux, save and reload for its PIDs.");

#define DVBBUFFER_SLOT_PROP(i, pid, pname) { \
      .type     = PT_STR, \
      .id       = pid, \
      .name     = pname, \
      .desc     = dvbbuffer_conf_slot_desc, \
      .get      = dvbbuffer_conf_slot_get_##i, \
      .set      = dvbbuffer_conf_slot_set_##i, \
      .get_opts = dvbbuffer_conf_slot_opts_##i, \
      .list     = dvbbuffer_conf_class_muxes_enum, \
      .opts     = PO_NOSAVE, \
      .group    = 1, \
    }
#define DVBBUFFER_ECM_PROP(i, pid, pname) { \
      .type     = PT_STR, \
      .islist   = 1, \
      .id       = pid, \
      .name     = pname, \
      .desc     = dvbbuffer_conf_ecm_desc, \
      .get      = dvbbuffer_conf_ecm_get_##i, \
      .set      = dvbbuffer_conf_ecm_set_##i, \
      .get_opts = dvbbuffer_conf_ecm_opts_##i, \
      .list     = dvbbuffer_conf_ecm_enum_##i, \
      .opts     = PO_NOSAVE | PO_ADVANCED, \
      .group    = 4, \
    }

const idclass_t dvbbuffer_conf_class = {
  .ic_snode      = &dvbbuffer_conf.idnode,
  .ic_class      = "dvbbuffer",
  .ic_caption    = N_("Instant zapping"),
  .ic_event      = "dvbbuffer",
  .ic_doc        = tvh_doc_dvbbuffer_class,
  .ic_perm_def   = ACCESS_ADMIN,
  .ic_changed    = dvbbuffer_conf_class_changed,
  .ic_save       = dvbbuffer_conf_class_save,
  .ic_groups     = (const property_group_t[]) {
    { .name = N_("General"),                 .number = 1 },
    { .name = N_("Recently used muxes"),     .number = 2 },
    { .name = N_("Live start"),              .number = 3 },
    { .name = N_("ECM prefetch (camd35)"),   .number = 4 },
    {}
  },
  .ic_properties = (const property_t[]){
    {
      .type   = PT_BOOL,
      .id     = "enabled",
      .name   = N_("Enabled"),
      .desc   = N_("Keep the muxes marked \"Prebuffer\" tuned, each with a "
                   "ring buffer of its whole transport stream - while a "
                   "client streams (HTSP, HTTP, SAT>IP; a recording alone "
                   "does not count) and 30 s after the last one stopped. "
                   "Without a client no tuner is held."),
      .off    = offsetof(dvbbuffer_conf_t, enabled),
      .group  = 1,
    },
    {
      .type   = PT_U32,
      .id     = "buffer_sec",
      .name   = N_("Buffer (seconds)"),
      .desc   = N_("History of the whole transport stream kept in RAM per "
                   "warm mux; a service started on it gets this much "
                   "backlog. A scrambled service gets 6 s at most: its "
                   "backlog must not hold two key changes (key periods of "
                   "7 s and more, e.g. HD+ and Sky); for pay TV with a "
                   "shorter key period keep it below that. Live clients "
                   "need about 3 s (newest keyframe with its audio). "
                   "The ring is sized when its mux starts: a higher value "
                   "applies to muxes started afterwards, a lower one "
                   "shortens the backlog at once."),
      .off    = offsetof(dvbbuffer_conf_t, buffer_sec),
      .group  = 1,
    },
    {
      .type   = PT_U32,
      .id     = "max_bitrate_kbps",
      .name   = N_("Maximum mux bitrate (kbit/s)"),
      .desc   = N_("The ring buffer is sized for the bitrate of the mux "
                   "computed from its tuning parameters, at most this "
                   "much; for this bitrate if they are unknown."),
      .off    = offsetof(dvbbuffer_conf_t, max_bitrate_kbps),
      .opts   = PO_ADVANCED,
      .group  = 1,
    },
    {
      .type   = PT_U32,
      .id     = "warm_weight",
      .name   = N_("Warm mux weight"),
      .desc   = N_("Subscription weight of the warm muxes (1 to 9): what "
                   "has a higher weight takes their tuners. Up to 3 the OTA "
                   "EPG grabber (4) may take them, up to 4 initial scans "
                   "(5), up to 5 user scans (6), up to 6 the service mapper "
                   "(7). Viewers and recordings always win."),
      .off    = offsetof(dvbbuffer_conf_t, warm_weight),
      .opts   = PO_ADVANCED,
      .group  = 1,
    },
    {
      .type   = PT_U32,
      .id     = "warm_max",
      .name   = N_("Maximum warm muxes"),
      .desc   = N_("At most this many muxes are kept warm (up to 16)."),
      .off    = offsetof(dvbbuffer_conf_t, warm_max),
      .group  = 1,
    },
    DVBBUFFER_SLOT_PROP(0, "prebuffer_mux_1", N_("Warm mux 1")),
    DVBBUFFER_SLOT_PROP(1, "prebuffer_mux_2", N_("Warm mux 2")),
    DVBBUFFER_SLOT_PROP(2, "prebuffer_mux_3", N_("Warm mux 3")),
    DVBBUFFER_SLOT_PROP(3, "prebuffer_mux_4", N_("Warm mux 4")),
    DVBBUFFER_SLOT_PROP(4, "prebuffer_mux_5", N_("Warm mux 5")),
    DVBBUFFER_SLOT_PROP(5, "prebuffer_mux_6", N_("Warm mux 6")),
    DVBBUFFER_SLOT_PROP(6, "prebuffer_mux_7", N_("Warm mux 7")),
    DVBBUFFER_SLOT_PROP(7, "prebuffer_mux_8", N_("Warm mux 8")),
    DVBBUFFER_SLOT_PROP(8, "prebuffer_mux_9", N_("Warm mux 9")),
    DVBBUFFER_SLOT_PROP(9, "prebuffer_mux_10", N_("Warm mux 10")),
    DVBBUFFER_SLOT_PROP(10, "prebuffer_mux_11", N_("Warm mux 11")),
    DVBBUFFER_SLOT_PROP(11, "prebuffer_mux_12", N_("Warm mux 12")),
    DVBBUFFER_SLOT_PROP(12, "prebuffer_mux_13", N_("Warm mux 13")),
    DVBBUFFER_SLOT_PROP(13, "prebuffer_mux_14", N_("Warm mux 14")),
    DVBBUFFER_SLOT_PROP(14, "prebuffer_mux_15", N_("Warm mux 15")),
    DVBBUFFER_SLOT_PROP(15, "prebuffer_mux_16", N_("Warm mux 16")),
    {
      .type   = PT_U32,
      .id     = "lru_max",
      .name   = N_("Recently used muxes kept warm"),
      .desc   = N_("Besides the prebuffer muxes, this many of the muxes "
                   "last watched stay tuned with a ring buffer (it starts "
                   "while watching), so zapping back starts from the "
                   "buffer. A scan asked for by a user and the first scan "
                   "of a mux count like watching it: the transponder stays "
                   "tuned for what follows (of a scan of many muxes, the "
                   "last one). Like the prebuffer muxes they are kept warm "
                   "only while a client streams; the muxes last watched "
                   "stay known for the next one. A mux behind a rotor "
                   "stays warm only while the dish stands at its position: "
                   "keeping a mux warm never moves a dish. 0 disables it, "
                   "at most 16."),
      .off    = offsetof(dvbbuffer_conf_t, lru_max),
      .group  = 2,
    },
    {
      .type   = PT_U32,
      .id     = "lru_weight",
      .name   = N_("Recently used mux weight"),
      .desc   = N_("Subscription weight of the recently used muxes, "
                   "normally below the warm mux weight: they give their "
                   "tuners away first."),
      .off    = offsetof(dvbbuffer_conf_t, lru_weight),
      .opts   = PO_ADVANCED,
      .group  = 2,
    },
    {
      .type   = PT_U32,
      .id     = "start_lag_ms",
      .name   = N_("Live start behind live (ms)"),
      .desc   = N_("After zapping, live clients (profiles with \"Instant "
                   "zapping: start live\") get the stream from the newest "
                   "keyframe at least this far behind live instead of the "
                   "whole backlog. 0 = the newest keyframe; more gives the "
                   "player that much buffer at once."),
      .off    = offsetof(dvbbuffer_conf_t, start_lag_ms),
      .group  = 3,
    },
    {
      .type   = PT_BOOL,
      .id     = "camd35_enabled",
      .name   = N_("ECM prefetch (camd35)"),
      .desc   = N_("Send the ECMs of the PIDs listed at the prebuffer muxes "
                   "(\"ECM prefetch PIDs\") to this camd35 (UDP) server as "
                   "they change, the answers are not used: the keys of these "
                   "services are in the server's cache when they start."),
      .off    = offsetof(dvbbuffer_conf_t, camd35_enabled),
      .opts   = PO_ADVANCED,
      .group  = 4,
    },
    {
      .type   = PT_STR,
      .id     = "camd35_host",
      .name   = N_("camd35 host"),
      .off    = offsetof(dvbbuffer_conf_t, camd35_host),
      .opts   = PO_ADVANCED,
      .group  = 4,
    },
    {
      .type   = PT_U32,
      .id     = "camd35_port",
      .name   = N_("camd35 port (UDP)"),
      .off    = offsetof(dvbbuffer_conf_t, camd35_port),
      .opts   = PO_ADVANCED,
      .group  = 4,
    },
    {
      .type   = PT_STR,
      .id     = "camd35_user",
      .name   = N_("camd35 user"),
      .off    = offsetof(dvbbuffer_conf_t, camd35_user),
      .opts   = PO_ADVANCED,
      .group  = 4,
    },
    {
      .type   = PT_STR,
      .id     = "camd35_pass",
      .name   = N_("camd35 password"),
      .off    = offsetof(dvbbuffer_conf_t, camd35_pass),
      .opts   = PO_ADVANCED | PO_PASSWORD,
      .group  = 4,
    },
    DVBBUFFER_ECM_PROP(0, "ecm_prefetch_1", N_("Warm mux 1: ECM prefetch")),
    DVBBUFFER_ECM_PROP(1, "ecm_prefetch_2", N_("Warm mux 2: ECM prefetch")),
    DVBBUFFER_ECM_PROP(2, "ecm_prefetch_3", N_("Warm mux 3: ECM prefetch")),
    DVBBUFFER_ECM_PROP(3, "ecm_prefetch_4", N_("Warm mux 4: ECM prefetch")),
    DVBBUFFER_ECM_PROP(4, "ecm_prefetch_5", N_("Warm mux 5: ECM prefetch")),
    DVBBUFFER_ECM_PROP(5, "ecm_prefetch_6", N_("Warm mux 6: ECM prefetch")),
    DVBBUFFER_ECM_PROP(6, "ecm_prefetch_7", N_("Warm mux 7: ECM prefetch")),
    DVBBUFFER_ECM_PROP(7, "ecm_prefetch_8", N_("Warm mux 8: ECM prefetch")),
    DVBBUFFER_ECM_PROP(8, "ecm_prefetch_9", N_("Warm mux 9: ECM prefetch")),
    DVBBUFFER_ECM_PROP(9, "ecm_prefetch_10", N_("Warm mux 10: ECM prefetch")),
    DVBBUFFER_ECM_PROP(10, "ecm_prefetch_11", N_("Warm mux 11: ECM prefetch")),
    DVBBUFFER_ECM_PROP(11, "ecm_prefetch_12", N_("Warm mux 12: ECM prefetch")),
    DVBBUFFER_ECM_PROP(12, "ecm_prefetch_13", N_("Warm mux 13: ECM prefetch")),
    DVBBUFFER_ECM_PROP(13, "ecm_prefetch_14", N_("Warm mux 14: ECM prefetch")),
    DVBBUFFER_ECM_PROP(14, "ecm_prefetch_15", N_("Warm mux 15: ECM prefetch")),
    DVBBUFFER_ECM_PROP(15, "ecm_prefetch_16", N_("Warm mux 16: ECM prefetch")),
    {}
  }
};

void
dvbbuffer_conf_init(void)
{
  static api_hook_t ah[] = {
    { "dvbbuffer/config/load", ACCESS_ADMIN, api_idnode_load_simple, &dvbbuffer_conf },
    { "dvbbuffer/config/save", ACCESS_ADMIN, api_idnode_save_simple, &dvbbuffer_conf },
    { "dvbbuffer/mux/list",    ACCESS_ADMIN, dvbbuffer_conf_api_mux_list, NULL },
    { NULL },
  };
  htsmsg_t *m;

  memset(&dvbbuffer_conf, 0, sizeof(dvbbuffer_conf));
  dvbbuffer_conf.idnode.in_class  = &dvbbuffer_conf_class;
  dvbbuffer_conf.enabled          = 1;
  dvbbuffer_conf.buffer_sec       = DVBBUFFER_BUFFER_SEC_DEFAULT;
  dvbbuffer_conf.max_bitrate_kbps = 80000;
  dvbbuffer_conf.warm_weight      = 5;
  dvbbuffer_conf.warm_max         = 4;
  dvbbuffer_conf.lru_max          = 0;  /* holds tuners: opt in */
  dvbbuffer_conf.lru_weight       = 3;

  idclass_register(&dvbbuffer_conf_class);

  if ((m = hts_settings_load("dvbbuffer/config"))) {
    idnode_load(&dvbbuffer_conf.idnode, m);
    htsmsg_destroy(m);
  }
  dvbbuffer_conf_fixup();

  api_register_all(ah);
}

void
dvbbuffer_conf_done(void)
{
  free(dvbbuffer_conf.camd35_host);
  free(dvbbuffer_conf.camd35_user);
  free(dvbbuffer_conf.camd35_pass);
  dvbbuffer_conf.camd35_host = dvbbuffer_conf.camd35_user = dvbbuffer_conf.camd35_pass = NULL;
}
