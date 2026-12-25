/*
 *  Tvheadend - Network Scanner
 *
 *  Copyright (C) 2014 Adam Sutton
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

#include "input.h"
#include "input/mpegts/mpegts_dvb.h"
#include "input/mpegts/mpegts_pidstats.h"
#if ENABLE_LINUXDVB
#include "input/mpegts/linuxdvb.h"
#endif
#if ENABLE_DECAP
#include "input/mpegts/mpegts_decap.h"
#endif
#include "dvbbuffer/tvh_dvbbuffer.h"

/******************************************************************************
 * Timer
 *****************************************************************************/

/* Notify */
static void
mpegts_network_scan_notify ( mpegts_mux_t *mm )
{
  idnode_notify_changed(&mm->mm_id);
  idnode_notify_changed(&mm->mm_network->mn_id);
}

/*
 * rules:
 *   1) prefer weight
 *   2) prefer muxes with the newer timestamp (scan interrupted?)
 *   3) do standard mux sorting
 */
static int
mm_cmp ( mpegts_mux_t *a, mpegts_mux_t *b )
{
  int r = b->mm_scan_weight - a->mm_scan_weight;
  if (r == 0) {
    int64_t l = b->mm_start_monoclock - a->mm_start_monoclock;
    if (l == 0)
      return mpegts_mux_compare(a, b);
    r = l > 0 ? 1 : -1;
  }
  return r;
}

/*
 * rules:
 *   1) prefer weight
 *   2) prefer muxes with the oldest timestamp
 *   3) do standard mux sorting
 */
static int
mm_cmp_idle ( mpegts_mux_t *a, mpegts_mux_t *b )
{
  int r = b->mm_scan_weight - a->mm_scan_weight;
  if (r == 0) {
    int64_t l = a->mm_start_monoclock - b->mm_start_monoclock;
    if (l == 0)
      return mpegts_mux_compare(a, b);
    r = l > 0 ? 1 : -1;
  }
  return r;
}

static int mpegts_network_scan_next_path ( const mpegts_mux_t *mm );
static void mpegts_network_scan_queue_add0
  ( mpegts_mux_t *mm, int weight, int flags, int delay );

static void
mpegts_network_scan_at ( mpegts_network_t *mn, int64_t when )
{
  if (!mtimer_armed(&mn->mn_scan_timer) || mn->mn_scan_timer.mti_expire > when)
    mtimer_arm_abs(&mn->mn_scan_timer, mpegts_network_scan_timer_cb, mn, when);
}

void
mpegts_network_scan_soon ( mpegts_network_t *mn, int secs )
{
  mpegts_network_scan_at(mn, mclk() + sec2mono(secs));
}

/* a sub-mux whose transponder is tuned (it is scanned through the way that
 * is tuned through) */
static int
mpegts_network_scan_top_tuned ( mpegts_mux_t *mm )
{
#if ENABLE_DECAP
  if (!mpegts_mux_is_submux(mm))
    return 0;
  while (mm && mpegts_mux_is_submux(mm))
    mm = mpegts_submux_parent(mm);
  return mm && mm->mm_active != NULL;
#else
  return 0;
#endif
}

#if ENABLE_MPEGTS_DVB
/* whether this is the scan of a blind tune that moved the mux to another
 * frequency and has not locked there (dvb_mux_blind_moved) */
static int
mpegts_network_scan_blind_moved ( mpegts_mux_t *mm )
{
  return idnode_is_instance(&mm->mm_id, &dvb_mux_dvbs_class) &&
         dvb_mux_blind_moved((dvb_mux_t *)mm);
}
#endif

/* whether mm is a sub-mux, on any level, of a disabled or ignored mux */
static int
mpegts_network_scan_parent_off ( mpegts_mux_t *mm )
{
#if ENABLE_DECAP
  while (mm && mpegts_mux_is_submux(mm)) {
    mm = mpegts_submux_parent(mm);
    if (mm && mm->mm_enabled != MM_ENABLE)
      return 1;
  }
#endif
  return 0;
}

static void
mpegts_network_scan_queue_del0 ( mpegts_mux_t *mm )
{
  mpegts_network_t *mn = mm->mm_network;
  if (mm->mm_scan_state == MM_SCAN_STATE_ACTIVE) {
    TAILQ_REMOVE(&mn->mn_scan_active, mm, mm_scan_link);
  } else if (mm->mm_scan_state == MM_SCAN_STATE_PEND) {
    TAILQ_REMOVE(&mn->mn_scan_pend, mm, mm_scan_link);
  } else if (mm->mm_scan_state == MM_SCAN_STATE_IPEND) {
    TAILQ_REMOVE(&mn->mn_scan_ipend, mm, mm_scan_link);
  }
}

#if ENABLE_DECAP
/* Whether the scan of a sub-mux has to wait for the scan of the mux it is
 * in. A sub-mux that is known needs nothing of that scan - but the service
 * it is carried in: it takes its stream through it, and a stage may hand
 * the name of that service to what it starts. Where that service is not
 * there (the services of its parent were deleted), or has no name yet, the
 * scan of its parent brings it: while that waits in a queue that is served
 * no later than its own, or runs, the sub-mux stays where it is, and the end
 * of that scan runs the queues again. It waits for one scan of its parent,
 * no longer: once a scan of the parent ran to its end after the sub-mux was
 * queued, the sub-mux is scanned with what there is - a service that is
 * gone and stays so, a parent whose scans fail. (The idle scan queues the
 * parent again at the end of each of its scans: such a sub-mux waited for
 * good.) */
static int
mpegts_network_scan_parent_first ( const mpegts_mux_t *mm )
{
  mpegts_mux_t *parent;
  const mpegts_service_t *svc;

  if (!mpegts_mux_is_submux(mm) || mm->mm_sub_service == 0 ||
      (parent = mpegts_submux_parent(mm)) == NULL)
    return 0;
  if (parent->mm_scan_state != MM_SCAN_STATE_ACTIVE &&
      parent->mm_scan_state != MM_SCAN_STATE_PEND &&
      !(mm->mm_scan_state == MM_SCAN_STATE_IPEND && parent->mm_scan_state == MM_SCAN_STATE_IPEND))
    return 0;
  svc = mpegts_submux_carrier(mm);
  if (svc && svc->s_dvb_svcname && svc->s_dvb_svcname[0])
    return 0;
  /* (a service without a name in a mux that was read: its SDT does not
   * name it, another scan will not either) */
  if (svc && MM_SCAN_CHECK_OK(parent))
    return 0;
  return parent->mm_scan_ended <= mm->mm_scan_queued;
}

/* A sub-mux unpacked from the stream of its parent (an input stream too, out
 * of the BBFrames its parent is tuned for - not one a tuner picks itself)
 * whose parent waits for its own scan, or is tuned
 * for it and its receiver tells no lock yet: it starts with the lock of the parent
 * (mpegts_network_scan_submux_kick), on the tuner the parent has. Started
 * before, it would tune the parent itself - or find no tuner for it and
 * try again and again. A parent tuned for other work: the sub-mux joins it
 * at once; one that is scanned no more: the sub-mux goes as before. */
static int
mpegts_network_scan_parent_tunes ( const mpegts_mux_t *mm )
{
  const mpegts_mux_t *parent;

  if (!mpegts_mux_is_submux(mm) || (parent = mpegts_submux_parent(mm)) == NULL)
    return 0;
  /* (an input stream of a transponder not tuned for its BBFrames: a tuner
   * picks it itself, it needs no parent) */
  if (mpegts_submux_isi(mm) >= 0 && mpegts_decap_mux_kind((mpegts_mux_t *)parent) != DECAP_GS)
    return 0;
  /* (a lock only from a receiver that tells one: a tuner, a stage that
   * demodulates - not a SAT>IP or HDHomeRun input, nor a sub-mux that is
   * only unpacked, where the sub-mux joins its parent at once) */
  if (parent->mm_scan_state == MM_SCAN_STATE_ACTIVE)
    return parent->mm_scan_rx.told && !parent->mm_scan_rx.locked;
  if (parent->mm_active)
    return 0;
  return parent->mm_scan_state == MM_SCAN_STATE_PEND ||
         (parent->mm_scan_state == MM_SCAN_STATE_IPEND &&
          mm->mm_scan_state == MM_SCAN_STATE_IPEND);
}

/* the scan of a mux has its lock: its sub-muxes that wait for it start now,
 * not with the next round of the queue */
static void
mpegts_network_scan_submux_kick ( mpegts_mux_t *mm )
{
  mpegts_mux_t *sub;

  MPEGTS_SUBMUX_FOREACH(sub, mm)
    if (sub->mm_scan_state == MM_SCAN_STATE_PEND || sub->mm_scan_state == MM_SCAN_STATE_IPEND) {
      tvhdebug(LS_MPEGTS, "%s - locked: the scans of its sub-muxes start", mm->mm_nicename);
      mpegts_network_scan_soon(mm->mm_network, 0);
      return;
    }
}
#endif

