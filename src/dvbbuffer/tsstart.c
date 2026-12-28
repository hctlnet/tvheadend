/*
 *  Tvheadend - instant channel switching, live start for raw TS chains
 *  Copyright (C) 2026 L-S-D
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation, either version 3 of the License, or
 *  (at your option) any later version.
 *
 *  The counterpart of start.c for the pass profiles (HTTP/UDP .ts): the
 *  service delivers the ring backlog as one burst of descrambled TS. This
 *  filter in front of the streaming queue holds the burst until the TS
 *  arrives in real time and passes it on from the newest video keyframe at
 *  least start_lag_ms behind live:
 *   - first the last PAT and PMT before the start,
 *   - video and the PCR from the keyframe, audio, subtitles and teletext
 *     from their first PES with a PTS at or after it, the rest from the
 *     keyframe. (Teletext from before it would keep its PTS - seconds older
 *     than the PCR of the start - and come first: a player such as VLC then
 *     finds no PCR for seconds and runs on a clock of its own.) If one of
 *     them carries the PCR, only the PCR passes from the keyframe until then.
 *  Keyframes are found on the clear ES after the PES header (parameter sets
 *  + IDR/I slice, IRAP, I picture), the random access indicator otherwise.
 *  Without video (radio) the start is the newest audio PES.
 *  Real time: a pause of DVBBUFFER_START_GAP between two chunks, or - at a
 *  rate where the chunks of ts_remux come closer than that - the PTS of the
 *  lead: it runs ahead of the clock while the backlog comes and keeps its
 *  distance once the stream is live.
 */

#include "dvbbuffer_private.h"
#include "streaming.h"
#include "packet.h"

#define TSS_MAXBYTES (24 << 20)     /* bytes: at most this much is held, always the
                                       newest (the start point is near the end;
                                       without one, DVBBUFFER_START_BURST at most
                                       is passed on) */
#define TSS_ES_SCAN     4096        /* ES bytes checked for a keyframe */
#define TSS_CHUNK        100        /* TS packets per message passed on */
#define TSS_RETRY     100000        /* us: waiting for a keyframe, the hold is
                                       looked through again at most this often */
#define TSS_AHEAD_MIN 500000        /* us: a backlog puts the lead this far ahead of
                                       the clock (its PTS against the arrival) */
#define TSS_AHEAD_STEP 100000       /* us: the lead got further ahead - the burst
                                       goes on (less is jitter of a live stream) */
#define TSS_STEADY    200000        /* us without that: the stream is live */

enum { K_OTHER = 0, K_VIDEO, K_AUDIO, K_SUB, K_TTX };
enum { V_UNKNOWN = 0, V_MPEG2, V_H264, V_HEVC };
enum { RAP_NO = 0, RAP_YES, RAP_UNKNOWN };
enum { TSS_DROP = 0, TSS_PASS, TSS_PCR };    /* what passes; TSS_PCR = only the PCR */

typedef struct dvbbuffer_tsstart {
  streaming_target_t  ts_input;
  streaming_target_t *ts_output;
  int                 ts_live;      /* profile option, not for recordings */
  int                 ts_armed;     /* holding since SMT_START */
  int                 ts_need_key;  /* released, but no keyframe yet */
  int                 ts_restart;   /* the streams restart while holding */
  int64_t             ts_scr;       /* the lead comes scrambled, since then: no
                                       start point to find, held until the backlog
                                       pass is over */
  int64_t             ts_try;       /* last look for a keyframe (ts_need_key) */
  int64_t             ts_first, ts_last;
  int                 ts_lead_seen; /* TS of the lead PID came: gaps count from
                                       now on (clear tables come before the keys) */
  int64_t             ts_pts0, ts_pts_top; /* first and newest PTS of the lead */
  int64_t             ts_wall0;     /* arrival of ts_pts0 */
  int64_t             ts_ahead;     /* how far the lead ran ahead of the clock */
  int64_t             ts_ahead_at;  /* when that last grew */
  struct streaming_message_queue ts_q;
  size_t              ts_qbytes;
  int                 ts_vpid, ts_vtype, ts_lead, ts_apid, ts_pcr;
  int                 ts_pcr_cc;    /* continuity counter of the packets that
                                       keep only their PCR, -1 = none yet */
  int                 ts_pmt;
  int                 ts_sid;       /* service id (for a PAT of our own) */
  int                 ts_tsid;      /* transport stream id (same), -1 unknown */
  uint8_t             ts_kind[8192];
  /* after the start: audio/subtitles from their first PES at the start */
  int64_t             ts_cut;       /* PTS, -1 = no cut */
  int64_t             ts_cut_until;
  uint8_t             ts_started[8192 / 8];
} dvbbuffer_tsstart_t;

/* ---------------------------------------------------------------------------
 * TS / PES / ES helpers (keyframe detection taken from the instant-zap ring)
 * ------------------------------------------------------------------------- */

static inline int tss_pid(const uint8_t *p) { return ((p[1] & 0x1f) << 8) | p[2]; }
static inline int tss_pusi(const uint8_t *p) { return (p[1] & 0x40) != 0; }

/* offset of the payload in the TS packet, -1 = none */
static int
tss_payload(const uint8_t *p)
{
  int off = 4;

  if ((p[3] & 0x10) == 0)
    return -1;
  if (p[3] & 0x20)
    off += 1 + p[4];
  return off < 188 ? off : -1;
}

