/*
 *  Tvheadend - Linux DVB: the way to a satellite transponder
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

/*
 * A position that a fixed dish and a dish a rotor turns both reach is one
 * network, in a satconf element of each way (of one satconf behind a DiSEqC
 * switch, or of two tuners). The fixed dish goes first. The rotor stands in
 * for it while it is free, and takes over where it is the better way.
 *
 * One place tells which ways there are (the enabled elements of enabled
 * tuners), how good a way is (linuxdvb_path_rank) and whether it is free
 * (linuxdvb_path_free); all else goes by these.
 */

#include "tvheadend.h"
#include "linuxdvb_private.h"
#include "subscriptions.h"

#define PATHS_BOTH  ((1 << MM_PATH_FIXED) | (1 << MM_PATH_ROTOR))

static const char *path_names[MM_PATHS] = {
  [MM_PATH_FIXED] = "fixed dish", [MM_PATH_ROTOR] = "rotor"
};

static inline int
path_other ( int path )
{
  return path == MM_PATH_FIXED ? MM_PATH_ROTOR : MM_PATH_FIXED;
}

/* **************************************************************************
 * The ways there are
 * *************************************************************************/

int
linuxdvb_path_of_ele ( const linuxdvb_satconf_ele_t *lse )
{
  return lse->lse_rotor ? MM_PATH_ROTOR : MM_PATH_FIXED;
}

static linuxdvb_satconf_ele_t *
path_ele ( linuxdvb_satconf_t *ls, mpegts_network_t *mn, int path )
{
  linuxdvb_satconf_ele_t *lse;

  TAILQ_FOREACH(lse, &ls->ls_elements, lse_link)
    if (lse->lse_enabled && idnode_set_exists(lse->lse_networks, &mn->mn_id) &&
        (path == MM_PATH_NONE || path == linuxdvb_path_of_ele(lse)))
      return lse;
  return NULL;
}

/* the ways a satconf receives the network through (1 << MM_PATH_*) */
static int
path_of_satconf ( linuxdvb_satconf_t *ls, mpegts_network_t *mn )
{
  return (path_ele(ls, mn, MM_PATH_FIXED) ? 1 << MM_PATH_FIXED : 0) |
         (path_ele(ls, mn, MM_PATH_ROTOR) ? 1 << MM_PATH_ROTOR : 0);
}

linuxdvb_satconf_ele_t *
linuxdvb_satconf_find_ele ( linuxdvb_satconf_t *ls, mpegts_mux_t *mm, int path )
{
  if (path < MM_PATH_NONE)
    return NULL;
  if (path == MM_PATH_NONE && path_of_satconf(ls, mm->mm_network) == PATHS_BOTH)
    path = mm->mm_path_tune ?: linuxdvb_path_default(mm);
  return path_ele(ls, mm->mm_network, path);
}

/* the satconf of a tuner that is on (a slave: its master's); NULL none */
static linuxdvb_satconf_t *
path_satconf ( linuxdvb_frontend_t *lfe )
{
  return lfe->lfe_type == DVB_TYPE_S && lfe->mi_enabled ? linuxdvb_frontend_rf_satconf(lfe) : NULL;
}

static int
path_of_frontend ( linuxdvb_frontend_t *lfe, mpegts_mux_t *mm )
{
  linuxdvb_satconf_t *ls = mm ? path_satconf(lfe) : NULL;

  return ls ? path_of_satconf(ls, mm->mm_network) : 0;
}

int
linuxdvb_path_of_network ( mpegts_network_t *mn )
{
  tvh_hardware_t *th;
  linuxdvb_adapter_t *la;
  linuxdvb_frontend_t *lfe;
  linuxdvb_satconf_t *ls;
  int paths = 0;

  if (mn == NULL)
    return 0;
  LINUXDVB_FOREACH_FRONTEND(th, la, lfe)
    if ((ls = path_satconf(lfe)) != NULL)
      paths |= path_of_satconf(ls, mn);
  return paths;
}

static inline int
path_both ( mpegts_mux_t *mm )
{
  return linuxdvb_path_of_network(mm->mm_network) == PATHS_BOTH;
}

/* **************************************************************************
 * The better way
 * *************************************************************************/

