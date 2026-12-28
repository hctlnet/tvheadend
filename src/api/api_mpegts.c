/*
 *  tvheadend - API access to MPEGTS system
 *
 *  Copyright (C) 2013 Adam Sutton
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
#include "access.h"
#include "htsmsg.h"
#include "api.h"
#include "input.h"
#include "descrambler/caclient.h"
#if ENABLE_MPEGTS_DVB
#include "input/mpegts/scanfile.h"
#if ENABLE_LINUXDVB_NEUMO
#include "input/mpegts/linuxdvb.h"
#endif
#endif

/*
 * Inputs
 */
static int
api_mpegts_input_network_list
  ( access_t *perm, void *opaque, const char *op, htsmsg_t *args, htsmsg_t **resp )
{
  int i, err = EINVAL;
  const char *uuid;
  mpegts_input_t *mi;
  mpegts_network_t *mn;
  idnode_set_t *is;
  char ubuf[UUID_HEX_SIZE];
  extern const idclass_t mpegts_input_class;

  if (!(uuid = htsmsg_get_str(args, "uuid")))
    return EINVAL;

  tvh_mutex_lock(&global_lock);

  mi = mpegts_input_find(uuid);
  if (!mi)
    goto exit;

  htsmsg_t     *l  = htsmsg_create_list();
  if ((is = mi->mi_network_list(mi))) {
    for (i = 0; i < is->is_count; i++) {
      char buf[256];
      mn = (mpegts_network_t*)is->is_array[i];
      mn->mn_display_name(mn, buf, sizeof(buf));
      htsmsg_add_msg(l, NULL, htsmsg_create_key_val(idnode_uuid_as_str(&mn->mn_id, ubuf), buf));
    }
    idnode_set_free(is);
  }
  err   = 0;
  *resp = htsmsg_create_map();
  htsmsg_add_msg(*resp, "entries", l);

exit:
  tvh_mutex_unlock(&global_lock);

  return err;
}

/*
 * Networks
 */
static void
api_mpegts_network_grid
  ( access_t *perm, idnode_set_t *ins, api_idnode_grid_conf_t *conf, htsmsg_t *args )
{
  mpegts_network_t *mn;

  LIST_FOREACH(mn, &mpegts_network_all, mn_global_link) {
    idnode_set_add(ins, (idnode_t*)mn, &conf->filter, perm->aa_lang_ui);
  }
}

static int
api_mpegts_network_builders
  ( access_t *perm, void *opaque, const char *op, htsmsg_t *args, htsmsg_t **resp )
{
  mpegts_network_builder_t *mnb;
  htsmsg_t *l, *e;

  /* List of available builder classes */
  l = htsmsg_create_list();
  LIST_FOREACH(mnb, &mpegts_network_builders, link)
    if ((e = idclass_serialize(mnb->idc, perm->aa_lang_ui)))
      htsmsg_add_msg(l, NULL, e);

  /* Output */
  *resp = htsmsg_create_map();  
  htsmsg_add_msg(*resp, "entries", l);

  return 0;
}

static int
api_mpegts_network_create
  ( access_t *perm, void *opaque, const char *op, htsmsg_t *args, htsmsg_t **resp )
{
  int err;
  const char *class;
  htsmsg_t *conf;
  mpegts_network_t *mn;

  if (!(class = htsmsg_get_str(args, "class")))
    return EINVAL;
  if (!(conf  = htsmsg_get_map(args, "conf")))
    return EINVAL;

  tvh_mutex_lock(&global_lock);
  mn = mpegts_network_build(class, conf);
  if (mn) {
    err = 0;
    api_idnode_create(resp, &mn->mn_id);
  } else {
    err = EINVAL;
  }
  tvh_mutex_unlock(&global_lock);

  return err;
}

#if ENABLE_LINUXDVB_NEUMO
/* the way of argument "path" ("fixed", "rotor"; else none: any) */
static int
api_mpegts_path_arg ( htsmsg_t *args )
{
  const char *s = htsmsg_get_str(args, "path");
  return s == NULL ? MM_PATH_NONE : !strcmp(s, "fixed") ? MM_PATH_FIXED :
         !strcmp(s, "rotor") ? MM_PATH_ROTOR : MM_PATH_NONE;
}
#endif

/*
 * The ways a scan goes through (argument "path": "fixed", "rotor" or
 * "both"; none: any way, as ever): of those the network is received
 * through. -1: a way asked for that the network does not have.
 */
