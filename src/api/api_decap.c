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

void
api_decap_init ( void )
{
  static api_hook_t ah[] = {
    { "decap/stage/list",   ACCESS_ADMIN, api_decap_stage_list, NULL },
    { "decap/probe/start",  ACCESS_ADMIN, api_decap_probe_start, NULL },
    { "decap/probe/result", ACCESS_ADMIN, api_decap_probe_result, NULL },
    { NULL },
  };

  api_register_all(ah);
}
