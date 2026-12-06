/*
 *  Tvheadend - instant channel switching, ECM prefetch
 *  Copyright (C) 2026 L-S-D
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation, either version 3 of the License, or
 *  (at your option) any later version.
 *
 *  For the ECM PIDs listed at a warm mux every new ECM goes to OSCam over
 *  camd35 (UDP, OSCam "cs357x") and the answer is thrown away: the control
 *  words of these services stay in OSCam's cache, a start of the service
 *  (capmt, the same ECM) is answered from there at once.
 *
 *  camd35: 4 bytes CRC32(MD5(user)) in clear, then AES-128-ECB with the key
 *  MD5(password) over a 20 byte header and the ECM, padded with 0xff to 16
 *  bytes; header: [0] command (0 = ECM), [1] ECM length (its low byte: for
 *  an ECM OSCam takes the length from the section header), [4..7] CRC32 of
 *  the ECM, [8..9] SID, [10..11] CAID, [12..15] provider, [16..17] index,
 *  [18..19] 0xff (OSCam module-camd35.c)
 */

#include <netdb.h>
#include <sys/socket.h>
#include <openssl/evp.h>

#include "dvbbuffer_private.h"

#define PREFETCH_SEEN     4       /* recent ECMs per PID, not sent again */
/* the longest ECM sent: the UDP server of OSCam reads 1021 bytes of a
 * datagram, 4 + the header and the ECM padded to 16 bytes */
#define CAMD35_ECM_MAX    988

/* owned by its table: freed with the table's last reference (mt_destroy), the
 * input thread may still be in the callback when the table is destroyed. We
 * hold a reference of our own (start/stop): mpegts_mux_stop() destroys all
 * tables of the mux before ml_mux_stop reaches dvbbuffer_prefetch_stop() */
struct dvbbuffer_prefetch {
  mpegts_table_t   *dp_table;
  uint16_t          dp_pid;
  /* SID/CAID/provider of the service of this ECM PID in one word
   * (prefetch_info()): resolved and renewed under global_lock, read in the
   * input thread once dp_resolved is set */
  uint64_t          dp_info;
  int               dp_resolved;
  uint32_t          dp_seen[PREFETCH_SEEN];
  int               dp_seen_n;
  /* written by the input thread, read under global_lock (atomic) */
  int               dp_sent;
  int64_t           dp_last;      /* last ECM section (mclk) */
  int64_t           dp_sent_at;   /* last ECM sent (mclk) */
  /* global_lock */
  int64_t           dp_watch_from; /* mclk() the watch counts from: the start,
                                      while camd35 is not up */
  int               dp_quiet;     /* warned: nothing sent for PREFETCH_QUIET */
};

#define PREFETCH_QUIET    sec2mono(30)

/* dp_info: SID, CAID and provider, written and read at once (atomic) */
static inline uint64_t
prefetch_info(uint16_t sid, uint16_t caid, uint32_t prid)
{
  return ((uint64_t)sid << 48) | ((uint64_t)caid << 32) | prid;
}

static inline uint16_t prefetch_sid(uint64_t info)  { return info >> 48; }
static inline uint16_t prefetch_caid(uint64_t info) { return (info >> 32) & 0xffff; }
static inline uint32_t prefetch_prid(uint64_t info) { return info & 0xffffffff; }

/* ---------------------------------------------------------------------------
 * camd35 over UDP
 * ------------------------------------------------------------------------- */

static tvh_mutex_t camd35_lock = TVH_THREAD_MUTEX_INITIALIZER;
static int         camd35_fd = -1;
static uint8_t     camd35_key[16];
static uint8_t     camd35_ucrc[4];
static uint16_t    camd35_idx;
static tvhlog_limit_t camd35_log;
static tvhlog_limit_t camd35_len_log;
static tvhlog_limit_t camd35_setup_log;
/* setup of the socket (camd35_lock): each change of the settings starts one
 * with the next generation, the result of an older one is dropped */