static int
api_mpegts_scan_paths ( htsmsg_t *args, mpegts_network_t *mn )
{
  const char *s = htsmsg_get_str(args, "path");
  int want, have = 0;

  if (s == NULL || !*s)
    return 0;
  want = !strcmp(s, "fixed") ? 1 << MM_PATH_FIXED :
         !strcmp(s, "rotor") ? 1 << MM_PATH_ROTOR :
         !strcmp(s, "both")  ? (1 << MM_PATH_FIXED) | (1 << MM_PATH_ROTOR) : -1;
  if (want < 0)
    return -1;
#if ENABLE_LINUXDVB
  have = linuxdvb_path_of_network(mn);
#endif
  /* (a network with one way only: a scan of it, through that way) */
  if (have == (1 << MM_PATH_FIXED) || have == (1 << MM_PATH_ROTOR))
    return (want & have) ? 0 : -1;
  return (want & have) ?: -1;
}

static int
api_mpegts_network_scan0 ( const char *uuid, htsmsg_t *args )
{
  mpegts_network_t *mn = mpegts_network_find(uuid);
  int paths;

  if (mn == NULL || mn->mn_scan == NULL)
    return ENOENT;
  if ((paths = api_mpegts_scan_paths(args, mn)) < 0)
    return EINVAL;
#if ENABLE_LINUXDVB
  /* (no way asked for: at a position a fixed dish and the rotor both reach
   * each mux goes by where the dish stands when its turn comes - asked here
   * once, the global lock is let go meanwhile) */
  if (paths == 0) {
    linuxdvb_path_scan_ask(uuid);
    if ((mn = mpegts_network_find(uuid)) == NULL || mn->mn_scan == NULL)
      return ENOENT;
  }
#endif
  if (paths)
    mpegts_network_scan_paths(mn, paths);
  else
    mn->mn_scan(mn);
  return 0;
}

static int
api_mpegts_network_scan
  ( access_t *perm, void *opaque, const char *op, htsmsg_t *args, htsmsg_t **resp )
{
  htsmsg_field_t *f;
  htsmsg_t *uuids;
  const char *uuid;
  int r, n = 0;

  if (!(f = htsmsg_field_find(args, "uuid")))
    return EINVAL;
  if ((uuids = htsmsg_field_get_list(f))) {
    HTSMSG_FOREACH(f, uuids) {
      if (!(uuid = htsmsg_field_get_str(f))) continue;
      tvh_mutex_lock(&global_lock);
      if (api_mpegts_network_scan0(uuid, args) == 0)
        n++;
      tvh_mutex_unlock(&global_lock);
    }
    /* (none is scanned: as for one network) */
    if (n == 0)
      return EINVAL;
  } else if ((uuid = htsmsg_field_get_str(f))) {
    tvh_mutex_lock(&global_lock);
    r = api_mpegts_network_scan0(uuid, args);
    tvh_mutex_unlock(&global_lock);
    return r;
  } else {
    return EINVAL;
  }

  return 0;
}

/* a user scan of muxes (uuid: one or a list), through the ways asked for
 * (path, as for a network) */
static int
api_mpegts_mux_scan
  ( access_t *perm, void *opaque, const char *op, htsmsg_t *args, htsmsg_t **resp )
{
  htsmsg_field_t *f;
  htsmsg_t *uuids, *one = NULL;
  mpegts_mux_t *mm;
  const char *uuid;
  int paths, n = 0;

  if (!(f = htsmsg_field_find(args, "uuid")))
    return EINVAL;
  if ((uuids = htsmsg_field_get_list(f)) == NULL) {
    if ((uuid = htsmsg_field_get_str(f)) == NULL)
      return EINVAL;
    uuids = one = htsmsg_create_list();
    htsmsg_add_str(one, NULL, uuid);
  }
  tvh_mutex_lock(&global_lock);
#if ENABLE_LINUXDVB
  /* (no way asked for: each network of the muxes is asked once where its
   * dish stands - the global lock is let go meanwhile, the muxes are found
   * again after it) */
  if (strempty(htsmsg_get_str(args, "path"))) {
    htsmsg_t *nets = htsmsg_create_map();
    char ubuf[UUID_HEX_SIZE];
    HTSMSG_FOREACH(f, uuids)
      if ((uuid = htsmsg_field_get_str(f)) && (mm = mpegts_mux_find(uuid)))
        htsmsg_set_u32(nets, idnode_uuid_as_str(&mm->mm_network->mn_id, ubuf), 1);
    HTSMSG_FOREACH(f, nets)
      linuxdvb_path_scan_ask(htsmsg_field_name(f));
    htsmsg_destroy(nets);
  }
#endif
  HTSMSG_FOREACH(f, uuids) {
    if (!(uuid = htsmsg_field_get_str(f)) || !(mm = mpegts_mux_find(uuid)))
      continue;
    /* (a mux that is not enabled, or whose network is switched off, is not
     * scanned) */
    if (!mm->mm_is_enabled(mm))
      continue;
    if ((paths = api_mpegts_scan_paths(args, mm->mm_network)) < 0)
      continue;
    if (paths)
      mpegts_mux_scan_paths(mm, paths);
    else
      mpegts_mux_scan_state_set(mm, MM_SCAN_STATE_PEND);
    n++;
  }
  tvh_mutex_unlock(&global_lock);
  htsmsg_destroy(one);
  return n ? 0 : EINVAL;
}

