/*
 *  Tvheadend - MPEGTS multiplex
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

#include "idnode.h"
#include "queue.h"
#include "input.h"
#include "subscriptions.h"
#include "streaming.h"
#include "channels.h"
#include "access.h"
#include "profile.h"
#include "dvb_charset.h"
#include "epggrab.h"
#include "config.h"
#include "dvbbuffer/tvh_dvbbuffer.h"

#include <assert.h>

static void mpegts_mux_scan_timeout ( void *p );
static void mpegts_mux_do_stop ( mpegts_mux_t *mm, int delconf );


/* ****************************************************************************
 * Mux instance (input linkage)
 * ***************************************************************************/

const idclass_t mpegts_mux_instance_class =
{
  .ic_super      = &tvh_input_instance_class,
  .ic_class      = "mpegts_mux_instance",
  .ic_caption    = N_("MPEG-TS multiplex PHY"),
  .ic_perm_def   = ACCESS_ADMIN
};

void
mpegts_mux_instance_delete
  ( tvh_input_instance_t *tii )
{
  mpegts_mux_instance_t *mmi = (mpegts_mux_instance_t *)tii;

  idnode_save_check(&tii->tii_id, 1);
  idnode_unlink(&tii->tii_id);
  LIST_REMOVE(mmi, mmi_mux_link);
  LIST_REMOVE(tii, tii_input_link);
  tvh_mutex_destroy(&mmi->tii_stats_mutex);
  free(mmi);
}

mpegts_mux_instance_t *
mpegts_mux_instance_create0
  ( mpegts_mux_instance_t *mmi, const idclass_t *class, const char *uuid,
    mpegts_input_t *mi, mpegts_mux_t *mm )
{
  // TODO: does this need to be an idnode?
  if (idnode_insert(&mmi->tii_id, uuid, class, 0)) {
    free(mmi);
    return NULL;
  }

  tvh_mutex_init(&mmi->tii_stats_mutex, NULL);

  /* Setup links */
  mmi->mmi_mux   = mm;
  mmi->mmi_input = mi;
  
  /* Callbacks */
  mmi->tii_delete = mpegts_mux_instance_delete;
  mmi->tii_clear_stats = tvh_input_instance_clear_stats;

  LIST_INSERT_HEAD(&mm->mm_instances, mmi, mmi_mux_link);
  LIST_INSERT_HEAD(&mi->mi_mux_instances, (tvh_input_instance_t *)mmi, tii_input_link);

  return mmi;
}

static void
mpegts_mux_scan_active
  ( mpegts_mux_t *mm, const char *buf, mpegts_input_t *mi )
{
  int t;

  /* Setup scan */
  if (mm->mm_scan_state == MM_SCAN_STATE_PEND ||
      mm->mm_scan_state == MM_SCAN_STATE_IPEND) {
    mpegts_network_scan_mux_active(mm);
    /* (the way it is received through: the input that tunes it now - it is
     * not the mux's active one yet; for a sub-mux the tuner of its parent) */
    if (mm->mm_scan_state == MM_SCAN_STATE_ACTIVE) {
      mpegts_input_t *pi = mi;
      mpegts_mux_t *tuned = mm;
#if ENABLE_DECAP
      mpegts_mux_t *parent = mpegts_mux_is_submux(mm) ? mpegts_submux_parent(mm) : NULL;
      /* (asked for the mux that tuner tunes: the way is that of its tune) */
      if (pi->mi_get_path == NULL && parent && parent->mm_active) {
        pi = parent->mm_active->mmi_input;
        tuned = parent;
      }
#endif
      if (pi->mi_get_path)
        mm->mm_scan_rx.path = pi->mi_get_path(pi, tuned);
    }

    /* Get timeout */
    t = mpegts_input_grace(mi, mm);
  
    /* Setup timeout */
    mtimer_arm_rel(&mm->mm_scan_timeout, mpegts_mux_scan_timeout, mm, sec2mono(t));
  }
}

static int
mpegts_mux_keep_exists
  ( mpegts_input_t *mi )
{
  const mpegts_mux_instance_t *mmi;
  const service_t *s;
  const th_subscription_t *ths;
  int ret;

  lock_assert(&global_lock);

  if (!mi)
    return 0;

  ret = 0;
  LIST_FOREACH(mmi, &mi->mi_mux_active, mmi_active_link)
    LIST_FOREACH(ths, &mmi->mmi_mux->mm_raw_subs, ths_mux_link) {
      s = ths->ths_service;
      if (s && s->s_type == STYPE_RAW && !strcmp(ths->ths_title, "keep")) {
        ret = 1;
        break;
      }
    }
  return ret;
}

static int
mpegts_mux_subscribe_keep
  ( mpegts_mux_t *mm, mpegts_input_t *mi )
{
  char *s;
  int r;

  s = mi->mi_linked;
  mi->mi_linked = NULL;
  tvhtrace(LS_MPEGTS, "subscribe keep for '%s' (%p)", mi->mi_name, mm);
  r = mpegts_mux_subscribe(mm, mi, "keep", SUBSCRIPTION_PRIO_KEEP,
                           SUBSCRIPTION_ONESHOT | SUBSCRIPTION_MINIMAL);
  mi->mi_linked = s;
  return r;
}

static void
mpegts_mux_subscribe_linked
  ( mpegts_input_t *mi, mpegts_mux_t *mm )
{
  mpegts_input_t *mi2 = mpegts_input_find(mi->mi_linked);
  mpegts_mux_instance_t *mmi2;
  mpegts_network_link_t *mnl2;
  mpegts_mux_t *mm2;
  char buf1[128], buf2[128];
  const char *serr = "All";
  int r = 0;

  tvhtrace(LS_MPEGTS, "subscribe linked");

  if (!mi2)
    return;
  
  if (!mpegts_mux_keep_exists(mi) && (r = mpegts_mux_subscribe_keep(mm, mi))) {
    serr = "active1";
    goto fatal;
  }

  if (mpegts_mux_keep_exists(mi2))
    return;

  mmi2 = LIST_FIRST(&mi2->mi_mux_active);
  if (mmi2) {
    if (!mpegts_mux_subscribe_keep(mmi2->mmi_mux, mi2))
      return;
    serr = "active2";
    goto fatal;
  }

  /* Try muxes within same network */
  LIST_FOREACH(mnl2, &mi2->mi_networks, mnl_mi_link)
    if (mnl2->mnl_network == mm->mm_network)
      LIST_FOREACH(mm2, &mnl2->mnl_network->mn_muxes, mm_network_link)
        if (!mm2->mm_active && MM_SCAN_CHECK_OK(mm) &&
            !LIST_EMPTY(&mm2->mm_services))
          if (!mpegts_mux_subscribe_keep(mm2, mi2))
            return;

  /* Try all other muxes */
  LIST_FOREACH(mnl2, &mi2->mi_networks, mnl_mi_link)
    if (mnl2->mnl_network != mm->mm_network)
      LIST_FOREACH(mm2, &mnl2->mnl_network->mn_muxes, mm_network_link)
        if (!mm2->mm_active && MM_SCAN_CHECK_OK(mm) &&
            !LIST_EMPTY(&mm2->mm_services))
          if (!mpegts_mux_subscribe_keep(mm2, mi2))
            return;

fatal:
  mi ->mi_display_name(mi,  buf1, sizeof(buf1));
  mi2->mi_display_name(mi2, buf2, sizeof(buf2));
  tvherror(LS_MPEGTS, "%s - %s - linked input cannot be started (%s: %i)", buf1, buf2, serr, r);
}

void
mpegts_mux_unsubscribe_linked
  ( mpegts_input_t *mi, service_t *t )
{
  th_subscription_t *ths, *ths_next;

  if (mi) {
    tvhtrace(LS_MPEGTS, "unsubscribing linked");

    for (ths = LIST_FIRST(&subscriptions); ths; ths = ths_next) {
      ths_next = LIST_NEXT(ths, ths_global_link);
      if (ths->ths_source == (tvh_input_t *)mi && !strcmp(ths->ths_title, "keep") &&
          ths->ths_service != t)
        subscription_unsubscribe(ths, UNSUBSCRIBE_FINAL);
    }
  }
}

static mpegts_mux_t *mpegts_mux_tuned ( mpegts_mux_t *mm );

int
mpegts_mux_instance_start
  ( mpegts_mux_instance_t **mmiptr, service_t *t, int weight, int flags )
{
  int r, join, retry;
  char buf[256];
  mpegts_mux_instance_t *mmi = *mmiptr;
  mpegts_mux_t          * mm = mmi->mmi_mux;
  mpegts_input_t        * mi = mmi->mmi_input;
  mpegts_service_t      *  s;

  /* Already active. The subscription joins the running tune, unless
   *  - the tune goes through another way than the subscription asks for
   *    (mi_join_ok < 0), or than is best for it (mi_join_ok 0), or
   *  - the tune has no signal and the subscription is that of a client who
   *    has just waited for one there in vain: it is the turn of another
   *    tuner now (retry).
   * The running tune then ends, provided that nobody loses anything by it:
   * background work that weighs less alone holds it (a mux kept warm, an EPG
   * grab, a scan), or it has no signal. The subscription starts the instance
   * chosen for it, which may be the one of the old tune if its tuner has
   * both ways, and the others follow it there. Any other tune goes on: a
   * client joins it as it is, while a subscription that asks for the other
   * way has no tuner until the tune is let go. */
  if (mm->mm_active && mm->mm_active->mmi_input) {
    join = mm->mm_active->mmi_input->mi_join_ok ?
           mm->mm_active->mmi_input->mi_join_ok(mm->mm_active->mmi_input, mm, flags, weight) : 1;
    retry = join > 0 && mm->mm_active != mmi && weight >= SUBSCRIPTION_PRIO_MIN &&
            mpegts_mux_tune_dead(mm);
    if ((join <= 0 || retry) && mpegts_mux_tune_ends(mm, weight)) {
      tvhinfo(LS_MPEGTS, "%s - its tune %s ends: a %s", mm->mm_nicename,
              !mpegts_mux_tune_dead(mm) ? "for background work alone" :
              mpegts_mux_tuned(mm)->mm_active->mmi_dead ? "has failed and" : "has no signal and",
              join < 0 ? "subscription asks for the other way" :
              retry ? "client tries another tuner" : "client takes the other way");
      mpegts_mux_restart(mm);
      /* (the instance starts for this subscription, with its flags) */
      if (mm->mm_active == NULL)
        mmi->mmi_start_flags = flags;
    } else if (join < 0) {
      tvhdebug(LS_MPEGTS, "%s - not joined: it is tuned through the other way than the "
               "one asked for", mm->mm_nicename);
      return SM_CODE_NO_FREE_ADAPTER;
    }
  }
  if (mm->mm_active) {
    *mmiptr = mm->mm_active;
    tvhdebug(LS_MPEGTS, "%s - already active", mm->mm_nicename);
    mpegts_mux_scan_active(mm, buf, (*mmiptr)->mmi_input);
    return 0;
  }

  /* Update nicename */
  mpegts_mux_update_nice_name(mm);

  /* Dead service check */
  LIST_FOREACH(s, &mm->mm_services, s_dvb_mux_link) {
    s->s_dvb_check_seen = s->s_dvb_last_seen;
    s->s_dvb_own_listed = 0;
    s->s_dvb_sdt_cand = 0;
  }
  mm->mm_own_tables = 0;
  mm->mm_own_pat_ver = mm->mm_own_sdt_ver = -1;
  mm->mm_sdt_cand_tsid = mm->mm_sdt_alias_tsid = MPEGTS_TSID_NONE;
#if ENABLE_MPEGTS_DVB
  if (idnode_is_instance(&mm->mm_id, &dvb_mux_dvbs_class))
    ((dvb_mux_t *)mm)->lm_nit_pos_now = 0;
#endif

  mm->mm_tsid_checks = 0;

  /* Start */
  mi->mi_display_name(mi, buf, sizeof(buf));
  tvhinfo(LS_MPEGTS, "%s - tuning on %s", mm->mm_nicename, buf);

  if (mi->mi_linked)
    mpegts_mux_unsubscribe_linked(mi, t);

  r = mi->mi_warm_mux(mi, mmi);
  if (r) return r;
  mm->mm_input_pos = 0;
  mmi->mmi_q_seen = 0;
  mmi->mmi_dead = 0;
  r = mi->mi_start_mux(mi, mmi, weight);
  if (r) return r;

  /* Start */
  tvhdebug(LS_MPEGTS, "%s - started", mm->mm_nicename);
  mm->mm_start_monoclock = mclk();
  mi->mi_started_mux(mi, mmi);

  /* Reset Error Counters */
  if (config.auto_clear_input_counters && mmi->tii_clear_stats) {
    mmi->tii_clear_stats((tvh_input_instance_t *)mmi);
  }

  /* Event handler */
  mpegts_fire_event(mm, ml_mux_start);

  /* Link */
  mpegts_mux_scan_active(mm, buf, mi);

  if (mi->mi_linked)
    mpegts_mux_subscribe_linked(mi, mm);

  return 0;
}

/* The clients on the mux and on the sub-muxes that run on it leave to start
 * anew, and those sub-muxes stop. Each client that leaves may stop its
 * service, its mux, and with a sub-mux the parent too, so the walk begins
 * again.
 *
 * It may be the subscription of a sub-mux that ends the tune: the tune has no
 * signal, and the scheduler has just taken the subscription off it to start it
 * on another tuner (mpegts_mux_instance_start). That sub-mux must not stop
 * here, because it would delete the very subscription that is being started */
static void
mpegts_mux_move_clients ( mpegts_mux_t *mm, int depth )
{
  mpegts_mux_t *sub;
  service_t *s;

  if (depth < 16)
    MPEGTS_SUBMUX_FOREACH(sub, mm)
      if (mpegts_submux_on_parent(sub)) {
        mpegts_mux_move_clients(sub, depth + 1);
        sub->mm_stop(sub, 1, SM_CODE_SUBSCRIPTION_OVERRIDDEN);
      }
again:
  LIST_FOREACH(s, &mm->mm_transports, s_active_link)
    if (subscription_move_clients(s))
      goto again;
}