/*
 * Whether the scan of a tuned mux joins it at once: everything that holds
 * it weighs less than the scan (a keep; for a scan of a user also an EPG
 * grab and a mux kept warm), or it runs for nobody but subscriptions that
 * never move a dish (SUBSCRIPTION_NOMOVE). Those are two kinds, and the
 * scan joins both whatever they weigh:
 * - a mux kept warm (dvbbuffer): it stays as it is, its scan would wait for
 *   good;
 * - an OTA EPG grab: it weighs more than an idle or a planned scan, but it
 *   only reads tables of the stream that is tuned, as the scan does - the
 *   two do not disturb each other, and the scan need not have the mux tuned
 *   once more when the grab is over. Also that of a sub-mux in the mux: the
 *   subscription of the sub-mux on it never moves a dish while none of its
 *   clients does.
 * Else the scan waits for the mux to be started again.
 */
static int
mpegts_network_scan_may_join ( mpegts_mux_t *mm )
{
  mpegts_input_t *mi = mm->mm_active ? mm->mm_active->mmi_input : NULL;
  const service_t *s;
  const th_subscription_t *ths;
  int join, warm = 0, other = 0;

  if (mi == NULL)
    return 0;
  tvh_mutex_lock(&mi->mi_output_lock);
  join = mpegts_mux_instance_weight(mm->mm_active) < mm->mm_scan_weight;
  if (!join) {
    LIST_FOREACH(s, &mm->mm_transports, s_active_link)
      LIST_FOREACH(ths, &s->s_subscriptions, ths_service_link) {
        if (ths->ths_flags & SUBSCRIPTION_NOMOVE)
          warm = 1;
        else
          other = 1;
      }
    join = warm && !other;
  }
  tvh_mutex_unlock(&mi->mi_output_lock);
  return join;
}

/* the ways the network of a mux is received through now (1 << MM_PATH_*) */
static int
mpegts_network_scan_ways ( const mpegts_mux_t *mm )
{
#if ENABLE_LINUXDVB
  return linuxdvb_path_of_network(mm->mm_network);
#else
  return 0;
#endif
}

/* The result of a mux both a fixed dish and a rotor reach, after a scan
 * with result: the better one of its ways (one it is received through is
 * enough for it to be there) */
static int
mpegts_network_scan_ways_result ( const mpegts_mux_t *mm, int result )
{
  static const int8_t ranks[] = { [MM_SCAN_OK] = 3, [MM_SCAN_PARTIAL] = 2, [MM_SCAN_FAIL] = 1,
                                  [MM_SCAN_IGNORE] = 0 };
  int ways = mpegts_network_scan_ways(mm), p, r;

  if (ways == ((1 << MM_PATH_FIXED) | (1 << MM_PATH_ROTOR)))
    for (p = MM_PATH_FIXED; p < MM_PATHS; p++) {
      r = mm->mm_path[p].result;
      if (r >= 0 && r < ARRAY_SIZE(ranks) && ranks[r] > ranks[result])
        result = r;
    }
  return result;
}

/* A user scan of ways, one of which is gone meanwhile (its tuner or its
 * satconf element was switched off): the other stays; 1: none is left, the
 * scan has nothing to tell */
static int
mpegts_network_scan_drop_ways ( mpegts_mux_t *mm )
{
  int gone = mm->mm_scan_paths & ~mpegts_network_scan_ways(mm);

  if (gone == 0)
    return 0;
  mm->mm_scan_paths &= ~gone;
  tvhinfo(LS_MPEGTS, "%s - no tuner has the %s any more: %s", mm->mm_nicename,
          gone == (1 << MM_PATH_FIXED) ? "fixed dish" :
          gone == (1 << MM_PATH_ROTOR) ? "rotor" : "ways of the scan",
          mm->mm_scan_paths ? "the scan takes the other way only" : "its scan ends");
  return mm->mm_scan_paths == 0;
}

/* Whether an input of the network can start scans of this kind (flags)
 * through the way path (MM_PATH_NONE: any): it is there, it is switched on,
 * and it takes part in initial or idle scans. As long as there is none, the
 * muxes wait for it, since it may be switched on or plugged in later. If
 * there is one and it does not take the mux, waiting does not help. */
static int
mpegts_network_scan_has_input ( mpegts_mux_t *mm, int flags, int path )
{
  const mpegts_network_link_t *mnl;
  mpegts_input_t *mi;
  int later;

  /* (if the network has only this way, any input will do) */
  if (mpegts_network_scan_ways(mm) == (1 << path))
    path = MM_PATH_NONE;
  LIST_FOREACH(mnl, &mm->mm_network->mn_inputs, mnl_mn_link) {
    mi = mnl->mnl_input;
    if (mi->mi_is_enabled(mi, NULL, flags, mm->mm_scan_weight) != MI_IS_ENABLED_NEVER &&
        (path == MM_PATH_NONE || mi->mi_tune_path == NULL ||
         mi->mi_tune_path(mi, mm, flags, mm->mm_scan_weight, &later) == path))
      return 1;
  }
  return 0;
}

/* Whether all the inputs of the network that can start the scan of mm are
 * taken by something that weighs as much, so that no mux of the network can be
 * tuned for a scan of this weight at present. The RF input that tuners share
 * is not looked at, because it depends on the mux whether it fits. For IPTV,
 * the limits of the network are asked for, which are the same for each of
 * its muxes. */
static int
mpegts_network_scan_inputs_taken ( mpegts_mux_t *mm )
{
  const int flags = mm->mm_scan_flags, weight = mm->mm_scan_weight;
  const mpegts_network_link_t *mnl;
  mpegts_input_t *mi;
  mpegts_mux_t *any = NULL;
#if ENABLE_IPTV
  extern const idclass_t iptv_network_class;

  if (idnode_is_instance(&mm->mm_network->mn_id, &iptv_network_class))
    any = mm;
#endif
  LIST_FOREACH(mnl, &mm->mm_network->mn_inputs, mnl_mn_link) {
    mi = mnl->mnl_input;
    if (mi->mi_is_enabled(mi, NULL, flags, weight) == MI_IS_ENABLED_OK &&
        mi->mi_get_weight(mi, any, flags, weight) < weight)
      return 0;
  }
  return 1;
}

/* Starts the scan of a waiting mux. Returns 1 if the mux has to go on waiting
 * because no input can start any scan of this kind and weight at present.
 * Otherwise it returns 0: the scan runs or is over, or the mux waits for
 * something that concerns it alone. */