static int         camd35_gen;
static int         camd35_failed;   /* the setup of camd35_gen failed */
static int64_t     camd35_retry;    /* ... mclk() of the next try */
static int         camd35_wait;     /* ... after this wait (s), doubled while
                                       it keeps failing */
#define CAMD35_WAIT_MIN  60
#define CAMD35_WAIT_MAX  960

/* CRC-32 as zlib's crc32() (reflected, 0xEDB88320) */
static uint32_t
camd35_crc32(uint32_t crc, const uint8_t *p, size_t len)
{
  int k;

  crc = ~crc;
  while (len--) {
    crc ^= *p++;
    for (k = 0; k < 8; k++)
      crc = (crc >> 1) ^ (0xEDB88320 & -(crc & 1));
  }
  return ~crc;
}

static int
camd35_md5(const char *s, uint8_t out[16])
{
  unsigned int len = 16;

  return EVP_Digest(s, strlen(s), out, &len, EVP_md5(), NULL) == 1 ? 0 : -1;
}

static void
camd35_put(uint8_t *p, uint32_t v, int n)
{
  while (n--) {
    p[n] = v & 0xff;
    v >>= 8;
  }
}

/* the settings the socket was opened for (host, port, user, password),
 * global_lock */
static char *camd35_cfg;

/* one setup of the socket: the settings it is for, copied */
typedef struct camd35_setup {
  int       cs_gen;
  char     *cs_host;
  uint32_t  cs_port;
  char     *cs_user;
  char     *cs_pass;
} camd35_setup_t;

static void
camd35_setup_free(camd35_setup_t *cs)
{
  free(cs->cs_host);
  free(cs->cs_user);
  free(cs->cs_pass);
  free(cs);
}

/* the thread of the setups (camd35_lock): it takes the newest one asked
 * for, an older one waiting is dropped */
static pthread_t       camd35_tid;
static tvh_cond_t      camd35_cond;
static camd35_setup_t *camd35_pending;
static int             camd35_running;

/*
 * Resolve the server and open the socket (camd35 thread, no lock held): a
 * slow DNS lookup (no name server: its timeouts, easily 20-30 s) holds up
 * neither global_lock (the settings page, the timers), nor the input thread
 * (it takes camd35_lock to send), nor the tasklets of others. The result
 * is taken under camd35_lock when it belongs to the current settings.
 */