void
mpegts_mux_restart ( mpegts_mux_t *mm )
{
  lock_assert(&global_lock);
  mpegts_mux_move_clients(mm, 0);
  /* (what is left is background work: a scan goes back to the queue) */
  mm->mm_stop(mm, 1, SM_CODE_SUBSCRIPTION_OVERRIDDEN);
}

/* the mux whose tune mm runs on: a sub-mux has that of its transponder */
static mpegts_mux_t *
mpegts_mux_tuned ( mpegts_mux_t *mm )
{
  mpegts_mux_t *parent;

  while (mpegts_mux_is_submux(mm) && (parent = mpegts_submux_parent(mm)) != NULL &&
         parent->mm_active)
    mm = parent;
  return mm;
}

/* how far the tune of mm (for a sub-mux, that of its transponder) has got:
 * MI_TUNE_* */
static int
mpegts_mux_tune_state ( mpegts_mux_t *mm )
{
  const mpegts_mux_instance_t *mmi;
  mpegts_input_t *mi;

  mm = mpegts_mux_tuned(mm);
  if ((mmi = mm->mm_active) == NULL || (mi = mmi->mmi_input) == NULL)
    return MI_TUNE_RUNS;
  if (mmi->mmi_dead)
    return MI_TUNE_DEAD;
  return mi->mi_tune_state ? mi->mi_tune_state(mi, mm) : MI_TUNE_RUNS;
}

int
mpegts_mux_tune_dead ( mpegts_mux_t *mm )
{
  return mpegts_mux_tune_state(mm) == MI_TUNE_DEAD;
}

int
mpegts_mux_tune_waits ( mpegts_mux_t *mm )
{
  return mpegts_mux_tune_state(mm) == MI_TUNE_WAITS;
}

int
mpegts_mux_tune_ends ( mpegts_mux_t *mm, int weight )
{
  mpegts_input_t *mi;
  int w;

  mm = mpegts_mux_tuned(mm);
  if (mm->mm_active == NULL || (mi = mm->mm_active->mmi_input) == NULL)
    return 0;
  if (weight >= SUBSCRIPTION_PRIO_MIN && mpegts_mux_tune_dead(mm))
    return 1;
  tvh_mutex_lock(&mi->mi_output_lock);
  w = mpegts_mux_instance_weight(mm->mm_active);
  tvh_mutex_unlock(&mi->mi_output_lock);
  return w < SUBSCRIPTION_PRIO_MIN && w < weight;
}

int
mpegts_mux_instance_weight ( mpegts_mux_instance_t *mmi )
{
  int w = 0;
  const service_t *s;
  const th_subscription_t *ths;
  mpegts_mux_t *mm = mmi->mmi_mux;
  lock_assert(&mmi->mmi_input->mi_output_lock);

  /* Service subs */
  LIST_FOREACH(s, &mm->mm_transports, s_active_link)
    LIST_FOREACH(ths, &s->s_subscriptions, ths_service_link)
      w = MAX(w, ths->ths_weight);

  return w;
}

/* ****************************************************************************
 * Class definition
 * ***************************************************************************/

static htsmsg_t *
mpegts_mux_class_save ( idnode_t *self, char *filename, size_t fsize )
{
  mpegts_mux_t *mm = (mpegts_mux_t*)self;
  if (mm->mm_config_save)
    return mm->mm_config_save(mm, filename, fsize);
  return NULL;
}

static void
mpegts_mux_class_delete ( idnode_t *self )
{
  mpegts_mux_t *mm = (mpegts_mux_t*)self;
  if (mm->mm_delete) mm->mm_delete(mm, 1);
}

static void
mpegts_mux_class_get_title
  ( idnode_t *self, const char *lang, char *dst, size_t dstsize )
{
  mpegts_mux_nice_name((mpegts_mux_t*)self, dst, dstsize);
}

static const void *
mpegts_mux_class_get_num_svc ( void *ptr )
{
  static int n;
  mpegts_mux_t *mm = ptr;
  mpegts_service_t *s;

  n = 0;
  LIST_FOREACH(s, &mm->mm_services, s_dvb_mux_link)
    n++;

  return &n;
}

static const void *
mpegts_mux_class_get_num_chn ( void *ptr )
{
  static int n;
  mpegts_mux_t *mm = ptr;
  mpegts_service_t *s;
  idnode_list_mapping_t *ilm;

  n = 0;
  LIST_FOREACH(s, &mm->mm_services, s_dvb_mux_link)
    LIST_FOREACH(ilm, &s->s_channels, ilm_in1_link)
      n++;

  return &n;
}

static const void *
mpegts_mux_class_get_network ( void *ptr )
{
  static char buf[512], *s = buf;
  mpegts_mux_t *mm = ptr;
  if (mm && mm->mm_network && mm->mm_network->mn_display_name)
    mm->mm_network->mn_display_name(mm->mm_network, buf, sizeof(buf));
  else
    *buf = 0;
  return &s;
}

static const void *
mpegts_mux_class_get_network_uuid ( void *ptr )
{
  mpegts_mux_t *mm = ptr;
  if (mm && mm->mm_network)
    idnode_uuid_as_str(&mm->mm_network->mn_id, prop_sbuf);
  else
    prop_sbuf[0] = '\0';
  return &prop_sbuf_ptr;
}

#if !ENABLE_DECAP
/* built without the stages: a sub-mux is named, but nothing unpacks it */
void
mpegts_submux_label ( const mpegts_mux_t *mm, char *buf, size_t len )
{
  snprintf(buf, len, "%s", mm->mm_sub_chain ?: "");
}

void
mpegts_submux_level ( const mpegts_mux_t *mm, char *buf, size_t len )
{
  if (len)
    *buf = '\0';
}

char *
mpegts_submux_chain_canon ( const char *text )
{
  return strdup(text ?: "");
}

int
mpegts_submux_chain_same ( const char *a, const char *b )
{
  return a && b && !strcmp(a, b);
}

void
mpegts_submux_create_instance ( mpegts_mux_t *mm )
{
}

/* (no stages: no service of the parent carries it, it is called by its
 * chain) */
uint16_t
mpegts_submux_chain_new ( mpegts_mux_t *sub )
{
  mpegts_mux_update_names(sub);
  return 0;
}
#endif

/* (a mux that names itself as its parent has none: a walk up ends; nor
 * has one that names a mux of another network - the way down looks for
 * the sub-muxes of a mux in its network only, mpegts_submux_child) */
mpegts_mux_t *
mpegts_submux_parent ( const mpegts_mux_t *mm )
{
  mpegts_mux_t *p = mm->mm_sub_parent ? mpegts_mux_find(mm->mm_sub_parent) : NULL;
  return p == mm || (p && p->mm_network != mm->mm_network) ? NULL : p;
}

/* (a tuner is tuned to the transponder: that one has the way, a sub-mux of
 * it has none of its own) */
int
mpegts_mux_path_tuned ( mpegts_mux_t *mm )
{
  while (mm && mpegts_mux_is_submux(mm))
    mm = mpegts_submux_parent(mm);
  if (mm == NULL || mm->mm_active == NULL)
    return MM_PATH_NONE;
  return mm->mm_path_tune == MM_PATH_FIXED || mm->mm_path_tune == MM_PATH_ROTOR
         ? mm->mm_path_tune : MM_PATH_NONE;
}

int
mpegts_mux_path_tuned_flags ( mpegts_mux_t *mm )
{
  const int path = mpegts_mux_path_tuned(mm);

  return path == MM_PATH_FIXED ? SUBSCRIPTION_PATH_FIXED :
         path == MM_PATH_ROTOR ? SUBSCRIPTION_PATH_ROTOR : 0;
}

/* (the muxes of its network: a mux is in the network of the mux it is in) */
mpegts_mux_t *
mpegts_submux_child ( const mpegts_mux_t *parent, const mpegts_mux_t *prev )
{
  char ubuf[UUID_HEX_SIZE];
  mpegts_mux_t *sub;

  if (parent->mm_network == NULL)
    return NULL;
  idnode_uuid_as_str(&parent->mm_id, ubuf);
  for (sub = prev ? LIST_NEXT(prev, mm_network_link) : LIST_FIRST(&parent->mm_network->mn_muxes);
       sub != NULL; sub = LIST_NEXT(sub, mm_network_link))
    if (sub != parent && sub->mm_sub_parent && !strcmp(sub->mm_sub_parent, ubuf))
      return sub;
  return NULL;
}

/* the name of a mux: what its class makes of its tuning; of a sub-mux the
 * name of that (the tuning of its transponder), what the sub-muxes it is in
 * are called, the outermost first, and what it is called itself - each as
 * the tree shows it, after the levels it lies below ("10717V ISI 171 Riks",
 * "11478.9H Oui FM") */
#define MPEGTS_MUX_NAME_DEPTH 8

static void
mpegts_mux_full_name ( mpegts_mux_t *mm, char *buf, size_t len )
{
  mpegts_mux_t *path[MPEGTS_MUX_NAME_DEPTH];
  mpegts_mux_t *m, *parent;
  size_t n;
  int i = 0;

  if (mm->mm_display_name)
    mm->mm_display_name(mm, buf, len);
  else
    *buf = '\0';
  for (m = mm; m && mpegts_mux_is_submux(m) && i < MPEGTS_MUX_NAME_DEPTH; m = parent) {
    parent = mpegts_submux_parent(m);
    /* (what a radio receives in one of its windows is a carrier at its own
     * frequency: that is its name - the window is no mux anyone sees) */
    if (parent && parent->mm_hidden)
      break;
    path[i++] = m;
  }
  while (i-- > 0) {
    n = strlen(buf);
    if (n + 2 >= len)
      break;
    buf[n++] = ' ';
    mpegts_submux_level(path[i], buf + n, len - n);
    if (buf[n] != '\0') {
      n += strlen(buf + n);
      if (n + 2 >= len)
        break;
      buf[n++] = ' ';
    }
    mpegts_submux_label(path[i], buf + n, len - n);
  }
}

#if ENABLE_DECAP
/* what the sub-mux tree shows of a mux: the name part of a sub-mux, the
 * stage that makes it, what it carries, what the mux gives its stages */
static const void *
mpegts_mux_class_get_sub_name ( void *ptr )
{
  static char buf[256], *s = buf;
  mpegts_mux_t *mm = ptr;

  *buf = '\0';
  if (mm && mpegts_mux_is_submux(mm))
    mpegts_submux_label(mm, buf, sizeof(buf));
  return &s;
}

static const void *
mpegts_mux_class_get_sub_type ( void *ptr )
{
  static char buf[128], *s = buf;
  mpegts_mux_t *mm = ptr;

  *buf = '\0';
  if (mm)
    mpegts_submux_type(mm, buf, sizeof(buf));
  return &s;
}

static const void *
mpegts_mux_class_get_sub_info ( void *ptr )
{
  static char buf[512], *s = buf;
  mpegts_mux_t *mm = ptr;

  *buf = '\0';
  if (mm)
    mpegts_submux_info(mm, buf, sizeof(buf));
  return &s;
}

static const void *
mpegts_mux_class_get_sub_content ( void *ptr )
{
  static char buf[64], *s = buf;
  mpegts_mux_t *mm = ptr;

  *buf = '\0';
  if (mm)
    mpegts_submux_content(mm, buf, sizeof(buf));
  return &s;
}

static const void *
mpegts_mux_class_get_found_streams ( void *ptr )
{
  static char buf[8192], *s = buf;
  mpegts_mux_t *mm = ptr;

  *buf = '\0';
  if (mm)
    mpegts_submux_found_streams(mm, buf, sizeof(buf));
  return &s;
}

static const void *
mpegts_mux_class_get_stream_kind ( void *ptr )
{
  static const char *s;
  mpegts_mux_t *mm = ptr;

  s = mm ? mpegts_submux_stream_kind(mm) : "";
  return &s;
}
#endif

static const void *
mpegts_mux_class_get_name ( void *ptr )
{
  static char buf[512], *s = buf;
  mpegts_mux_t *mm = ptr;
  if (mm)
    mpegts_mux_full_name(mm, buf, sizeof(buf));
  else
    *buf = 0;
  return &s;
}

static struct strtab
scan_state_tab[] = {
  { N_("IDLE"),        MM_SCAN_STATE_IDLE },
  { N_("PEND"),        MM_SCAN_STATE_PEND },
  { N_("IDLE PEND"),   MM_SCAN_STATE_IPEND },
  { N_("ACTIVE"),      MM_SCAN_STATE_ACTIVE },
};

static struct strtab
scan_result_tab[] = {
 { N_("NONE"),         MM_SCAN_NONE },
 { N_("OK"),           MM_SCAN_OK   },
 { N_("FAIL"),         MM_SCAN_FAIL },
 { N_("OK (partial)"), MM_SCAN_PARTIAL },
 { N_("IGNORE"),       MM_SCAN_IGNORE },
};

/* the parent of a sub-mux: not the mux itself, nor one of its own sub-muxes
 * - the walks up to the root would never end -, nor a mux of another
 * network: its sub-muxes are looked for in its network (stopped and
 * deleted with it, mpegts_submux_child). (An unknown uuid is taken: at the
 * start the parent may come later; mpegts_submux_parent() does not take
 * one of another network then) */
static int
mpegts_mux_class_parent_set ( void *o, const void *v )
{
  mpegts_mux_t *mm = o, *p;
  const char *s = v && *(const char *)v ? v : NULL;
  int depth;

  if (strcmp(s ?: "", mm->mm_sub_parent ?: "") == 0)
    return 0;
  p = s ? mpegts_mux_find(s) : NULL;
  if (p && p->mm_network != mm->mm_network) {
    tvherror(LS_MPEGTS, "%s - the parent %s is a mux of another network, not taken",
             mm->mm_nicename ?: "mux", s);
    return 0;
  }
  for (depth = 0; p && depth < 64; depth++) {
    if (p == mm) {
      tvherror(LS_MPEGTS, "%s - the parent %s is the mux itself or in it, not taken",
               mm->mm_nicename ?: "mux", s);
      return 0;
    }
    p = mpegts_submux_parent(p);
  }
  free(mm->mm_sub_parent);
  mm->mm_sub_parent = s ? strdup(s) : NULL;
  return 1;
}