/* the live view of the PIDs of a mux (mpegts_pidlive.c): "check" whether
 * one would move a dish, else its statistics now - the first question
 * starts it, "stop" reports that the page leaves (the view ends with its last
 * page); "page": the name that the page gave itself, which tells the pages of a
 * view apart; "move": a dish may be turned for it. The server remembers this as
 * long as the page keeps asking, and "move" in the answer says so */
static int
api_mpegts_mux_pids
  ( access_t *perm, void *opaque, const char *op, htsmsg_t *args, htsmsg_t **resp )
{
  const char *uuid, *what;

  if (!(uuid = htsmsg_get_str(args, "uuid")))
    return EINVAL;
  what = htsmsg_get_str(args, "op") ?: "";
  tvh_mutex_lock(&global_lock);
  if (strcmp(what, "check") == 0)
    *resp = mpegts_pidlive_check(uuid);
  else
    *resp = mpegts_pidlive_poll(uuid, htsmsg_get_str(args, "page") ?: "",
                                strcmp(what, "stop") == 0,
                                htsmsg_get_bool_or_default(args, "move", 0),
                                htsmsg_get_s64_or_default(args, "view", -1),
                                htsmsg_get_s64_or_default(args, "gen", -1),
                                htsmsg_get_bool_or_default(args, "inside", 0),
                                htsmsg_get_str(args, "open"),
                                htsmsg_get_s64_or_default(args, "igen", -1));
  tvh_mutex_unlock(&global_lock);
  return *resp ? 0 : ENOENT;
}

#if ENABLE_CONSTCW
/* the constant key of a service as it is typed: a BISS-1 session word (12
 * hex digits; the fourth and the eighth byte of the control word are the
 * sums of the three before them) or a whole control word (16 hex digits,
 * taken as it is), with " ", ":", "-" or "." between the bytes at will.
 * Returns 0 for a key, else what is wrong with it */
static const char *
api_mpegts_biss_key ( const char *text, uint8_t cw[8] )
{
  uint8_t nib[16];
  int n = 0, i, c;

  for (; *text; text++) {
    c = (unsigned char)*text;
    if (c == ' ' || c == ':' || c == '-' || c == '.')
      continue;
    if (!isxdigit(c))
      return "A key has hex digits only";
    if (n == 16)
      return "A key has 12 or 16 hex digits";
    nib[n++] = isdigit(c) ? c - '0' : (tolower(c) - 'a' + 10);
  }
  if (n == 12) {
    for (i = 0; i < 3; i++) {
      cw[i]     = (nib[2 * i] << 4) | nib[2 * i + 1];
      cw[4 + i] = (nib[6 + 2 * i] << 4) | nib[7 + 2 * i];
    }
    cw[3] = cw[0] + cw[1] + cw[2];
    cw[7] = cw[4] + cw[5] + cw[6];
  } else if (n == 16) {
    for (i = 0; i < 8; i++)
      cw[i] = (nib[2 * i] << 4) | nib[2 * i + 1];
  } else {
    return "A key has 12 or 16 hex digits";
  }
  memset(nib, 0, sizeof(nib));
  return NULL;
}

/* the constant key (BISS) of a service: "key" sets it (a CA client bound
 * to the service keeps it), no or an empty "key" removes it. A key that
 * is no key is refused with the reason in "error". It is told nowhere */
