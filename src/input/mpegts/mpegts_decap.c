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

#include "tvheadend.h"
#include "clock.h"
#include "input.h"
#include "subscriptions.h"
#include "streaming.h"
#include "profile.h"
#include "input/mpegts/mpegts_dvb.h"
#include "input/mpegts/mpegts_decap.h"

#include <stdarg.h>

#if ENABLE_MPEGTS_DVB
/* the PID tvheadend takes the BBFrames of a transponder from is the one the
 * stage for them (bbf-ts) reads: two names of one number of the driver */
_Static_assert(DVB_BBFRAMES_PID == DECAP_GS_PID,
               "DVB_BBFRAMES_PID and DECAP_GS_PID of tvh-decap differ");
#endif

/* a line of a stage: the levels are those of syslog. The level comes from
 * a plugin: tvhlog takes it as an index, so it is bounded (no notify flag,
 * no trace - the plugin has no trace subsystem of its own) */
static void
mpegts_decap_host_log ( void *ctx, int level, const char *fmt, ... )
{
  va_list ap;

  level &= ~LOG_TVH_NOTIFY;
  level = MINMAX(level, LOG_ERR, LOG_DEBUG);
  va_start(ap, fmt);
  tvhlogv(__FILE__, __LINE__, level, LS_DECAP, fmt, &ap);
  va_end(ap);
}

static int64_t
mpegts_decap_host_now ( void *ctx )
{
  return getfastmonoclock();
}

const decap_host_t mpegts_decap_host = {
  .abi    = TVH_DECAP_ABI,
  .size   = sizeof(decap_host_t),
  .log    = mpegts_decap_host_log,
  .now_us = mpegts_decap_host_now,
};

const char *
mpegts_decap_kind_name ( decap_kind_t kind )
{
  switch (kind) {
  case DECAP_TS: return "TS";
  case DECAP_GS: return "GS";
  case DECAP_IP: return "IP";
  case DECAP_IQ: return "IQ";
  }
  return "?";
}

decap_kind_t
mpegts_decap_mux_kind ( mpegts_mux_t *mm )
{
  if (mpegts_mux_is_submux(mm))
    return DECAP_TS;
  if (idnode_is_instance(&mm->mm_id, &dvb_mux_dvbs_class) && ((dvb_mux_t *)mm)->lm_frames)
    return DECAP_GS;
  if (idnode_is_instance(&mm->mm_id, &dvb_mux_sdr_class))
    return DECAP_IQ;
  return DECAP_TS;
}

void
mpegts_decap_kind_pids ( decap_kind_t kind, mpegts_apids_t *pids )
{
  if (kind == DECAP_GS)
    mpegts_pid_add(pids, DVB_BBFRAMES_PID, MPS_WEIGHT_RAW);
  else if (kind == DECAP_IQ)
    mpegts_pid_add(pids, DECAP_IQ_PID, MPS_WEIGHT_RAW);
  else
    pids->all = 1;
}

size_t
mpegts_decap_source_packets
  ( decap_gs_source_t *gs, decap_iq_source_t *iq, const uint8_t *data, size_t len )
{
  size_t n = 0;

  for ( ; len >= 188; data += 188, len -= 188) {
    if (gs) {
      if (data[0] != 0x47 || (((data[1] & 0x1f) << 8) | data[2]) != DVB_BBFRAMES_PID)
        continue;
      decap_gs_source_packet(gs, data);
    } else if (iq) {
      decap_iq_source_packet(iq, data);
    }
    n++;
  }
  return n;
}

th_subscription_t *
mpegts_decap_subscribe
  ( profile_chain_t *prch, streaming_target_t *st, mpegts_mux_t *mm,
    mpegts_service_t *svc, mpegts_apids_t *pids, int weight, int flags,
    const char *title, const char *name, int *error )
{
  th_subscription_t *ths;
  mpegts_service_t *ms;
  int r;

  profile_chain_init(prch, NULL, svc ? (void *)svc : (void *)mm, 0);
  prch->prch_st = st;
  prch->prch_flags = SUBSCRIPTION_MPEGTS;
  flags |= SUBSCRIPTION_MPEGTS | SUBSCRIPTION_ONESHOT;
  if (svc)
    ths = subscription_create_from_service(prch, NULL, weight, title,
                                           flags | SUBSCRIPTION_CONTACCESS,
                                           NULL, NULL, name, error);
  else
    ths = subscription_create_from_mux(prch, NULL, weight, title, flags,
                                       NULL, NULL, name, error);
  if (ths == NULL)
    return NULL;
  ths->ths_flags &= ~SUBSCRIPTION_ONESHOT;
  if (svc)
    return ths;
  ms = (mpegts_service_t *)ths->ths_service;
  r = ms->s_update_pids(ms, pids);
  if (r) {
    subscription_unsubscribe(ths, UNSUBSCRIBE_FINAL);
    if (error)
      *error = SM_CODE_TUNING_FAILED;
    return NULL;
  }
  return ths;
}

/* the service of the mux whose PMT has all these PIDs as its streams - ones
 * tvheadend makes nothing of, or takes for something by their stream type
 * (a DAB ensemble under the private type 0x80): what is unpacked from them
 * is carried in it. Also by the streams its PMT listed when it was read
 * last, kept with the service: a stream of a private type is no component,
 * and before the PMT is read again (after a start) only that tells. 0: none
 * (or more than one - no service is told then) */