static int
mpegts_network_scan_do_mux ( mpegts_mux_t *mm )
{
  int r, state = mm->mm_scan_state, path, flags, moved = 0;

  assert(state == MM_SCAN_STATE_PEND ||
         state == MM_SCAN_STATE_IPEND ||
         state == MM_SCAN_STATE_ACTIVE);

  /* started meanwhile (the start of another mux of the queue started it: a
   * linked tuner, a sub-mux and its parent): its scan runs, its timeout
   * is set */
  if (state == MM_SCAN_STATE_ACTIVE)
    return 0;

#if ENABLE_DECAP
  /* a transponder no tuner hears as BBFrames, whose input streams tuners
   * pick themselves: they are scanned in its place (when it was queued
   * they may not have been there - made at once from the NIT -, or the
   * network had no inputs yet - at the start) */
  if (!mm->mm_active &&
      mpegts_submux_scan_streams(mm, mm->mm_scan_weight ?: SUBSCRIPTION_PRIO_SCAN_INIT,
                                 mm->mm_scan_flags, 0)) {
    mpegts_network_scan_queue_del0(mm);
    mm->mm_scan_state  = MM_SCAN_STATE_IDLE;
    mm->mm_scan_weight = 0;
    mpegts_network_scan_notify(mm);
    /* (a blind tune of it is over: this scan tells it nothing) */
    mpegts_network_scan_blind_end(mm, MM_SCAN_NONE);
    return 0;
  }
  /* (the service it is carried in is not there yet: the scan of its parent
   * brings it) */
  if (mpegts_network_scan_parent_first(mm)) {
    tvhtrace(LS_MPEGTS, "%s - scan waits for the service it is carried in", mm->mm_nicename);
    return 0;
  }
  /* (it starts with the lock of the parent's scan, on that tuner) */
  if (mpegts_network_scan_parent_tunes(mm)) {
    tvhtrace(LS_MPEGTS, "%s - scan waits for the lock of its parent", mm->mm_nicename);
    return 0;
  }
#endif

  /* a scan through one way does not join the mux tuned through the other
   * one: it takes it over from lighter work (a mux kept warm or recently
   * used, an EPG grab), else it waits for it to be let go */
  if (mpegts_network_scan_drop_ways(mm)) {
    mpegts_network_scan_mux_cancel(mm, 0);
    return 0;
  }
  path = mpegts_network_scan_next_path(mm);
#if ENABLE_LINUXDVB
  /* (a scan that asks for no way, at a position both reach: by where the
   * dish stands - the rotor when it is there, else the fixed dish; a mux
   * tuned already is joined as it is, a sub-mux whose transponder is tuned
   * too) */
  if (path == MM_PATH_NONE && mm->mm_active == NULL && !mpegts_network_scan_top_tuned(mm))
    path = linuxdvb_path_scan(mm);
#endif
  if (mm->mm_active && path != MM_PATH_NONE && mm->mm_active->mmi_input->mi_get_path &&
      mm->mm_active->mmi_input->mi_get_path(mm->mm_active->mmi_input, mm) != path) {
    if (!mpegts_network_scan_may_join(mm)) {
      tvhtrace(LS_MPEGTS, "%s - scan waits, the mux is tuned through the other way", mm->mm_nicename);
      return 0;
    }
    tvhdebug(LS_MPEGTS, "%s - tuned through the other way for lighter work only: the scan "
             "takes it over", mm->mm_nicename);
    mm->mm_stop(mm, 1, SM_CODE_SUBSCRIPTION_OVERRIDDEN);
  }

  /* Don't try to subscribe already tuned muxes - but one that only work of
   * less weight than the scan holds (an EPG grab, a keep): the scan joins it
   * at once instead of waiting until it is let go */
  if (mm->mm_active) {
    /* (one that is only kept warm stays as it is: its scan runs on it, it
     * would wait for good otherwise) */
    if (!mpegts_network_scan_may_join(mm)) {
      tvhtrace(LS_MPEGTS, "%s - scan skipped, mux is already tuned", mm->mm_nicename);
      return 0;
    }
    tvhdebug(LS_MPEGTS, "%s - scan joins the tuned mux (only lighter work, a warm mux "
             "or an EPG grab holds it)", mm->mm_nicename);
  }

#if ENABLE_DECAP
  /* an input stream no tuner of its network can take, neither out of the
   * BBFrames of its transponder nor directly: it fails now, it would wait
   * for a tuner for good */
  if (!mm->mm_active && !mpegts_submux_isi_reachable(mm)) {
    tvhinfo(LS_MPEGTS, "%s - scan failed: no tuner gives BBFrames or picks an input stream",
            mm->mm_nicename);
    mm->mm_scan_paths = 0;
    goto failed;
  }
#endif

  /* Attempt to tune */
  flags = mm->mm_scan_flags |
          (path == MM_PATH_FIXED ? SUBSCRIPTION_PATH_FIXED :
           path == MM_PATH_ROTOR ? SUBSCRIPTION_PATH_ROTOR : 0) |
          SUBSCRIPTION_ONESHOT |
          SUBSCRIPTION_TABLES;
  r = mpegts_mux_subscribe(mm, NULL, "scan", mm->mm_scan_weight, flags);

  /* Started */
  state = mm->mm_scan_state;
  if (!r) {
    assert(state == MM_SCAN_STATE_ACTIVE);
    return 0;
  }
  assert(state == MM_SCAN_STATE_PEND ||
         state == MM_SCAN_STATE_IPEND);

  /* If there is no input that can start the scan, the mux waits for one. (If
   * only the way of this mux has no input, the others of the queue may take the
   * other way.) If there is one and it refuses the mux, the scan has failed.
   * The mux would wait for good otherwise, and the rest of the queue with it */
  if (r == SM_CODE_NO_ADAPTERS && !mpegts_network_scan_has_input(mm, flags, path)) {
    tvhtrace(LS_MPEGTS, "%s - scan waits (%s)", mm->mm_nicename, streaming_code2txt(r));
    return path == MM_PATH_NONE;
  }
  /* No free tuner for this mux: it waits, the queue goes on - what is free
   * depends on the mux (tuners that share an RF input take only what is of
   * the polarisation and band it is set to, a dish stands at one place),
   * so a mux further on may start where this one cannot */
  if (r == SM_CODE_NO_FREE_ADAPTER) {
    tvhtrace(LS_MPEGTS, "%s - scan waits (%s)", mm->mm_nicename, streaming_code2txt(r));
    return mpegts_network_scan_inputs_taken(mm);
  }

  /* (why, at the mux: the input may have told more) */
  tvhinfo(LS_MPEGTS, "%s - scan failed: %s", mm->mm_nicename, streaming_code2txt(r));

  /* (a user scan of ways: it could not start through this one) */
  mm->mm_scan_paths &= ~(1 << path);

  /* Failed */
#if ENABLE_DECAP
failed:
#endif
  mpegts_network_scan_queue_del0(mm);
#if ENABLE_MPEGTS_DVB
  /* (a blind tune at another frequency than that of the mux says nothing about
   * it, see mpegts_network_scan_mux_done0) */
  moved = mpegts_network_scan_blind_moved(mm);
#endif
  r = mpegts_network_scan_ways_result(mm, MM_SCAN_FAIL);
  if (!moved && mm->mm_scan_result != r) {
    mm->mm_scan_result = r;
    idnode_changed(&mm->mm_id);
  }
#if ENABLE_MPEGTS_DVB
  if (!moved)
    dvb_network_scan_failed(mm);
#endif
  mm->mm_scan_state  = MM_SCAN_STATE_IDLE;
  mm->mm_scan_weight = 0;
  mpegts_network_scan_notify(mm);
  /* (a blind tune that could not start: it failed - else its flags stayed,
   * a new mux stayed, the next blind tune of the carrier was refused) */
  mpegts_network_scan_blind_end(mm, MM_SCAN_FAIL);
  mpegts_network_scan_next_way(mm);
  return 0;
}

/* Starts what can be started from a queue, the one of the muxes in this state.
 * Returns when the first mux that is left out for now (mm_scan_after) is due,
 * or next if that is earlier */
static int64_t
mpegts_network_scan_run ( mpegts_mux_queue_t *q, mpegts_mux_scan_state_t state, int64_t next )
{
  mpegts_mux_t *mm, *nxt;
  int busy = 0, kind = 0;

  /* (a start may take the next mux of the queue along - a linked tuner, a
   * sub-mux and its parent: when it left the queue, the walk starts over;
   * each time one mux less is left) */
  for (mm = TAILQ_FIRST(q); mm != NULL; mm = nxt) {
    nxt = TAILQ_NEXT(mm, mm_scan_link);
    if (mm->mm_scan_after > mclk()) {
      next = MIN(next, mm->mm_scan_after);
      continue;
    }
    /* No input is left for scans of this kind, or for any scan at all if it was
     * a user scan, as all inputs take part in those. Only what is already tuned
     * can still be scanned, so the other muxes that are waiting are not tried
     * in vain */
    if (mm->mm_scan_weight <= busy &&
        (mm->mm_scan_flags == kind || (kind & SUBSCRIPTION_USERSCAN)) &&
        !mm->mm_active && !mpegts_network_scan_top_tuned(mm))
      continue;
    if (mpegts_network_scan_do_mux(mm)) {
      busy = mm->mm_scan_weight;
      kind = mm->mm_scan_flags;
    }
    if (nxt && nxt->mm_scan_state != state)
      nxt = TAILQ_FIRST(q);
  }
  return next;
}

void
mpegts_network_scan_timer_cb ( void *p )
{
  mpegts_network_t *mn = p;
  /* Really this is just a safety measure as we'd normally expect the timer
   * to be forcefully triggered on finish of a mux scan */
  int64_t next = mclk() + sec2mono(120);

  /* (switched off: the muxes wait until it is switched on again) */
  if (!mn->mn_enabled)
    return;

  next = mpegts_network_scan_run(&mn->mn_scan_pend, MM_SCAN_STATE_PEND, next);
  if (mn->mn_scan_idle_after <= mclk())
    next = mpegts_network_scan_run(&mn->mn_scan_ipend, MM_SCAN_STATE_IPEND, next);
  else if (!TAILQ_EMPTY(&mn->mn_scan_ipend))
    next = MIN(next, mn->mn_scan_idle_after);

  /* (A timer that has been set during this run stays if it is due earlier.
   * Otherwise a mux that was queued in the course of the run, such as an input
   * stream that a transponder hands its scan to, would have to wait two
   * minutes.) */
  mpegts_network_scan_at(mn, next);
}

/******************************************************************************
 * Mux transition
 *****************************************************************************/

static void
mpegts_network_scan_idle_mux_add ( mpegts_network_t *mn, mpegts_mux_t *mm )
{
  /* the state tells the queue (mpegts_network_scan_queue_del0) */
  mm->mm_scan_state  = MM_SCAN_STATE_IPEND;
  mm->mm_scan_weight = SUBSCRIPTION_PRIO_SCAN_IDLE;
  mm->mm_scan_flags  = SUBSCRIPTION_IDLESCAN;
  mm->mm_scan_queued = mclk();
  mm->mm_scan_after  = 0;
  TAILQ_INSERT_SORTED_R(&mn->mn_scan_ipend, mpegts_mux_queue, mm,
                        mm_scan_link, mm_cmp_idle);
  mpegts_network_scan_soon(mn, 10);
}

/* How a mux is received while it is scanned: a receiver tells (a tuner
 * with every status it reads, a stage that demodulates with its signal) */