static int
api_mpegts_service_biss
  ( access_t *perm, void *opaque, const char *op, htsmsg_t *args, htsmsg_t **resp )
{
  mpegts_service_t *s;
  const char *uuid, *key, *err = NULL;
  uint8_t cw[8];
  int r = 0, set;

  if (!(uuid = htsmsg_get_str(args, "uuid")))
    return EINVAL;
  key = htsmsg_get_str(args, "key") ?: "";
  set = key[strspn(key, " :-.")] != '\0';
  if (set)
    err = api_mpegts_biss_key(key, cw);
  *resp = htsmsg_create_map();
  if (err) {
    htsmsg_add_str(*resp, "error", err);
    return 0;
  }
  tvh_mutex_lock(&global_lock);
  s = mpegts_service_find_by_uuid(uuid);
  if (s == NULL)
    r = ENOENT;
  else
    r = constcw_service_key_set((service_t *)s, set ? cw : NULL);
  if (r == 0)
    htsmsg_add_bool(*resp, "const_key", constcw_service_has_key((service_t *)s));
  tvh_mutex_unlock(&global_lock);
  memset(cw, 0, sizeof(cw));
  if (r) {
    htsmsg_destroy(*resp);
    *resp = NULL;
  }
  return r;
}
#endif

#if ENABLE_LINUXDVB_NEUMO
static int
api_mpegts_network_blindscan
  ( access_t *perm, void *opaque, const char *op, htsmsg_t *args, htsmsg_t **resp )
{
  mpegts_network_t *mn;
  const char *uuid, *err = NULL;
  int r;

  if (!(uuid = htsmsg_get_str(args, "uuid")))
    return EINVAL;
  tvh_mutex_lock(&global_lock);
  if ((mn = mpegts_network_find(uuid)) == NULL) {
    tvh_mutex_unlock(&global_lock);
    return ENOENT;
  }
  r = linuxdvb_blindscan_start(mn, htsmsg_get_str(args, "pols"),
                               htsmsg_get_u32_or_default(args, "start", 0),
                               htsmsg_get_u32_or_default(args, "end", 0),
                               /* lock the new carriers: from this SNR (0.01 dB) */
                               htsmsg_get_s32_or_default(args, "lock_snr", -1),
                               api_mpegts_path_arg(args), &err);
  tvh_mutex_unlock(&global_lock);
  *resp = htsmsg_create_map();
  htsmsg_add_bool(*resp, "started", r == 0);
  if (err)
    htsmsg_add_str(*resp, "error", err);
  /* why it did not start is in the answer (as for blindscan_tune) */
  return 0;
}

static int
api_mpegts_network_blindscan_tune
  ( access_t *perm, void *opaque, const char *op, htsmsg_t *args, htsmsg_t **resp )
{
  mpegts_network_t *mn;
  const char *uuid, *err = NULL;
  char muxuuid[UUID_HEX_SIZE];
  int r;

  if (!(uuid = htsmsg_get_str(args, "uuid")))
    return EINVAL;
  tvh_mutex_lock(&global_lock);
  if ((mn = mpegts_network_find(uuid)) == NULL) {
    tvh_mutex_unlock(&global_lock);
    return ENOENT;
  }
  /* "mux": the transponder that is meant (two of a network may be at one
   * frequency: a frequency alone would take the nearest); "freq", "pol"
   * and "sr" say where the carrier is, without them it is where the mux
   * has it. Without "mux" the transponder at the frequency, or a new one */
  r = linuxdvb_blindscan_tune(mn, htsmsg_get_str(args, "mux"),
                              htsmsg_get_u32_or_default(args, "freq", 0),
                              htsmsg_get_str(args, "pol"),
                              htsmsg_get_u32_or_default(args, "sr", 0),
                              htsmsg_get_u32_or_default(args, "range", 0),
                              api_mpegts_path_arg(args), &err, muxuuid);
  tvh_mutex_unlock(&global_lock);
  *resp = htsmsg_create_map();
  htsmsg_add_bool(*resp, "started", r == 0);
  if (r == 0)
    htsmsg_add_str(*resp, "mux", muxuuid);
  if (err)
    htsmsg_add_str(*resp, "error", err);
  return 0;
}

static int
api_mpegts_network_blindscan_stop
  ( access_t *perm, void *opaque, const char *op, htsmsg_t *args, htsmsg_t **resp )
{
  mpegts_network_t *mn;
  const char *uuid;

  if (!(uuid = htsmsg_get_str(args, "uuid")))
    return EINVAL;
  tvh_mutex_lock(&global_lock);
  if ((mn = mpegts_network_find(uuid)) != NULL)
    linuxdvb_blindscan_stop(mn, htsmsg_get_u32_or_default(args, "run", 0));
  tvh_mutex_unlock(&global_lock);
  return mn ? 0 : ENOENT;
}