/* whether an address of the chain holds a key ("biss=<key>", which a stage
 * descrambles a PID with outside tvheadend). Not taken in a chain: here the
 * CA client gives the keys and the service of the parent descrambles the
 * PIDs (a scrambled packet never reaches the first stage), and the chain is
 * kept in the configuration and told in the log as it is: a key is left out
 * (mpegts_submux_chain_no_key). (Here, not in mpegts_submux.c: the setter
 * of the chain keeps to it in a build without the stages too) */
int
mpegts_submux_chain_has_key ( const char *text )
{
  const char *p = text;

  while (p && (p = strstr(p, "biss=")) != NULL) {
    if (p == text || p[-1] == ' ' || p[-1] == ';' || p[-1] == '\t')
      return 1;
    p += 5;
  }
  return 0;
}

/* the chain without its keys: each field "biss=<key>" of an address goes,
 * with the ";" before it (or after it, as the first field) */
char *
mpegts_submux_chain_no_key ( const char *text )
{
  const char *p = text ?: "", *f, *e;
  size_t o = 0;
  char *s = malloc(strlen(p) + 1);

  if (s == NULL)
    return NULL;
  while ((f = strstr(p, "biss=")) != NULL) {
    if (f != text && f[-1] != ' ' && f[-1] != ';' && f[-1] != '\t') {
      memcpy(s + o, p, f + 5 - p);
      o += f + 5 - p;
      p = f + 5;
      continue;
    }
    for (e = f + 5; *e && *e != ';' && *e != ' ' && *e != '\t' && *e != '/'; e++);
    memcpy(s + o, p, f - p);
    o += f - p;
    if (o > 0 && s[o - 1] == ';')
      o--;                      /* "pid=8001;biss=..." */
    else if (*e == ';')
      e++;                      /* "biss=...;pid=8001" */
    p = e;
  }
  strcpy(s + o, p);
  return s;
}

/* the chain of a sub-mux in the one spelling the probe writes and finds
 * again: "mpe pid=3000/udp-ts 239.1.2.3:1234" by hand would else be a
 * second sub-mux next to the "mpe pid=3000 / udp-ts 239.1.2.3:1234" of a
 * scan. (Whether its stages fit is told where it starts: at the load of
 * the configuration its parent and the plugins may not be there yet) */
static int
mpegts_mux_class_chain_set ( void *o, const void *v )
{
  mpegts_mux_t *mm = o;
  char *s, *k = NULL;

  /* a key is not kept, nor told in the log (the chain is not named). Given
   * by hand the chain is refused, as the API that makes a sub-mux refuses
   * it: the sub-mux goes on as it is. As the configuration is loaded it is
   * left out, and the sub-mux stays a sub-mux, switched off (create0 does
   * it, whatever order the fields load in) and saved without it */
  if (mpegts_submux_chain_has_key(v)) {
    if (!mm->mm_in_load) {
      tvhwarn(LS_DECAP, "%s - a chain with a key is not taken (the CA client gives the keys, "
              "the service of the parent descrambles its PIDs)", mm->mm_nicename ?: "");
      return 0;
    }
    tvhwarn(LS_DECAP, "%s - a key in the chain is not taken (the CA client gives the keys, "
            "the service of the parent descrambles its PIDs): left out, the sub-mux is "
            "switched off", mm->mm_nicename ?: "");
    if ((k = mpegts_submux_chain_no_key(v)) == NULL)
      return 0;
    v = k;
    mm->mm_sub_key_left = 1;
  }
  s = mpegts_submux_chain_canon(v);
  free(k);
  if (s == NULL || strcmp(s, mm->mm_sub_chain ?: "") == 0) {
    free(s);
    return 0;
  }
  /* (a chain changed, not the first one of the load: the service it is
   * carried in and its name follow) */
  k = mm->mm_sub_chain;
  mm->mm_sub_chain = s;
  if (k) {
    free(k);
    if (mm->mm_sub_parent)
      mpegts_submux_chain_new(mm);
  }
  return 1;
}

int
mpegts_mux_class_scan_state_set ( void *o, const void *p )
{
  mpegts_mux_t *mm = o;
  int state = *(int*)p;

  /* Ignore */
  if (!mm->mm_is_enabled(mm))
    return 0;
  
  /* Start */
  if (state == MM_SCAN_STATE_PEND ||
      state == MM_SCAN_STATE_IPEND ||
      state == MM_SCAN_STATE_ACTIVE) {

    /* Start (only if required) */
    mpegts_network_scan_queue_add(mm, SUBSCRIPTION_PRIO_SCAN_USER,
                                  SUBSCRIPTION_USERSCAN, 0);

  /* Stop */
  } else if (state == MM_SCAN_STATE_IDLE) {

    /* No change */
    if (mm->mm_scan_state == MM_SCAN_STATE_IDLE)
      return 0;

    /* Update (a scan stopped for good: no ways of it either) */
    mm->mm_scan_paths = 0;
    mpegts_network_scan_mux_cancel(mm, 0);

  /* Invalid */
  } else {
  }

  return 1;
}

/* a user scan through the ways given (a scan that runs takes them on after
 * it, mpegts_network_scan_mux_done0) */
void
mpegts_mux_scan_paths ( mpegts_mux_t *mm, int paths )
{
  if (!mm->mm_is_enabled(mm))
    return;
  /* (a sub-mux has no ways of its own: they are its transponder's, it is
   * scanned through the way that is tuned through - an input stream a
   * tuner picks itself takes them from the scan of its transponder,
   * mpegts_submux_scan_streams) */
  if (mpegts_mux_is_submux(mm))
    paths = 0;
  if (mm->mm_scan_state == MM_SCAN_STATE_ACTIVE)
    mm->mm_scan_paths |= paths;
  else
    mm->mm_scan_paths = paths;
  mpegts_network_scan_queue_add(mm, SUBSCRIPTION_PRIO_SCAN_USER, SUBSCRIPTION_USERSCAN, 0);
}

static htsmsg_t *
mpegts_mux_class_scan_state_enum ( void *p, const char *lang )
{
  return strtab2htsmsg(scan_state_tab, 1, lang);
}

static htsmsg_t *
mpegts_mux_class_scan_result_enum ( void *p, const char *lang )
{
  return strtab2htsmsg(scan_result_tab, 1, lang);
}

static struct strtab
scan_lock_tab[] = {
  { N_("NONE"), MM_SCAN_LOCK_NONE },
  { N_("NO"),   MM_SCAN_LOCK_NO   },
  { N_("YES"),  MM_SCAN_LOCK_YES  },
};

static htsmsg_t *
mpegts_mux_class_scan_lock_enum ( void *p, const char *lang )
{
  return strtab2htsmsg(scan_lock_tab, 1, lang);
}

static void
mpegts_mux_class_enabled_notify ( void *p, const char *lang )
{
  mpegts_mux_t *mm = p;
  if (!mm->mm_is_enabled(mm)) {
    /* (the scan and its probe first: after the stop of the mux the scan
     * is out of its queue and idle, and the probe of an ignored mux has a
     * subscription that never tells it the end - it made the sub-muxes of
     * the ignored mux and queued their scans) */
    mpegts_network_scan_mux_cancel(mm, 0);
    mm->mm_stop(mm, 1, SM_CODE_MUX_NOT_ENABLED);
    if (mm->mm_enabled == MM_IGNORE) {
      mpegts_mux_do_stop(mm, 1);
      mm->mm_scan_result = MM_SCAN_IGNORE;
      /* what its probe found is of a transponder that is not here (the twin
       * of one of the satellite beside): it goes - a disabled mux keeps it */
      htsmsg_destroy(mm->mm_probe_finds);
      mm->mm_probe_finds = NULL;
      mm->mm_probe_fresh = 0;
    }
  }
#if ENABLE_DVBBUFFER
  dvbbuffer_mux_enabled_notify();
#endif
}

void
mpegts_mux_ignore ( mpegts_mux_t *mm )
{
  if (mm->mm_enabled == MM_IGNORE)
    return;
  mm->mm_enabled = MM_IGNORE;
  mpegts_mux_class_enabled_notify(mm, NULL);
  idnode_changed(&mm->mm_id);
}

static htsmsg_t *
mpegts_mux_enable_list ( void *o, const char *lang )
{
  static const struct strtab tab[] = {
    { N_("Ignore"),                   MM_IGNORE },
    { N_("Disable"),                  MM_DISABLE },
    { N_("Enable"),                   MM_ENABLE },
  };
  return strtab2htsmsg(tab, 1, lang);
}

static htsmsg_t *
mpegts_mux_epg_list ( void *o, const char *lang )
{
  static const struct strtab tab[] = {
    { N_("Disable"),                  MM_EPG_DISABLE },
    { N_("Enable (auto)"),            MM_EPG_ENABLE },
    { N_("Force (auto)"),             MM_EPG_FORCE },
    { N_("Manual selection"),         MM_EPG_MANUAL },
    { N_("Auto-Detected"),            MM_EPG_DETECTED },
  };
  return strtab2htsmsg(tab, 1, lang);
}

static htsmsg_t *
mpegts_mux_epg_module_id_list ( void *o, const char *lang )
{
  return epggrab_ota_module_id_list(lang);
}

static htsmsg_t *
mpegts_mux_ac3_list ( void *o, const char *lang )
{
  static const struct strtab tab[] = {
    { N_("Standard"),                 MM_AC3_STANDARD },
    { N_("AC-3 = descriptor 6"),      MM_AC3_PMT_06 },
    { N_("Ignore descriptor 5"),      MM_AC3_PMT_N05 },
  };
  return strtab2htsmsg(tab, 1, lang);
}

CLASS_DOC(mpegts_mux)

