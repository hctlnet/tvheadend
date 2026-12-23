/*
 *  Tvheadend - the stages that unpack a sub-mux out of its parent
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

#ifndef __TVH_MPEGTS_DECAP_H__
#define __TVH_MPEGTS_DECAP_H__

#include <tvh_decap_host.h>

/*
 * A sub-mux is a transport stream inside another mux: an input stream of a
 * multistream transponder, the TS in the datagrams of an MPE PID, a DAB
 * ensemble. What unpacks it is a chain of stages (tvh-decap): each turns
 * one kind of stream into another, the last one gives the TS. The stages
 * are those built into that library and those of its plugins, shared
 * libraries in a directory; tvheadend knows none of them by name - but for
 * a few things the interface does not tell: an input stream of a
 * transponder is "bbf-ts stream=<n>" (mpegts_submux.c), "t2mi" names its
 * PIDs and PLPs, and the frequency of an SDR carrier is the "khz=<n>" at
 * the start of the address of its first stage (dvb_mux_sdr_chain_freq).
 */

/* the stages there are: the plugins of plugindir are loaded (NULL: of the
 * directory the library was installed with) */
void mpegts_decap_init ( const char *plugindir );
void mpegts_decap_done ( void );

/* what tvheadend offers a stage: its log (subsystem decap) and its clock */
extern const decap_host_t mpegts_decap_host;

/* "TS", "GS", "IP" or "IQ" */
const char *mpegts_decap_kind_name ( decap_kind_t kind );

/*
 * What a mux gives the stages, for its sub-muxes and for its probe - the
 * same for both, or the chains a probe finds do not fit the sub-muxes made
 * of them: its kind, the PIDs it comes in, the packets of a BBFrame or
 * sample source, the subscription that delivers them
 */
struct mpegts_service;
struct profile_chain;
struct streaming_target;
struct th_subscription;

/* its transport stream (a sub-mux is the TS at the end of its chain), the
 * BBFrames of a transponder tuned for them, the samples of a window of a
 * radio */
decap_kind_t mpegts_decap_mux_kind ( mpegts_mux_t *mm );

/* the PIDs that carry what a mux of this kind gives: that of its BBFrames,
 * of its samples, all of a TS */
void mpegts_decap_kind_pids ( decap_kind_t kind, mpegts_apids_t *pids );

/* packets of a mux for its BBFrames (gs) or its samples (iq; the other
 * NULL): those of their PID go to the source. How many did */
size_t mpegts_decap_source_packets
  ( decap_gs_source_t *gs, decap_iq_source_t *iq, const uint8_t *data, size_t len );

/* a subscription that delivers into st, through prch: on svc, a service of
 * the mux (its streams, descrambled - "no access" keeps it up), else on the
 * mux itself for pids. It starts now (ONESHOT: as a new one it would wait
 * for the next run of the scheduler), then it is one like the others: it
 * moves to another tuner when it loses its own. flags: those of the client
 * it is for, besides MPEGTS. NULL: none, *error why (prch is closed by the
 * caller either way) */
struct th_subscription *mpegts_decap_subscribe
  ( struct profile_chain *prch, struct streaming_target *st, mpegts_mux_t *mm,
    struct mpegts_service *svc, mpegts_apids_t *pids, int weight, int flags,
    const char *title, const char *name, int *error );

/* a stream of the PMT of a service that tvheadend makes nothing of - its
 * PID, stream type and descriptors: a stage that takes a TS and tells it as
 * its own makes the service announce it (s_announced; with s_stream_mutex).
 * scrambled: the PMT has a CA descriptor for the stream or its program */
void mpegts_decap_pmt_stream
  ( struct mpegts_service *s, uint16_t pid, uint8_t stream_type,
    const uint8_t *desc, size_t desc_len, int scrambled );

/* the service of a mux whose PMT lists all these PIDs as its streams (what
 * is unpacked from them is carried in it), 0: none, or more than one */
uint16_t mpegts_decap_service_of_pids ( mpegts_mux_t *mm, const uint16_t *pids, int n );

/* the first stage of the chain of a sub-mux - the one that takes what its
 * parent gives - and the address of that stage (into address); NULL: no
 * sub-mux, or its chain is none for its parent (mpegts_submux.c) */
const decap_stage_t *mpegts_submux_first_stage
  ( const mpegts_mux_t *sub, char *address, size_t len );

/* A chain on what mm gives that ends with another kind than a sub-mux does
 * (want: IP datagrams, for a capture of them - mpegts_pcap.c): its stages,
 * each known, each takes what the one before gives, and their addresses -
 * max of them at most. The addresses point into *copy, the caller's to
 * free. Returns how many stages, -1 and why (mpegts_submux.c) */
int mpegts_submux_chain_stages
  ( mpegts_mux_t *mm, const char *text, decap_kind_t want, const decap_stage_t **stage,
    const char **address, int max, char **copy, char *err, size_t errlen );
/* station logos a stream sends (mpegts_logo.c): what the last stage of a
 * sub-mux has beside its stream, from the thread that feeds it */
void mpegts_logo_side ( const tvh_uuid_t *mux, const decap_side_t *side );

#endif /* __TVH_MPEGTS_DECAP_H__ */