/* the live view of a network: starts it, or takes the window and keeps it
 * on (the page asks every few seconds); with "lock" (a carrier's freq and
 * sr, freq 0 none) the second tuner. The answer: whether it runs
 * ("started"), which run it is (its messages have it) and the way it takes,
 * else why not ("error"; "ending": the one before has not ended yet, ask
 * again); "lock_error": it runs, the second tuner does not */
static int
api_mpegts_network_blindscan_live
  ( access_t *perm, void *opaque, const char *op, htsmsg_t *args, htsmsg_t **resp )
{
  mpegts_network_t *mn;
  linuxdvb_live_run_t run;
  const char *uuid, *err = NULL, *lock_err = NULL;
  int r;

  if (!(uuid = htsmsg_get_str(args, "uuid")))
    return EINVAL;
  tvh_mutex_lock(&global_lock);
  if ((mn = mpegts_network_find(uuid)) == NULL) {
    tvh_mutex_unlock(&global_lock);
    return ENOENT;
  }
  r = linuxdvb_blindscan_live(mn, htsmsg_get_u32_or_default(args, "freq", 0),
                              htsmsg_get_u32_or_default(args, "span", 0),
                              htsmsg_get_str(args, "pol"), api_mpegts_path_arg(args), &run, &err);
  if (r == 0 && htsmsg_get_str(args, "lock") != NULL)
    linuxdvb_blindscan_live_lock(mn, htsmsg_get_u32_or_default(args, "lock_freq", 0),
                                 htsmsg_get_u32_or_default(args, "lock_sr", 0), &lock_err);
  tvh_mutex_unlock(&global_lock);
  *resp = htsmsg_create_map();
  htsmsg_add_bool(*resp, "started", r == 0);
  if (r == 0) {
    htsmsg_add_u32(*resp, "run", run.id);
    htsmsg_add_str(*resp, "path", run.path == MM_PATH_ROTOR ? "rotor" : "fixed");
    htsmsg_add_u32(*resp, "span_max", run.span_max);
  } else if (r == EINPROGRESS) {
    htsmsg_add_bool(*resp, "ending", 1);
  }
  if (err)
    htsmsg_add_str(*resp, "error", err);
  if (lock_err)
    htsmsg_add_str(*resp, "lock_error", lock_err);
  return 0;
}

/* Starts the alignment of an LNB of this network. "lnb" is the uuid of a satconf
 * element that uses the LNB, as returned by lnb_align_status; if it is missing,
 * the server chooses an LNB. "low" and "high" are the muxes that serve as
 * reference carriers of the two bands, "low_freq" and "high_freq" the
 * frequencies at which they are transmitted (kHz). blindscan_stop cancels the
 * alignment. */
static int
api_mpegts_network_lnb_align
  ( access_t *perm, void *opaque, const char *op, htsmsg_t *args, htsmsg_t **resp )
{
  mpegts_network_t *mn;
  linuxdvb_lnb_ref_t refs[2];
  const char *uuid, *err = NULL;
  int r;

  if (!(uuid = htsmsg_get_str(args, "uuid")))
    return EINVAL;
  refs[0].mux = htsmsg_get_str(args, "low");
  refs[0].freq = htsmsg_get_u32_or_default(args, "low_freq", 0);
  refs[1].mux = htsmsg_get_str(args, "high");
  refs[1].freq = htsmsg_get_u32_or_default(args, "high_freq", 0);
  tvh_mutex_lock(&global_lock);
  if ((mn = mpegts_network_find(uuid)) == NULL) {
    tvh_mutex_unlock(&global_lock);
    return ENOENT;
  }
  r = linuxdvb_lnb_align_start(mn, htsmsg_get_str(args, "lnb"), refs, &err);
  tvh_mutex_unlock(&global_lock);
  *resp = htsmsg_create_map();
  htsmsg_add_bool(*resp, "started", r == 0);
  if (err)
    htsmsg_add_str(*resp, "error", err);
  return 0;
}

