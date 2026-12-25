/*
 *  API - the stages that unpack a sub-mux out of its parent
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
#include "access.h"
#include "api.h"
#include "input.h"
#include "subscriptions.h"
#include "input/mpegts/mpegts_network_scan.h"
#include "input/mpegts/mpegts_decap.h"

/* the stages there are, in the order they were registered: built in first */
static int
api_decap_stage_list
  ( access_t *perm, void *opaque, const char *op, htsmsg_t *args, htsmsg_t **resp )
{
  const decap_stage_t *const *s;
  const char *origin;
  htsmsg_t *l = htsmsg_create_list();
  htsmsg_t *e;

  for (s = decap_stages(); *s; s++) {
    origin = decap_stage_origin(*s);
    e = htsmsg_create_map();
    htsmsg_add_str(e, "name", (*s)->name);
    htsmsg_add_str(e, "title", (*s)->title);
    htsmsg_add_str(e, "in", mpegts_decap_kind_name((*s)->in));
    htsmsg_add_str(e, "out", mpegts_decap_kind_name((*s)->out));
    if (origin)
      htsmsg_add_str(e, "plugin", origin);
    htsmsg_add_bool(e, "in_pids", DECAP_STAGE_HAS(*s, in_pids));
    htsmsg_add_bool(e, "out_pids", DECAP_STAGE_HAS(*s, out_pids));
    htsmsg_add_bool(e, "side", DECAP_STAGE_HAS(*s, side));
    /* the ids of the TS it gives the stage makes up itself: not of the signal */
    htsmsg_add_bool(e, "made_tsid", (DECAP_STAGE_VALUE(*s, made) & DECAP_MADE_TSID) != 0);
    htsmsg_add_bool(e, "made_onid", (DECAP_STAGE_VALUE(*s, made) & DECAP_MADE_ONID) != 0);
#ifdef DECAP_MADE_NOTHING
    /* it is only used by a probe, which learns the names of streams from it */
    htsmsg_add_bool(e, "names_only", (DECAP_STAGE_VALUE(*s, made) & DECAP_MADE_NOTHING) != 0);
#endif
    /* how long it may take to its first packet (a scan waits that long) */
    if (DECAP_STAGE_VALUE(*s, start_ms))
      htsmsg_add_u32(e, "start_ms", DECAP_STAGE_VALUE(*s, start_ms));
    htsmsg_add_msg(l, NULL, e);
  }
  *resp = htsmsg_create_map();
  htsmsg_add_msg(*resp, "entries", l);
  return 0;
}

/* a probe of a mux, by hand: "apply" (default 1) makes the sub-muxes of
 * what it finds; it ends by itself, decap/probe/result tells the finds */
static int
api_decap_probe_start
  ( access_t *perm, void *opaque, const char *op, htsmsg_t *args, htsmsg_t **resp )
{
  const char *uuid = htsmsg_get_str(args, "uuid");
  mpegts_mux_t *mm;
  int r;

  if (uuid == NULL)
    return EINVAL;
  tvh_mutex_lock(&global_lock);
  mm = mpegts_mux_find(uuid);
  r = mm ? mpegts_probe_start(mm, SUBSCRIPTION_PRIO_SCAN_USER, htsmsg_get_bool_or_default(args, "apply", 1))
         : ENOENT;
  tvh_mutex_unlock(&global_lock);
  if (r == 0)
    *resp = htsmsg_create_map();
  return r ? EINVAL : 0;
}

/* what the last probe of a mux found; "running" while one looks */
static int
api_decap_probe_result
  ( access_t *perm, void *opaque, const char *op, htsmsg_t *args, htsmsg_t **resp )
{
  const char *uuid = htsmsg_get_str(args, "uuid");
  mpegts_mux_t *mm;

  if (uuid == NULL)
    return EINVAL;
  tvh_mutex_lock(&global_lock);
  mm = mpegts_mux_find(uuid);
  if (mm == NULL) {
    tvh_mutex_unlock(&global_lock);
    return ENOENT;
  }
  *resp = htsmsg_create_map();
  htsmsg_add_bool(*resp, "running", mm->mm_probe != NULL);
  htsmsg_add_msg(*resp, "entries", mm->mm_probe_finds ? htsmsg_copy(mm->mm_probe_finds)
                                                       : htsmsg_create_list());
  tvh_mutex_unlock(&global_lock);
  return 0;
}