const idclass_t mpegts_mux_class =
{
  .ic_class      = "mpegts_mux",
  .ic_caption    = N_("DVB Inputs - Multiplex"),
  .ic_event      = "mpegts_mux",
  .ic_doc        = tvh_doc_mpegts_mux_class,
  .ic_perm_def   = ACCESS_ADMIN,
  .ic_save       = mpegts_mux_class_save,
  .ic_delete     = mpegts_mux_class_delete,
  .ic_get_title  = mpegts_mux_class_get_title,
  .ic_properties = (const property_t[]){
    {
      .type     = PT_INT,
      .id       = "enabled",
      .name     = N_("Enabled"),
      .desc     = N_("Enable, disable or ignore the mux. "
                     "When the mux is marked as ignore, "
                     "all discovered services are removed."),
      .off      = offsetof(mpegts_mux_t, mm_enabled),
      .def.i    = MM_ENABLE,
      .list     = mpegts_mux_enable_list,
      .notify   = mpegts_mux_class_enabled_notify,
      .opts     = PO_DOC_NLIST
    },
    {
      .type     = PT_INT,
      .id       = "epg",
      .name     = N_("EPG scan"),
      .desc     = N_("The EPG grabber to use on the mux. "
                     "Enable (auto) is the recommended value."),
      .off      = offsetof(mpegts_mux_t, mm_epg),
      .def.i    = MM_EPG_ENABLE,
      .list     = mpegts_mux_epg_list,
      .opts     = PO_DOC_NLIST,
    },
    {
      .type     = PT_STR,
      .id       = "epg_module_id",
      .name     = N_("EPG module id"),
      .desc     = N_("The EPG grabber to use on the mux. "
                     "The 'EPG scan' field must be set to 'manual'."),
      .off      = offsetof(mpegts_mux_t, mm_epg_module_id),
      .list     = mpegts_mux_epg_module_id_list,
      .opts     = PO_DOC_NLIST,
    },
    {
      .type     = PT_STR,
      .id       = "parent",
      .name     = N_("Parent mux"),
      .desc     = N_("The mux this one is carried in (its UUID). A "
                     "sub-mux is not tuned itself: it is unpacked from "
                     "the stream of its parent by its chain of stages."),
      .off      = offsetof(mpegts_mux_t, mm_sub_parent),
      .set      = mpegts_mux_class_parent_set,
      .opts     = PO_EXPERT,
    },
    {
      .type     = PT_U16,
      .id       = "parent_service",
      .name     = N_("Service of the parent"),
      .desc     = N_("The service of the parent mux (its SID) the PIDs "
                     "of a sub-mux are streams of. They are taken through "
                     "that service then - descrambled, where it is "
                     "scrambled. A scan sets it for a sub-mux it finds, "
                     "and a sub-mux made by hand gets it too: the one "
                     "service whose PMT lists the PIDs of its first "
                     "stage. 0: the PIDs are taken as they are."),
      .off      = offsetof(mpegts_mux_t, mm_sub_service),
      .opts     = PO_EXPERT,
    },
    {
      .type     = PT_STR,
      .id       = "chain",
      .name     = N_("Chain of stages"),
      .desc     = N_("How the transport stream of a sub-mux is unpacked "
                     "from the stream of its parent: the stages and their "
                     "addresses in it, \"stage address / stage address\" - "
                     "for example \"bbf-ts stream=5\" or \"mpe pid=3000 / "
                     "udp-ts 239.1.2.3:1234\". Empty: no sub-mux. A key "
                     "(\"biss=\") is not taken in a chain: the CA "
                     "client gives the keys, and the service of the "
                     "parent descrambles its PIDs."),
      .off      = offsetof(mpegts_mux_t, mm_sub_chain),
      .set      = mpegts_mux_class_chain_set,
      .opts     = PO_EXPERT,
    },
    {
      .type     = PT_STR,
      .id       = "label",
      .name     = N_("Label"),
      .desc     = N_("What the stages of the chain of a sub-mux call "
                     "what was found: a PID, an input stream, the name of "
                     "a DAB ensemble - one for each stage, with a tab "
                     "between. It is part of the name of the sub-mux; a "
                     "scan sets it."),
      .off      = offsetof(mpegts_mux_t, mm_sub_label),
      .opts     = PO_EXPERT,
    },
    {
      .type     = PT_STR,
      .id       = "sub_given",
      .name     = N_("Name given"),
      .desc     = N_("The name the mux a sub-mux is in gives it beside its "
                     "stream (a session announcement, as a table of a "
                     "transport stream names its services). The sub-mux is "
                     "called so, and the service of a stream that names "
                     "nothing itself. A scan of the mux sets it."),
      .off      = offsetof(mpegts_mux_t, mm_sub_given),
      .opts     = PO_EXPERT,
    },
#if ENABLE_DECAP
    {
      .type     = PT_STR,
      .id       = "sub_name",
      .name     = N_("Sub-mux name"),
      .desc     = N_("What a sub-mux is called below its parent: the "
                     "name of the service it is carried in (and its own "
                     "name after it), else its label, else the address of "
                     "the last stage of its chain, else the title of that "
                     "stage."),
      .opts     = PO_RDONLY | PO_NOSAVE | PO_EXPERT,
      .get      = mpegts_mux_class_get_sub_name,
    },
    {
      .type     = PT_STR,
      .id       = "sub_type",
      .name     = N_("Sub-mux type"),
      .desc     = N_("The stage that makes a sub-mux - the last one of "
                     "its chain - as it calls itself."),
      .opts     = PO_RDONLY | PO_NOSAVE | PO_EXPERT,
      .get      = mpegts_mux_class_get_sub_type,
    },
    {
      .type     = PT_STR,
      .id       = "sub_info",
      .name     = N_("Carries"),
      .desc     = N_("What the last scan of the parent found a sub-mux "
                     "to carry, in one line."),
      .opts     = PO_RDONLY | PO_NOSAVE | PO_EXPERT,
      .get      = mpegts_mux_class_get_sub_info,
    },
    {
      .type     = PT_STR,
      .id       = "sub_content",
      .name     = N_("Carries for the most part"),
      .desc     = N_("What more than half of what a sub-mux carries is, "
                     "by the last scan of its parent, as one word "
                     "(\"tellicast\", \"rtp\"), or \"dvb-nip\" for a "
                     "DVB-NIP stream (it has the announcement channel); "
                     "empty when that is not known."),
      .opts     = PO_RDONLY | PO_NOSAVE | PO_EXPERT | PO_HIDDEN,
      .get      = mpegts_mux_class_get_sub_content,
    },
    {
      .type     = PT_STR,
      .id       = "stream_kind",
      .name     = N_("Gives its stages"),
      .desc     = N_("What the stages of the sub-muxes of this mux take: "
                     "a transport stream (TS), the BBFrames of a "
                     "transponder (GS) or the samples of a radio (IQ)."),
      .opts     = PO_RDONLY | PO_NOSAVE | PO_EXPERT,
      .get      = mpegts_mux_class_get_stream_kind,
    },
    {
      .type     = PT_STR,
      .id       = "found_streams",
      .name     = N_("Streams found"),
      .desc     = N_("What the last scan of the mux found in it that is "
                     "no sub-mux of its own - an input stream or a PID "
                     "that carries IP, no transport stream, or a stream "
                     "that was told but nothing installed decodes: a line "
                     "each, with the chain, the label, what it carries, the "
                     "service it is in and what it carries for the most "
                     "part, separated by tabs (the last two may be left "
                     "out)."),
      .opts     = PO_RDONLY | PO_NOSAVE | PO_EXPERT | PO_HIDDEN,
      .get      = mpegts_mux_class_get_found_streams,
    },
#endif
    {
      .type     = PT_STR,
      .id       = "network",
      .name     = N_("Network"),
      .desc     = N_("The network the mux is on."),
      .opts     = PO_RDONLY | PO_NOSAVE,
      .get      = mpegts_mux_class_get_network,
    },
    {
      .type     = PT_STR,
      .id       = "network_uuid",
      .name     = N_("Network UUID"),
      .desc     = N_("The networks' universally unique identifier (UUID)."),
      .opts     = PO_RDONLY | PO_NOSAVE | PO_HIDDEN | PO_EXPERT,
      .get      = mpegts_mux_class_get_network_uuid,
    },
    {
      .type     = PT_STR,
      .id       = "name",
      .name     = N_("Name"),
      .desc     = N_("The name (or frequency) the mux is on."),
      .opts     = PO_RDONLY | PO_NOSAVE,
      .get      = mpegts_mux_class_get_name,
    },
    {
      .type     = PT_STR,
      .id       = "pnetwork_name",
      .name     = N_("Provider network name"),
      .desc     = N_("The provider's network name."),
      .off      = offsetof(mpegts_mux_t, mm_provider_network_name),
      .opts     = PO_RDONLY | PO_HIDDEN | PO_EXPERT,
    },
    {
      .type     = PT_U32,
      .id       = "onid",
      .name     = N_("Original network ID"),
      .desc     = N_("The provider's network ID."),
      .opts     = PO_RDONLY | PO_ADVANCED,
      .off      = offsetof(mpegts_mux_t, mm_onid),
    },
    {
      .type     = PT_U32,
      .id       = "sdt_onid",
      .name     = N_("Original network ID of its own SDT"),
      .desc     = N_("The original network ID the SDT of the transport "
                     "stream itself told when it was read the last time."),
      .opts     = PO_RDONLY | PO_NOUI,
      .off      = offsetof(mpegts_mux_t, mm_sdt_onid),
    },
    {
      .type     = PT_U32,
      .id       = "services_tsid",
      .name     = N_("Transport stream ID of its services"),
      .desc     = N_("The transport stream ID under which the services of "
                     "the mux were found."),
      .opts     = PO_RDONLY | PO_NOUI,
      .off      = offsetof(mpegts_mux_t, mm_svc_tsid),
    },
    {
      .type     = PT_U32,
      .id       = "services_onid",
      .name     = N_("Original network ID of its services"),
      .desc     = N_("The original network ID under which the services of "
                     "the mux were found."),
      .opts     = PO_RDONLY | PO_NOUI,
      .off      = offsetof(mpegts_mux_t, mm_svc_onid),
    },
    {
      .type     = PT_TIME,
      .id       = "services_other",
      .name     = N_("Possibly another transponder since"),
      .desc     = N_("The time since when the transport stream has been "
                     "reporting other IDs than those the services of the "
                     "mux were found under, or listing other services."),
      .opts     = PO_RDONLY | PO_NOUI,
      .off      = offsetof(mpegts_mux_t, mm_svc_other),
    },
    {
      .type     = PT_U32,
      .id       = "tsid",
      .name     = N_("Transport stream ID"),
      .desc     = N_("The transport stream ID of the mux within the "
                     "network."),
      .opts     = PO_RDONLY | PO_ADVANCED,
      .off      = offsetof(mpegts_mux_t, mm_tsid),
    },
    {
      .type     = PT_STR,
      .id       = "cridauth",
      .name     = N_("CRID authority"),
      .desc     = N_("The Content reference identifier (CRID) authority."),
      .opts     = PO_RDONLY | PO_HIDDEN | PO_EXPERT,
      .off      = offsetof(mpegts_mux_t, mm_crid_authority),
    },
    {
      .type     = PT_INT,
      .id       = "scan_state",
      .name     = N_("Scan status"),
      .desc     = N_("The scan state. New muxes will automatically be "
                     "changed to the PEND state. You can change this to "
                     "ACTIVE to queue a scan of this mux."),
      .off      = offsetof(mpegts_mux_t, mm_scan_state),
      .set      = mpegts_mux_class_scan_state_set,
      .list     = mpegts_mux_class_scan_state_enum,
      .opts     = PO_ADVANCED | PO_NOSAVE | PO_SORTKEY | PO_DOC_NLIST,
    },
    {
      .type     = PT_INT,
      .id       = "scan_result",
      .name     = N_("Scan result"),
      .desc     = N_("The outcome of the last scan performed."),
      .off      = offsetof(mpegts_mux_t, mm_scan_result),
      .opts     = PO_STATE | PO_RDONLY | PO_SORTKEY | PO_DOC_NLIST,
      .list     = mpegts_mux_class_scan_result_enum,
    },
    {
      .type     = PT_STR,
      .id       = "charset",
      .name     = N_("Character set"),
      .desc     = N_("The character set to use/used. You should "
                     "not have to change this unless channel names "
                      "and EPG data appear garbled."),
      .off      = offsetof(mpegts_mux_t, mm_charset),
      .list     = dvb_charset_enum,
      .opts     = PO_ADVANCED | PO_DOC_NLIST,
    },
    {
      .type     = PT_INT,
      .id       = "num_svc",
      .name     = N_("Services"),
      .desc     = N_("The total number of services found."),
      .opts     = PO_RDONLY | PO_NOSAVE,
      .get      = mpegts_mux_class_get_num_svc,
    },
    {
      .type     = PT_INT,
      .id       = "num_chn",
      .name     = N_("Mapped"),
      .desc     = N_("The number of services currently mapped to "
                     "channels."),
      .opts     = PO_RDONLY | PO_NOSAVE,
      .get      = mpegts_mux_class_get_num_chn,
    },
    {
       .type     = PT_BOOL,
       .id       = "tsid_zero",
       .name     = N_("Accept zero value for TSID"),
       .off      = offsetof(mpegts_mux_t, mm_tsid_accept_zero_value),
       .opts     = PO_EXPERT
    },
    {
      .type     = PT_INT,
      .id       = "pmt_06_ac3",
      .name     = N_("AC-3 detection"),
      .desc     = N_("Use AC-3 detection."),
      .off      = offsetof(mpegts_mux_t, mm_pmt_ac3),
      .def.i    = MM_AC3_STANDARD,
      .list     = mpegts_mux_ac3_list,
      .opts     = PO_HIDDEN | PO_EXPERT | PO_DOC_NLIST,
    },
    {
      .type     = PT_BOOL,
      .id       = "eit_tsid_nocheck",
      .name     = N_("EIT - skip TSID check"),
      .desc     = N_("Skip TSID checking. For when providers use invalid "
                     "Transport Stream IDs."),
      .off      = offsetof(mpegts_mux_t, mm_eit_tsid_nocheck),
      .opts     = PO_HIDDEN | PO_EXPERT
    },
    {
      .type     = PT_U16,
      .id       = "sid_filter",
      .name     = N_("Service ID"),
      .desc     = N_("Use only this service ID, filter out others."),
      .off      = offsetof(mpegts_mux_t, mm_sid_filter),
      .opts     = PO_HIDDEN | PO_EXPERT
    },
#if ENABLE_DVBBUFFER
    {
      .type     = PT_BOOL,
      .id       = "prebuffer",
      .name     = N_("Prebuffer (instant zapping)"),
      .desc     = N_("Keep this mux tuned with a low weight and hold the "
                     "last seconds of the whole transport stream in RAM."),
      .off      = offsetof(mpegts_mux_t, mm_prebuffer),
      .notify   = dvbbuffer_mux_prebuffer_notify,
      .opts     = PO_ADVANCED
    },
    {
      .type     = PT_STR,
      .id       = "ecm_prefetch",
      .name     = N_("ECM prefetch PIDs"),
      .desc     = N_("ECM PIDs of a prebuffer mux whose ECMs are sent to "
                     "OSCam (camd35) as they change, so that their keys are "
                     "in its cache when a service starts. Comma separated, "
                     "0x for hexadecimal, at most 16."),
      .off      = offsetof(mpegts_mux_t, mm_ecm_prefetch),
      .notify   = dvbbuffer_mux_prefetch_notify,
      .opts     = PO_ADVANCED
    },
#endif
    {
      .type     = PT_TIME,
      .id       = "created",
      .name     = N_("Created"),
      .desc     = N_("When the mux was created."),
      .off      = offsetof(mpegts_mux_t, mm_created),
      .opts     = PO_ADVANCED | PO_RDONLY,
    },
    {
      .type     = PT_TIME,
      .id       = "scan_first",
      .name     = N_("First scan"),
      .desc     = N_("When the mux was successfully scanned for the first time."),
      .off      = offsetof(mpegts_mux_t, mm_scan_first),
      .opts     = PO_STATE | PO_ADVANCED | PO_RDONLY,
    },
    {
      .type     = PT_TIME,
      .id       = "scan_last",
      .name     = N_("Last scan"),
      .desc     = N_("When the mux was successfully scanned."),
      .off      = offsetof(mpegts_mux_t, mm_scan_last_seen),
      .opts     = PO_STATE | PO_ADVANCED | PO_RDONLY,
    },
    {
      .type     = PT_TIME,
      .id       = "scan_tried",
      .name     = N_("Last tried"),
      .desc     = N_("When a scan of the mux last ran to its end, "
                     "with whatever result."),
      .off      = offsetof(mpegts_mux_t, mm_scan_tried),
      .opts     = PO_STATE | PO_ADVANCED | PO_RDONLY,
    },
    {
      .type     = PT_INT,
      .id       = "scan_lock",
      .name     = N_("Lock at scan"),
      .desc     = N_("Whether what receives the mux - a tuner, or a stage "
                     "that demodulates - locked on its signal while the "
                     "last scan ran. None for a mux nothing receives by "
                     "itself."),
      .off      = offsetof(mpegts_mux_t, mm_scan_lock),
      .opts     = PO_STATE | PO_ADVANCED | PO_RDONLY | PO_DOC_NLIST,
      .list     = mpegts_mux_class_scan_lock_enum,
    },
    {
      .type     = PT_INT,
      .id       = "scan_signal",
      .name     = N_("Signal strength at scan"),
      .desc     = N_("The mean signal strength while the last scan ran, "
                     "in the unit its scale tells."),
      .off      = offsetof(mpegts_mux_t, mm_scan_signal),
      .opts     = PO_STATE | PO_ADVANCED | PO_RDONLY,
    },
    {
      .type     = PT_INT,
      .id       = "scan_signal_scale",
      .name     = N_("Scale of the signal strength at scan"),
      .desc     = N_("0 none, 1 relative (0...65535), 2 in thousandths "
                     "of a dBm."),
      .off      = offsetof(mpegts_mux_t, mm_scan_signal_scale),
      .opts     = PO_STATE | PO_EXPERT | PO_HIDDEN | PO_RDONLY,
    },
    {
      .type     = PT_INT,
      .id       = "scan_snr",
      .name     = N_("SNR at scan"),
      .desc     = N_("The mean signal to noise ratio while the last scan "
                     "ran and the signal was locked on, in the unit its "
                     "scale tells."),
      .off      = offsetof(mpegts_mux_t, mm_scan_snr),
      .opts     = PO_STATE | PO_ADVANCED | PO_RDONLY,
    },
    {
      .type     = PT_INT,
      .id       = "scan_snr_scale",
      .name     = N_("Scale of the SNR at scan"),
      .desc     = N_("0 none, 1 relative (0...65535), 2 in thousandths "
                     "of a dB."),
      .off      = offsetof(mpegts_mux_t, mm_scan_snr_scale),
      .opts     = PO_STATE | PO_EXPERT | PO_HIDDEN | PO_RDONLY,
    },
    {
      .type     = PT_INT,
      .id       = "path_fixed",
      .name     = N_("Scan result (fixed dish)"),
      .desc     = N_("The result of the last scan through the fixed dish, "
                     "where the position has both ways."),
      .off      = offsetof(mpegts_mux_t, mm_path[MM_PATH_FIXED].result),
      .opts     = PO_STATE | PO_ADVANCED | PO_RDONLY | PO_DOC_NLIST,
      .list     = mpegts_mux_class_scan_result_enum,
    },
    {
      .type     = PT_INT,
      .id       = "path_fixed_snr",
      .name     = N_("SNR (fixed dish)"),
      .desc     = N_("The mean signal to noise ratio of the last scan "
                     "through the fixed dish, as \"SNR at scan\"."),
      .off      = offsetof(mpegts_mux_t, mm_path[MM_PATH_FIXED].snr),
      .opts     = PO_STATE | PO_ADVANCED | PO_RDONLY,
    },
    {
      .type     = PT_INT,
      .id       = "path_fixed_snr_scale",
      .name     = N_("Scale of the SNR (fixed dish)"),
      .desc     = N_("0 none, 1 relative (0...65535), 2 in thousandths "
                     "of a dB."),
      .off      = offsetof(mpegts_mux_t, mm_path[MM_PATH_FIXED].snr_scale),
      .opts     = PO_STATE | PO_EXPERT | PO_HIDDEN | PO_RDONLY,
    },
    {
      .type     = PT_TIME,
      .id       = "path_fixed_tried",
      .name     = N_("Last scan (fixed dish)"),
      .desc     = N_("When the last scan through the fixed dish ran to its end."),
      .off      = offsetof(mpegts_mux_t, mm_path[MM_PATH_FIXED].tried),
      .opts     = PO_STATE | PO_ADVANCED | PO_RDONLY,
    },
    {
      .type     = PT_INT,
      .id       = "path_rotor",
      .name     = N_("Scan result (rotor)"),
      .desc     = N_("The result of the last scan through the dish a rotor turns, "
                     "where the position has both ways."),
      .off      = offsetof(mpegts_mux_t, mm_path[MM_PATH_ROTOR].result),
      .opts     = PO_STATE | PO_ADVANCED | PO_RDONLY | PO_DOC_NLIST,
      .list     = mpegts_mux_class_scan_result_enum,
    },
    {
      .type     = PT_INT,
      .id       = "path_rotor_snr",
      .name     = N_("SNR (rotor)"),
      .desc     = N_("The mean signal to noise ratio of the last scan "
                     "through the dish a rotor turns, as \"SNR at scan\"."),
      .off      = offsetof(mpegts_mux_t, mm_path[MM_PATH_ROTOR].snr),
      .opts     = PO_STATE | PO_ADVANCED | PO_RDONLY,
    },
    {
      .type     = PT_INT,
      .id       = "path_rotor_snr_scale",
      .name     = N_("Scale of the SNR (rotor)"),
      .desc     = N_("0 none, 1 relative (0...65535), 2 in thousandths "
                     "of a dB."),
      .off      = offsetof(mpegts_mux_t, mm_path[MM_PATH_ROTOR].snr_scale),
      .opts     = PO_STATE | PO_EXPERT | PO_HIDDEN | PO_RDONLY,
    },
    {
      .type     = PT_TIME,
      .id       = "path_rotor_tried",
      .name     = N_("Last scan (rotor)"),
      .desc     = N_("When the last scan through the dish a rotor turns ran to its end."),
      .off      = offsetof(mpegts_mux_t, mm_path[MM_PATH_ROTOR].tried),
      .opts     = PO_STATE | PO_ADVANCED | PO_RDONLY,
    },
    {}
  }
};