static int
api_mpegts_network_lnb_align_status
  ( access_t *perm, void *opaque, const char *op, htsmsg_t *args, htsmsg_t **resp )
{
  mpegts_network_t *mn;
  const char *uuid;

  if (!(uuid = htsmsg_get_str(args, "uuid")))
    return EINVAL;
  tvh_mutex_lock(&global_lock);
  if ((mn = mpegts_network_find(uuid)) != NULL)
    *resp = linuxdvb_lnb_align_status(mn, htsmsg_get_str(args, "lnb"));
  tvh_mutex_unlock(&global_lock);
  return mn ? 0 : ENOENT;
}

static int
api_mpegts_network_blindscan_result
  ( access_t *perm, void *opaque, const char *op, htsmsg_t *args, htsmsg_t **resp )
{
  mpegts_network_t *mn;
  const char *uuid;

  if (!(uuid = htsmsg_get_str(args, "uuid")))
    return EINVAL;
  tvh_mutex_lock(&global_lock);
  if ((mn = mpegts_network_find(uuid)) != NULL)
    *resp = linuxdvb_blindscan_result(mn, htsmsg_get_s32_or_default(args, "points", 4000));
  tvh_mutex_unlock(&global_lock);
  return mn ? 0 : ENOENT;
}
#endif

static int
api_mpegts_network_muxclass
  ( access_t *perm, void *opaque, const char *op, htsmsg_t *args, htsmsg_t **resp )
{
  int err = EINVAL;
  const idclass_t *idc; 
  mpegts_network_t *mn;
  const char *uuid;

  if (!(uuid = htsmsg_get_str(args, "uuid")))
    return EINVAL;
  
  tvh_mutex_lock(&global_lock);
  
  if (!(mn  = mpegts_network_find(uuid)))
    goto exit;

  if (!(idc = mn->mn_mux_class(mn)))
    goto exit;

  *resp = idclass_serialize(idc, perm->aa_lang_ui);
  err    = 0;

exit:
  tvh_mutex_unlock(&global_lock);
  return err;
}

static int
api_mpegts_network_muxcreate
  ( access_t *perm, void *opaque, const char *op, htsmsg_t *args, htsmsg_t **resp )
{
  int err = EINVAL;
  mpegts_network_t *mn;
  mpegts_mux_t *mm;
  htsmsg_t *conf;
  const char *uuid;

  if (!(uuid = htsmsg_get_str(args, "uuid")))
    return EINVAL;
  if (!(conf = htsmsg_get_map(args, "conf")))
    return EINVAL;
  
  tvh_mutex_lock(&global_lock);
  
  if (!(mn  = mpegts_network_find(uuid)))
    goto exit;
  
  if (!(mm = mn->mn_mux_create2(mn, conf)))
    goto exit;

  api_idnode_create(resp, &mm->mm_id);
  err = 0;

exit:
  tvh_mutex_unlock(&global_lock);
  return err;
}

/*
 * Muxes
 */
static void
api_mpegts_mux_grid
  ( access_t *perm, idnode_set_t *ins, api_idnode_grid_conf_t *conf, htsmsg_t *args )
{
  mpegts_network_t *mn;
  mpegts_mux_t *mm;
  int hide = 1;
  const char *s = htsmsg_get_str(args, "hidemode");
  if (s) {
    if (!strcmp(s, "all"))
      hide = 2;
    else if (!strcmp(s, "none"))
      hide = 0;
  }

  LIST_FOREACH(mn, &mpegts_network_all, mn_global_link) {
    if (hide && !mn->mn_enabled) continue;
    LIST_FOREACH(mm, &mn->mn_muxes, mm_network_link) {
      if (hide == 2 && !mm->mm_is_enabled(mm)) continue;
      /* (the windows a radio is tuned to for its carriers) */
      if (mm->mm_hidden) continue;
      idnode_set_add(ins, (idnode_t*)mm, &conf->filter, perm->aa_lang_ui);
    }
  }
}

/*
 * Services
 */