static inline int
path_found ( const mpegts_mux_t *mm, int path )
{
  return mm->mm_path[path].result == MM_SCAN_OK || mm->mm_path[path].result == MM_SCAN_PARTIAL;
}

/* whether the last scan through the way says that it does not receive mm.
 * A scan that had a lock (it has an SNR then) but found no tables only says
 * so if the other way does find them: a mux without tables has none through
 * either way */
static int
path_scan_failed ( const mpegts_mux_t *mm, int path )
{
  return mm->mm_path[path].result == MM_SCAN_FAIL &&
         (mm->mm_path[path].snr_scale == SIGNAL_STATUS_SCALE_UNKNOWN ||
          path_found(mm, path_other(path)));
}

/* whether mm is tuned through the way just now and gets no signal */
static int
path_dead ( const mpegts_mux_t *mm, int path )
{
  return mm->mm_active != NULL && mm->mm_path_tune == path &&
         mpegts_mux_tune_dead((mpegts_mux_t *)mm);
}

/* When a tune through the way failed last (0: never). A tune without a
 * signal may go on after the client it was made for has given up, because
 * somebody else holds it as well: it fails at this very moment. */
static int64_t
path_failed_at ( const mpegts_mux_t *mm, int path )
{
  return path_dead(mm, path) ? mclk() : mm->mm_path_nolock[path];
}

/* whether a tune through the way has failed within the given time (seconds) */
static int
path_tune_failed ( const mpegts_mux_t *mm, int path, int seconds )
{
  int64_t at = path_failed_at(mm, path);

  return at && mclk() - at < sec2mono(seconds);
}

int
linuxdvb_path_rank ( const mpegts_mux_t *mm, int path )
{
  if (path_scan_failed(mm, path) || path_tune_failed(mm, path, LINUXDVB_PATH_NOLOCK))
    return LINUXDVB_PATH_NO_SIGNAL;
  return dvb_mux_path_bad_data(mm, path) ? LINUXDVB_PATH_BAD_DATA : LINUXDVB_PATH_GOOD;
}

/* whether the way is known to receive mm: a scan through it found the mux,
 * or the last tune through it locked. (Never tried counts as not known: a
 * scan asks for its way, a client finds out and falls back) */
static int
path_known ( const mpegts_mux_t *mm, int path )
{
  return path_found(mm, path) || mm->mm_path_locked[path] || dvb_mux_path_locked(mm, path);
}

/* whether the way is better than the other one: by the rank, and between
 * two with bad data by the C/N, where only that of the way is enough */
static int
path_better ( const mpegts_mux_t *mm, int path )
{
  int other = path_other(path);
  int rank = linuxdvb_path_rank(mm, path), rank2 = linuxdvb_path_rank(mm, other);

  if (rank != rank2)
    return rank < rank2;
  return rank == LINUXDVB_PATH_BAD_DATA && dvb_mux_path_cn_better(mm, path, other);
}

/* If neither way has a signal, neither is better, but one has to go first.
 * If a tune has failed a moment ago, that is the way whose last failure is
 * the older one, so that a client whose tune failed gets the other way next,
 * on the next tuner too. After that moment, it is the way that is known to
 * receive the mux: if only the rotor does, the fixed dish is not tried first
 * for minutes because the positioner did not answer once */
int
linuxdvb_path_default ( const mpegts_mux_t *mm )
{
  if (linuxdvb_path_rank(mm, MM_PATH_FIXED) == LINUXDVB_PATH_NO_SIGNAL &&
      linuxdvb_path_rank(mm, MM_PATH_ROTOR) == LINUXDVB_PATH_NO_SIGNAL) {
    if (path_tune_failed(mm, MM_PATH_FIXED, LINUXDVB_PATH_JUST) ||
        path_tune_failed(mm, MM_PATH_ROTOR, LINUXDVB_PATH_JUST))
      return path_failed_at(mm, MM_PATH_FIXED) > path_failed_at(mm, MM_PATH_ROTOR) ?
             MM_PATH_ROTOR : MM_PATH_FIXED;
    return !path_known(mm, MM_PATH_FIXED) && path_known(mm, MM_PATH_ROTOR) ?
           MM_PATH_ROTOR : MM_PATH_FIXED;
  }
  return path_better(mm, MM_PATH_ROTOR) ? MM_PATH_ROTOR : MM_PATH_FIXED;
}