static int
tss_rai(const uint8_t *p)
{
  return (p[3] & 0x20) && p[4] > 0 && (p[5] & 0x40);
}

static int
tss_has_pcr(const uint8_t *p)
{
  return (p[3] & 0x20) && p[4] >= 7 && p[4] <= 183 && (p[5] & 0x10);
}

/* PTS of the PES starting in this packet, -1 = none; *es = offset of the ES */
static int64_t
tss_pes_pts(const uint8_t *p, int *es)
{
  int off = tss_payload(p);
  const uint8_t *b;

  if (off < 0 || off + 14 > 188)
    return -1;
  b = p + off;
  if (b[0] != 0 || b[1] != 0 || b[2] != 1 || b[3] < 0xbc || (b[6] & 0xc0) != 0x80)
    return -1;
  if (es)
    *es = off + 9 + b[8];
  if (!(b[7] & 0x80))
    return -1;
  return ((int64_t)(b[9] & 0x0e) << 29) | ((int64_t)b[10] << 22) |
         ((int64_t)(b[11] & 0xfe) << 14) | ((int64_t)b[12] << 7) | ((int64_t)b[13] >> 1);
}

typedef struct tss_bits {
  const uint8_t *d;
  size_t n, pos;
} tss_bits_t;

static int
tss_bit(tss_bits_t *b)
{
  int v;

  if (b->pos >= b->n * 8)
    return -1;
  v = (b->d[b->pos / 8] >> (7 - b->pos % 8)) & 1;
  b->pos++;
  return v;
}

static int64_t
tss_ue(tss_bits_t *b)
{
  int zeros = 0, bit, i;
  int64_t v = 0;

  for (;;) {
    if ((bit = tss_bit(b)) < 0 || zeros > 31)
      return -1;
    if (bit)
      break;
    zeros++;
  }
  for (i = 0; i < zeros; i++) {
    if ((bit = tss_bit(b)) < 0)
      return -1;
    v = (v << 1) | bit;
  }
  return ((int64_t)1 << zeros) - 1 + v;
}

static size_t
tss_unescape(const uint8_t *src, size_t n, uint8_t *dst, size_t max)
{
  size_t o = 0, zeros = 0, i;

  for (i = 0; i < n && o < max; i++) {
    if (zeros >= 2 && src[i] == 0x03) {
      zeros = 0;
      continue;
    }
    zeros = src[i] == 0 ? zeros + 1 : 0;
    dst[o++] = src[i];
  }
  return o;
}

static size_t
tss_next_start(const uint8_t *es, size_t len, size_t from)
{
  size_t i;

  for (i = from; i + 3 <= len; i++)
    if (es[i] == 0 && es[i + 1] == 0 && es[i + 2] == 1)
      return i + 3;
  return len;
}

static int
tss_rap_mpeg2(const uint8_t *es, size_t len)
{
  int seq_hdr = 0;
  size_t p;

  for (p = tss_next_start(es, len, 0); p < len; p = tss_next_start(es, len, p)) {
    if (es[p] == 0xb3) {
      seq_hdr = 1;
    } else if (es[p] == 0x00) {  /* picture header */
      if (p + 2 >= len)
        return RAP_UNKNOWN;
      if (((es[p + 2] >> 3) & 7) != 1)
        return RAP_NO;
      return seq_hdr ? RAP_YES : RAP_UNKNOWN;
    }
  }
  return RAP_UNKNOWN;
}

/* slice type of a non-IDR slice NAL (payload after the NAL header): I or SI
 * = 1, other = 0, -1 = unknown */
static int
tss_h264_intra_slice(const uint8_t *nal, size_t len)
{
  uint8_t rbsp[32];
  tss_bits_t br;
  int64_t first_mb, t;

  br.d = rbsp;
  br.n = tss_unescape(nal, len, rbsp, sizeof(rbsp));
  br.pos = 0;
  first_mb = tss_ue(&br);
  t = tss_ue(&br);
  if (first_mb < 0 || t < 0)
    return -1;
  t %= 5;
  return t == 2 || t == 4;
}

/* IDR or I slice, with SPS and PPS in front (a keyframe without them is no
 * start point) */
static int
tss_rap_h264(const uint8_t *es, size_t len)
{
  int sps = 0, pps = 0, intra;
  uint8_t nal;
  size_t p;

  for (p = tss_next_start(es, len, 0); p < len; p = tss_next_start(es, len, p)) {
    nal = es[p] & 0x1f;
    if (nal == 7) {
      sps = 1;
    } else if (nal == 8) {
      pps = 1;
    } else if (nal == 5 || nal == 1 || nal == 2) {
      intra = nal == 5 ? 1 : tss_h264_intra_slice(es + p + 1, len - p - 1);
      if (intra < 0)
        return RAP_UNKNOWN;
      return intra && sps && pps ? RAP_YES : RAP_NO;
    }
  }
  return RAP_UNKNOWN;
}

static int
tss_rap_hevc(const uint8_t *es, size_t len)
{
  int vps = 0, sps = 0, pps = 0, nal;
  size_t p;

  for (p = tss_next_start(es, len, 0); p < len; p = tss_next_start(es, len, p)) {
    nal = (es[p] >> 1) & 0x3f;
    if (nal == 32)
      vps = 1;
    else if (nal == 33)
      sps = 1;
    else if (nal == 34)
      pps = 1;
    if (nal >= 16 && nal <= 21)
      return vps && sps && pps ? RAP_YES : RAP_NO;
    if (nal < 16 || (nal >= 22 && nal <= 31))
      return RAP_NO;
  }
  return RAP_UNKNOWN;
}