void
mpegts_mux_scan_signal
  ( mpegts_mux_t *mm, int lock, int signal, int signal_scale, int snr, int snr_scale )
{
  /* (a probe without a scan also reports how the mux is received) */
  if (mm->mm_scan_state != MM_SCAN_STATE_ACTIVE && mm->mm_probe == NULL)
    return;
  mm->mm_scan_rx.told = 1;
  if (lock && !mm->mm_scan_rx.locked) {
    mm->mm_scan_rx.locked = 1;
    mpegts_mux_scan_locked(mm);
#if ENABLE_DECAP
    mpegts_network_scan_submux_kick(mm);
#endif
  }
  /* the level: of whatever comes in. A receiver that changes its scale
   * (a driver that answers another way after a while): from then on */
  if (signal_scale != SIGNAL_STATUS_SCALE_UNKNOWN) {
    if (mm->mm_scan_rx.signal_scale != signal_scale) {
      mm->mm_scan_rx.signal_scale = signal_scale;
      mm->mm_scan_rx.signal_sum = 0;
      mm->mm_scan_rx.signal_n = 0;
    }
    mm->mm_scan_rx.signal_sum += signal;
    mm->mm_scan_rx.signal_n++;
  }
  /* the signal to noise ratio: of a signal that is followed */
  if (lock && snr_scale != SIGNAL_STATUS_SCALE_UNKNOWN) {
    if (mm->mm_scan_rx.snr_scale != snr_scale) {
      mm->mm_scan_rx.snr_scale = snr_scale;
      mm->mm_scan_rx.snr_sum = 0;
      mm->mm_scan_rx.snr_n = 0;
    }
    mm->mm_scan_rx.snr_sum += snr;
    mm->mm_scan_rx.snr_n++;
  }
}

/* The result of a scan (mm_scan_result, mm_scan_snr set) is that of the way
 * it was received through, too (none: nothing of a way) - and the mux keeps
 * the better one of its ways */
void
mpegts_mux_scan_path_result ( mpegts_mux_t *mm, int result )
{
  int p = mm->mm_scan_rx.path;

  if (p <= MM_PATH_NONE || p >= MM_PATHS)
    return;
#if ENABLE_MPEGTS_DVB
  /* (such a scan says nothing about the way to the mux at its old
   * frequency, so no result is kept; for a user scan of both ways this way
   * is done all the same) */
  if (mpegts_network_scan_blind_moved(mm)) {
    mm->mm_scan_paths &= ~(1 << p);
    return;
  }
  dvb_mux_ways_check(mm);
#endif
  /* (this way is done, for a user scan of both ways) */
  mm->mm_scan_paths &= ~(1 << p);
  /* A scan that failed before the tuner could look for the carrier says
   * nothing about the reception: the rotor did not turn, or the RF input
   * stayed busy. What is known of the way remains */
  if (result == MM_SCAN_FAIL && !mm->mm_scan_rx.told) {
    mm->mm_scan_result = mpegts_network_scan_ways_result(mm, result);
    return;
  }
  mm->mm_path[p].result = result;
  mm->mm_path[p].snr = mm->mm_scan_snr;
  mm->mm_path[p].snr_scale = mm->mm_scan_snr_scale;
  mm->mm_path[p].tried = mm->mm_scan_tried;
  mm->mm_scan_result = mpegts_network_scan_ways_result(mm, result);
}

/* A user scan of ways goes on through the next one, once the scan through
 * one ended with a result - its own, or that of the probe it left it to */
void
mpegts_network_scan_next_way ( mpegts_mux_t *mm )
{
  if (mm->mm_scan_paths == 0 || mm->mm_scan_state != MM_SCAN_STATE_IDLE)
    return;
  mm->mm_scan_flags = 0;
  mpegts_network_scan_queue_add(mm, SUBSCRIPTION_PRIO_SCAN_USER, SUBSCRIPTION_USERSCAN, 0);
}

/* The scan is over: the means. Nothing was told: nothing is known of how
 * the mux is received (the caller says that the mux changed) */
void
mpegts_mux_scan_signal_done ( mpegts_mux_t *mm )
{
  mm->mm_scan_lock = !mm->mm_scan_rx.told ? MM_SCAN_LOCK_NONE :
                     mm->mm_scan_rx.locked ? MM_SCAN_LOCK_YES : MM_SCAN_LOCK_NO;
  mm->mm_scan_signal_scale = mm->mm_scan_rx.signal_n ? mm->mm_scan_rx.signal_scale
                                                     : SIGNAL_STATUS_SCALE_UNKNOWN;
  mm->mm_scan_signal = mm->mm_scan_rx.signal_n
                     ? (int)(mm->mm_scan_rx.signal_sum / mm->mm_scan_rx.signal_n) : 0;
  mm->mm_scan_snr_scale = mm->mm_scan_rx.snr_n ? mm->mm_scan_rx.snr_scale
                                               : SIGNAL_STATUS_SCALE_UNKNOWN;
  mm->mm_scan_snr = mm->mm_scan_rx.snr_n
                  ? (int)(mm->mm_scan_rx.snr_sum / mm->mm_scan_rx.snr_n) : 0;
}

/******************************************************************************
 * The statistics of the PIDs of a scan
 *****************************************************************************/

#define PIDSTATS_TOP 16

static void
pidstats_set ( mpegts_mux_t *mm, mpegts_pidstats_t *ps )
{
  mpegts_mux_instance_t *mmi = mm->mm_active;
  mpegts_input_t *mi = mmi ? mmi->mmi_input : NULL;

  if (mi)
    tvh_mutex_lock(&mi->mi_output_lock);
  mm->mm_pidstats = ps;
  if (mi)
    tvh_mutex_unlock(&mi->mi_output_lock);
}

#if ENABLE_MPEGTS_DVB
/* a mux whose tune a blindscan asked for and has not heard the end of */
static dvb_mux_t *
mpegts_network_scan_blind_mux ( mpegts_mux_t *mm )
{
  if (!idnode_is_instance(&mm->mm_id, &dvb_mux_dvbs_class) ||
      !dvb_mux_blind_tune((dvb_mux_t *)mm))
    return NULL;
  return (dvb_mux_t *)mm;
}
#endif

/* the scan of a tune a blindscan asked for: what the PIDs carry (all of
 * them open while it runs) - for a carrier without tables a scan reads */
static void
mpegts_network_scan_pidstats_start ( mpegts_mux_t *mm )
{
#if ENABLE_MPEGTS_DVB
  mpegts_pidstats_t *ps;

  if (mm->mm_pidstats || mm->mm_active == NULL || mpegts_mux_is_submux(mm) ||
      mpegts_network_scan_blind_mux(mm) == NULL)
    return;
  if ((ps = mpegts_pidstats_create()) == NULL)
    return;
  /* a transponder tuned for its BBFrames: the driver passes them in a PID */
  if (((dvb_mux_t *)mm)->lm_frames)
    mpegts_pidstats_bbframes(ps, DVB_BBFRAMES_PID);
  pidstats_set(mm, ps);
  mpegts_mux_update_pids(mm);
#endif
}

static void
pidstats_ids ( htsmsg_t *m, const char *name, const uint8_t *bits )
{
  htsmsg_t *l = NULL;
  int i;

  for (i = 0; i < 256; i++)
    if (bits[i >> 3] & (1 << (i & 7))) {
      if (l == NULL)
        l = htsmsg_create_list();
      htsmsg_add_u32(l, NULL, i);
    }
  if (l)
    htsmsg_add_msg(m, name, l);
}

/* the summary of statistics of the PIDs: microseconds, packets, null
 * packets, packets with a transport error, PIDs, and the top PIDs by
 * packets (at most n; 0 all of them) - packets, scrambled ones, continuity
 * errors, the stream id and elementary stream of a PES, the table ids of
 * the sections, the BBFrames of the BBFrame PID. The caller keeps the input
 * thread from feeding ps meanwhile (mi_output_lock), or ps is fed no more */
