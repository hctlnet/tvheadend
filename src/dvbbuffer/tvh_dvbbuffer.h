/*
 *  Tvheadend - instant channel switching
 *  Copyright (C) 2026 L-S-D
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation, either version 3 of the License, or
 *  (at your option) any later version.
 */

#ifndef __TVH_DVBBUFFER_H__
#define __TVH_DVBBUFFER_H__

#include "build.h"

#include <stdint.h>

struct mpegts_mux;
struct mpegts_service;
struct streaming_target;
struct th_subscription;

#if ENABLE_DVBBUFFER

void dvbbuffer_init(void);
void dvbbuffer_done(void);

/* 1 while the module runs (capability "dvbbuffer", configuration tab) */
extern uint32_t dvbbuffer_running;

/* the number of muxes with a ring buffer now */
int dvbbuffer_mux_count(void);

/*
 * The ring buffer of a warm mux sits in front of tvh's input processing
 * (mpegts_input_process(), input thread, mi_output_lock held): every chunk
 * goes into the ring first, tvh then processes it from the ring memory.
 */
typedef struct dvbbuffer_span {
  uint64_t seq, end;
} dvbbuffer_span_t;

/* 1 = process the chunk from the ring, piece by piece (dvbbuffer_mux_span),
   0 = process the chunk itself (no ring, or the chunk is too large) */
int dvbbuffer_mux_feed0(struct mpegts_mux *mm, const uint8_t *tsb, int len,
                        dvbbuffer_span_t *sp);
#define dvbbuffer_mux_feed(mm, tsb, len, sp) \
  ((mm)->mm_dvbbuffer ? dvbbuffer_mux_feed0(mm, tsb, len, sp) : 0)
/* the next piece in one piece of ring memory: bytes, 0 = done */
int dvbbuffer_mux_span(struct mpegts_mux *mm, dvbbuffer_span_t *sp, const uint8_t **data);
/* the same, only the packets of the PIDs in the bitmap pids (8192 bits) */
int dvbbuffer_mux_span_pids(struct mpegts_mux *mm, dvbbuffer_span_t *sp,
                            const uint8_t *pids, const uint8_t **data);
/* the ring holds a backlog for new PID subscriptions (not just tuned) */
int dvbbuffer_mux_backlog_ready(struct mpegts_mux *mm);
/* the backlog for new PID subscriptions, oldest first (read with
   dvbbuffer_mux_span); capids: bitmap (8192 bits) of the ECM PIDs of the
   services they belong to, NULL = none - the backlog then starts at the
   first ECM, the packets before it have no key */
void dvbbuffer_mux_backlog(struct mpegts_mux *mm, dvbbuffer_span_t *sp,
                           const uint8_t *capids);

/* mux property "prebuffer" changed, global_lock held */
void dvbbuffer_mux_prebuffer_notify(void *p, const char *lang);
/* mux property "ecm_prefetch" changed, global_lock held */
void dvbbuffer_mux_prefetch_notify(void *p, const char *lang);

/* a mux or network was enabled or disabled, global_lock held */
void dvbbuffer_mux_enabled_notify(void);

/* a service starts (+1) or stops (-1): mux use for the recently used muxes
   kept warm (LRU), global_lock held */
void dvbbuffer_service_used(struct mpegts_service *s, int delta);
/* the scan of a mux starts (flags: SUBSCRIPTION_*SCAN): its transponder
   counts as a recently used mux too, global_lock held */
void dvbbuffer_mux_scanned(struct mpegts_mux *mm, int flags);
/* a subscription starts (start = 1) or ends (0): muxes are kept warm only
   while a client streams, global_lock held */
void dvbbuffer_subscription(struct th_subscription *s, int start);

/* The size of a start from the ring, in one place. All its data arrives within
 * a few milliseconds, and the queue of a client has to hold it until the client
 * can read it. At most, this is the whole backlog, which is calculated as
 * buffer_sec at 25 Mbit/s: dvbbuffer_backlog_bytes(). This much arrives without
 * the live start (if it is switched off in the profile). A live start passes on
 * the data from its key frame on, which is not much less with a long GOP or a
 * large start_lag_ms. Only if it does not find a key frame does it pass on no
 * more than the newest DVBBUFFER_START_BURST bytes: of TS (tsstart.c) and of
 * parsed packets (start.c, for the other profiles). dvbbuffer_queue_bytes() is
 * the size that a queue needs in all these cases, including the live data that
 * arrives before the client has read the burst. */
#define DVBBUFFER_START_BURST (4u << 20)
size_t dvbbuffer_backlog_bytes(void);
size_t dvbbuffer_queue_bytes(void);

/* how long a start from the ring waits for its first key (monoclock): a
 * live start holds it that long at most, the descrambler keeps its queue
 * big that long */
int64_t dvbbuffer_hold_time(void);
/* ... and the packets the descrambler queues meanwhile at most: the
 * backlog of a scrambled service (6 s of it at most) and the live packets
 * of that time, at 25 Mbit/s */
uint32_t dvbbuffer_backlog_packets(void);

/* live start in front of tsfix (profile chains): after a service start the
   client gets the stream from the newest keyframe at least start_lag_ms
   behind live, not the whole backlog; live = 0: everything passes */
struct streaming_target *dvbbuffer_start_create(struct streaming_target *output, int live);
void dvbbuffer_start_destroy(struct streaming_target *st);
/* the same for raw TS chains (pass profiles), in front of the queue */
struct streaming_target *dvbbuffer_ts_start_create(struct streaming_target *output, int live);
void dvbbuffer_ts_start_destroy(struct streaming_target *st);

#else

static inline void dvbbuffer_init(void) { }
static inline void dvbbuffer_done(void) { }
static inline void dvbbuffer_subscription(struct th_subscription *s, int start) { }
static inline struct streaming_target *
dvbbuffer_start_create(struct streaming_target *output, int live) { return output; }
static inline void dvbbuffer_start_destroy(struct streaming_target *st) { }
static inline struct streaming_target *
dvbbuffer_ts_start_create(struct streaming_target *output, int live) { return output; }
static inline void dvbbuffer_ts_start_destroy(struct streaming_target *st) { }
static inline uint32_t dvbbuffer_backlog_packets(void) { return 0; }
static inline int64_t dvbbuffer_hold_time(void) { return 0; }

#endif

#endif /* __TVH_DVBBUFFER_H__ */