/* ---------------------------------------------------------------------------
 * Held packets
 * ------------------------------------------------------------------------- */

typedef struct tss_pkts {
  const uint8_t **p;
  int n;
} tss_pkts_t;

/* the held TS packets in stream order; 0 = out of memory */
static int
tss_index(dvbbuffer_tsstart_t *ts, tss_pkts_t *pk)
{
  streaming_message_t *sm;
  pktbuf_t *pb;
  size_t len, i;
  int n = 0;

  pk->n = 0;
  pk->p = malloc((ts->ts_qbytes / 188 + 1) * sizeof(*pk->p));
  if (pk->p == NULL)
    return 0;
  TAILQ_FOREACH(sm, &ts->ts_q, sm_link) {
    pb = sm->sm_data;
    len = pktbuf_len(pb);
    for (i = 0; i + 188 <= len; i += 188)
      if (pktbuf_ptr(pb)[i] == 0x47)
        pk->p[n++] = pktbuf_ptr(pb) + i;
  }
  pk->n = n;
  return 1;
}

/* keyframe at packet i (video PUSI): the ES after the PES header from this
 * and the following packets of the PID */
static int
tss_keyframe(dvbbuffer_tsstart_t *ts, tss_pkts_t *pk, int i)
{
  uint8_t es[TSS_ES_SCAN];
  size_t len = 0, l;
  int j, off = -1, r = RAP_UNKNOWN;

  tss_pes_pts(pk->p[i], &off);
  if (off <= 0 || off >= 188)        /* no PES header (or it goes on) */
    return RAP_NO;
  for (j = i; j < pk->n && len < sizeof(es); j++) {
    if (tss_pid(pk->p[j]) != ts->ts_vpid)
      continue;
    if (j > i) {
      if (tss_pusi(pk->p[j]))
        break;
      off = tss_payload(pk->p[j]);
    }
    if (off < 0 || off >= 188)
      continue;
    l = MIN(188 - off, sizeof(es) - len);
    memcpy(es + len, pk->p[j] + off, l);
    len += l;
  }
  switch (ts->ts_vtype) {
  case V_MPEG2: r = tss_rap_mpeg2(es, len); break;
  case V_H264:  r = tss_rap_h264(es, len); break;
  case V_HEVC:  r = tss_rap_hevc(es, len); break;
  default:      break;
  }
  if (r == RAP_UNKNOWN && ts->ts_vtype == V_UNKNOWN)
    r = tss_rai(pk->p[i]) ? RAP_YES : RAP_NO;
  return r;
}

/* ---------------------------------------------------------------------------
 * Output
 * ------------------------------------------------------------------------- */

typedef struct tss_out {
  dvbbuffer_tsstart_t *ts;
  uint8_t buf[TSS_CHUNK * 188];
  int n, sent;
} tss_out_t;

static void
tss_out_flush(tss_out_t *o)
{
  pktbuf_t *pb;

  if (o->n == 0)
    return;
  if ((pb = pktbuf_alloc(o->buf, o->n * 188)) != NULL)
    streaming_target_deliver2(o->ts->ts_output, streaming_msg_create_data(SMT_MPEGTS, pb));
  o->n = 0;
}

static void
tss_out_add(tss_out_t *o, const uint8_t *p)
{
  memcpy(o->buf + o->n * 188, p, 188);
  o->sent++;
  if (++o->n == TSS_CHUNK)
    tss_out_flush(o);
}

/* Passes on only the PCR of a packet: the adaptation field stays, and stuffing
 * replaces the payload. The continuity counter only counts packets with a
 * payload, so all of these packets get the same one. */
static void
tss_out_pcr(tss_out_t *o, const uint8_t *p)
{
  dvbbuffer_tsstart_t *ts = o->ts;
  const int n = 5 + p[4];
  uint8_t b[188];

  if (ts->ts_pcr_cc < 0)
    ts->ts_pcr_cc = (p[3] - 1) & 0x0f;
  memcpy(b, p, n);
  memset(b + n, 0xff, sizeof(b) - n);
  b[1] &= ~0x40;                   /* no PES starts here */
  b[3] = (p[3] & 0xc0) | 0x20 | ts->ts_pcr_cc;
  b[4] = 183;
  tss_out_add(o, b);
}

/*
 * A PAT of our own for the start point: a source without a ring has no PAT in
 * front of the start (the table packets of the first chunk pass the service
 * before it listens to them), and a TS player discards the video until it
 * has seen PAT and PMT. One program: the service id on the PMT PID; the pass
 * muxer behind rewrites it for its output.
 */