htsmsg_t *
mpegts_pidstats_msg ( mpegts_pidstats_t *ps, int n )
{
  static const char *es[] = {
    [MPEGTS_PIDSTATS_ES_MPEG2V]    = "mpeg2video",
    [MPEGTS_PIDSTATS_ES_H264]      = "h264",
    [MPEGTS_PIDSTATS_ES_HEVC]      = "hevc",
    [MPEGTS_PIDSTATS_ES_MPA]       = "mpegaudio",
    [MPEGTS_PIDSTATS_ES_ADTS]      = "aac-adts",
    [MPEGTS_PIDSTATS_ES_LATM]      = "aac-latm",
    [MPEGTS_PIDSTATS_ES_AC3]       = "ac3",
    [MPEGTS_PIDSTATS_ES_AC4]       = "ac4",
    [MPEGTS_PIDSTATS_ES_TELETEXT]  = "teletext",
    [MPEGTS_PIDSTATS_ES_SUBTITLES] = "subtitles",
    [MPEGTS_PIDSTATS_ES_OTHER]     = "other",
  };
  mpegts_pidstats_total_t tot;
  mpegts_pidstats_pid_t *top;
  htsmsg_t *m, *l, *e;
  int i;

  mpegts_pidstats_get(ps, &tot, NULL, 0);
  /* (the PIDs seen and the null PID) */
  if (n <= 0 || n > tot.pids + 1)
    n = tot.pids + 1;
  top = malloc(n * sizeof(*top));
  n = top ? mpegts_pidstats_get(ps, &tot, top, n) : 0;
  m = htsmsg_create_map();
  htsmsg_add_s64(m, "us", tot.duration);
  htsmsg_add_s64(m, "packets", tot.packets);
  htsmsg_add_s64(m, "nulls", tot.nulls);
  htsmsg_add_s64(m, "tei", tot.tei);
  htsmsg_add_s32(m, "pids", tot.pids);
  l = htsmsg_create_list();
  for (i = 0; i < n; i++) {
    e = htsmsg_create_map();
    htsmsg_add_u32(e, "pid", top[i].pid);
    htsmsg_add_s64(e, "packets", top[i].packets);
    if (top[i].scrambled)
      htsmsg_add_s64(e, "scrambled", top[i].scrambled);
    if (top[i].cc_errors)
      htsmsg_add_s64(e, "cc", top[i].cc_errors);
    if (top[i].stream_id >= 0)
      htsmsg_add_u32(e, "stream_id", top[i].stream_id);
    if (top[i].es != MPEGTS_PIDSTATS_ES_NONE && (size_t)top[i].es < ARRAY_SIZE(es) && es[top[i].es])
      htsmsg_add_str(e, "es", es[top[i].es]);
    pidstats_ids(e, "tables", top[i].tables);
    pidstats_ids(e, "short", top[i].tables_short);
    if (top[i].bbframes) {
      htsmsg_t *b = htsmsg_create_map();
      htsmsg_add_s64(b, "frames", top[i].bb.frames);
      htsmsg_add_s64(b, "hem", top[i].bb.hem);
      htsmsg_add_s64(b, "dfl_bits", top[i].bb.dfl_bits);
      if (top[i].bb.matype >= 0)
        htsmsg_add_s32(b, "matype", top[i].bb.matype);
      /* a MATYPE-2 that counts the frames: how many values it had, no
       * input streams */
      if (top[i].bb.isi_counter) {
        htsmsg_add_s32(b, "isi_counter", top[i].bb.isi_values);
      } else if (top[i].bb.isi_values) {
        /* the input streams, and the bits of the data fields of each (in
         * their order) */
        htsmsg_t *bits = htsmsg_create_list();
        int isi;

        pidstats_ids(b, "isis", top[i].bb.isis);
        for (isi = 0; isi < 256; isi++)
          if (top[i].bb.isis[isi >> 3] & (1 << (isi & 7)))
            htsmsg_add_s64(bits, NULL, mpegts_pidstats_isi_bits(ps, isi));
        htsmsg_add_msg(b, "isi_bits", bits);
      }
      htsmsg_add_msg(e, "bbframes", b);
    }
    htsmsg_add_msg(l, NULL, e);
  }
  free(top);
  htsmsg_add_msg(m, "list", l);
  return m;
}

/* the end of the statistics; their summary (summary set, pidstats_msg()).
 * What the BBFrames or the PIDs carry - GSE, MPE, IP - is not in it: the
 * probes of the stages tell that, as sub-muxes and found streams */
htsmsg_t *
mpegts_network_scan_pidstats_end ( mpegts_mux_t *mm, int summary )
{
  mpegts_pidstats_t *ps = mm->mm_pidstats;
  htsmsg_t *m = NULL;

  if (ps == NULL)
    return NULL;
  pidstats_set(mm, NULL);
  /* (the timer updates the PIDs of the input, mm_update_pids_flag is for
   * the input thread and set under mi_output_lock) */
  mpegts_mux_update_pids(mm);
  if (summary)
    m = mpegts_pidstats_msg(ps, PIDSTATS_TOP);
  mpegts_pidstats_destroy(ps);
  return m;
}


/*
 * The scan of a mux ended with result (none: it was stopped). That of a
 * tune a blindscan asked for goes back to it. Where a probe of the stages
 * looks alongside the scan, what the tune found is complete only when that
 * has ended too - the sub-muxes, and whether a mux without tables carries
 * something: the blindscan is told at once what the scan got ("probing"),
 * and the whole when the probe has ended
 * (mpegts_network_scan_blind_probed()).
 */
static void
mpegts_network_scan_blind_done ( mpegts_mux_t *mm, int result )
{
#if ENABLE_MPEGTS_DVB
  dvb_mux_t *lm = mpegts_network_scan_blind_mux(mm);

  if (lm == NULL) {
    mpegts_network_scan_pidstats_end(mm, 0);
    return;
  }
  if (result == MM_SCAN_NONE) {
    if (mm->mm_probe_scan_fail)
      /* it failed, but the probe goes on looking: its end tells */
      lm->lm_blindscan_wait = MM_SCAN_FAIL;
    else if (!lm->lm_blindscan_wait)
      /* stopped */
      mpegts_network_scan_pidstats_end(mm, 0);
    return;
  }
#if ENABLE_DECAP
  if (mpegts_probe_scanning(mm)) {
    if (dvb_mux_blindscan_done(lm, result, NULL, 1)) {
      /* (the mux goes: no more to come) */
      lm->lm_blindscan_wait = 0;
      mpegts_network_scan_pidstats_end(mm, 0);
    } else {
      lm->lm_blindscan_wait = result;
    }
    return;
  }
#endif
  lm->lm_blindscan_wait = 0;
  dvb_mux_blindscan_done(lm, result, mpegts_network_scan_pidstats_end(mm, 1), 0);
#endif
}

/* the scan of a mux is over for good by another way than its end on the
 * tuner - stopped and not queued again, not started at all, handed on to
 * its input streams: a blind tune of it ends with that, the blindscan
 * hears so (its flags would tune the mux blind from now on and refuse the
 * next blind tune of it, a new mux would stay) */
void
mpegts_network_scan_blind_end ( mpegts_mux_t *mm, int result )
{
#if ENABLE_MPEGTS_DVB
  dvb_mux_t *lm = mpegts_network_scan_blind_mux(mm);

  if (lm == NULL)
    return;
  lm->lm_blindscan_wait = 0;
  dvb_mux_blindscan_done(lm, result, mpegts_network_scan_pidstats_end(mm, 0), 0);
#endif
}

/* the probe of a mux has ended (found: whether it found something; -1: it
 * was stopped before its end): a blindscan that waits for it hears the
 * whole now */
void
mpegts_network_scan_blind_probed ( mpegts_mux_t *mm, int found )
{
#if ENABLE_MPEGTS_DVB
  dvb_mux_t *lm = mpegts_network_scan_blind_mux(mm);
  int result;

  if (lm == NULL || !lm->lm_blindscan_wait)
    return;
  result = lm->lm_blindscan_wait;
  lm->lm_blindscan_wait = 0;
  /* scanned again by now: that scan tells */
  if (mm->mm_scan_state == MM_SCAN_STATE_ACTIVE)
    return;
  /* what the probe made of it (probe_result()): a mux without tables in
   * which it found something is readable */
  if (found >= 0 && !mpegts_network_scan_blind_moved(mm))
    /* (this is the result of the way through which the carrier was tuned, not
     * that of the better one. If the mux was moved to another frequency and did
     * not lock there, these are the results at its own frequency) */
    result = mm->mm_scan_rx.path > MM_PATH_NONE && mm->mm_scan_rx.path < MM_PATHS ?
             mm->mm_path[mm->mm_scan_rx.path].result : mm->mm_scan_result;
  if (result != MM_SCAN_OK && result != MM_SCAN_PARTIAL)
    result = MM_SCAN_FAIL;
  dvb_mux_blindscan_done(lm, result, mpegts_network_scan_pidstats_end(mm, 1), 0);
#endif
}

/* Finished */

/* what a failed scan of a mux at the top leads to: after a day of such the
 * NIT may change a tuning a lock had confirmed, and the NIT is looked into
 * for other parameters. From the end of the scan, or from the end of the
 * probe the scan left its failure to.
 *
 * A failed tune of the parameters it is only when a tuner tuned the mux
 * and told no lock in the scan's time (mm_scan_rx: of this scan until the
 * next one starts) - the rule of the tuner itself for every other tune
 * (linuxdvb_frontend_stop_mux). A scan that failed without a tune - its
 * rotor command or its RF input refused - or with a lock and no tables
 * tells nothing against the parameters */
void
mpegts_network_scan_mux_failed ( mpegts_mux_t *mm )
{
#if ENABLE_MPEGTS_DVB
  /* (a blind tune at another frequency than the mux had does not count
   * against the parameters of the mux) */
  if (mpegts_network_scan_blind_moved(mm))
    return;
  if (dvb_mux_own_tune(mm) && idnode_is_instance(&mm->mm_id, &dvb_mux_class) &&
      mm->mm_scan_rx.told && !mm->mm_scan_rx.locked)
    dvb_mux_tuning_failed((dvb_mux_t *)mm);
  dvb_network_scan_failed(mm);
#endif
}