static void
camd35_setup_run(camd35_setup_t *cs)
{
  struct addrinfo hints, *ai = NULL, *a;
  uint8_t md5[16], key[16] = { 0 }, ucrc[4] = { 0 };
  char port[16];
  int fd = -1, old = -1, current, failed = 0, r;

  tvh_mutex_lock(&camd35_lock);
  current = cs->cs_gen == camd35_gen;
  tvh_mutex_unlock(&camd35_lock);
  if (!current)       /* the settings changed again: a newer setup follows */
    goto end;
  memset(&hints, 0, sizeof(hints));
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_DGRAM;
  snprintf(port, sizeof(port), "%u", cs->cs_port);
  if ((r = getaddrinfo(cs->cs_host, port, &hints, &ai)) != 0 || ai == NULL) {
    if (tvhlog_limit(&camd35_setup_log, 600))
      tvherror(LS_DVBBUFFER, "ECM prefetch: camd35 server %s port %u: %s", cs->cs_host,
               cs->cs_port, r ? gai_strerror(r) : "no address");
    /* not resolved (network not up yet): tried again from the timer */
    ai = NULL;
    failed = 1;
    goto swap;
  }
  /* an IPv4 address of the name first: over UDP nothing tells when the
   * server does not listen on the address taken, and a camd35 server without
   * IPv6 support (OSCam built without it) listens on IPv4 only; else the
   * first address */
  for (a = ai; a && a->ai_family != AF_INET; a = a->ai_next)
    ;
  if (a == NULL)
    a = ai;
  fd = socket(a->ai_family, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
  /* connected: the kernel takes datagrams of the server only, and a server
   * that does not listen shows as ECONNREFUSED */
  if (fd < 0 || connect(fd, a->ai_addr, a->ai_addrlen) ||
      camd35_md5(cs->cs_pass, key) || camd35_md5(cs->cs_user, md5)) {
    if (tvhlog_limit(&camd35_setup_log, 600))
      tvherror(LS_DVBBUFFER, "ECM prefetch: no socket for %s:%u", cs->cs_host, cs->cs_port);
    if (fd >= 0)
      close(fd);
    fd = -1;
    /* out of file descriptors, MD5 not available: tried again as well */
    failed = 1;
    goto swap;
  }
  camd35_put(ucrc, camd35_crc32(0, md5, 16), 4);
swap:
  if (ai)
    freeaddrinfo(ai);
  tvh_mutex_lock(&camd35_lock);
  current = cs->cs_gen == camd35_gen;
  if (current) {
    old = camd35_fd;
    camd35_fd = fd;
    if (fd >= 0) {
      memcpy(camd35_key, key, sizeof(camd35_key));
      memcpy(camd35_ucrc, ucrc, sizeof(camd35_ucrc));
    }
    camd35_failed = failed;
    if (failed) {
      camd35_wait = MIN(MAX(camd35_wait * 2, CAMD35_WAIT_MIN), CAMD35_WAIT_MAX);
      camd35_retry = mclk() + sec2mono(camd35_wait);
    } else {
      camd35_wait = 0;
    }
  }
  tvh_mutex_unlock(&camd35_lock);
  if (old >= 0)
    close(old);
  if (!current) {     /* the settings changed meanwhile */
    if (fd >= 0)
      close(fd);
  } else if (fd >= 0) {
    tvhinfo(LS_DVBBUFFER, "ECM prefetch: camd35 (UDP) to %s:%u as %s",
            cs->cs_host, cs->cs_port, cs->cs_user);
  }
end:
  camd35_setup_free(cs);
}

static void *
camd35_thread(void *aux)
{
  camd35_setup_t *cs;

  tvh_mutex_lock(&camd35_lock);
  while (camd35_running) {
    if ((cs = camd35_pending) == NULL) {
      tvh_cond_wait(&camd35_cond, &camd35_lock);
      continue;
    }
    camd35_pending = NULL;
    tvh_mutex_unlock(&camd35_lock);
    camd35_setup_run(cs);
    tvh_mutex_lock(&camd35_lock);
  }
  cs = camd35_pending;
  camd35_pending = NULL;
  tvh_mutex_unlock(&camd35_lock);
  if (cs)
    camd35_setup_free(cs);
  return NULL;
}

/* hand the setup of generation gen for the settings c to the camd35 thread
 * (global_lock); 0 = out of memory */
static int
camd35_setup_start(int gen, const dvbbuffer_conf_t *c)
{
  camd35_setup_t *cs = calloc(1, sizeof(*cs)), *old;

  if (cs == NULL)
    return 0;
  cs->cs_gen  = gen;
  cs->cs_host = strdup(c->camd35_host);
  cs->cs_port = c->camd35_port;
  cs->cs_user = strdup(c->camd35_user);
  cs->cs_pass = strdup(c->camd35_pass);
  if (!cs->cs_host || !cs->cs_user || !cs->cs_pass) {
    camd35_setup_free(cs);
    return 0;
  }
  tvh_mutex_lock(&camd35_lock);
  if (!camd35_running) {      /* (no thread for it) */
    tvh_mutex_unlock(&camd35_lock);
    camd35_setup_free(cs);
    return 0;
  }
  old = camd35_pending;
  camd35_pending = cs;
  tvh_cond_signal(&camd35_cond, 0);
  tvh_mutex_unlock(&camd35_lock);
  if (old)
    camd35_setup_free(old);
  return 1;
}

/* (re)open the socket for the configured server (global_lock): when a camd35
 * setting changed - this runs on every save of the settings page - or the
 * last setup failed; resolving and setting up run in the camd35 thread */
void
dvbbuffer_camd35_reconf(void)
{
  dvbbuffer_conf_t *c = &dvbbuffer_conf;
  char cfg[1024];
  int gen, failed, old = -1;

  lock_assert(&global_lock);
  cfg[0] = '\0';
  if (dvbbuffer_running && c->camd35_enabled && c->camd35_host && *c->camd35_host &&
      c->camd35_port && c->camd35_user && c->camd35_pass)
    snprintf(cfg, sizeof(cfg), "%s\n%u\n%s\n%s", c->camd35_host, c->camd35_port,
             c->camd35_user, c->camd35_pass);
  tvh_mutex_lock(&camd35_lock);
  failed = camd35_failed;
  tvh_mutex_unlock(&camd35_lock);
  if (camd35_cfg && !strcmp(camd35_cfg, cfg) && !failed)
    return;
  /* other settings: the first wait after a failure is the shortest again */
  if (camd35_cfg == NULL || strcmp(camd35_cfg, cfg)) {
    tvh_mutex_lock(&camd35_lock);
    camd35_wait = 0;
    tvh_mutex_unlock(&camd35_lock);
  }
  free(camd35_cfg);
  camd35_cfg = strdup(cfg);
  tvh_mutex_lock(&camd35_lock);
  gen = ++camd35_gen;       /* a setup still running is dropped */
  camd35_failed = 0;
  if (!cfg[0]) {            /* off: closed at once */
    old = camd35_fd;
    camd35_fd = -1;
  }
  tvh_mutex_unlock(&camd35_lock);
  if (old >= 0)
    close(old);
  if (cfg[0] && !camd35_setup_start(gen, c)) {
    /* out of memory (or no thread): tried again from the timer */
    tvh_mutex_lock(&camd35_lock);
    camd35_failed = 1;
    camd35_retry = mclk() + sec2mono(CAMD35_WAIT_MIN);
    tvh_mutex_unlock(&camd35_lock);
  }
}

static int
camd35_send(uint16_t sid, uint16_t caid, uint32_t prid, const uint8_t *ecm, int len)
{
  uint8_t pkt[20 + CAMD35_ECM_MAX + 16], out[4 + sizeof(pkt)], drain[512];
  EVP_CIPHER_CTX *ctx;
  int l, outl = 0, ok = 0, i;

  if (len < 3)
    return -1;
  if (len > CAMD35_ECM_MAX) {
    tvh_mutex_lock(&camd35_lock);
    if (tvhlog_limit(&camd35_len_log, 600))
      tvhwarn(LS_DVBBUFFER, "ECM prefetch: an ECM of %d bytes not sent, a camd35 "
              "server takes %d over UDP", len, CAMD35_ECM_MAX);
    tvh_mutex_unlock(&camd35_lock);
    return -1;
  }
  l = (20 + len + 15) & ~15;
  memset(pkt, 0, 20);
  memset(pkt + 20, 0xff, l - 20);
  pkt[1] = len & 0xff;
  camd35_put(pkt + 8, sid, 2);
  camd35_put(pkt + 10, caid, 2);
  camd35_put(pkt + 12, prid, 4);
  pkt[18] = pkt[19] = 0xff;
  memcpy(pkt + 20, ecm, len);
  camd35_put(pkt + 4, camd35_crc32(0, pkt + 20, len), 4);

  tvh_mutex_lock(&camd35_lock);
  if (camd35_fd < 0)
    goto end;
  camd35_put(pkt + 16, ++camd35_idx, 2);
  memcpy(out, camd35_ucrc, 4);
  if ((ctx = EVP_CIPHER_CTX_new()) == NULL)
    goto end;
  if (EVP_EncryptInit_ex(ctx, EVP_aes_128_ecb(), NULL, camd35_key, NULL) == 1 &&
      EVP_CIPHER_CTX_set_padding(ctx, 0) == 1 &&
      EVP_EncryptUpdate(ctx, out + 4, &outl, pkt, l) == 1 && outl == l)
    ok = 1;
  EVP_CIPHER_CTX_free(ctx);
  if (!ok)
    goto end;
  if (send(camd35_fd, out, 4 + l, MSG_DONTWAIT) != 4 + l) {
    if (tvhlog_limit(&camd35_log, 30))
      tvhwarn(LS_DVBBUFFER, "ECM prefetch: send failed: %s", strerror(errno));
    ok = 0;
  }
  /* the answers are not needed: only keep the socket buffer empty (a few
   * at a time, this is the input thread) */
  for (i = 0; i < 8 && recv(camd35_fd, drain, sizeof(drain), MSG_DONTWAIT) > 0; i++)
    ;
end:
  tvh_mutex_unlock(&camd35_lock);
  return ok ? 0 : -1;
}

void
dvbbuffer_camd35_done(void)
{
  int running;

  tvh_mutex_lock(&camd35_lock);
  camd35_gen++;       /* a setup still running is dropped */
  camd35_failed = 0;
  if (camd35_fd >= 0)
    close(camd35_fd);
  camd35_fd = -1;
  running = camd35_running;
  camd35_running = 0;
  tvh_cond_signal(&camd35_cond, 0);
  tvh_mutex_unlock(&camd35_lock);
  /* (a lookup under way is waited for) */
  if (running)
    pthread_join(camd35_tid, NULL);
  tvh_cond_destroy(&camd35_cond);
  free(camd35_cfg);
  camd35_cfg = NULL;
}

/* ---------------------------------------------------------------------------
 * ECM PIDs of a warm mux
 * ------------------------------------------------------------------------- */

/* SID, CAID and provider of the service whose CA stream is this PID
 * (global_lock): on start and from the timer - a CAID or provider changed
 * in the PMT is followed; no such service (any more): kept as it is */
static void
prefetch_resolve(mpegts_mux_t *mm, dvbbuffer_prefetch_t *dp)
{
  mpegts_service_t *s;
  elementary_stream_t *st;
  caid_t *c;
  uint64_t info = 0;
  int found = 0;

  LIST_FOREACH(s, &mm->mm_services, s_dvb_mux_link) {
    tvh_mutex_lock(&s->s_stream_mutex);
    TAILQ_FOREACH(st, &s->s_components.set_all, es_link) {
      if (st->es_type != SCT_CA || st->es_pid != dp->dp_pid)
        continue;
      LIST_FOREACH(c, &st->es_caids, link)
        if (c->use)
          break;
      if (c == NULL)
        c = LIST_FIRST(&st->es_caids);
      if (c) {
        info = prefetch_info(service_id16(s), c->caid, c->providerid);
        found = 1;
      }
      break;
    }
    tvh_mutex_unlock(&s->s_stream_mutex);
    if (found)
      break;
  }
  if (!found || (atomic_get(&dp->dp_resolved) && atomic_get_u64(&dp->dp_info) == info))
    return;
  atomic_set_u64(&dp->dp_info, info);
  atomic_set(&dp->dp_resolved, 1);
  tvhdebug(LS_DVBBUFFER, "%s: ECM prefetch pid %d = %s (sid %d, caid %04X, provider %06X)",
           mm->mm_nicename, dp->dp_pid, s->s_dvb_svcname ?: "?",
           prefetch_sid(info), prefetch_caid(info), prefetch_prid(info));
}

/* an ECM section of a listed PID (input thread) */
static int
prefetch_ecm(mpegts_table_t *mt, const uint8_t *sec, int len, int tableid)
{
  dvbbuffer_prefetch_t *dp = mt->mt_opaque;
  uint64_t info;
  uint32_t crc;
  int i;

  atomic_set_s64(&dp->dp_last, mclk());
  if (len < 3 || (sec[0] & 0xfe) != 0x80 || !atomic_get(&dp->dp_resolved))
    return 0;
  info = atomic_get_u64(&dp->dp_info);
  crc = camd35_crc32(0, sec, len);
  for (i = 0; i < dp->dp_seen_n; i++)
    if (dp->dp_seen[i] == crc)
      return 0;
  /* an ECM that could not be sent (no server, no connection) is not
   * marked as seen: its repetition is sent when the server is back */
  if (camd35_send(prefetch_sid(info), prefetch_caid(info), prefetch_prid(info),
                  sec, len) != 0)
    return 0;
  if (dp->dp_seen_n < PREFETCH_SEEN)
    dp->dp_seen_n++;
  memmove(dp->dp_seen + 1, dp->dp_seen, (PREFETCH_SEEN - 1) * sizeof(uint32_t));
  dp->dp_seen[0] = crc;
  atomic_add(&dp->dp_sent, 1);
  atomic_set_s64(&dp->dp_sent_at, mclk());
  tvhtrace(LS_DVBBUFFER, "ECM prefetch pid %d table %02X (sid %d, caid %04X) sent",
           dp->dp_pid, sec[0], prefetch_sid(info), prefetch_caid(info));
  return 0;
}

static void
prefetch_table_destroy(mpegts_table_t *mt)
{
  free(mt->mt_opaque);
}

/* open the tables of the listed ECM PIDs (global_lock, ring attached) */
void
dvbbuffer_prefetch_start(mpegts_mux_t *mm)
{
  static tvhlog_limit_t limit_more;
  dvbbuffer_mux_t *dm = mm->mm_dvbbuffer;
  dvbbuffer_prefetch_t *dp;
  uint16_t pids[DVBBUFFER_PREFETCH_MAX];
  int i, n, more;

  lock_assert(&global_lock);
  if (dm == NULL || dm->dm_prefetch_n)
    return;
  n = dvbbuffer_ecm_pids_parse(mm->mm_ecm_prefetch, pids, DVBBUFFER_PREFETCH_MAX, &more);
  /* (started with each zap to a recently used mux: once an hour) */
  if (more && tvhlog_limit(&limit_more, 3600))
    tvhwarn(LS_DVBBUFFER, "%s: ECM prefetch: more than %d PIDs listed, the first %d are used",
            mm->mm_nicename, DVBBUFFER_PREFETCH_MAX, DVBBUFFER_PREFETCH_MAX);
  if (n == 0)
    return;
  dm->dm_prefetch = calloc(n, sizeof(*dm->dm_prefetch));
  if (dm->dm_prefetch == NULL)
    return;
  for (i = 0; i < n; i++) {
    if ((dp = calloc(1, sizeof(*dp))) == NULL)
      break;
    dp->dp_pid = pids[i];
    dp->dp_last = dp->dp_sent_at = dp->dp_watch_from = mclk();
    prefetch_resolve(mm, dp);
    /* below MPS_WEIGHT_ALLLIMIT (the weight of the scan PMTs): an input with
     * a PID limit drops these PIDs before those of the viewers, and they do
     * not switch it to all PIDs; a service started on the mux opens its ECM
     * PID with the CA weight itself */
    dp->dp_table = mpegts_table_add(mm, 0x80, 0xfe, prefetch_ecm, dp, "dvbbuffer-ecm",
                                    LS_DVBBUFFER, MT_FULL | MT_DEFER | MT_FAST,
                                    pids[i], MPS_WEIGHT_PMT_SCAN);
    dp->dp_table->mt_destroy = prefetch_table_destroy;
    mpegts_table_grab(dp->dp_table);
    dm->dm_prefetch[dm->dm_prefetch_n++] = dp;
    if (!atomic_get(&dp->dp_resolved))
      tvhdebug(LS_DVBBUFFER, "%s: ECM prefetch pid %d: no service with this ECM PID (yet)",
               mm->mm_nicename, pids[i]);
  }
  /* with the ring: debug for a recently used mux (dvbbuffer_mux_attach()) */
  tvhlog(dm->dm_lru ? LOG_DEBUG : LOG_INFO, LS_DVBBUFFER,
         "%s: ECM prefetch for %d PID(s)", mm->mm_nicename, dm->dm_prefetch_n);
}

/* close them (global_lock) */
void
dvbbuffer_prefetch_stop(dvbbuffer_mux_t *dm)
{
  mpegts_table_t *mt;
  int i;

  lock_assert(&global_lock);
  /* the entries go with their tables (prefetch_table_destroy): destroy (a no-op
   * when mpegts_mux_stop() did it already), then drop our reference */
  for (i = 0; i < dm->dm_prefetch_n; i++) {
    mt = dm->dm_prefetch[i]->dp_table;
    mpegts_table_destroy(mt);
    mpegts_table_release(mt);
  }
  free(dm->dm_prefetch);
  dm->dm_prefetch = NULL;
  dm->dm_prefetch_n = 0;
}

/* PIDs not resolved yet (service list or PMT came later) and a CAID or
 * provider changed since: resolved again (global_lock) */
void
dvbbuffer_prefetch_check(mpegts_mux_t *mm)
{
  dvbbuffer_mux_t *dm = mm->mm_dvbbuffer;
  int i;

  if (dm == NULL)
    return;
  for (i = 0; i < dm->dm_prefetch_n; i++)
    prefetch_resolve(mm, dm->dm_prefetch[i]);
}

/* a listed PID without ECMs sent (they change every few seconds): say so
 * once, with the table state (global_lock) */
static void
prefetch_watch(mpegts_mux_t *mm, int active)
{
  dvbbuffer_mux_t *dm = mm->mm_dvbbuffer;
  dvbbuffer_prefetch_t *dp;
  int64_t now = mclk(), last;
  int i;

  if (dm == NULL)
    return;
  for (i = 0; i < dm->dm_prefetch_n; i++) {
    dp = dm->dm_prefetch[i];
    if (!active)
      dp->dp_watch_from = now;    /* counts from the (re)start of camd35 */
    last = MAX(atomic_get_s64(&dp->dp_sent_at), dp->dp_watch_from);
    if (now - last > PREFETCH_QUIET && !dp->dp_quiet) {
      dp->dp_quiet = 1;
      tvhwarn(LS_DVBBUFFER, "%s: ECM prefetch pid %d: nothing sent for %"PRId64" s, "
              "last section %"PRId64" s ago (resolved %d, table subscribed %d, "
              "waiting for the ring %d, sent %d)",
              mm->mm_nicename, dp->dp_pid, mono2sec(now - last),
              mono2sec(now - atomic_get_s64(&dp->dp_last)), atomic_get(&dp->dp_resolved),
              dp->dp_table->mt_subscribed, dp->dp_table->mt_backlog,
              atomic_get(&dp->dp_sent));
    } else if (now - last <= PREFETCH_QUIET && dp->dp_quiet) {
      dp->dp_quiet = 0;
      tvhinfo(LS_DVBBUFFER, "%s: ECM prefetch pid %d: sending again", mm->mm_nicename,
              dp->dp_pid);
    }
  }
}

static mtimer_t prefetch_timer;

static void
prefetch_timer_cb(void *aux)
{
  mpegts_network_t *mn;
  mpegts_mux_t *mm;
  int active, retry;

  tvh_mutex_lock(&camd35_lock);
  active = camd35_fd >= 0;
  retry = camd35_failed && camd35_retry <= mclk();
  tvh_mutex_unlock(&camd35_lock);
  if (retry)
    dvbbuffer_camd35_reconf();
  LIST_FOREACH(mn, &mpegts_network_all, mn_global_link)
    LIST_FOREACH(mm, &mn->mn_muxes, mm_network_link) {
      dvbbuffer_prefetch_check(mm);
      prefetch_watch(mm, active);
    }
  mtimer_arm_rel(&prefetch_timer, prefetch_timer_cb, NULL, sec2mono(15));
}

void
dvbbuffer_prefetch_init(void)
{
  tvh_cond_init(&camd35_cond, 1);
  camd35_running = 1;
  if (tvh_thread_create(&camd35_tid, NULL, camd35_thread, NULL, "camd35")) {
    tvherror(LS_DVBBUFFER, "ECM prefetch: unable to start its thread");
    camd35_running = 0;
  }
  dvbbuffer_camd35_reconf();
  mtimer_arm_rel(&prefetch_timer, prefetch_timer_cb, NULL, sec2mono(15));
}

void
dvbbuffer_prefetch_done(void)
{
  mtimer_disarm(&prefetch_timer);
  dvbbuffer_camd35_done();
}