static void
tss_out_pat(tss_out_t *o, int sid, int tsid, int pmt_pid)
{
  uint8_t p[188], *b;
  uint32_t crc;

  memset(p, 0xff, sizeof(p));
  p[0] = 0x47;
  p[1] = 0x40;                     /* PUSI, PID 0 */
  p[2] = 0x00;
  p[3] = 0x10;                     /* payload only, CC rewritten by the muxer */
  p[4] = 0x00;                     /* pointer field */
  b = p + 5;
  b[0] = 0x00;                     /* table id: PAT */
  b[1] = 0xb0;
  b[2] = 13;                       /* 5 + one program (4) + CRC (4) */
  /* the transport stream id of the mux where it is known (the muxer may
   * rewrite the PAT), else the service id as before */
  if (tsid < 0)
    tsid = sid;
  b[3] = tsid >> 8;                /* transport stream id */
  b[4] = tsid;
  b[5] = 0xc1;                     /* version 0, current */
  b[6] = b[7] = 0;                 /* section 0 of 0 */
  b[8] = sid >> 8;
  b[9] = sid;
  b[10] = 0xe0 | ((pmt_pid >> 8) & 0x1f);
  b[11] = pmt_pid;
  crc = tvh_crc32(b, 12, 0xffffffff);
  b[12] = crc >> 24;
  b[13] = crc >> 16;
  b[14] = crc >> 8;
  b[15] = crc;
  tss_out_add(o, p);
  o->sent--;                       /* not one of the held packets */
}

/* the section starting at packet start (PUSI) of this PID - with its
 * continuation, which may follow the start point (long PMTs) - marked as
 * passed */
static void
tss_out_section(tss_out_t *o, tss_pkts_t *pk, int start, int pid, uint8_t *done)
{
  int i;

  for (i = start; i >= 0 && i < pk->n; i++) {
    if (tss_pid(pk->p[i]) != pid)
      continue;
    if (i > start && tss_pusi(pk->p[i]))
      break;
    tss_out_add(o, pk->p[i]);
    done[i] = 1;
  }
}

static void
tss_flush(dvbbuffer_tsstart_t *ts, int deliver)
{
  streaming_message_t *sm;

  while ((sm = TAILQ_FIRST(&ts->ts_q)) != NULL) {
    TAILQ_REMOVE(&ts->ts_q, sm, sm_link);
    if (deliver)
      streaming_target_deliver2(ts->ts_output, sm);
    else
      streaming_msg_free(sm);
  }
  ts->ts_qbytes = 0;
}

/* Drops the oldest held data until no more than max bytes are left. Returns the
 * number of bytes that were dropped. */
static size_t
tss_drop_oldest(dvbbuffer_tsstart_t *ts, size_t max)
{
  streaming_message_t *sm;
  size_t n, cut = 0;

  while (ts->ts_qbytes > max && (sm = TAILQ_FIRST(&ts->ts_q)) != NULL) {
    TAILQ_REMOVE(&ts->ts_q, sm, sm_link);
    n = pktbuf_len(sm->sm_data);
    ts->ts_qbytes -= MIN(n, ts->ts_qbytes);
    cut += n;
    streaming_msg_free(sm);
  }
  return cut;
}

/* the hold is given up - no start point in it, or none to find: what is
 * passed on as it is, is the newest of it, and no more than a consumer's
 * queue takes. (All of it went on: up to 24 MiB at once into a queue of
 * 6 MB, which kept the oldest part and dropped the rest without a word -
 * a hole of seconds between an old start and the live stream) */
static void
tss_pass_newest(dvbbuffer_tsstart_t *ts)
{
  const size_t cut = tss_drop_oldest(ts, DVBBUFFER_START_BURST);

  if (cut)
    tvhdebug(LS_DVBBUFFER, "live start (TS): the oldest %zu kB of the hold left out, "
             "%zu kB passed", cut / 1024, ts->ts_qbytes / 1024);
  tss_flush(ts, 1);
}

/* first PES at or after the cut on this audio/subtitle PID */
static inline int
tss_starts(dvbbuffer_tsstart_t *ts, const uint8_t *p)
{
  int64_t pts;

  if (!tss_pusi(p))
    return 0;
  pts = tss_pes_pts(p, NULL);
  return pts >= 0 && dvbbuffer_ts_diff(pts, ts->ts_cut) >= 0;
}

static inline void
tss_set_started(dvbbuffer_tsstart_t *ts, int pid)
{
  ts->ts_started[pid >> 3] |= 1 << (pid & 7);
}

static inline int
tss_is_started(dvbbuffer_tsstart_t *ts, int pid)
{
  return (ts->ts_started[pid >> 3] >> (pid & 7)) & 1;
}

/* live edge: up to where the video and the first audio PID are held (a TS
 * player waits for these, not for further audio tracks); -1 = none */
static int64_t
tss_edge(const dvbbuffer_tsstart_t *ts, const tss_pkts_t *pk)
{
  int64_t vtop = -1, atop = -1, pts;
  int i, pid;

  for (i = 0; i < pk->n; i++) {
    pid = tss_pid(pk->p[i]);
    if ((pid != ts->ts_vpid && pid != ts->ts_apid) || !tss_pusi(pk->p[i]))
      continue;
    if ((pts = tss_pes_pts(pk->p[i], NULL)) < 0)
      continue;
    if (pid == ts->ts_vpid) {
      if (vtop < 0 || dvbbuffer_ts_diff(pts, vtop) > 0)
        vtop = pts;
    } else if (atop < 0 || dvbbuffer_ts_diff(pts, atop) > 0) {
      atop = pts;
    }
  }
  if (vtop < 0)
    return atop;
  if (atop < 0 || dvbbuffer_ts_diff(vtop, atop) < 0)
    return vtop;
  return atop;
}

/* the start: the newest keyframe (audio PES) of the lead PID at least the
 * lag behind the edge, else the oldest one; -1 = none, *kpts its PTS */
