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
#include "input/mpegts/mpegts_decap.h"

#include <stdarg.h>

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

/* the service of the mux whose PMT has all these PIDs as its streams - ones
 * tvheadend makes nothing of, or takes for something by their stream type
 * (a DAB ensemble under the private type 0x80): what is unpacked from them
 * is carried in it. 0: none (or more than one - no service is told then) */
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

void
mpegts_decap_pmt_stream
  ( mpegts_service_t *s, uint16_t pid, uint8_t stream_type, const uint8_t *desc, size_t desc_len )
{
  const decap_stage_t *const *st;
  char address[sizeof(s->s_announced[0].address)];
  int i;

  for (st = decap_stages(); *st; st++) {
    if ((*st)->in != DECAP_TS || !DECAP_STAGE_HAS(*st, pmt_stream))
      continue;
    address[0] = '\0';
    if (!(*st)->pmt_stream(pid, stream_type, desc, desc_len, address, sizeof(address)))
      continue;
    address[sizeof(address) - 1] = '\0';
    if (s->s_announced_count >= MPEGTS_SERVICE_ANNOUNCED)
      return;
    i = s->s_announced_count++;
    s->s_announced[i].pid = pid;
    s->s_announced[i].stage = *st;
    strlcpy(s->s_announced[i].address, address, sizeof(s->s_announced[i].address));
    tvhdebug(LS_DECAP, "%s - PID %d of its PMT (stream type 0x%02X): %s %s",
             s->s_nicename, pid, stream_type, (*st)->name, address);
  }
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