/* ****************************************************************************
 * Class methods
 * ***************************************************************************/

static void
mpegts_mux_display_name ( mpegts_mux_t *mm, char *buf, size_t len )
{
  snprintf(buf, len, "Multiplex [onid:%04X tsid:%04X]",
           mm->mm_onid, mm->mm_tsid);
}

static void
mpegts_mux_do_stop ( mpegts_mux_t *mm, int delconf )
{
  mpegts_mux_instance_t *mmi;
  th_subscription_t *ths;
  mpegts_service_t *s;

  /* Cancel scan */
  mpegts_network_scan_queue_del(mm);

  /* Its sub-muxes on the sub-mux input subscribe to it: they stop first */
  mpegts_submux_stop_children(mm);

  /* Remove instances */
  while ((mmi = LIST_FIRST(&mm->mm_instances))) {
    mmi->tii_delete((tvh_input_instance_t *)mmi);
  }

#if ENABLE_DECAP
  /* the hold after a probe: the raw subscriber of a timer, which ends
   * with it (the others belong to their clients, which free them) */
  mpegts_probe_hold_release(mm);
#endif

  /* Remove raw subscribers */
  while ((ths = LIST_FIRST(&mm->mm_raw_subs))) {
    subscription_unsubscribe(ths, 0);
  }

  /* Delete services */
  while ((s = LIST_FIRST(&mm->mm_services))) {
    service_destroy((service_t*)s, delconf);
  }
}

void
mpegts_mux_free ( mpegts_mux_t *mm )
{
  free(mm->mm_provider_network_name);
  free(mm->mm_crid_authority);
  free(mm->mm_charset);
#if ENABLE_DVBBUFFER
  free(mm->mm_ecm_prefetch);
#endif
  free(mm->mm_epg_module_id);
  free(mm->mm_sub_parent);
  free(mm->mm_sub_chain);
  free(mm->mm_sub_label);
  free(mm->mm_sub_given);
  htsmsg_destroy(mm->mm_probe_finds);
  free(mm->mm_nicename);
  free(mm);
}

void
mpegts_mux_delete ( mpegts_mux_t *mm, int delconf )
{
  idnode_save_check(&mm->mm_id, delconf);

  tvhinfo(LS_MPEGTS, "%s (%p) - deleting", mm->mm_nicename, mm);

  /* its sub-muxes go with it (not at the end of tvheadend: delconf 0) */
  mm->mm_deleting = 1;
  if (delconf)
    mpegts_submux_delete_children(mm);

  /* Tell the listeners while the mux is still complete */
  mpegts_fire_event(mm, ml_mux_delete);

#if ENABLE_DECAP
  /* what the stages look at in it (its hold ends in mpegts_mux_do_stop) */
  mtimer_disarm(&mm->mm_probe_scan_timer);
  mpegts_probe_stop(mm);
#endif

  /* Stop */
  mm->mm_stop(mm, 1, SM_CODE_ABORTED);

  /* Remove from network */
  LIST_REMOVE(mm, mm_network_link);

  /* Real stop */
  mpegts_mux_do_stop(mm, delconf);
  mpegts_network_scan_pidstats_end(mm, 0);

  /* Free memory */
  idnode_save_check(&mm->mm_id, 1);
  idnode_unlink(&mm->mm_id);
  mpegts_mux_release(mm);
}

static htsmsg_t *
mpegts_mux_config_save ( mpegts_mux_t *mm, char *filename, size_t fsize )
{
  return NULL;
}

static int
mpegts_mux_is_enabled ( mpegts_mux_t *mm )
{
  return mm->mm_network->mn_enabled && mm->mm_enabled == MM_ENABLE;
}

static int
mpegts_mux_is_epg ( mpegts_mux_t *mm )
{
  return mm->mm_epg;
}

static void
mpegts_mux_create_instances ( mpegts_mux_t *mm )
{
  mpegts_network_link_t *mnl;

  /* a sub-mux is of no tuner: the sub-mux input unpacks it from its parent;
   * an input stream of a transponder is also of the tuners that pick it */
  if (mpegts_mux_is_submux(mm)) {
    mpegts_submux_create_instance(mm);
    if (mpegts_submux_isi(mm) < 0)
      return;
  }
  LIST_FOREACH(mnl, &mm->mm_network->mn_inputs, mnl_mn_link) {
    mpegts_input_t *mi = mnl->mnl_input;
    if (mi->mi_is_enabled(mi, mm, 0, -1) != MI_IS_ENABLED_NEVER)
      mi->mi_create_mux_instance(mi, mm);
  }
}

static int
mpegts_mux_has_subscribers ( mpegts_mux_t *mm, const char *name )
{
  mpegts_mux_instance_t *mmi = mm->mm_active;
  if (mmi) {
    if (mmi->mmi_input->mi_has_subscription(mmi->mmi_input, mm)) {
      tvhtrace(LS_MPEGTS, "%s - keeping mux", name);
      return 1;
    }
  }
  return 0;
}

static void
mpegts_mux_stop ( mpegts_mux_t *mm, int force, int reason )
{
  mpegts_service_t *ms;
  char *s;
  mpegts_mux_instance_t *mmi = mm->mm_active, *mmi2;
  mpegts_input_t *mi = NULL, *mi2;
  mpegts_pid_t *mp;
  mpegts_pid_sub_t *mps;

  if (!force && mpegts_mux_has_subscribers(mm, mm->mm_nicename))
    return;

  /* Stop possible recursion */
  if (!mmi) return;

  tvhdebug(LS_MPEGTS, "%s - stopping mux%s", mm->mm_nicename, force ? " (forced)" : "");

  mi = mmi->mmi_input;
  assert(mi);

  /* Linked input */
  if (mi->mi_linked) {
    mi2 = mpegts_input_find(mi->mi_linked);
    if (mi2 && (mmi2 = LIST_FIRST(&mi2->mi_mux_active)) != NULL) {
      if (mmi2 && !mpegts_mux_has_subscribers(mmi2->mmi_mux, mmi2->mmi_mux->mm_nicename)) {
        s = mi2->mi_linked;
        mi2->mi_linked = NULL;
        mpegts_mux_unsubscribe_linked(mi2, NULL);
        mi2->mi_linked = s;
      } else {
        if (!force) {
          tvhtrace(LS_MPEGTS, "%s - keeping subscribed (linked tuner active)", mm->mm_nicename);
          return;
        }
      }
    }
  }

  if (mm->mm_active != mmi)
    return;

  mi->mi_stopping_mux(mi, mmi);
  mtimer_disarm(&mm->mm_update_pids_timer); /* Stop PID timer */
  mi->mi_stop_mux(mi, mmi);
  mi->mi_stopped_mux(mi, mmi);

  assert(mm->mm_active == NULL);

  /* Flush all tables */
  tvhtrace(LS_MPEGTS, "%s - flush tables", mm->mm_nicename);
  mpegts_table_flush_all(mm);

  tvhtrace(LS_MPEGTS, "%s - mi=%p", mm->mm_nicename, (void *)mi);
  /* Flush table data queue */
  mpegts_input_flush_mux(mi, mm);

  /* Ensure PIDs are cleared */
  tvh_mutex_lock(&mi->mi_output_lock);
  mm->mm_last_pid = -1;
  mm->mm_last_mp = NULL;
  while ((mp = RB_FIRST(&mm->mm_pids))) {
    assert(mi);
    if (mp->mp_pid == MPEGTS_FULLMUX_PID ||
        mp->mp_pid == MPEGTS_TABLES_PID) {
      while ((mps = LIST_FIRST(&mm->mm_all_subs))) {
        tvhdebug(LS_MPEGTS, "%s - close PID %s subscription [%d/%p]",
                 mm->mm_nicename,
                 mp->mp_pid == MPEGTS_TABLES_PID ? "tables" : "fullmux",
                 mps->mps_type, mps->mps_owner);
        LIST_REMOVE(mps, mps_svcraw_link);
        free(mps);
      }
    } else {
      while ((mps = RB_FIRST(&mp->mp_subs))) {
        tvhdebug(LS_MPEGTS, "%s - close PID %04X (%d) [%d/%p]",
                 mm->mm_nicename,
                 mp->mp_pid, mp->mp_pid, mps->mps_type, mps->mps_owner);
        RB_REMOVE(&mp->mp_subs, mps, mps_link);
        if (mps->mps_type & (MPS_SERVICE|MPS_ALL))
          LIST_REMOVE(mps, mps_svcraw_link);
        if (mps->mps_type & MPS_RAW)
          LIST_REMOVE(mps, mps_raw_link);
        free(mps);
      }
    }
    RB_REMOVE(&mm->mm_pids, mp, mp_link);
    free(mp);
  }
  tvh_mutex_unlock(&mi->mi_output_lock);

  /* Scanning */
  mpegts_network_scan_mux_cancel(mm, 1);

  /* the names its SDT gave while it ran (dvb_sdt_mux) */
  LIST_FOREACH(ms, &mm->mm_services, s_dvb_mux_link)
    if (ms->s_dvb_name_unsaved) {
      ms->s_dvb_name_unsaved = 0;
      idnode_changed(&ms->s_id);
    }

  /* Events */
  mpegts_fire_event1(mm, ml_mux_stop, reason);

  free(mm->mm_fastscan_muxes);
  mm->mm_fastscan_muxes = NULL;
}

static void
mpegts_mux_update_pids_cb ( void *aux )
{
  mpegts_mux_t *mm = aux;
  mpegts_input_t *mi;

  if (mm && mm->mm_active) {
    mi = mm->mm_active->mmi_input;
    if (mi) {
      tvh_mutex_lock(&mi->mi_output_lock);
      mm->mm_update_pids_flag = 0;
      mi->mi_update_pids(mi, mm);
      tvh_mutex_unlock(&mi->mi_output_lock);
    }
  }
}

void
mpegts_mux_update_pids ( mpegts_mux_t *mm )
{
  if (mm && mm->mm_active)
    mtimer_arm_rel(&mm->mm_update_pids_timer, mpegts_mux_update_pids_cb, mm, 0);
}