/* whether a tuner could take mm through the way once the tune of mm itself
 * ended: one that has the way and is usable, where all that is in its place
 * weighs less than limit. The tuner but is left out (NULL: none) */
static int
path_free ( mpegts_mux_t *mm, int path, int limit, const linuxdvb_frontend_t *but )
{
  tvh_hardware_t *th, *th2;
  linuxdvb_adapter_t *la, *la2;
  linuxdvb_frontend_t *lfe, *lfe2;
  int blocked;

  LINUXDVB_FOREACH_FRONTEND(th, la, lfe) {
    if (lfe == but || !(path_of_frontend(lfe, mm) & (1 << path)) ||
        linuxdvb_frontend_usable(lfe, mm, 0, SUBSCRIPTION_PRIO_MIN) != MI_IS_ENABLED_OK)
      continue;
    blocked = 0;
    LINUXDVB_FOREACH_FRONTEND(th2, la2, lfe2)
      if (!blocked && linuxdvb_frontend_blocks(lfe2, lfe, mm, path, limit))
        blocked = 1;
    if (!blocked)
      return 1;
  }
  return 0;
}

/* whether a client (a viewer, a recording) of the weight takes the other
 * way than path: that one is better and free for it, or the tune through
 * path has no signal and it is the turn of the other one now. Where path
 * receives nothing the client may push aside there what is lighter, as for
 * any tuner; where it does receive (bad data, a tune that runs and has a
 * signal) no other client stops for it. Background work stays with the way
 * it has */
static int
path_prefers_other ( mpegts_mux_t *mm, int path, int weight )
{
  int other = path_other(path), dead = path_dead(mm, path), nothing;

  if (weight < SUBSCRIPTION_PRIO_MIN ||
      !(path_better(mm, other) || (dead && linuxdvb_path_default(mm) == other)))
    return 0;
  nothing = dead || (mm->mm_active == NULL &&
                     linuxdvb_path_rank(mm, path) == LINUXDVB_PATH_NO_SIGNAL);
  return path_free(mm, other, nothing ? weight : SUBSCRIPTION_PRIO_MIN, NULL);
}

/* **************************************************************************
 * The way of a subscription
 * *************************************************************************/

/* the flags ask for the way the tune of mm does not go through (a
 * subscription that never moves a dish asks for nothing: it joins) */
static int
path_asked_other ( mpegts_mux_t *mm, int flags )
{
  int path = mm->mm_path_tune;

  if (mm->mm_active == NULL || path <= MM_PATH_NONE || path >= MM_PATHS || !path_both(mm) ||
      (flags & SUBSCRIPTION_NOMOVE))
    return 0;
  return (flags & (path == MM_PATH_FIXED ? SUBSCRIPTION_PATH_ROTOR :
                                           SUBSCRIPTION_PATH_FIXED)) != 0;
}

int
linuxdvb_path_join_ok ( mpegts_input_t *mi, mpegts_mux_t *mm, int flags, int weight )
{
  int path = mm->mm_path_tune;

  if (path <= MM_PATH_NONE || path >= MM_PATHS || !path_both(mm))
    return 1;
  /* (a subscription that asks for the way of the tune, or one that never
   * moves a dish, joins the tune as it is) */
  if (flags & ((path == MM_PATH_FIXED ? SUBSCRIPTION_PATH_FIXED : SUBSCRIPTION_PATH_ROTOR) |
               SUBSCRIPTION_NOMOVE))
    return 1;
  /* (one that asks for the other way never does: it would get the data of
   * this one) */
  if (path_asked_other(mm, flags))
    return -1;
  return !path_prefers_other(mm, path, weight);
}