static int
tss_find_key(dvbbuffer_tsstart_t *ts, tss_pkts_t *pk, int64_t edge, int64_t *kpts)
{
  int64_t pts, lag = (int64_t)dvbbuffer_conf.start_lag_ms * 90;
  int i, key = -1, oldest = -1, npes = 0, nrap[3] = { 0, 0, 0 }, r;

  for (i = 0; edge >= 0 && i < pk->n; i++) {
    if (tss_pid(pk->p[i]) != ts->ts_lead || !tss_pusi(pk->p[i]) ||
        (pts = tss_pes_pts(pk->p[i], NULL)) < 0)
      continue;
    npes++;
    if (ts->ts_vpid >= 0) {
      r = tss_keyframe(ts, pk, i);
      nrap[r]++;
      if (r != RAP_YES)
        continue;
    }
    if (oldest < 0)
      oldest = i;
    if (dvbbuffer_ts_diff(edge, pts) >= lag) {
      key = i;
      *kpts = pts;
    }
  }
  if (key < 0 && oldest >= 0) {
    key = oldest;
    *kpts = tss_pes_pts(pk->p[key], NULL);
  }
  if (key < 0)
    tvhtrace(LS_DVBBUFFER, "live start (TS): no start point in %d packets (%d lead PES, "
             "keyframes yes %d no %d unknown %d)", pk->n, npes, nrap[RAP_YES], nrap[RAP_NO],
             nrap[RAP_UNKNOWN]);
  return key;
}

/* A packet of an audio, subtitle or teletext PID after the key: the PID begins
 * with its first PES that belongs to the start. Before that, only its PCR
 * passes. */
static int
tss_begins(dvbbuffer_tsstart_t *ts, const uint8_t *p)
{
  int pid = tss_pid(p);

  if (!tss_is_started(ts, pid)) {
    if (!tss_starts(ts, p))
      return pid == ts->ts_pcr && tss_has_pcr(p) ? TSS_PCR : TSS_DROP;
    tss_set_started(ts, pid);
  }
  return TSS_PASS;
}

/* Decides what passes of the held packet i (TSS_*): audio, subtitles and
 * teletext from their first PES that belongs to the start, everything else from
 * the key on. */
static int
tss_passes(dvbbuffer_tsstart_t *ts, const uint8_t *p, int i, int key, int *ttx)
{
  int pid = tss_pid(p), pass;

  switch (ts->ts_kind[pid]) {
  case K_TTX:
  case K_AUDIO:
  case K_SUB:
    if (pid == ts->ts_lead) {
      if (i < key)
        return TSS_DROP;
      tss_set_started(ts, pid);
      return TSS_PASS;
    }
    pass = tss_begins(ts, p);
    if (pass == TSS_PCR && i < key)
      return TSS_DROP;
    if (pass == TSS_PASS && ts->ts_kind[pid] == K_TTX)
      (*ttx)++;
    return pass;
  default:
    /* video, PCR, the rest; PAT/PMT before the start went first */
    return i >= key ? TSS_PASS : TSS_DROP;
  }
}

/* The continuity counter for the packets that keep only their PCR: the value
 * before the first whole packet of the PID, if that one is already held; -1 =
 * not known */
static int
tss_find_pcr_cc(dvbbuffer_tsstart_t *ts, const tss_pkts_t *pk)
{
  int i;

  for (i = 0; i < pk->n; i++)
    if (tss_pid(pk->p[i]) == ts->ts_pcr && tss_starts(ts, pk->p[i]))
      return (pk->p[i][3] - 1) & 0x0f;
  return -1;
}

/* PAT and PMT before the start, then what passes; the number passed, -1 =
 * out of memory; *notes: what was missing (log line) */
static int
tss_emit(dvbbuffer_tsstart_t *ts, tss_pkts_t *pk, int key, int *ttx, char *notes, size_t nsize)
{
  tss_out_t *o;
  uint8_t *done;
  size_t l = 0;
  int i, pid, pat = -1, pmt = -1, sent, pass;

  /* the last PAT and PMT section before it */
  for (i = 0; i < key; i++) {
    if (!tss_pusi(pk->p[i]))
      continue;
    pid = tss_pid(pk->p[i]);
    if (pid == 0)
      pat = i;
    else if (pid == ts->ts_pmt)
      pmt = i;
  }
  o = malloc(sizeof(*o));
  done = calloc(1, pk->n);
  if (o == NULL || done == NULL) {
    free(o);
    free(done);
    return -1;
  }
  o->ts = ts;
  o->n = o->sent = 0;
  notes[0] = '\0';
  if (pat >= 0) {
    tss_out_section(o, pk, pat, 0, done);
  } else if (ts->ts_sid > 0 && ts->ts_pmt > 0 && ts->ts_pmt < 8192) {
    tss_out_pat(o, ts->ts_sid, ts->ts_tsid, ts->ts_pmt);
    tvh_strlcatf(notes, nsize, l, ", PAT made");
  } else {
    tvh_strlcatf(notes, nsize, l, ", no PAT");
  }
  if (pmt < 0)
    tvh_strlcatf(notes, nsize, l, ", no PMT");
  tss_out_section(o, pk, pmt, ts->ts_pmt, done);
  ts->ts_pcr_cc = tss_find_pcr_cc(ts, pk);
  for (i = 0; i < pk->n; i++) {
    if (done[i])
      continue;
    pass = tss_passes(ts, pk->p[i], i, key, ttx);
    if (pass == TSS_PASS)
      tss_out_add(o, pk->p[i]);
    else if (pass == TSS_PCR)
      tss_out_pcr(o, pk->p[i]);
  }
  tss_out_flush(o);
  sent = o->sent;
  free(o);
  free(done);
  return sent;
}