static inline void
mpegts_network_scan_mux_done0
  ( mpegts_mux_t *mm, mpegts_mux_scan_result_t result, int weight )
{
  mpegts_network_t *mn = mm->mm_network;
  mpegts_mux_scan_state_t state = mm->mm_scan_state;
  int next_path = mpegts_network_scan_next_path(mm);
  int moved = 0;

#if ENABLE_DECAP
  /* what the stages find in it counts too */
  result = mpegts_probe_scan_result(mm, result);
#endif
  /* a scan that ran to its end, with a result or with its failure left to
   * the probe that still looks - not one that was stopped, interrupted, or
   * goes on with the mux tuned anew (mpegts_network_scan_parent_first) */
  if (result != MM_SCAN_NONE || mm->mm_probe_scan_fail)
    mm->mm_scan_ended = mclk();

#if ENABLE_MPEGTS_DVB
  /* A blind tune that moved the mux to another frequency has found nothing
   * there, and the mux returns to its old frequency (dvb_mux_blindscan_done
   * below). This scan says nothing about the mux at that frequency: its result,
   * the times and the reception of the last scan stay, and nothing counts
   * against its tuning. A user scan of both ways is finished with this one,
   * however */
  moved = result == MM_SCAN_FAIL && mpegts_network_scan_blind_moved(mm);
  if (moved) {
    mm->mm_scan_paths &= ~(1 << (state == MM_SCAN_STATE_ACTIVE &&
                                 mm->mm_scan_rx.path > MM_PATH_NONE ? mm->mm_scan_rx.path : next_path));
    memset(&mm->mm_scan_rx, 0, sizeof(mm->mm_scan_rx));
  }
#endif

  /* a tune asked for from a blindscan: its result goes back to it */
  mpegts_network_scan_blind_done(mm, result);

  if (result == MM_SCAN_OK || result == MM_SCAN_PARTIAL) {
    mm->mm_scan_last_seen = gclk();
    if (mm->mm_scan_first == 0)
      mm->mm_scan_first = mm->mm_scan_last_seen;
    idnode_changed(&mm->mm_id);
  }

  /* prevent double del: */
  /*   mpegts_mux_stop -> mpegts_network_scan_mux_cancel */
  mm->mm_scan_state = MM_SCAN_STATE_IDLE;
  mpegts_mux_unsubscribe_by_name(mm, "scan");
  mm->mm_scan_state = state;

  if (state == MM_SCAN_STATE_PEND || state == MM_SCAN_STATE_IPEND) {
    /* (a scan that waits ends here with no weight: only one that runs is
     * interrupted and put back, mpegts_network_scan_mux_cancel) */
    if (mn->mn_idlescan) {
      mpegts_network_scan_queue_del0(mm);
      mpegts_network_scan_idle_mux_add(mn, mm);
      weight = 0;
    } else {
      mpegts_network_scan_queue_del(mm);
    }
  } else {
    if (weight == 0 && mn->mn_idlescan)
      weight = SUBSCRIPTION_PRIO_SCAN_IDLE;
    mpegts_network_scan_queue_del(mm);
  }

  /* what a failed scan leads to (when the mux is out of its queue: the NIT
   * may describe it with other parameters, and that is tried then) */
  if (result == MM_SCAN_FAIL && !moved)
    mpegts_network_scan_mux_failed(mm);

  /* a scan that ran to its end - not an interrupted one -, with whatever
   * result: when the mux was tried last, and how it was received then (a
   * scan that did not start received nothing: what the last one that ran
   * told stays) */
  if (result != MM_SCAN_NONE && !moved) {
    mm->mm_scan_tried = gclk();
    if (state == MM_SCAN_STATE_ACTIVE)
      mpegts_mux_scan_signal_done(mm);
    mm->mm_scan_result = mpegts_network_scan_ways_result(mm, result);
    /* ... and of the way it was received through (a scan that did not
     * start through one tells nothing of a way) */
    if (state == MM_SCAN_STATE_ACTIVE)
      mpegts_mux_scan_path_result(mm, result);
    /* a user scan of ways: the one it could not start through is done too */
    if (!(state == MM_SCAN_STATE_ACTIVE && mm->mm_scan_rx.path > MM_PATH_NONE))
      mm->mm_scan_paths &= ~(1 << next_path);
    idnode_changed(&mm->mm_id);
#if ENABLE_MPEGTS_DVB
    /* (a transponder of a neighbouring satellite?) */
    if (result == MM_SCAN_OK)
      dvb_network_twin_scan_done(mm);
#endif
#if ENABLE_DECAP
    /* (an input stream: a transponder that is scanned by its streams has
     * its result from them) */
    if (mpegts_submux_isi(mm) >= 0 && mpegts_submux_parent(mm))
      mpegts_submux_streams_result(mpegts_submux_parent(mm));
#endif
  }

  /* A pause after each scan before the next idle one. (Several scans that
   * end within the pause do not make it longer: with a few tuners, it would
   * hardly ever end) */
  if (state == MM_SCAN_STATE_ACTIVE && mn->mn_scan_idle_after <= mclk())
    mn->mn_scan_idle_after = mclk() + sec2mono(10);

  /* Re-enable? (a user scan of ways goes before an idle scan) */
  if (weight > 0 && !(weight == SUBSCRIPTION_PRIO_SCAN_IDLE && result != MM_SCAN_NONE &&
                      mm->mm_scan_paths)) {
    /* (also if its network is switched off: it waits in the queue until that is
     * switched on again) */
    if (mm->mm_enabled == MM_ENABLE)
      mpegts_network_scan_queue_add0(mm, weight, mm->mm_scan_flags, 10);
    /* (a scan that was interrupted is not repeated at once, because whatever
     * took its tuner is still there. The other muxes do not wait for that) */
    if (result == MM_SCAN_NONE)
      mm->mm_scan_after = mclk() + sec2mono(10);
  }
  /* ... or through the next way of a user scan of ways (the rotor after
   * the fixed dish) */
  else if (result != MM_SCAN_NONE)
    mpegts_network_scan_next_way(mm);
  /* (a scan that ended with a result and has no way left: none; one that
   * was interrupted keeps its ways for when it is queued again - a tune
   * anew for the frames of the mux, say) */
  if (result != MM_SCAN_NONE && mm->mm_scan_state == MM_SCAN_STATE_IDLE)
    mm->mm_scan_paths = 0;

#if ENABLE_MPEGTS_DVB
  /* a blind tune whose scan was stopped for good - not queued again, no
   * probe to tell later, not about to be tuned anew for its frames (that
   * scan tells then) */
  if (result == MM_SCAN_NONE && mm->mm_scan_state == MM_SCAN_STATE_IDLE) {
    const dvb_mux_t *lm = mpegts_network_scan_blind_mux(mm);
    if (lm && !lm->lm_blindscan_wait && !mm->mm_probe_scan_fail && !mm->mm_scan_resume)
      mpegts_network_scan_blind_end(mm, MM_SCAN_NONE);
  }
#endif
}

/* Failed - couldn't start */
void
mpegts_network_scan_mux_fail ( mpegts_mux_t *mm )
{
  mpegts_network_scan_mux_done0(mm, MM_SCAN_FAIL, 0);
}

/* Completed succesfully */
void
mpegts_network_scan_mux_done ( mpegts_mux_t *mm )
{
  mm->mm_scan_flags = 0;
  mpegts_network_scan_mux_done0(mm, MM_SCAN_OK, 0);
}

/* Partially completed (not all tables were read) */
void
mpegts_network_scan_mux_partial ( mpegts_mux_t *mm )
{
  mpegts_network_scan_mux_done0(mm, MM_SCAN_PARTIAL, 0);
}

/* Interrupted (re-add) */
void
mpegts_network_scan_mux_cancel ( mpegts_mux_t *mm, int reinsert )
{
  if (reinsert) {
    if (mm->mm_scan_state != MM_SCAN_STATE_ACTIVE)
      return;
  } else {
#if ENABLE_DECAP
    /* stopped for good (the user, the mux disabled or ignored): the probe
     * of the scan stops too - it would hold the tuner, queue the scans of
     * all the sub-muxes at its end, and one that looks for the verdict on
     * the frames alone would tune the mux anew and queue it again. Also
     * when the scan itself is over and only the probe still looks (a scan
     * ends after seconds, its probe looks half a minute longer) */
    mtimer_disarm(&mm->mm_probe_scan_timer);
    mm->mm_probe_scan_pending = 0;
    mm->mm_probe_scan_fail = 0;
    mpegts_probe_stop(mm);
#endif
    if (mm->mm_scan_state == MM_SCAN_STATE_IDLE)
      return;
    mm->mm_scan_flags = 0;
  }

  mpegts_network_scan_mux_done0(mm, MM_SCAN_NONE,
                                reinsert ? mm->mm_scan_weight : 0);
}

/*
 * The scan of a tuned mux becomes active (out of its queue). It is a scan
 * of its own: what a probe of an earlier one left does not count, the PMTs
 * are read for it also where it joined a mux tuned already. probe: the
 * stages look for its sub-muxes alongside - with a subscription of the
 * scan weight, which a scan that was idle does not have.
 */