void
mpegts_mux_open_table ( mpegts_mux_t *mm, mpegts_table_t *mt, int subscribe )
{
  mpegts_input_t *mi;

  lock_assert(&mm->mm_tables_lock);

  if (mt->mt_destroyed)
    return;
  if (!mm->mm_active || !mm->mm_active->mmi_input) {
    mt->mt_subscribed = 0;
    LIST_INSERT_HEAD(&mm->mm_tables, mt, mt_link);
    mm->mm_num_tables++;
    return;
  }
  if (mt->mt_flags & MT_DEFER) {
    if (mt->mt_defer_cmd == MT_DEFER_OPEN_PID)
      return;
    mpegts_table_grab(mt); /* thread will release the table */
    LIST_INSERT_HEAD(&mm->mm_tables, mt, mt_link);
    mm->mm_num_tables++;
    mt->mt_defer_cmd = MT_DEFER_OPEN_PID;
    TAILQ_INSERT_TAIL(&mm->mm_defer_tables, mt, mt_defer_link);
    return;
  }
  mi = mm->mm_active->mmi_input;
  LIST_INSERT_HEAD(&mm->mm_tables, mt, mt_link);
  mm->mm_num_tables++;
  if (subscribe && !mt->mt_subscribed) {
    mpegts_table_grab(mt);
    mt->mt_subscribed = 1;
    tvh_mutex_unlock(&mm->mm_tables_lock);
    tvh_mutex_lock(&mi->mi_output_lock);
    mpegts_input_open_pid(mi, mm, mt->mt_pid, mpegts_table_type(mt), mt->mt_weight, mt, 0);
    tvh_mutex_unlock(&mi->mi_output_lock);
    tvh_mutex_lock(&mm->mm_tables_lock);
    mpegts_table_release(mt);
  }
}

/* a scan has become active on a mux that was tuned already (for the EPG,
 * kept): its tables that are subscribed while a scan runs (the PMTs of the
 * PAT) were made unsubscribed - they are now */
void
mpegts_mux_subscribe_scan_tables ( mpegts_mux_t *mm )
{
  mpegts_input_t *mi;
  mpegts_table_t *mt;

  if (!mm->mm_active || (mi = mm->mm_active->mmi_input) == NULL)
    return;
  tvh_mutex_lock(&mm->mm_tables_lock);
again:
  LIST_FOREACH(mt, &mm->mm_tables, mt_link) {
    if (!mt->mt_scansubs || mt->mt_subscribed || mt->mt_destroyed || mt->mt_pid < 0 ||
        (mt->mt_flags & MT_DEFER))
      continue;
    mpegts_table_grab(mt);
    mt->mt_subscribed = 1;
    tvh_mutex_unlock(&mm->mm_tables_lock);
    tvh_mutex_lock(&mi->mi_output_lock);
    mpegts_input_open_pid(mi, mm, mt->mt_pid, mpegts_table_type(mt), mt->mt_weight, mt, 0);
    tvh_mutex_unlock(&mi->mi_output_lock);
    tvh_mutex_lock(&mm->mm_tables_lock);
    mpegts_table_release(mt);
    /* (the list may have changed meanwhile) */
    goto again;
  }
  tvh_mutex_unlock(&mm->mm_tables_lock);
}

void
mpegts_mux_unsubscribe_table ( mpegts_mux_t *mm, mpegts_table_t *mt )
{
  mpegts_input_t *mi;

  lock_assert(&mm->mm_tables_lock);

  mi = mm->mm_active->mmi_input;
  if (mt->mt_subscribed) {
    mpegts_table_grab(mt);
    mt->mt_subscribed = 0;
    tvh_mutex_unlock(&mm->mm_tables_lock);
    tvh_mutex_lock(&mi->mi_output_lock);
    mpegts_input_close_pid(mi, mm, mt->mt_pid, mpegts_table_type(mt), mt);
    tvh_mutex_unlock(&mi->mi_output_lock);
    tvh_mutex_lock(&mm->mm_tables_lock);
    mpegts_table_release(mt);
  }
  if ((mt->mt_flags & MT_DEFER) && mt->mt_defer_cmd == MT_DEFER_OPEN_PID) {
    TAILQ_REMOVE(&mm->mm_defer_tables, mt, mt_defer_link);
    mt->mt_defer_cmd = 0;
    mpegts_table_release(mt);
  }
}

void
mpegts_mux_close_table ( mpegts_mux_t *mm, mpegts_table_t *mt )
{
  lock_assert(&mm->mm_tables_lock);

  if (!mm->mm_active || !mm->mm_active->mmi_input) {
    if (mt->mt_defer_cmd) {
      TAILQ_REMOVE(&mm->mm_defer_tables, mt, mt_defer_link);
      mt->mt_defer_cmd = 0;
      if (mpegts_table_release(mt))
        return;
    }
    mt->mt_subscribed = 0;
    LIST_REMOVE(mt, mt_link);
    mm->mm_num_tables--;
    return;
  }
  if (mt->mt_flags & MT_DEFER) {
    if (mt->mt_defer_cmd == MT_DEFER_CLOSE_PID)
      return;
    LIST_REMOVE(mt, mt_link);
    mm->mm_num_tables--;
    if (mt->mt_defer_cmd == MT_DEFER_OPEN_PID) {
      TAILQ_REMOVE(&mm->mm_defer_tables, mt, mt_defer_link);
      mt->mt_defer_cmd = 0;
      mpegts_table_release(mt);
      return;
    }
    mpegts_table_grab(mt); /* thread will free the table */
    mt->mt_defer_cmd = MT_DEFER_CLOSE_PID;
    TAILQ_INSERT_TAIL(&mm->mm_defer_tables, mt, mt_defer_link);
    return;
  }
  LIST_REMOVE(mt, mt_link);
  mm->mm_num_tables--;
  mm->mm_unsubscribe_table(mm, mt);
}

/* **************************************************************************
 * Scanning
 * *************************************************************************/

/* May the stream that was received last be another one than the stream that the
 * services of the mux come from? That is the case if it reports other IDs than
 * those the services were found under. As long as no scan has confirmed these
 * IDs, it is also the case if the stream lists other services. */
int
mpegts_mux_other_stream ( const mpegts_mux_t *mm )
{
  if (!mm->mm_svc_sure && mm->mm_svc_other)
    return 1;
  return mm->mm_svc_tsid != MPEGTS_TSID_NONE &&
         (mm->mm_tsid != mm->mm_svc_tsid || mm->mm_sdt_onid != mm->mm_svc_onid);
}

/* A service that is mapped to a channel is left alone while this may not be the
 * stream of the mux. */
static int
mpegts_mux_scan_keeps ( const mpegts_mux_t *mm, const mpegts_service_t *s )
{
  return !LIST_EMPTY(&s->s_channels) && mpegts_mux_other_stream(mm);
}

#if ENABLE_MPEGTS_DVB
/* Is the service missing from the tables of the stream, and does the option of
 * the network require something to be done about it? */
static int
mpegts_mux_scan_gone ( const mpegts_mux_t *mm, const mpegts_service_t *s )
{
  return !s->s_dvb_own_listed && s->s_auto != SERVICE_AUTO_OFF &&
         (s->s_enabled || mm->mm_network->mn_unlisted != MN_UNLISTED_DISABLE);
}

/*
 * Can the services of the mux be updated from the tables that this tune has
 * read? Not if the stream reports another TSID or ONID than the one that the
 * services were found under. It may be another transponder then, because a
 * switch did not turn, a neighbouring satellite is received or the dish points
 * elsewhere, and this can go on for days.
 *
 * The new IDs are accepted if the stream lists most of the known services and
 * all of those that are mapped to a channel. Otherwise nothing is done until
 * the stream has been reporting other IDs for a week without the known ones
 * coming back in between. After that, the services are updated from the tables,
 * but one that is mapped to a channel is not touched before the IDs have been
 * confirmed. It is up to the user to delete it if it is really gone. (The other
 * services come back by themselves when their stream is received again.)
 *
 * IDs that no scan has confirmed, as in a configuration from before they were
 * stored, are not trusted either, because the last tune may have received
 * another stream.
 */
#define MM_SVC_OTHER_TIME (7*24*3600)

static int
mpegts_mux_scan_own_stream ( mpegts_mux_t *mm )
{
  const int whole = (mm->mm_own_tables & (MM_OWN_PAT | MM_OWN_SDT)) == (MM_OWN_PAT | MM_OWN_SDT);
  const int other = mpegts_mux_other_stream(mm);
  mpegts_service_t *s;
  int known = 0, listed = 0, others = 0, others_listed = 0, mapped = 0;
  char under[64] = "";

  /* The IDs changed during this tune, so the tables may come from both streams. */
  if (mm->mm_own_tables & MM_OWN_CHANGED) {
    tvhinfo(LS_MPEGTS, "%s - its transport stream reports another TSID or ONID than before, "
            "so services that it does not list are left unchanged this time", mm->mm_nicename);
    if (other && mm->mm_svc_other == 0) {
      mm->mm_svc_other = gclk();
      idnode_changed(&mm->mm_id);
    }
    return 0;
  }
  /* This is the known stream, or there is nothing that could confirm the IDs. */
  if (!other && (mm->mm_svc_sure || !whole))
    return 1;

  LIST_FOREACH(s, &mm->mm_services, s_dvb_mux_link) {
    if (s->s_dvb_listed > MS_LISTED_NONE) {
      known++;
      listed += s->s_dvb_own_listed != 0;
    } else if (s->s_dvb_listed == MS_LISTED_UNKNOWN && s->s_enabled) {
      others++;
      others_listed += s->s_dvb_own_listed != 0;
    }
    if (!LIST_EMPTY(&s->s_channels) && mpegts_mux_scan_gone(mm, s))
      mapped++;
  }
  /* The known services are those that were listed when a scan last updated
   * them, or all of them if that never happened. */
  if (known == 0) {
    known = others;
    listed = others_listed;
  }

  if (!whole || mapped || (known && listed * 2 <= known)) {
    if (mm->mm_svc_other == 0) {
      mm->mm_svc_other = gclk();
      idnode_changed(&mm->mm_id);
    }
    if (other)
      snprintf(under, sizeof(under), " found under TSID %04X ONID %04X", mm->mm_svc_tsid, mm->mm_svc_onid);
    if (mm->mm_svc_other + MM_SVC_OTHER_TIME > gclk()) {
      tvhinfo(LS_MPEGTS, "%s - this may be another transponder: it reports TSID %04X ONID %04X "
              "and lists %d of %d services%s, the others are left unchanged", mm->mm_nicename,
              mm->mm_tsid, mm->mm_sdt_onid, listed, known, under);
      return 0;
    }
    if (mapped)
      tvhinfo(LS_MPEGTS, "%s - this may have been another transponder for a week: it reports TSID "
              "%04X ONID %04X and does not list %d services%s that are mapped to a channel. They are "
              "left unchanged, please delete them by hand if they are gone", mm->mm_nicename,
              mm->mm_tsid, mm->mm_sdt_onid, mapped, under);
    if (!whole || mapped)
      return 1;
  }

  mm->mm_svc_tsid = mm->mm_tsid;
  mm->mm_svc_onid = mm->mm_sdt_onid;
  mm->mm_svc_sure = 1;
  mm->mm_svc_other = 0;
  idnode_changed(&mm->mm_id);
  return 1;
}
#endif

/*
 * The services the transport stream of the mux lists no more. A tune that
 * read the PAT and the SDT of the stream itself whole knows what the stream
 * has: a service neither of them lists is gone - or was never there. By the
 * option of its network it is deleted, or disabled as missing (and enabled
 * again when the stream lists it again). A service in the SDT only stays: a
 * channel that is on air at times is in the PAT only then.
 *
 * Nothing is done if this may not be the stream of the mux
 * (mpegts_mux_scan_own_stream). Services with automatic checking disabled are
 * left alone, just like in the check of the time when they were last seen.
 *
 * And the other way round: a service the PAT or the SDT of this tune lists
 * is not missing. One that was disabled as missing is enabled again, and it
 * counts as seen for the rule by the time. The SDT and a PMT with audio or
 * video did that already - a data service that only the PAT lists had
 * nothing that did, and was disabled as "missing in PAT/SDT" at its first
 * scan.
 *
 * Returns 1 if the check of the time last seen has to be skipped for this scan,
 * because the tables were sufficient or because they cannot be trusted.
 */
static int
mpegts_mux_scan_unlisted ( mpegts_mux_t *mm )
{
  mpegts_service_t *s;
#if ENABLE_MPEGTS_DVB
  const int whole = MM_OWN_PAT | MM_OWN_SDT;
  mpegts_network_t *mn = mm->mm_network;
  const int dvb = idnode_is_instance(&mn->mn_id, &dvb_network_class);
  mpegts_service_t *snext;

  if (dvb && !mpegts_mux_scan_own_stream(mm))
    return 1;
#else
  const int dvb = 0;
#endif

  if (dvb || !(mm->mm_own_tables & MM_OWN_CHANGED))
    LIST_FOREACH(s, &mm->mm_services, s_dvb_mux_link)
      if (s->s_dvb_own_listed)
        mpegts_service_autoenable(s, "PAT/SDT");

#if ENABLE_MPEGTS_DVB
  if (!dvb || (mm->mm_own_tables & whole) != whole)
    return 0;
  for (s = LIST_FIRST(&mm->mm_services); s; s = snext) {
    const int listed = MS_LISTED_NONE + (s->s_dvb_own_listed & (MM_OWN_PAT | MM_OWN_SDT));
    snext = LIST_NEXT(s, s_dvb_mux_link);
    /* (where it stood is kept with the service: the interface tells one
     * that is in the SDT only from one that was never looked into) */
    if (s->s_dvb_listed != listed) {
      s->s_dvb_listed = listed;
      idnode_changed(&s->s_id);
    }
    if (!mpegts_mux_scan_gone(mm, s) || mpegts_mux_scan_keeps(mm, s))
      continue;
    if (mn->mn_unlisted == MN_UNLISTED_DISABLE) {
      tvhinfo(LS_MPEGTS, "disabling service %s [sid %04X/%d] (missing in PAT/SDT)",
              s->s_nicename ?: "<unknown>", service_id16(s), service_id16(s));
      service_set_enabled((service_t *)s, 0, SERVICE_AUTO_PAT_MISSING);
    } else {
      tvhinfo(LS_MPEGTS, "deleting service %s [sid %04X/%d] (neither the PAT nor the SDT of its transport stream lists it)",
              s->s_nicename ?: "<unknown>", service_id16(s), service_id16(s));
      service_destroy((service_t *)s, 1);
    }
  }
  return 1;
#else
  return 0;
#endif
}