/*
 * Real time reached: pass the held TS on from the start point.
 * 0 = no keyframe held yet (video), keep holding
 */
static int
tss_release(dvbbuffer_tsstart_t *ts, int64_t now)
{
  tss_pkts_t pk;
  int64_t edge, kpts = -1;
  char notes[32];
  int key, sent, ttx = 0;

  if (!tss_index(ts, &pk)) {
    tss_flush(ts, 1);
    ts->ts_armed = ts->ts_need_key = 0;
    return 1;
  }
  edge = tss_edge(ts, &pk);
  if ((key = tss_find_key(ts, &pk, edge, &kpts)) < 0) {
    free(pk.p);
    return 0;
  }
  ts->ts_cut = kpts;
  ts->ts_cut_until = now + DVBBUFFER_START_CUT;
  memset(ts->ts_started, 0, sizeof(ts->ts_started));
  if ((sent = tss_emit(ts, &pk, key, &ttx, notes, sizeof(notes))) < 0) {
    /* out of memory: as it is */
    free(pk.p);
    tss_flush(ts, 1);
    ts->ts_armed = ts->ts_need_key = 0;
    return 1;
  }
  tvhdebug(LS_DVBBUFFER, "live start (TS) at the %s %"PRId64" ms behind live: "
           "%d of %d packets passed (%d teletext)%s, held %"PRId64" ms",
           ts->ts_vpid >= 0 ? "keyframe" : "audio PES",
           dvbbuffer_ts_diff(edge, kpts) / 90, sent, pk.n, ttx, notes,
           (now - ts->ts_first) / 1000);
  free(pk.p);
  tss_flush(ts, 0);
  ts->ts_armed = ts->ts_need_key = 0;
  return 1;
}

/* just started: audio/subtitle/teletext PIDs not begun yet wait for their
 * first PES at the start (sent late in the mux); each packet is decided before the
 * started bit of its PID changes, so what comes before that PES in the same
 * block is dropped too */
static void
tss_cut_live(dvbbuffer_tsstart_t *ts, streaming_message_t *sm)
{
  pktbuf_t *pb = sm->sm_data;
  const uint8_t *p, *q, *start, *end;
  tss_out_t *o = NULL;
  int k, pass;

  start = pktbuf_ptr(pb);
  end = start + pktbuf_len(pb);
  for (p = start; p + 188 <= end; p += 188) {
    k = ts->ts_kind[tss_pid(p)];
    pass = k == K_AUDIO || k == K_SUB || k == K_TTX ? tss_begins(ts, p) : TSS_PASS;
    if (o == NULL) {
      if (pass == TSS_PASS)
        continue;
      /* the first packet that does not pass unchanged: copy from here on */
      if ((o = malloc(sizeof(*o))) == NULL) {
        streaming_target_deliver2(ts->ts_output, sm);
        return;
      }
      o->ts = ts;
      o->n = o->sent = 0;
      for (q = start; q < p; q += 188)
        tss_out_add(o, q);
    }
    if (pass == TSS_PASS)
      tss_out_add(o, p);
    else if (pass == TSS_PCR)
      tss_out_pcr(o, p);
  }
  if (o == NULL) {
    streaming_target_deliver2(ts->ts_output, sm);
    return;
  }
  tss_out_flush(o);
  free(o);
  streaming_msg_free(sm);
}

/* 1 = the PID is in it, 2 = a PES of it starts there */
static int
tss_has_pid(pktbuf_t *pb, int pid)
{
  const uint8_t *p = pktbuf_ptr(pb), *end = p + pktbuf_len(pb);
  int r = 0;

  for (; p + 188 <= end; p += 188)
    if (tss_pid(p) == pid) {
      if (tss_pusi(p))
        return 2;
      r = 1;
    }
  return r;
}

/* a packet of the PID with its payload scrambled (transport_scrambling_control) */
static int
tss_scrambled(pktbuf_t *pb, int pid)
{
  const uint8_t *p = pktbuf_ptr(pb), *end = p + pktbuf_len(pb);

  for (; p + 188 <= end; p += 188)
    if (tss_pid(p) == pid && (p[3] & 0xc0) != 0)
      return 1;
  return 0;
}

/* the newest PTS of a PES of the PID in the message, -1 = none */
static int64_t
tss_lead_pts(pktbuf_t *pb, int pid)
{
  const uint8_t *p = pktbuf_ptr(pb), *end = p + pktbuf_len(pb);
  int64_t top = -1, pts;

  for (; p + 188 <= end; p += 188)
    if (tss_pid(p) == pid && tss_pusi(p) && (pts = tss_pes_pts(p, NULL)) >= 0 &&
        (top < 0 || dvbbuffer_ts_diff(pts, top) > 0))
      top = pts;
  return top;
}