static void
mpegts_network_scan_mux_start ( mpegts_mux_t *mm, int probe )
{
  mpegts_network_t *mn = mm->mm_network;

  mpegts_network_scan_queue_del0(mm);
  mm->mm_scan_state = MM_SCAN_STATE_ACTIVE;
  mm->mm_scan_init  = 0;
  mm->mm_scan_after = 0;
  memset(&mm->mm_scan_rx, 0, sizeof(mm->mm_scan_rx));
  /* (the way it is received through: the result is that way's too) */
  if (mm->mm_active && mm->mm_active->mmi_input->mi_get_path)
    mm->mm_scan_rx.path = mm->mm_active->mmi_input->mi_get_path(mm->mm_active->mmi_input, mm);
  TAILQ_INSERT_TAIL(&mn->mn_scan_active, mm, mm_scan_link);
  mm->mm_probe_scan_fail = 0;
  mm->mm_probe_fresh = 0;
  mm->mm_scan_start_flags = mm->mm_scan_flags;
  mpegts_mux_subscribe_scan_tables(mm);
#if ENABLE_DECAP
  /* what the stages find in it: its sub-muxes */
  if (probe)
    mpegts_probe_scan(mm);
#endif
#if ENABLE_DVBBUFFER
  /* the transponder stays tuned after the scan, as a recently used mux */
  dvbbuffer_mux_scanned(mm, mm->mm_scan_flags);
#endif
  /* what the PIDs of a blindscan tune carry */
  mpegts_network_scan_pidstats_start(mm);
}

/* the way a scan of the mux goes through next (a user scan of the ways in
 * mm_scan_paths: the fixed dish first), MM_PATH_NONE any */
static int
mpegts_network_scan_next_path ( const mpegts_mux_t *mm )
{
  return (mm->mm_scan_paths & (1 << MM_PATH_FIXED)) ? MM_PATH_FIXED :
         (mm->mm_scan_paths & (1 << MM_PATH_ROTOR)) ? MM_PATH_ROTOR : MM_PATH_NONE;
}

/* Mux has been started */
void
mpegts_network_scan_mux_active ( mpegts_mux_t *mm )
{
  if (mm->mm_scan_state != MM_SCAN_STATE_PEND &&
      mm->mm_scan_state != MM_SCAN_STATE_IPEND)
    return;
  mpegts_network_scan_mux_start(mm, 1);
}

/*
 * Mux has been reactivated (the transport stream of a tuned mux changed).
 * One that waited in a scan queue starts as a scan that joins the tuned
 * mux, with the probe; an idle one has no scan weight (a probe would hold
 * the tuner at the weight of a viewer): without.
 */
int
mpegts_network_scan_mux_reactivate ( mpegts_mux_t *mm )
{
  int queued = mm->mm_scan_state == MM_SCAN_STATE_PEND ||
               mm->mm_scan_state == MM_SCAN_STATE_IPEND;

  if (mm->mm_scan_state == MM_SCAN_STATE_ACTIVE)
    return 0;
  /* Only a tuned mux may be moved to the active queue. Otherwise, the mux
   * is orphaned - it is taken out of the scan queues, but nothing is able
   * to finish the scan for it, so it never returns to the idle state.
   */
  if (mm->mm_active == NULL) {
    tvhtrace(LS_MPEGTS, "%s - scan not reactivated, mux is not tuned", mm->mm_nicename);
    return 0;
  }
  mpegts_network_scan_mux_start(mm, queued && mm->mm_scan_weight > 0);
  return 1;
}

/******************************************************************************
 * Mux queue handling
 *****************************************************************************/

/* since when the oldest mux of the scan queues of a network waits, 0 none;
 * weight: the highest scan weight that waits (each queue has it first) */
static int64_t
mpegts_network_scan_waiting ( mpegts_network_t *mn, int *weight )
{
  mpegts_mux_t *mm;
  int64_t first = 0;

  *weight = 0;
  TAILQ_FOREACH(mm, &mn->mn_scan_pend, mm_scan_link)
    if (first == 0 || mm->mm_scan_queued < first)
      first = mm->mm_scan_queued ?: 1;
  TAILQ_FOREACH(mm, &mn->mn_scan_ipend, mm_scan_link)
    if (first == 0 || mm->mm_scan_queued < first)
      first = mm->mm_scan_queued ?: 1;
  if ((mm = TAILQ_FIRST(&mn->mn_scan_pend)) != NULL)
    *weight = mm->mm_scan_weight;
  if ((mm = TAILQ_FIRST(&mn->mn_scan_ipend)) != NULL)
    *weight = MAX(*weight, mm->mm_scan_weight);
  return first;
}

typedef struct scan_kick {
  mpegts_network_t *mn;
  int64_t           since;
  int               weight;
} scan_kick_t;

static int
scan_kick_cmp ( const void *a, const void *b )
{
  const scan_kick_t *x = a, *y = b;

  if (x->weight != y->weight)
    return y->weight - x->weight;
  return x->since < y->since ? -1 : x->since > y->since;
}

/*
 * A tuner may be free now (a scan ended, a sub-mux or a probe let its
 * transponder go): the queues of the networks that wait for one go on at
 * once, not at their next timer - networks that share tuners, the sub-muxes
 * a scan made. Not the one given, it goes on by itself (a network finishes
 * first: no switch of LNB, DiSEqC or rotor for each mux). The others by the
 * highest scan weight that waits in them, so the tuner goes to the scan that
 * would take it over anyway (an initial or a user scan before an idle scan,
 * which waits nearly always and is the oldest), then in the order of how long
 * they wait, the longest first: one that comes late in the list of networks
 * does not wait behind all the others each time.
 */
void
mpegts_network_scan_kick ( mpegts_network_t *skip )
{
  mpegts_network_t *mn;
  scan_kick_t *k;
  int n = 0, i;

  LIST_FOREACH(mn, &mpegts_network_all, mn_global_link)
    n++;
  if (n == 0)
    return;
  k = malloc(n * sizeof(*k));
  n = 0;
  LIST_FOREACH(mn, &mpegts_network_all, mn_global_link) {
    if (mn == skip || !mn->mn_enabled)
      continue;
    k[n].since = mpegts_network_scan_waiting(mn, &k[n].weight);
    if (k[n].since == 0)
      continue;
    k[n++].mn = mn;
  }
  qsort(k, n, sizeof(*k), scan_kick_cmp);
  /* (only sooner: a timer due before stays - the next try of a network
   * was put off else at each kick) */
  for (i = 0; i < n; i++)
    mpegts_network_scan_at(k[i].mn, mclk() + ms2mono(500 + 100 * MIN(i, 50)));
  free(k);
}

void
mpegts_network_scan_queue_del ( mpegts_mux_t *mm )
{
  mpegts_network_t *mn = mm->mm_network;
  const int active = mm->mm_scan_state == MM_SCAN_STATE_ACTIVE;
  tvhdebug(LS_MPEGTS, "removing mux %s from scan queue", mm->mm_nicename);
  mpegts_network_scan_queue_del0(mm);
  mm->mm_scan_state  = MM_SCAN_STATE_IDLE;
  mm->mm_scan_weight = 0;
  mtimer_disarm(&mm->mm_scan_timeout);
  mpegts_network_scan_soon(mn, 0);
  /* (the other networks only where a scan ended - its tuner may be free
   * now: not for each mux that was only queued, or idle, when it stops or
   * goes, nor while tvheadend ends) */
  if (active && tvheadend_is_running())
    mpegts_network_scan_kick(mn);
  mpegts_network_scan_notify(mm);
}

static void
mpegts_network_scan_queue_add0
  ( mpegts_mux_t *mm, int weight, int flags, int delay )
{
  int requeue = 0;
  mpegts_network_t *mn = mm->mm_network;
  mpegts_mux_instance_t *mmi;
#if ENABLE_SDR
  mpegts_mux_t *through;
#endif

  if (weight <= 0) return;

  /* (what is in a mux that the user has disabled or ignored is only scanned if
   * the user asks for it) */
  if (!(flags & SUBSCRIPTION_USERSCAN) && mpegts_network_scan_parent_off(mm))
    return;

#if ENABLE_DECAP
  /* a transponder no tuner hears as BBFrames: its input streams instead */
  if (mpegts_submux_scan_streams(mm, weight, flags, delay))
    return;
#endif
#if ENABLE_SDR
  /* a carrier of a radio whose kind is not known (a frequency alone): what
   * is there, the probe of its window finds */
  if ((through = dvb_mux_sdr_scan_through(mm)) != NULL) {
    mpegts_network_scan_queue_add(through, weight, flags, delay);
    return;
  }
#endif

  /* (if the user asks for the scan, a tuner that has refused the mux before is
   * tried again, as its settings may have changed) */
  if (flags & SUBSCRIPTION_USERSCAN)
    LIST_FOREACH(mmi, &mm->mm_instances, mmi_mux_link)
      mmi->mmi_tune_failed = 0;

  /* The scan is of the kind of the heaviest request (an initial, a user or
   * an idle one). Which inputs may start it depends on that: one that takes
   * no part in idle scans does start a user scan of a mux that has been
   * waiting for an idle scan so far. */
  if (weight > mm->mm_scan_weight) {
    mm->mm_scan_weight = weight;
    mm->mm_scan_flags  = weight == SUBSCRIPTION_PRIO_SCAN_IDLE || flags == 0 ?
                         SUBSCRIPTION_IDLESCAN : flags;
    requeue = 1;
  }

  /* Already active */
  if (mm->mm_scan_state == MM_SCAN_STATE_ACTIVE)
    return;

  /* Remove entry (or ignore) */
  if (mm->mm_scan_state == MM_SCAN_STATE_PEND ||
      mm->mm_scan_state == MM_SCAN_STATE_IPEND) {
    if (!requeue) {
      /* (the user has asked again, so the mux does not wait any longer) */
      if (flags & SUBSCRIPTION_USERSCAN) {
        mm->mm_scan_after = 0;
        mpegts_network_scan_soon(mn, delay);
      }
      return;
    }
    mpegts_network_scan_queue_del0(mm);
  } else {
    /* it waits from now on (a higher weight keeps its place in time) */
    mm->mm_scan_queued = mclk();
  }
  mm->mm_scan_after = 0;

  tvhdebug(LS_MPEGTS, "adding mux %s to scan queue weight %d flags %04X",
                      mm->mm_nicename, weight, flags);

  /* Add new entry */
  if (weight == SUBSCRIPTION_PRIO_SCAN_IDLE) {
    mm->mm_scan_state  = MM_SCAN_STATE_IPEND;
    TAILQ_INSERT_SORTED_R(&mn->mn_scan_ipend, mpegts_mux_queue,
                          mm, mm_scan_link, mm_cmp_idle);
  } else {
    mm->mm_scan_state  = MM_SCAN_STATE_PEND;
    TAILQ_INSERT_SORTED_R(&mn->mn_scan_pend, mpegts_mux_queue,
                          mm, mm_scan_link, mm_cmp);
  }
  mpegts_network_scan_soon(mn, delay);
  mpegts_network_scan_notify(mm);
}