uint16_t
mpegts_decap_service_of_pids ( mpegts_mux_t *mm, const uint16_t *pids, int n )
{
  mpegts_service_t *s;
  elementary_stream_t *st;
  uint16_t sid = 0;
  int i, k, has;

  if (n <= 0)
    return 0;
  LIST_FOREACH(s, &mm->mm_services, s_dvb_mux_link) {
    tvh_mutex_lock(&s->s_stream_mutex);
    for (i = 0, has = 1; i < n && has; i++) {
      for (k = 0; k < s->s_other_pids_count && s->s_other_pids[k] != pids[i]; k++)
        ;
      has = k < s->s_other_pids_count;
      if (!has)
        TAILQ_FOREACH(st, &s->s_components.set_all, es_link)
          if (st->es_pid == pids[i]) {
            has = 1;
            break;
          }
      if (!has)
        has = mpegts_service_pmt_lists(s, pids[i]);
    }
    tvh_mutex_unlock(&s->s_stream_mutex);
    if (!has)
      continue;
    if (sid)
      return 0;
    sid = service_id16(s);
  }
  return sid;
}

static void
mpegts_decap_announce
  ( mpegts_service_t *s, uint16_t pid, uint8_t stream_type, const decap_stage_t *st,
    const char *address, const char *why, int guess )
{
  int i;

  /* full: a stream a stage tells takes the place of a guess */
  if (s->s_announced_count >= MPEGTS_SERVICE_ANNOUNCED) {
    for (i = MPEGTS_SERVICE_ANNOUNCED - 1; i >= 0 && (guess || !s->s_announced[i].guess); i--)
      ;
    if (i < 0) {
      tvhdebug(LS_DECAP, "%s - PID %d of its PMT (stream type 0x%02X): %s %s%s - no place left",
               s->s_nicename, pid, stream_type, st->name, address, why);
      return;
    }
  } else
    i = s->s_announced_count++;
  s->s_announced[i].pid = pid;
  s->s_announced[i].stage = st;
  s->s_announced[i].guess = guess;
  strlcpy(s->s_announced[i].address, address, sizeof(s->s_announced[i].address));
  tvhdebug(LS_DECAP, "%s - PID %d of its PMT (stream type 0x%02X): %s %s%s",
           s->s_nicename, pid, stream_type, st->name, address, why);
}

void
mpegts_decap_pmt_stream
  ( mpegts_service_t *s, uint16_t pid, uint8_t stream_type, const uint8_t *desc, size_t desc_len,
    int scrambled )
{
  const decap_stage_t *const *st;
  const decap_stage_t *pid_ts;
  char address[sizeof(s->s_announced[0].address)];
  int told = 0;

  for (st = decap_stages(); *st; st++) {
    if ((*st)->in != DECAP_TS || !DECAP_STAGE_HAS(*st, pmt_stream))
      continue;
    address[0] = '\0';
    if (!(*st)->pmt_stream(pid, stream_type, desc, desc_len, address, sizeof(address)))
      continue;
    address[sizeof(address) - 1] = '\0';
    mpegts_decap_announce(s, pid, stream_type, *st, address, "", 0);
    told = 1;
  }
  /* A stream of a scrambled service that no stage tells and tvheadend makes
   * nothing of may be a TS piped in its PID that nothing says so of (30W
   * 12631 V): where the network asks for it, worth a look through the
   * service - the second look of the probe finds it only when the CA client
   * gives the key and the descrambled packets are a TS. Not streams of
   * sections or DSM-CC: they carry those by their type */
  if (told || !scrambled || pid >= 0x1fff || stream_type == 0x05 ||
      (stream_type >= 0x0a && stream_type <= 0x0d) ||
      s->s_dvb_mux == NULL || !s->s_dvb_mux->mm_network->mn_scrambled_ts_find ||
      (pid_ts = decap_stage_find("pid-ts")) == NULL || pid_ts->in != DECAP_TS)
    return;
  snprintf(address, sizeof(address), "pid=%d", pid);
  mpegts_decap_announce(s, pid, stream_type, pid_ts, address, " (scrambled, to be looked at)", 1);
}

/* a library of the plugin directory: its stages, or why it gave none */
static void
mpegts_decap_plugin_line ( int level, const char *line )
{
  /* (a library that did not load, or a stage of it refused: a warning) */
  tvhlog(level <= LOG_WARNING ? LOG_WARNING : LOG_INFO, LS_DECAP, "plugin %s", line);
}

void
mpegts_decap_init ( const char *plugindir )
{
  const decap_stage_t *const *s;
  const char *origin;
  int n = 0;

  if (plugindir == NULL)
    plugindir = TVH_DECAP_PLUGINDIR;
  if (plugindir[0])
    decap_plugins_load(plugindir, mpegts_decap_plugin_line);
  for (s = decap_stages(); *s; s++, n++) {
    origin = decap_stage_origin(*s);
    tvhdebug(LS_DECAP, "stage %s: %s to %s, %s (%s)", (*s)->name,
             mpegts_decap_kind_name((*s)->in), mpegts_decap_kind_name((*s)->out),
             (*s)->title, origin ? origin : "built in");
  }
  tvhinfo(LS_DECAP, "%d stages for sub-muxes (plugins of %s)", n,
          plugindir[0] ? plugindir : "no directory");
}

void
mpegts_decap_done ( void )
{
  /* the plugins stay loaded: stages may still be named by muxes that go */
}