static void
api_mpegts_service_grid
  ( access_t *perm, idnode_set_t *ins, api_idnode_grid_conf_t *conf, htsmsg_t *args )
{
  mpegts_network_t *mn;
  mpegts_mux_t *mm;
  mpegts_service_t *ms;
  int hide = 1, ignored = 0;
  const char *s = htsmsg_get_str(args, "hidemode");
  if (s) {
    if (!strcmp(s, "all"))
      hide = 2;
    else if (!strcmp(s, "none"))
      hide = 0;
    /* all but the services of ignored muxes (a sub-mux of one too), as the
     * tree of the muxes hides them at first */
    else if (!strcmp(s, "ignored"))
      hide = 0, ignored = 1;
  }

  LIST_FOREACH(mn, &mpegts_network_all, mn_global_link) {
    if (hide && !mn->mn_enabled) continue;
    LIST_FOREACH(mm, &mn->mn_muxes, mm_network_link) {
      if (hide && !mm->mm_is_enabled(mm)) continue;
      if (ignored) {
        mpegts_mux_t *p = mm;
        int depth = 0;
        while (p && p->mm_enabled != MM_IGNORE && depth++ < 8)
          p = mpegts_mux_is_submux(p) ? mpegts_submux_parent(p) : NULL;
        if (p && p->mm_enabled == MM_IGNORE) continue;
      }
      LIST_FOREACH(ms, &mm->mm_services, s_dvb_mux_link) {
        if (hide && !ms->s_verified) continue;
        if (hide == 2 && !ms->s_is_enabled((service_t*)ms, 0)) continue;
        idnode_set_add(ins, (idnode_t*)ms, &conf->filter, perm->aa_lang_ui);
      }
    }
  }
}

/*
 * Mux scheduler
 */
static void
api_mpegts_mux_sched_grid
  ( access_t *perm, idnode_set_t *ins, api_idnode_grid_conf_t *conf, htsmsg_t *args )
{
  mpegts_mux_sched_t *mms;
  LIST_FOREACH(mms, &mpegts_mux_sched_all, mms_link)
    idnode_set_add(ins, (idnode_t*)mms, &conf->filter, perm->aa_lang_ui);
}

static int
api_mpegts_mux_sched_create
  ( access_t *perm, void *opaque, const char *op, htsmsg_t *args, htsmsg_t **resp )
{
  int err;
  htsmsg_t *conf;
  mpegts_mux_sched_t *mms;

  if (!(conf  = htsmsg_get_map(args, "conf")))
    return EINVAL;

  tvh_mutex_lock(&global_lock);
  mms = mpegts_mux_sched_create(NULL, conf);
  if (mms) {
    err = 0;
    api_idnode_create(resp, &mms->mms_id);
  } else {
    err = EINVAL;
  }
  tvh_mutex_unlock(&global_lock);

  return err;
}

#if ENABLE_MPEGTS_DVB
static int
api_dvb_orbitalpos_list
  ( access_t *perm, void *opaque, const char *op, htsmsg_t *args, htsmsg_t **resp )
{
  htsmsg_t *l, *e, *c;
  htsmsg_field_t *f;
  const char *s;
  int satpos, i;
  char buf[128];

  if (!satellites)
    return 0;

  l = htsmsg_create_list();
  HTSMSG_FOREACH(f, satellites) {
    if((c = htsmsg_get_map_by_field(f)) == NULL)
      continue;
    if(htsmsg_get_s32(c, "pos", &satpos))
      continue;
    if((s = htsmsg_get_str(c, "name")) == NULL)
      continue;
    e = htsmsg_create_map();
    dvb_sat_position_to_str(satpos, buf, sizeof(buf));
    htsmsg_add_str(e, "key", buf);
    i = strlen(buf);
    snprintf(buf + i, sizeof(buf) - i, " : %s", s);
    htsmsg_add_str(e, "val", buf);
    htsmsg_add_msg(l, NULL, e);
  }
  *resp = htsmsg_create_map();
  htsmsg_add_msg(*resp, "entries", l);

  return 0;
}
#endif

#if ENABLE_MPEGTS_DVB
static int
api_dvb_scanfile_list
  ( access_t *perm, void *opaque, const char *op, htsmsg_t *args, htsmsg_t **resp )
{
  char buf[512];
  const char *type = htsmsg_get_str(args, "type");
  int satpos = htsmsg_get_s32_or_default(args, "satpos", INT_MAX);
  scanfile_region_list_t *list = NULL;
  htsmsg_t *l, *e;
  scanfile_region_t *r;
  scanfile_network_t *n;

  if (!type)
    return EINVAL;

  list = scanfile_find_region_list(type);
  if (!list)
    return EINVAL;
  
  l = htsmsg_create_list();
  LIST_FOREACH(r, &list->srl_regions, sfr_link) {
    LIST_FOREACH(n, &r->sfr_networks, sfn_link) {
      if (satpos != INT_MAX &&
          abs(n->sfn_satpos - satpos) > 2 &&
          abs(satpos - n->sfn_satpos) > 2) continue;
      e = htsmsg_create_map();
      sprintf(buf, "%s/%s/%s", type, r->sfr_id, n->sfn_id);
      htsmsg_add_str(e, "key", buf);
      if (strcmp(list->srl_type, "dvb-s")) {
        sprintf(buf, "%s: %s", r->sfr_name, n->sfn_name);
        htsmsg_add_str(e, "val", buf);
      } else {
        htsmsg_add_str(e, "val", n->sfn_name);
      }
      htsmsg_add_msg(l, NULL, e);
    }
  }
  *resp = htsmsg_create_map();
  htsmsg_add_msg(*resp, "entries", l);

  return 0;
}
#endif