/* join: the subscription joins a tune of mm that runs on the tuner */
static int
path_intended ( mpegts_input_t *mi, mpegts_mux_t *mm, int flags, int weight, int join )
{
  int paths = path_of_frontend((linuxdvb_frontend_t *)mi, mm);
  int path, here;

  if (paths == 0)
    return MM_PATH_NONE;
  if (flags & SUBSCRIPTION_PATH_FIXED)
    return (paths & (1 << MM_PATH_FIXED)) ? MM_PATH_FIXED : -1;
  if (flags & SUBSCRIPTION_PATH_ROTOR)
    return (paths & (1 << MM_PATH_ROTOR)) ? MM_PATH_ROTOR : -1;
  /* (a mux tuned here already: the way it is tuned through - what joins it
   * takes that one) */
  if (join && mm->mm_active && mm->mm_active->mmi_input == mi &&
      mm->mm_path_tune > MM_PATH_NONE)
    return mm->mm_path_tune;
  if (paths != PATHS_BOTH)
    return paths == (1 << MM_PATH_FIXED) ? MM_PATH_FIXED : MM_PATH_ROTOR;
  if (weight >= 0 && weight < SUBSCRIPTION_PRIO_MIN)
    return MM_PATH_FIXED;
  path = linuxdvb_path_default(mm);
  /* a client that cannot have the RF input for the way chosen for the mux
   * takes the way the input is set up through, if that way receives the
   * mux: it joins the input as it stands, nothing is switched and no dish
   * moves */
  if (weight >= SUBSCRIPTION_PRIO_MIN) {
    here = linuxdvb_frontend_rf_input_path((linuxdvb_frontend_t *)mi, mm, flags, weight);
    if (here > MM_PATH_NONE && here != path &&
        linuxdvb_path_rank(mm, here) != LINUXDVB_PATH_NO_SIGNAL)
      return here;
  }
  return path;
}

int
linuxdvb_path_intended ( mpegts_input_t *mi, mpegts_mux_t *mm, int flags, int weight )
{
  return path_intended(mi, mm, flags, weight, 1);
}

/* whether the running tune of mm ends when the subscription starts it
 * (mpegts_mux_instance_start) */
static int
path_tune_ends ( mpegts_mux_t *mm, int flags, int weight )
{
  return mm->mm_active != NULL &&
         linuxdvb_path_join_ok(mm->mm_active->mmi_input, mm, flags, weight) <= 0 &&
         mpegts_mux_tune_ends(mm, weight);
}

int
linuxdvb_path_next
  ( mpegts_input_t *mi, mpegts_mux_t *mm, int flags, int weight, int *later )
{
  int path;

  *later = 0;
  if (!path_both(mm))
    return MM_PATH_NONE;
  path = path_intended(mi, mm, flags, weight, !path_tune_ends(mm, flags, weight));
  if (path <= MM_PATH_NONE)
    return MM_PATH_NONE;
  *later = path != linuxdvb_path_default(mm);
  return path;
}

int
linuxdvb_path_of_start ( mpegts_mux_t *mm, int flags, int weight )
{
  if (!path_both(mm))
    return MM_PATH_NONE;
  if (mm->mm_active && mm->mm_path_tune > MM_PATH_NONE && !path_tune_ends(mm, flags, weight))
    return mm->mm_path_tune;
  if (flags & SUBSCRIPTION_PATH_FIXED)
    return MM_PATH_FIXED;
  if (flags & SUBSCRIPTION_PATH_ROTOR)
    return MM_PATH_ROTOR;
  return weight < SUBSCRIPTION_PRIO_MIN ? MM_PATH_FIXED : linuxdvb_path_default(mm);
}

int
linuxdvb_path_none_receives ( const mpegts_mux_t *mm )
{
  return linuxdvb_path_of_network(mm->mm_network) == PATHS_BOTH &&
         linuxdvb_path_rank(mm, MM_PATH_FIXED) == LINUXDVB_PATH_NO_SIGNAL &&
         linuxdvb_path_rank(mm, MM_PATH_ROTOR) == LINUXDVB_PATH_NO_SIGNAL;
}