/* how far the lead runs ahead of the clock since its first PES */
static void
tss_progress(dvbbuffer_tsstart_t *ts, pktbuf_t *pb, int64_t now)
{
  int64_t pts = tss_lead_pts(pb, ts->ts_lead), ahead;

  if (pts < 0)
    return;
  if (ts->ts_pts0 < 0) {
    ts->ts_pts0 = ts->ts_pts_top = pts;
    ts->ts_wall0 = ts->ts_ahead_at = now;
    ts->ts_ahead = 0;
    return;
  }
  if (dvbbuffer_ts_diff(pts, ts->ts_pts_top) > 0)
    ts->ts_pts_top = pts;
  ahead = dvbbuffer_ts_diff(ts->ts_pts_top, ts->ts_pts0) * 100 / 9 - (now - ts->ts_wall0);
  if (ahead > ts->ts_ahead + TSS_AHEAD_STEP) {
    ts->ts_ahead = ahead;
    ts->ts_ahead_at = now;
  }
}

/* the backlog is out: the lead ran ahead of the clock and has kept its
 * distance since */
static inline int
tss_caught_up(const dvbbuffer_tsstart_t *ts, int64_t now)
{
  return ts->ts_ahead >= TSS_AHEAD_MIN && now - ts->ts_ahead_at >= TSS_STEADY;
}

static int
tss_vtype(streaming_component_type_t type)
{
  switch (type) {
  case SCT_MPEG2VIDEO: return V_MPEG2;
  case SCT_H264:       return V_H264;
  case SCT_HEVC:       return V_HEVC;
  default:             return V_UNKNOWN;
  }
}

static void
tss_arm(dvbbuffer_tsstart_t *ts, const streaming_start_t *ss)
{
  const streaming_start_component_t *ssc;
  int i, audio = -1;

  tss_flush(ts, 0);
  ts->ts_armed = ts->ts_need_key = 0;
  ts->ts_try = 0;
  ts->ts_cut = -1;
  ts->ts_vpid = ts->ts_lead = -1;
  ts->ts_vtype = V_UNKNOWN;
  ts->ts_pcr = ts->ts_pcr_cc = -1;
  ts->ts_last = 0;
  ts->ts_lead_seen = 0;
  ts->ts_scr = 0;
  ts->ts_pts0 = ts->ts_pts_top = -1;
  ts->ts_wall0 = ts->ts_ahead = ts->ts_ahead_at = 0;
  memset(ts->ts_kind, 0, sizeof(ts->ts_kind));
  /* only a start with the ring backlog (not a restart, not a cold mux) */
  if (!ts->ts_live || !ss->ss_dvbbuffer || !dvbbuffer_running || !dvbbuffer_conf.enabled)
    return;
  ts->ts_pmt = ss->ss_pmt_pid;
  ts->ts_pcr = ss->ss_pcr_pid;
  ts->ts_sid = ss->ss_service_id;
  ts->ts_tsid = ss->ss_si.si_dvb_ids ? ss->ss_si.si_tsid : -1;
  for (i = 0; i < ss->ss_num_components; i++) {
    ssc = &ss->ss_components[i];
    if (ssc->ssc_disabled || ssc->es_pid <= 0 || ssc->es_pid >= 8192)
      continue;
    if (SCT_ISVIDEO(ssc->es_type)) {
      if (ts->ts_vpid < 0) {
        ts->ts_vpid = ssc->es_pid;
        ts->ts_vtype = tss_vtype(ssc->es_type);
      }
      ts->ts_kind[ssc->es_pid] = K_VIDEO;
    } else if (SCT_ISAUDIO(ssc->es_type)) {
      ts->ts_kind[ssc->es_pid] = K_AUDIO;
      if (audio < 0)
        audio = ssc->es_pid;
    } else if (ssc->es_type == SCT_TELETEXT) {
      ts->ts_kind[ssc->es_pid] = K_TTX;
    } else if (SCT_ISSUBTITLE(ssc->es_type)) {
      ts->ts_kind[ssc->es_pid] = K_SUB;
    }
  }
  ssc = dvbbuffer_start_lead(ss, 1);
  ts->ts_lead = ssc ? ssc->es_pid : -1;
  ts->ts_apid = audio;
  ts->ts_armed = ts->ts_lead >= 0;
}