/*
 * Init
 */
void
api_mpegts_init ( void )
{
  extern const idclass_t mpegts_network_class;
  extern const idclass_t mpegts_mux_class;
  extern const idclass_t mpegts_service_class;

  static api_hook_t ah[] = {
    { "mpegts/input/network_list", ACCESS_ADMIN, api_mpegts_input_network_list, NULL },
    { "mpegts/network/grid",       ACCESS_ADMIN, api_idnode_grid,  api_mpegts_network_grid },
    { "mpegts/network/class",      ACCESS_ADMIN, api_idnode_class, (void*)&mpegts_network_class },
    { "mpegts/network/builders",   ACCESS_ADMIN, api_mpegts_network_builders, NULL },
    { "mpegts/network/create",     ACCESS_ADMIN, api_mpegts_network_create,   NULL },
    { "mpegts/network/mux_class",  ACCESS_ADMIN, api_mpegts_network_muxclass, NULL },
    { "mpegts/network/mux_create", ACCESS_ADMIN, api_mpegts_network_muxcreate, NULL },
    { "mpegts/network/scan",       ACCESS_ADMIN, api_mpegts_network_scan, NULL },
#if ENABLE_LINUXDVB_NEUMO
    { "mpegts/network/blindscan",  ACCESS_ADMIN, api_mpegts_network_blindscan, NULL },
    { "mpegts/network/blindscan_stop", ACCESS_ADMIN, api_mpegts_network_blindscan_stop, NULL },
    { "mpegts/network/blindscan_tune", ACCESS_ADMIN, api_mpegts_network_blindscan_tune, NULL },
    { "mpegts/network/blindscan_result", ACCESS_ADMIN, api_mpegts_network_blindscan_result, NULL },
    { "mpegts/network/blindscan_live", ACCESS_ADMIN, api_mpegts_network_blindscan_live, NULL },
    { "mpegts/network/lnb_align",  ACCESS_ADMIN, api_mpegts_network_lnb_align, NULL },
    { "mpegts/network/lnb_align_status", ACCESS_ADMIN, api_mpegts_network_lnb_align_status, NULL },
#endif
    { "mpegts/mux/grid",           ACCESS_ADMIN, api_idnode_grid,  api_mpegts_mux_grid },
    { "mpegts/mux/scan",           ACCESS_ADMIN, api_mpegts_mux_scan, NULL },
    { "mpegts/mux/pids",           ACCESS_ADMIN, api_mpegts_mux_pids, NULL },
    { "mpegts/mux/class",          ACCESS_ADMIN, api_idnode_class, (void*)&mpegts_mux_class },
    { "mpegts/service/grid",       ACCESS_ADMIN, api_idnode_grid,  api_mpegts_service_grid },
    { "mpegts/service/class",      ACCESS_ADMIN, api_idnode_class, (void*)&mpegts_service_class },
#if ENABLE_CONSTCW
    { "mpegts/service/biss",       ACCESS_ADMIN, api_mpegts_service_biss, NULL },
#endif
    { "mpegts/mux_sched/class",    ACCESS_ADMIN, api_idnode_class, (void*)&mpegts_mux_sched_class },
    { "mpegts/mux_sched/grid",     ACCESS_ADMIN, api_idnode_grid, api_mpegts_mux_sched_grid },
    { "mpegts/mux_sched/create",   ACCESS_ADMIN, api_mpegts_mux_sched_create, NULL },
#if ENABLE_MPEGTS_DVB
    { "dvb/orbitalpos/list",       ACCESS_ADMIN, api_dvb_orbitalpos_list, NULL },
    { "dvb/scanfile/list",         ACCESS_ADMIN, api_dvb_scanfile_list, NULL },
#endif
    { NULL },
  };

  api_register_all(ah);
}