/* a sub-mux of a mux by hand: "chain" from the stream of the mux to the TS
 * ("stage address / stage address"), "label" optional; it is scanned at
 * once. The new uuid */
static int
api_decap_submux_create
  ( access_t *perm, void *opaque, const char *op, htsmsg_t *args, htsmsg_t **resp )
{
  const char *uuid = htsmsg_get_str(args, "uuid");
  const char *text = htsmsg_get_str(args, "chain");
  const char *label = htsmsg_get_str(args, "label");
  mpegts_mux_t *mm, *sub;
  char err[160], ubuf[UUID_HEX_SIZE];
  char *chain;
  int r = 0;

  if (uuid == NULL || text == NULL || text[0] == '\0')
    return EINVAL;
  /* (in the spelling of the probe, which finds its sub-mux by it) */
  if ((chain = mpegts_submux_chain_canon(text)) == NULL)
    return ENOMEM;
  tvh_mutex_lock(&global_lock);
  mm = mpegts_mux_find(uuid);
  /* why a sub-mux is not made goes back in the answer ("error"), as for a
   * blindscan: the user typed the chain */
  if (mm == NULL) {
    r = ENOENT;
  /* (a key is not told in the log: the chain is not named) */
  } else if (mpegts_submux_chain_has_key(chain)) {
    tvhwarn(LS_DECAP, "%s - no sub-mux: a key in its chain (the CA client gives the keys, "
            "the service of the parent descrambles its PIDs)", mm->mm_nicename);
    *resp = htsmsg_create_map();
    htsmsg_add_str(*resp, "error", "no key in a chain: the CA client gives the keys, and the "
                   "service of the parent descrambles its PIDs");
  } else if (mpegts_submux_chain_check(mm, chain, err, sizeof(err))) {
    tvhwarn(LS_DECAP, "%s - no sub-mux \"%s\": %s", mm->mm_nicename, chain, err);
    *resp = htsmsg_create_map();
    htsmsg_add_str(*resp, "error", err);
  } else if (mpegts_submux_find(mm, chain)) {
    tvhwarn(LS_DECAP, "%s - it has the sub-mux \"%s\" already", mm->mm_nicename, chain);
    *resp = htsmsg_create_map();
    htsmsg_add_str(*resp, "error", "the mux has this sub-mux already");
  } else if ((sub = mpegts_submux_create(mm, chain, label && label[0] ? label : NULL)) == NULL) {
    *resp = htsmsg_create_map();
    htsmsg_add_str(*resp, "error", "the network of the mux makes no sub-muxes");
  } else {
    /* its PIDs through the service whose PMT lists them, as for a sub-mux a
     * scan found: descrambled where that is scrambled */
    uint16_t sid = mpegts_submux_chain_new(sub);
    if (sid) {
      tvhinfo(LS_DECAP, "%s - new sub-mux \"%s\" (by hand), carried in the service %d",
              mm->mm_nicename, chain, sid);
    } else {
      tvhinfo(LS_DECAP, "%s - new sub-mux \"%s\" (by hand)", mm->mm_nicename, chain);
    }
    if (sub->mm_enabled == MM_ENABLE)
      mpegts_network_scan_queue_add(sub, SUBSCRIPTION_PRIO_SCAN_USER, SUBSCRIPTION_USERSCAN, 0);
    *resp = htsmsg_create_map();
    htsmsg_add_str(*resp, "uuid", idnode_uuid_as_str(&sub->mm_id, ubuf));
  }
  tvh_mutex_unlock(&global_lock);
  free(chain);
  return r;
}

void
api_decap_init ( void )
{
  static api_hook_t ah[] = {
    { "decap/stage/list",   ACCESS_ADMIN, api_decap_stage_list, NULL },
    { "decap/probe/start",  ACCESS_ADMIN, api_decap_probe_start, NULL },
    { "decap/probe/result", ACCESS_ADMIN, api_decap_probe_result, NULL },
    { "decap/submux/create", ACCESS_ADMIN, api_decap_submux_create, NULL },
    { NULL },
  };

  api_register_all(ah);
}