/* holding since the start: the TS waits until it arrives in real time */
static void
tss_hold(dvbbuffer_tsstart_t *ts, streaming_message_t *sm)
{
  int64_t now = getmonoclock();
  int lead;

  if (TAILQ_EMPTY(&ts->ts_q))
    ts->ts_first = now;
  TAILQ_INSERT_TAIL(&ts->ts_q, sm, sm_link);
  ts->ts_qbytes += pktbuf_len(sm->sm_data);
  lead = tss_has_pid(sm->sm_data, ts->ts_lead);
  /* the service is passed on scrambled (a profile without descrambling):
   * the PES of the lead, PTS and keyframe are encrypted, there is no start
   * to find - it is passed on as it is, not after the safety time: when
   * its backlog is through. That comes chunk on chunk within some ten
   * milliseconds; the first chunk after a gap is live, and so is what
   * comes TSS_STEADY later. Of the backlog the newest goes on
   * (tss_pass_newest), not all of it into the consumer's queue */
  if (lead && !ts->ts_scr && tss_scrambled(sm->sm_data, ts->ts_lead)) {
    tvhdebug(LS_DVBBUFFER, "live start (TS): the lead PID %d comes scrambled, "
             "no start point to find", ts->ts_lead);
    ts->ts_scr = now;
  }
  if (ts->ts_scr) {
    if ((ts->ts_last && now - ts->ts_last >= DVBBUFFER_START_GAP) ||
        now - ts->ts_scr >= TSS_STEADY) {
      tss_pass_newest(ts);
      ts->ts_armed = ts->ts_need_key = 0;
      ts->ts_scr = 0;
      return;
    }
    /* (held meanwhile: no more than will be passed) */
    tss_drop_oldest(ts, DVBBUFFER_START_BURST);
    ts->ts_last = now;
    return;
  }
  if (lead == 2)
    tss_progress(ts, sm->sm_data, now);
  if (ts->ts_need_key) {
    /* a keyframe starts with a PES of the lead; each look goes through the
     * whole hold, so not at every PES */
    if (lead == 2 && now - ts->ts_try >= TSS_RETRY) {
      ts->ts_try = now;
      tss_release(ts, now);
    }
  } else if (ts->ts_lead_seen &&
             (now - ts->ts_last >= DVBBUFFER_START_GAP || tss_caught_up(ts, now)) &&
             !tss_release(ts, now)) {
    ts->ts_need_key = 1;
  }
  if (lead)
    ts->ts_lead_seen = 1;
  ts->ts_last = now;
  if (!ts->ts_armed)
    return;
  /* The backlog may be larger than what is held here: many seconds of a service
   * with a high bit rate. The start point is near the end, so the oldest part
   * is dropped. */
  tss_drop_oldest(ts, TSS_MAXBYTES);
  /* safety: something else than a backlog burst - pass it as it is */
  if (now - ts->ts_first > dvbbuffer_hold_time()) {
    tvhdebug(LS_DVBBUFFER, "live start (TS): no start point after %"PRId64" ms in "
             "%zu kB, the newest passed as they are", (now - ts->ts_first) / 1000,
             ts->ts_qbytes / 1024);
    tss_pass_newest(ts);
    ts->ts_armed = ts->ts_need_key = 0;
  }
}

/* the lead PID is in the start (a restart keeps holding for it) */
static int
tss_has_lead(const dvbbuffer_tsstart_t *ts, const streaming_start_t *ss)
{
  int i;

  for (i = 0; i < ss->ss_num_components; i++)
    if (ss->ss_components[i].es_pid == ts->ts_lead &&
        !ss->ss_components[i].ssc_disabled)
      return 1;
  return 0;
}

static void
tss_input(void *opaque, streaming_message_t *sm)
{
  dvbbuffer_tsstart_t *ts = opaque;

  switch (sm->sm_type) {
  case SMT_MPEGTS:
    if (ts->ts_armed) {
      tss_hold(ts, sm);
      return;
    }
    if (ts->ts_cut >= 0 && getmonoclock() > ts->ts_cut_until)
      ts->ts_cut = -1;
    if (ts->ts_cut >= 0) {
      tss_cut_live(ts, sm);
      return;
    }
    break;
  case SMT_START:
    /* a restart while the backlog is held: keep holding - and say so, as
     * start.c does (the start that follows says no backlog, and a consumer
     * after this filter may have seen none before). A copy: the message
     * may be shared with other subscriptions of the service */
    if (ts->ts_restart && ts->ts_armed && tss_has_lead(ts, sm->sm_data)) {
      streaming_start_t *ss = sm->sm_data;
      ts->ts_restart = 0;
      if (!ss->ss_dvbbuffer) {
        ss = streaming_start_copy(ss);
        ss->ss_dvbbuffer = 1;
        streaming_start_unref(sm->sm_data);
        sm->sm_data = ss;
      }
      break;
    }
    ts->ts_restart = 0;
    tss_arm(ts, sm->sm_data);
    break;
  case SMT_STOP:
    if (ts->ts_armed && sm->sm_code == SM_CODE_SOURCE_RECONFIGURED) {
      tvhdebug(LS_DVBBUFFER, "live start (TS): the streams restart, %zu kB held "
               "stay held", ts->ts_qbytes / 1024);
      ts->ts_restart = 1;
      break;
    }
    tss_flush(ts, 0);
    ts->ts_armed = ts->ts_need_key = 0;
    ts->ts_cut = -1;
    break;
  default:
    break;
  }
  streaming_target_deliver2(ts->ts_output, sm);
}

static htsmsg_t *
tss_input_info(void *opaque, htsmsg_t *list)
{
  dvbbuffer_tsstart_t *ts = opaque;
  streaming_target_t *st = ts->ts_output;

  htsmsg_add_str(list, NULL, "dvbbuffer live start (TS) input");
  return st->st_ops.st_info(st->st_opaque, list);
}

static streaming_ops_t tss_input_ops = {
  .st_cb   = tss_input,
  .st_info = tss_input_info
};

streaming_target_t *
dvbbuffer_ts_start_create(streaming_target_t *output, int live)
{
  dvbbuffer_tsstart_t *ts = calloc(1, sizeof(*ts));

  if (ts == NULL)
    return output;    /* no live start (the chain destroys only a filter) */
  ts->ts_output = output;
  ts->ts_live = live;
  ts->ts_vpid = ts->ts_lead = ts->ts_pcr = ts->ts_pcr_cc = -1;
  ts->ts_cut = -1;
  TAILQ_INIT(&ts->ts_q);
  streaming_target_init(&ts->ts_input, &tss_input_ops, ts, 0);
  return &ts->ts_input;
}

void
dvbbuffer_ts_start_destroy(streaming_target_t *st)
{
  dvbbuffer_tsstart_t *ts = (dvbbuffer_tsstart_t *)st;

  if (ts == NULL)
    return;
  tss_flush(ts, 0);
  free(ts);
}