int
linuxdvb_path_check
  ( mpegts_input_t *mi, mpegts_mux_t *mm, int flags, int weight, int path, int *fallback )
{
  int asked = flags & (SUBSCRIPTION_PATH_FIXED | SUBSCRIPTION_PATH_ROTOR);
  int w, dead;

  *fallback = 0;
  if (path < MM_PATH_NONE)
    return MI_IS_ENABLED_NEVER;
  /* A subscription that asks for a way gets no data of the other one. While
   * the mux is tuned through that, on whatever tuner, there is no tuner for
   * it - but where background work that weighs less alone holds that tune:
   * it ends for the subscription (mpegts_mux_instance_start) */
  if (path_asked_other(mm, flags) && weight >= 0 && !mpegts_mux_tune_ends(mm, weight))
    return MI_IS_ENABLED_RETRY;
  /* A mux tuned here is joined through the way it is tuned through, which
   * moves nothing. A client takes a better way that is free instead, but
   * only if background work alone holds the tune, or if it has no signal:
   * the tune then ends for the client (mpegts_mux_instance_start), while one
   * that another client receives goes on and is joined as it is. The client
   * starts the instance of another tuner that is free for the better way, or
   * this one again if there is no such tuner */
  if (mm->mm_active && mm->mm_active->mmi_input == mi && path == mm->mm_path_tune) {
    if (linuxdvb_path_join_ok(mi, mm, flags, weight))
      return MI_IS_ENABLED_OK;
    tvh_mutex_lock(&mi->mi_output_lock);
    w = mpegts_mux_instance_weight(mm->mm_active);
    tvh_mutex_unlock(&mi->mi_output_lock);
    dead = mpegts_mux_tune_dead(mm);
    return (dead || w < SUBSCRIPTION_PRIO_MIN) &&
           path_free(mm, path_other(path), dead ? weight : SUBSCRIPTION_PRIO_MIN,
                     (linuxdvb_frontend_t *)mi) ?
           MI_IS_ENABLED_NEVER : MI_IS_ENABLED_OK;
  }
  /* (weight < 0: the instances of the mux are made - one for each way) */
  if (asked || path == MM_PATH_NONE || weight < 0 || !path_both(mm))
    return MI_IS_ENABLED_OK;
  if (path == MM_PATH_ROTOR && weight < SUBSCRIPTION_PRIO_MIN)
    return MI_IS_ENABLED_NEVER;
  /* background work goes to the fixed dish so that it leaves the rotor
   * alone - but only where that dish is known to receive the mux: a mux
   * that locks through the rotor only is not tuned in the background at all
   * (kept warm, grabbed), instead of a tune that locks on nothing or on a
   * neighbour */
  if (weight < SUBSCRIPTION_PRIO_MIN && !path_known(mm, MM_PATH_FIXED)) {
    tvhtrace(LS_LINUXDVB, "%s - no background work through the fixed dish: it is not known "
             "to receive the mux", mm->mm_nicename);
    return MI_IS_ENABLED_NEVER;
  }
  /* (a frontend with both ways chose already) */
  if (path_of_frontend((linuxdvb_frontend_t *)mi, mm) != PATHS_BOTH &&
      path_prefers_other(mm, path, weight))
    return MI_IS_ENABLED_NEVER;
  *fallback = path == MM_PATH_ROTOR && linuxdvb_path_default(mm) != MM_PATH_ROTOR;
  return MI_IS_ENABLED_OK;
}

void
linuxdvb_path_tune_failed ( mpegts_mux_instance_t *mmi, int path )
{
  /* This says nothing about the way if the tuner itself refused the
   * parameters of the mux (mmi_tune_failed), or if the dish stands elsewhere
   * and may not be moved for background work */
  if (path <= MM_PATH_NONE || path >= MM_PATHS || mmi->mmi_tune_failed ||
      (mmi->mmi_start_flags & SUBSCRIPTION_NOMOVE))
    return;
  mmi->mmi_mux->mm_path_nolock[path] = getmonoclock();
}

void
linuxdvb_path_move ( linuxdvb_frontend_t *lfe, mpegts_mux_t *mm, int path )
{
  mpegts_mux_instance_t *mmi = mm->mm_active;
  mpegts_input_t *mi = (mpegts_input_t *)lfe;
  int other = path_other(path), w;

  lock_assert(&global_lock);
  if (mmi == NULL || mmi->mmi_input != mi || !path_both(mm))
    return;
  tvh_mutex_lock(&mi->mi_output_lock);
  w = mpegts_mux_instance_weight(mmi);
  tvh_mutex_unlock(&mi->mi_output_lock);
  if (w < SUBSCRIPTION_PRIO_MIN)
    return;
  if (!path_better(mm, other)) {
    tvhinfo(LS_LINUXDVB, "%s - bad data through the %s: the %s failed too, its clients stay",
            mm->mm_nicename, path_names[path], path_names[other]);
    return;
  }
  if (!path_free(mm, other, LINUXDVB_ROTOR_BUSY, NULL)) {
    tvhinfo(LS_LINUXDVB, "%s - bad data through the %s: no tuner is free for the %s, its "
            "clients stay", mm->mm_nicename, path_names[path], path_names[other]);
    return;
  }
  tvhinfo(LS_LINUXDVB, "%s - bad data through the %s: its clients take the %s",
          mm->mm_nicename, path_names[path], path_names[other]);
  /* (the tune as a whole: the tuner of the other way may be this one, and a
   * client that left alone would be put back to the ones still here) */
  mpegts_mux_restart(mm);
}