static void
mpegts_mux_scan_service_check ( mpegts_mux_t *mm )
{
  mpegts_service_t *s, *snext;
  time_t last_seen;

  if (mpegts_mux_scan_unlisted(mm))
    return;

  /*
   * Disable "not seen" services. It's quite easy algorithm which
   * compares the time for the most recent services with others.
   * If there is a big gap (24 hours) the service will be removed.
   *
   * Note that this code is run only when the PAT table scan is
   * fully completed (all live services are known at this point).
   */
  last_seen = 0;
  LIST_FOREACH(s, &mm->mm_services, s_dvb_mux_link)
    if (last_seen < s->s_dvb_check_seen)
      last_seen = s->s_dvb_check_seen;
  for (s = LIST_FIRST(&mm->mm_services); s; s = snext) {
    snext = LIST_NEXT(s, s_dvb_mux_link);
    if (s->s_enabled && s->s_auto != SERVICE_AUTO_OFF &&
        s->s_dvb_check_seen + 24 * 3600 < last_seen &&
        !mpegts_mux_scan_keeps(mm, s)) {
      tvhinfo(LS_MPEGTS, "disabling service %s [sid %04X/%d] (missing in PAT/SDT)",
              s->s_nicename ?: "<unknown>",
              service_id16(s), service_id16(s));
      service_set_enabled((service_t *)s, 0, SERVICE_AUTO_PAT_MISSING);
    }
  }
}

void
mpegts_mux_scan_done ( mpegts_mux_t *mm, const char *buf, int res )
{
  mpegts_table_t *mt;
  int total = 0, incomplete = 0;

  assert(mm->mm_scan_state == MM_SCAN_STATE_ACTIVE);

  /* Log */
  tvh_mutex_lock(&mm->mm_tables_lock);
  mpegts_table_consistency_check(mm);
  LIST_FOREACH(mt, &mm->mm_tables, mt_link) {
    if (mt->mt_flags & MT_QUICKREQ) {
      const char *s = "not found";
      if (mt->mt_complete) {
        s = "complete";
        total++;
      } else if (mt->mt_count) {
        s = "incomplete";
        total++;
        incomplete++;
      }
      tvhdebug(LS_MPEGTS, "%s - %04X (%d) %s %s", buf, mt->mt_pid, mt->mt_pid, mt->mt_name, s);
    }
  }
  tvh_mutex_unlock(&mm->mm_tables_lock);

  /* override if all tables were found */
  if (res < 0 && incomplete <= 0 && total > 2)
    res = 1;

  if (res < 0) {
    /* is threshold 3 missing tables enough? */
    if (incomplete > 0 && total > incomplete && incomplete <= 3) {
      tvhinfo(LS_MPEGTS, "%s - scan complete (partial - %d/%d tables)", buf, incomplete, total);
      mpegts_network_scan_mux_partial(mm);
      /* (the PAT and the SDT of the stream itself may be whole all the same) */
      mpegts_mux_scan_unlisted(mm);
    } else {
      tvhwarn(LS_MPEGTS, "%s - scan timed out (%d/%d tables)", buf, incomplete, total);
      mpegts_network_scan_mux_fail(mm);
    }
  } else if (res) {
    tvhinfo(LS_MPEGTS, "%s scan complete", buf);
    mpegts_network_scan_mux_done(mm);
    mpegts_mux_scan_service_check(mm);
  } else {
    tvhinfo(LS_MPEGTS, "%s - scan no data, failed", buf);
    mpegts_network_scan_mux_fail(mm);
  }
}

/*
 * The first lock of the input a scan runs on: the time it was given for a
 * search of the carrier (a narrow carrier gets much more) is not needed
 * any more - from now on the tables get what the input gives a scan with a
 * lock. Only shortened: a scan whose first look is nearer stays as it is.
 */
void
mpegts_mux_scan_locked ( mpegts_mux_t *mm )
{
  mpegts_input_t *mi = mm->mm_active ? mm->mm_active->mmi_input : NULL;
  int64_t left, want;
  int g;

  if (mm->mm_scan_init || !mtimer_armed(&mm->mm_scan_timeout) ||
      mi == NULL || mi->mi_get_grace_locked == NULL)
    return;
  g = mi->mi_get_grace_locked(mi, mm);
  if (g < 5)
    g = 5;
  left = mm->mm_scan_timeout.mti_expire - mclk();
  want = sec2mono(g);
  if (left <= want)
    return;
  tvhdebug(LS_MPEGTS, "%s - locked: the tables get %d s from now (not %"PRId64" s more)",
           mm->mm_nicename, g, mono2sec(left));
  mtimer_arm_rel(&mm->mm_scan_timeout, mpegts_mux_scan_timeout, mm, want);
}

/* the scan looks at its tables now, as when its time is up: whether it
 * has any - none, and it fails - or waits for more */
void
mpegts_mux_scan_check_now ( mpegts_mux_t *mm )
{
  if (mtimer_armed(&mm->mm_scan_timeout))
    mtimer_arm_rel(&mm->mm_scan_timeout, mpegts_mux_scan_timeout, mm, 0);
}

static void
mpegts_mux_scan_timeout ( void *aux )
{
  int c, q, w;
  mpegts_mux_t *mm = aux;
  mpegts_table_t *mt;

#if ENABLE_DECAP
  /* a sub-mux whose parent mux does not deliver: the scan waits for a tuner
   * as any scan does - it gives up when the mux was tuned and nothing came */
  switch (mpegts_submux_scan_wait(mm)) {
  case 1:
    mtimer_arm_rel(&mm->mm_scan_timeout, mpegts_mux_scan_timeout, mm, sec2mono(5));
    return;
  case 2:
    tvhinfo(LS_MPEGTS, "%s - scan waits: its parent mux has no tuner", mm->mm_nicename);
    mpegts_probe_stop(mm);
    mpegts_network_scan_mux_cancel(mm, 1);
    return;
  case 3:
    mtimer_arm_rel(&mm->mm_scan_timeout, mpegts_mux_scan_timeout, mm, sec2mono(1));
    return;
  default:
    break;
  }
#endif

  /* Timeout */
  if (mm->mm_scan_init) {
    mpegts_mux_scan_done(mm, mm->mm_nicename, -1);
    return;
  }
  mm->mm_scan_init = 1;
  
  /* Check tables */
again:
  tvh_mutex_lock(&mm->mm_tables_lock);
  mpegts_table_consistency_check(mm);
  c = q = w = 0;
  LIST_FOREACH(mt, &mm->mm_tables, mt_link) {
    if (!(mt->mt_flags & MT_QUICKREQ) && !mt->mt_working) continue;
    if (!mt->mt_count) {
      mpegts_table_grab(mt);
      tvh_mutex_unlock(&mm->mm_tables_lock);
      mpegts_table_destroy(mt);
      mpegts_table_release(mt);
      goto again;
    } else if (!mt->mt_complete || mt->mt_working) {
      q++;
      if (mt->mt_working)
        w++;
    } else {
      c++;
    }
  }
  tvh_mutex_unlock(&mm->mm_tables_lock);
      
  /* No DATA - give up now */
  if (!c) {
    mpegts_mux_scan_done(mm, mm->mm_nicename, 0);

  /* Pending tables (another 20s or 30s - bit arbitrary) */
  } else if (q) {
    tvhtrace(LS_MPEGTS, "%s - scan needs more time", mm->mm_nicename);
    mtimer_arm_rel(&mm->mm_scan_timeout, mpegts_mux_scan_timeout, mm, sec2mono(w ? 30 : 20));
    return;

  /* Complete */
  } else {
    mpegts_mux_scan_done(mm, mm->mm_nicename, 1);
  }
}

/* **************************************************************************
 * Creation / Config
 * *************************************************************************/

mpegts_mux_t *
mpegts_mux_create0
  ( mpegts_mux_t *mm, const idclass_t *class, const char *uuid,
    mpegts_network_t *mn, uint32_t onid, uint32_t tsid, htsmsg_t *conf )
{
  if (idnode_insert(&mm->mm_id, uuid, class, 0)) {
    if (uuid)
      tvherror(LS_MPEGTS, "invalid mux uuid '%s'", uuid);
    free(mm);
    return NULL;
  }

  mm->mm_refcount            = 1;

  /* Enabled by default */
  mm->mm_enabled             = MM_ENABLE;
  mm->mm_epg                 = MM_EPG_ENABLE;

  /* Identification */
  mm->mm_onid                = onid;
  mm->mm_tsid                = tsid;
  mm->mm_sdt_onid            = MPEGTS_ONID_NONE;
  mm->mm_svc_tsid            = MPEGTS_TSID_NONE;
  mm->mm_svc_onid            = MPEGTS_ONID_NONE;
  mm->mm_sdt_cand_tsid       = MPEGTS_TSID_NONE;
  mm->mm_sdt_alias_tsid      = MPEGTS_TSID_NONE;

  /* Add to network */
  LIST_INSERT_HEAD(&mn->mn_muxes, mm, mm_network_link);
  mm->mm_network             = mn;

  /* Debug/Config */
  mm->mm_delete              = mpegts_mux_delete;
  mm->mm_free                = mpegts_mux_free;
  mm->mm_display_name        = mpegts_mux_display_name;
  mm->mm_config_save         = mpegts_mux_config_save;
  mm->mm_is_enabled          = mpegts_mux_is_enabled;
  mm->mm_is_epg              = mpegts_mux_is_epg;

  /* Start/stop */
  mm->mm_stop                = mpegts_mux_stop;
  mm->mm_create_instances    = mpegts_mux_create_instances;

  /* Table processing */
  mm->mm_open_table          = mpegts_mux_open_table;
  mm->mm_unsubscribe_table   = mpegts_mux_unsubscribe_table;
  mm->mm_close_table         = mpegts_mux_close_table;
  tvh_mutex_init(&mm->mm_tables_lock, NULL);
  TAILQ_INIT(&mm->mm_table_queue);
  TAILQ_INIT(&mm->mm_defer_tables);
  LIST_INIT(&mm->mm_descrambler_caids);
  TAILQ_INIT(&mm->mm_descrambler_tables);
  TAILQ_INIT(&mm->mm_descrambler_emms);
  tvh_mutex_init(&mm->mm_descrambler_lock, NULL);

  mm->mm_last_pid            = -1;
  mm->mm_created             = gclk();

  /* Configuration */
  if (conf) {
    htsmsg_t *c;
    mm->mm_in_load = 1;
    idnode_load(&mm->mm_id, conf);
    mm->mm_in_load = 0;
    mm->mm_svc_sure = mm->mm_svc_tsid != MPEGTS_TSID_NONE;
#if ENABLE_MPEGTS_DVB
    /* Not confirmed by a scan: use the IDs that its own tables had last time. */
    if (!mm->mm_svc_sure && mm->mm_sdt_onid != MPEGTS_ONID_NONE &&
        idnode_is_instance(&mn->mn_id, &dvb_network_class)) {
      mm->mm_svc_tsid = mm->mm_tsid;
      mm->mm_svc_onid = mm->mm_sdt_onid;
    }
#endif
    /* (only what a tuner receives itself comes through a way: older ones
     * hold a copy of those of the transponder) */
    if (mpegts_mux_is_submux(mm) && mpegts_submux_isi(mm) < 0)
      memset(mm->mm_path, 0, sizeof(mm->mm_path));
    if (mm->mm_sub_key_left)    /* (whatever order the fields load in) */
      mm->mm_enabled = MM_DISABLE;
    /* what the stages found in it at the last probe (saved by
     * mpegts_mux_save for every kind of mux) */
    if ((c = htsmsg_get_list(conf, "probe_finds")) != NULL && mm->mm_enabled != MM_IGNORE)
      mm->mm_probe_finds = htsmsg_copy(c);
  }

  return mm;
}

mpegts_mux_t *
mpegts_mux_post_create ( mpegts_mux_t *mm )
{
  mpegts_network_t *mn;

  if (mm == NULL)
    return NULL;

  mn = mm->mm_network;
  if (mm->mm_enabled == MM_IGNORE)
    mm->mm_scan_result = MM_SCAN_IGNORE;

  mpegts_mux_update_nice_name(mm);
  tvhtrace(LS_MPEGTS, "%s - created", mm->mm_nicename);

  /* saved again without the key its chain held */
  if (mm->mm_sub_key_left) {
    mm->mm_sub_key_left = 0;
    idnode_changed(&mm->mm_id);
  }

  /* Initial scan */
  if (mm->mm_scan_result == MM_SCAN_NONE || !mn->mn_skipinitscan)
    mpegts_network_scan_queue_add(mm, SUBSCRIPTION_PRIO_SCAN_INIT,
                                  SUBSCRIPTION_INITSCAN, 10);
  else if (mm->mm_network->mn_idlescan)
    mpegts_network_scan_queue_add(mm, SUBSCRIPTION_PRIO_SCAN_IDLE,
                                  SUBSCRIPTION_IDLESCAN, 10);

  return mm;
}

void
mpegts_mux_save ( mpegts_mux_t *mm, htsmsg_t *c, int refs )
{
  mpegts_service_t *ms;
  mpegts_mux_instance_t *mmi;
  htsmsg_t *root = !refs ? htsmsg_create_map() : c;
  htsmsg_t *services = !refs ? htsmsg_create_map() : htsmsg_create_list();
  htsmsg_t *e;
  char ubuf[UUID_HEX_SIZE];

  idnode_save(&mm->mm_id, root);
  if (!mm->mm_svc_sure) {
    htsmsg_delete_field(root, "services_tsid");
    htsmsg_delete_field(root, "services_onid");
  }
  LIST_FOREACH(mmi, &mm->mm_instances, mmi_mux_link) {
    mmi->mmi_tune_failed = 0;
  }
  LIST_FOREACH(ms, &mm->mm_services, s_dvb_mux_link) {
    if (refs) {
      htsmsg_add_uuid(services, NULL, &ms->s_id.in_uuid);
    } else {
      e = htsmsg_create_map();
      service_save((service_t *)ms, e);
      htsmsg_add_msg(services, idnode_uuid_as_str(&ms->s_id, ubuf), e);
    }
  }
  htsmsg_add_msg(root, "services", services);
  /* what the stages found in it at the last probe: its content */
  if (mm->mm_probe_finds)
    htsmsg_add_msg(root, "probe_finds", htsmsg_copy(mm->mm_probe_finds));
  if (!refs)
    htsmsg_add_msg(c, "config", root);
}