/* The mux waits for a scan of this weight and kind (flags) from now on, and
 * its queue is served in at most delay seconds */
void
mpegts_network_scan_queue_add
  ( mpegts_mux_t *mm, int weight, int flags, int delay )
{
  if (mm->mm_is_enabled(mm))
    mpegts_network_scan_queue_add0(mm, weight, flags, delay);
}

/******************************************************************************
 * Bouquet helper
 *****************************************************************************/

#if ENABLE_MPEGTS_DVB
static ssize_t
startswith( const char *str, const char *start )
{
  size_t len = strlen(start);
  if (!strncmp(str, start, len))
    return len;
  return -1;
}
#endif

void
mpegts_mux_bouquet_rescan ( const char *src, const char *extra )
{
#if ENABLE_MPEGTS_DVB
  mpegts_network_t *mn;
  mpegts_mux_t *mm;
  ssize_t l;
  const idclass_t *ic;
  uint32_t freq;
  int satpos;
#endif

  if (!src)
    return;
#if ENABLE_MPEGTS_DVB
  if ((l = startswith(src, "dvb-bouquet://dvbs,")) > 0) {
    uint32_t tsid, nbid;
    src += l;
    if ((satpos = dvb_sat_position_from_str(src)) == INT_MAX)
      return;
    while (*src && *src != ',')
      src++;
    if (sscanf(src, ",%x,%x", &tsid, &nbid) != 2)
      return;
    LIST_FOREACH(mn, &mpegts_network_all, mn_global_link)
      LIST_FOREACH(mm, &mn->mn_muxes, mm_network_link)
        if (idnode_is_instance(&mm->mm_id, &dvb_mux_dvbs_class) &&
            mm->mm_tsid == tsid &&
            ((dvb_mux_t *)mm)->lm_tuning.u.dmc_fe_qpsk.orbital_pos == satpos)
          mpegts_mux_scan_state_set(mm, MM_SCAN_STATE_PEND);
    return;
  }
  if ((l = startswith(src, "dvb-bouquet://dvbt,")) > 0) {
    uint32_t tsid, nbid;
    if (sscanf(src, "%x,%x", &tsid, &nbid) != 2)
      return;
    ic = &dvb_mux_dvbt_class;
    goto tsid_lookup;
  }
  if ((l = startswith(src, "dvb-bouquet://dvbc,")) > 0) {
    uint32_t tsid, nbid;
    if (sscanf(src, "%x,%x", &tsid, &nbid) != 2)
      return;
    ic = &dvb_mux_dvbc_class;
tsid_lookup:
    LIST_FOREACH(mn, &mpegts_network_all, mn_global_link)
      LIST_FOREACH(mm, &mn->mn_muxes, mm_network_link)
        if (idnode_is_instance(&mm->mm_id, ic) &&
            mm->mm_tsid == tsid)
          mpegts_mux_scan_state_set(mm, MM_SCAN_STATE_PEND);
    return;
  }
  if ((l = startswith(src, "dvb-bskyb://dvbs,")) > 0 ||
      (l = startswith(src, "dvb-freesat://dvbs,")) > 0) {
    if ((satpos = dvb_sat_position_from_str(src + l)) == INT_MAX)
      return;
    /* a bit tricky, but we don't have other info */
    if (!extra)
      return;
    freq = strtod(extra, NULL) * 1000;

    LIST_FOREACH(mn, &mpegts_network_all, mn_global_link)
      LIST_FOREACH(mm, &mn->mn_muxes, mm_network_link)
        if (idnode_is_instance(&mm->mm_id, &dvb_mux_dvbs_class) &&
            deltaU32(((dvb_mux_t *)mm)->lm_tuning.dmc_fe_freq, freq) < 2000 &&
            ((dvb_mux_t *)mm)->lm_tuning.u.dmc_fe_qpsk.orbital_pos == satpos)
          mpegts_mux_scan_state_set(mm, MM_SCAN_STATE_PEND);
    return;
  }
  if ((l = startswith(src, "dvb-fastscan://")) > 0) {
    uint32_t pid, symbol, dvbs2;
    char pol[2];
    pol[1] = '\0';
    src += l;

    if ((l = startswith(src, "DVBS2,")) > 0 || (l = startswith(src, "DVBS-2,")) > 0)
      dvbs2 = 1;
    else if ((l = startswith(src, "DVBS,")) > 0 || (l = startswith(src, "DVB-S,")) > 0)
      dvbs2 = 0;
    else
      return;
    src += l;

    if ((satpos = dvb_sat_position_from_str(src)) == INT_MAX)
      return;
    while (*src && *src != ',')
      src++;
    if (sscanf(src, ",%u,%c,%u,%u", &freq, &pol[0], &symbol, &pid) != 4)
      return;

    // search for fastscan mux
    LIST_FOREACH(mn, &mpegts_network_all, mn_global_link)
      LIST_FOREACH(mm, &mn->mn_muxes, mm_network_link)
        if (idnode_is_instance(&mm->mm_id, &dvb_mux_dvbs_class) &&
            deltaU32(((dvb_mux_t *)mm)->lm_tuning.dmc_fe_freq, freq) < 2000 &&
            ((dvb_mux_t *)mm)->lm_tuning.u.dmc_fe_qpsk.polarisation == dvb_str2pol(pol) &&
            ((dvb_mux_t *)mm)->lm_tuning.u.dmc_fe_qpsk.orbital_pos == satpos)
        {
          tvhinfo(LS_MPEGTS, "fastscan mux found '%s', set scan state 'PENDING'", mm->mm_nicename);
          mpegts_mux_scan_state_set(mm, MM_SCAN_STATE_PEND);
          return;
        }
    tvhinfo(LS_MPEGTS, "fastscan mux not found, position:%i, frequency:%i, polarisation:%c", satpos, freq, pol[0]);

    // fastscan mux not found, try to add it automatically
    LIST_FOREACH(mn, &mpegts_network_all, mn_global_link)
      if (mn->mn_satpos != INT_MAX && mn->mn_satpos == satpos)
      {
        dvb_mux_conf_t *mux;
        mpegts_mux_t *mm = NULL;

        mux = tvh_malloc(sizeof(dvb_mux_conf_t));
        dvb_mux_conf_init(mn, mux, dvbs2 ? DVB_SYS_DVBS2 : DVB_SYS_DVBS);
        mux->dmc_fe_freq = freq;
        mux->u.dmc_fe_qpsk.symbol_rate = symbol;
        mux->u.dmc_fe_qpsk.polarisation = dvb_str2pol(pol);
        mux->u.dmc_fe_qpsk.orbital_pos = satpos;
        mux->u.dmc_fe_qpsk.fec_inner = DVB_FEC_AUTO;
        mux->dmc_fe_modulation = dvbs2 ? DVB_MOD_PSK_8 : DVB_MOD_QPSK;
        mux->dmc_fe_rolloff = DVB_ROLLOFF_AUTO;

        mm = (mpegts_mux_t*)dvb_mux_create0((dvb_network_t*)mn,
                                            MPEGTS_ONID_NONE,
                                            MPEGTS_TSID_NONE,
                                            mux, NULL, NULL);
        if (mm) {
          char buf[256];
          mpegts_mux_post_create(mm);
          idnode_changed(&mm->mm_id);
          mn->mn_display_name(mn, buf, sizeof(buf));
          tvhinfo(LS_MPEGTS, "fastscan mux add to network '%s'", buf);
        }
        free(mux);
      }
    return;
  }
#endif
}

/******************************************************************************
 * Subsystem setup / tear down
 *****************************************************************************/

void
mpegts_network_scan_init ( void )
{
}

void
mpegts_network_scan_done ( void )
{
}

/******************************************************************************
 * Editor Configuration
 *
 * vim:sts=2:ts=2:sw=2:et
 *****************************************************************************/