/* **************************************************************************
 * The way of a scan
 * *************************************************************************/

int
linuxdvb_path_scan ( mpegts_mux_t *mm )
{
  tvh_hardware_t *th;
  linuxdvb_adapter_t *la;
  linuxdvb_frontend_t *lfe;
  linuxdvb_satconf_t *ls;
  linuxdvb_satconf_ele_t *lse;

  if (!path_both(mm))
    return MM_PATH_NONE;
  LINUXDVB_FOREACH_FRONTEND(th, la, lfe)
    if ((ls = path_satconf(lfe)) != NULL &&
        (lse = path_ele(ls, mm->mm_network, MM_PATH_ROTOR)) != NULL &&
        linuxdvb_rotor_positioned(lse->lse_rotor, ls))
      return MM_PATH_ROTOR;
  return MM_PATH_FIXED;
}

/* the satconf with the external rotor of a network and the rotor's slot;
 * NULL none */
static linuxdvb_satconf_t *
path_ext_rotor ( mpegts_network_t *mn, int *slot )
{
  tvh_hardware_t *th;
  linuxdvb_adapter_t *la;
  linuxdvb_frontend_t *lfe;
  linuxdvb_satconf_t *ls;
  linuxdvb_satconf_ele_t *lse;

  LINUXDVB_FOREACH_FRONTEND(th, la, lfe)
    if ((ls = path_satconf(lfe)) != NULL &&
        (lse = path_ele(ls, mn, MM_PATH_ROTOR)) != NULL &&
        (*slot = linuxdvb_rotor_ext_slot(lse->lse_rotor)) >= 0)
      return ls;
  return NULL;
}

void
linuxdvb_path_scan_ask ( const char *net_uuid )
{
  tvh_hardware_t *th;
  linuxdvb_adapter_t *la;
  linuxdvb_frontend_t *lfe;
  mpegts_network_t *mn;
  linuxdvb_satconf_t *ls;
  char *cmd;
  int slot = -1, at;

  lock_assert(&global_lock);
  if ((mn = mpegts_network_find(net_uuid)) == NULL ||
      linuxdvb_path_of_network(mn) != PATHS_BOTH ||
      (ls = path_ext_rotor(mn, &slot)) == NULL ||
      ls->ls_rotor_extcmd == NULL || !*ls->ls_rotor_extcmd)
    return;
  cmd = strdup(ls->ls_rotor_extcmd);
  tvh_mutex_unlock(&global_lock);
  at = linuxdvb_rotor_ext_where(cmd);
  tvh_mutex_lock(&global_lock);
  /* (all may have changed meanwhile; each satconf that turns the dish with
   * this command learns where it stands) */
  LINUXDVB_FOREACH_FRONTEND(th, la, lfe)
    if ((ls = lfe->lfe_satconf) != NULL && ls->ls_rotor_extcmd && !strcmp(ls->ls_rotor_extcmd, cmd))
      linuxdvb_rotor_ext_seen(ls, at);
  free(cmd);
  if ((mn = mpegts_network_find(net_uuid)) == NULL || path_ext_rotor(mn, &slot) == NULL)
    return;
  if (at >= 0)
    tvhinfo(LS_LINUXDVB, "%s - the dish stands on slot %d, the network's is %d: its scan goes "
            "through the %s while it stays there", mn->mn_network_name ?: "", at, slot,
            at == slot ? "rotor" : "fixed dish");
  else if (at == -2)
    tvhinfo(LS_LINUXDVB, "%s - the rotor command did not tell where the dish stands: its scan "
            "goes by where it was sent last", mn->mn_network_name ?: "");
  else
    tvhinfo(LS_LINUXDVB, "%s - the dish stands on no slot: its scan goes through the fixed dish",
            mn->mn_network_name ?: "");
}