int
mpegts_mux_set_network_name ( mpegts_mux_t *mm, const char *name )
{
  if (strcmp(mm->mm_provider_network_name ?: "", name ?: "")) {
    tvh_str_update(&mm->mm_provider_network_name, name ?: "");
    return 1;
  }
  return 0;
}

int
mpegts_mux_set_onid ( mpegts_mux_t *mm, uint32_t onid )
{
  if (onid == mm->mm_onid)
    return 0;
  mm->mm_onid = onid;
  tvhtrace(LS_MPEGTS, "%s - set onid %04X (%d)", mm->mm_nicename, onid, onid);
  idnode_changed(&mm->mm_id);
  return 1;
}

int
mpegts_mux_set_tsid ( mpegts_mux_t *mm, uint32_t tsid, int force )
{
  if (tsid == mm->mm_tsid)
    return 0;
  if (!force && mm->mm_tsid != MPEGTS_TSID_NONE)
    return 0;
  mm->mm_tsid = tsid;
  tvhtrace(LS_MPEGTS, "%s - set tsid %04X (%d)", mm->mm_nicename, tsid, tsid);
  idnode_changed(&mm->mm_id);
  mpegts_network_scan_mux_reactivate(mm);
  return 1;
}

int 
mpegts_mux_set_crid_authority ( mpegts_mux_t *mm, const char *defauth )
{
  if (defauth && !strcmp(defauth, mm->mm_crid_authority ?: ""))
    return 0;
  tvh_str_update(&mm->mm_crid_authority, defauth);
  tvhtrace(LS_MPEGTS, "%s - set crid authority %s", mm->mm_nicename, defauth);
  idnode_changed(&mm->mm_id);
  return 1;
}

int
mpegts_mux_set_epg_module ( mpegts_mux_t *mm, const char *modid )
{
  switch (mm->mm_epg) {
  case MM_EPG_ENABLE:
  case MM_EPG_DETECTED:
    break;
  default:
    return 0;
  }
  if (modid && !strcmp(modid, mm->mm_epg_module_id ?: ""))
    return 0;
  mm->mm_epg = MM_EPG_DETECTED;
  tvh_str_update(&mm->mm_epg_module_id, modid);
  tvhtrace(LS_MPEGTS, "%s - set EPG module id %s", mm->mm_nicename, modid);
  idnode_changed(&mm->mm_id);
  return 1;
}

void
mpegts_mux_nice_name( mpegts_mux_t *mm, char *buf, size_t len )
{
  size_t len2;

  if (len == 0 || buf == NULL || mm == NULL) {
    if (buf && len > 0)
      *buf = '\0';
    return;
  }
  mpegts_mux_full_name(mm, buf, len);
  len2 = strlen(buf);
  buf += len2;
  len -= len2;
  if (len2 + 16 >= len)
    return;
  strcpy(buf, " in ");
  buf += 4;
  len -= 4;
  if (mm->mm_network && mm->mm_network->mn_display_name)
    mm->mm_network->mn_display_name(mm->mm_network, buf, len);
}

void
mpegts_mux_update_nice_name( mpegts_mux_t *mm )
{
  char buf[256];

  mpegts_mux_nice_name(mm, buf, sizeof(buf));
  /* a running mux is named anew too (a sub-mux after its parent): its input
   * thread logs the name under mi_output_lock - the name changes only when
   * it is another, under that lock */
  if (mm->mm_nicename && !strcmp(mm->mm_nicename, buf))
    return;
  if (mm->mm_active && mm->mm_active->mmi_input) {
    mpegts_input_t *mi = mm->mm_active->mmi_input;
    char *old = mm->mm_nicename;
    tvh_mutex_lock(&mi->mi_output_lock);
    mm->mm_nicename = strdup(buf);
    tvh_mutex_unlock(&mi->mi_output_lock);
    free(old);
    return;
  }
  free(mm->mm_nicename);
  mm->mm_nicename = tvh_strdup(buf);
}

/* the sub-muxes in a mux are named after it: when it is called anew, they
 * are too (and theirs) */
static void
mpegts_mux_update_names_below ( mpegts_mux_t *mm, int depth )
{
  mpegts_mux_t *sub;

  if (depth >= MPEGTS_MUX_NAME_DEPTH)
    return;
  MPEGTS_SUBMUX_FOREACH(sub, mm) {
    if (!mpegts_mux_is_submux(sub))
      continue;
    mpegts_mux_update_nice_name(sub);
    idnode_changed(&sub->mm_id);
    mpegts_mux_update_names_below(sub, depth + 1);
  }
}

void
mpegts_mux_update_names ( mpegts_mux_t *mm )
{
  mpegts_mux_update_nice_name(mm);
  mpegts_mux_update_names_below(mm, 0);
}

/* **************************************************************************
 * Subscriptions
 * *************************************************************************/

void
mpegts_mux_remove_subscriber
  ( mpegts_mux_t *mm, th_subscription_t *s, int reason )
{
  tvhtrace(LS_MPEGTS, "%s - remove subscriber (reason %i)", mm->mm_nicename, reason);
  mm->mm_stop(mm, 0, reason);
}

int
mpegts_mux_subscribe
  ( mpegts_mux_t *mm, mpegts_input_t *mi,
    const char *name, int weight, int flags )
{
  profile_chain_t prch;
  th_subscription_t *s;
  int err = 0;
  memset(&prch, 0, sizeof(prch));
  prch.prch_id = mm;
  s = subscription_create_from_mux(&prch, (tvh_input_t *)mi,
                                   weight, name,
                                   SUBSCRIPTION_NONE | flags,
                                   NULL, NULL, NULL, &err);
  return s ? 0 : (err ? err : SM_CODE_UNDEFINED_ERROR);
}

void
mpegts_mux_unsubscribe_by_name
  ( mpegts_mux_t *mm, const char *name )
{
  const service_t *t;
  th_subscription_t *s, *n;

  s = LIST_FIRST(&mm->mm_raw_subs);
  while (s) {
    n = LIST_NEXT(s, ths_mux_link);
    t = s->ths_service;
    if (t && t->s_type == STYPE_RAW && !strcmp(s->ths_title, name))
      subscription_unsubscribe(s, UNSUBSCRIBE_FINAL);
    s = n;
  }
}

th_subscription_t *
mpegts_mux_find_subscription_by_name
  ( mpegts_mux_t *mm, const char *name )
{
  const service_t *t;
  th_subscription_t *s;

  LIST_FOREACH(s, &mm->mm_raw_subs, ths_mux_link) {
    t = s->ths_service;
    if (t && t->s_type == STYPE_RAW && !strcmp(s->ths_title, name))
      return s;
  }
  return NULL;
}

static void
mpegts_mux_grace_extend0 ( mpegts_mux_t *mm, int secs, int depth )
{
  mpegts_service_t *s;
  th_subscription_t *ths;
  mpegts_mux_t *sub;
  int64_t left;

  LIST_FOREACH(s, &mm->mm_services, s_dvb_mux_link)
    service_grace_extend((service_t *)s, secs);
  LIST_FOREACH(ths, &mm->mm_raw_subs, ths_mux_link)
    if (ths->ths_raw_service)
      service_grace_extend(ths->ths_raw_service, secs);
  if (mtimer_armed(&mm->mm_scan_timeout)) {
    left = mm->mm_scan_timeout.mti_expire - mclk();
    mtimer_arm_rel(&mm->mm_scan_timeout, mpegts_mux_scan_timeout, mm,
                   (left > 0 ? left : 0) + sec2mono(secs));
  }
  /* the sub-muxes that run out of it wait for the same dish: their
   * services and scans took the grace time of the mux as it was when they
   * started (submux_input_get_grace), and theirs in turn */
  if (depth >= MPEGTS_MUX_NAME_DEPTH)
    return;
  MPEGTS_SUBMUX_FOREACH(sub, mm)
    if (sub->mm_active && sub->mm_active->mmi_submux)
      mpegts_mux_grace_extend0(sub, secs, depth + 1);
}

void
mpegts_mux_grace_extend ( mpegts_mux_t *mm, int secs )
{
  lock_assert(&global_lock);
  if (secs > 0)
    mpegts_mux_grace_extend0(mm, secs, 0);
}

void
mpegts_mux_grace_renew ( mpegts_mux_t *mm )
{
  mpegts_service_t *s;
  th_subscription_t *ths;

  lock_assert(&global_lock);
  LIST_FOREACH(s, &mm->mm_services, s_dvb_mux_link)
    service_grace_renew((service_t *)s);
  LIST_FOREACH(ths, &mm->mm_raw_subs, ths_mux_link)
    if (ths->ths_raw_service)
      service_grace_renew(ths->ths_raw_service);
}

/* a subscription on the mux that is not of one try (SUBSCRIPTION_ONESHOT) */
static int
mpegts_mux_has_lasting_subscription ( mpegts_mux_t *mm )
{
  mpegts_input_t *mi = mm->mm_active->mmi_input;
  service_t *t;
  th_subscription_t *s;
  int r = 0;

  tvh_mutex_lock(&mi->mi_output_lock);
  LIST_FOREACH(t, &mm->mm_transports, s_active_link)
    LIST_FOREACH(s, &t->s_subscriptions, ths_service_link)
      if ((s->ths_flags & SUBSCRIPTION_ONESHOT) == 0)
        r = 1;
  tvh_mutex_unlock(&mi->mi_output_lock);
  return r;
}

void
mpegts_mux_tune_failed ( mpegts_mux_t *mm )
{
  lock_assert(&global_lock);
  if (mm->mm_scan_state == MM_SCAN_STATE_ACTIVE) {
    tvhinfo(LS_MPEGTS, "%s - tuning failed after the start: its scan ends", mm->mm_nicename);
    mpegts_mux_scan_done(mm, mm->mm_nicename, 0);
  }
  /* (the scan was the last subscription: the mux stopped) */
  if (mm->mm_active == NULL || mm->mm_active->mmi_input == NULL)
    return;
  /* (its subscriptions leave one after the other. Those that still hold it
   * must not get the first ones back, mpegts_mux_instance_start) */
  mm->mm_active->mmi_dead = 1;
  /* a subscription that takes another tuner (TSS_TUNING) and marks this
   * instance failed: the mux stops when it left, and there is no reason
   * to delay that */
  if (mpegts_mux_has_lasting_subscription(mm)) {
    subscription_delayed_reschedule(0);
    return;
  }
  /* only work of one try: the mux stops, with the tuning failed (an EPG
   * grab takes it as a failed start, not as stolen - that grabs again at
   * once) */
  tvhinfo(LS_MPEGTS, "%s - tuning failed after the start: the mux stops", mm->mm_nicename);
  mpegts_mux_stop(mm, 1, SM_CODE_TUNING_FAILED);
}

void
mpegts_mux_tuning_error ( const char *mux_uuid, mpegts_mux_instance_t *mmi_match )
{
  mpegts_mux_t *mm;
  mpegts_mux_instance_t *mmi;

  if (!tvh_mutex_timedlock(&global_lock, 2000000)) {
    mm = mpegts_mux_find(mux_uuid);
    if (mm) {
      if ((mmi = mm->mm_active) != NULL && mmi == mmi_match)
        if (mmi->mmi_input)
          mmi->mmi_input->mi_error(mmi->mmi_input, mm, TSS_TUNING);
    }
    tvh_mutex_unlock(&global_lock);
  }
}

/* **************************************************************************
 * Search
 * *************************************************************************/

mpegts_service_t *
mpegts_mux_find_service ( mpegts_mux_t *mm, uint16_t sid )
{
  mpegts_service_t *ms;
  LIST_FOREACH(ms, &mm->mm_services, s_dvb_mux_link)
    if (service_id16(ms) == sid && ms->s_enabled)
      break;
  return ms;
}

static int mp_cmp ( mpegts_pid_t *a, mpegts_pid_t *b )
{
  return a->mp_pid - b->mp_pid;
}

mpegts_pid_t *
mpegts_mux_find_pid_ ( mpegts_mux_t *mm, int pid, int create )
{
  mpegts_pid_t skel, *mp;

  if (pid < 0 || pid > MPEGTS_TABLES_PID) return NULL;

  skel.mp_pid = pid;
  mp = RB_FIND(&mm->mm_pids, &skel, mp_link, mp_cmp);
  if (mp == NULL) {
    if (create) {
      mp = tvh_calloc(1, sizeof(*mp));
      mp->mp_pid = pid;
      if (!RB_INSERT_SORTED(&mm->mm_pids, mp, mp_link, mp_cmp)) {
        mp->mp_cc = -1;
      } else {
        free(mp);
        mp = NULL;
      }
    }
  }
  if (mp) {
    mm->mm_last_pid = pid;
    mm->mm_last_mp = mp;
  }
  return mp;
}

/* **************************************************************************
 * Misc
 * *************************************************************************/

int
mpegts_mux_compare ( mpegts_mux_t *a, mpegts_mux_t *b )
{
  int r = uuid_cmp(&a->mm_network->mn_id.in_uuid,
                   &b->mm_network->mn_id.in_uuid);
  if (r)
    return r;
#if ENABLE_MPEGTS_DVB
  if (idnode_is_instance(&a->mm_id, &dvb_mux_dvbs_class) &&
      idnode_is_instance(&b->mm_id, &dvb_mux_dvbs_class)) {
    dvb_mux_conf_t *mc1 = &((dvb_mux_t *)a)->lm_tuning;
    dvb_mux_conf_t *mc2 = &((dvb_mux_t *)b)->lm_tuning;
    assert(mc1->dmc_fe_type == DVB_TYPE_S);
    assert(mc2->dmc_fe_type == DVB_TYPE_S);
    r = (int)mc1->u.dmc_fe_qpsk.polarisation -
        (int)mc2->u.dmc_fe_qpsk.polarisation;
    if (r == 0)
      r = mc1->dmc_fe_freq - mc2->dmc_fe_freq;
  }
#endif
  return r ?: uuid_cmp(&a->mm_id.in_uuid, &b->mm_id.in_uuid);
}

/******************************************************************************
 * Editor Configuration
 *
 * vim:sts=2:ts=2:sw=2:et
 *****************************************************************************/
