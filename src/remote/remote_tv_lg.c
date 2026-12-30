/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 *  Remote control - a TV by LG
 *
 *  The TV tells what it does and takes keys, so it can be used without TVF, too.
 */
#include "remote_worker.h"

/* The TV has taken the key. Is it the one that gave it out? */
static void
lg_check_cert ( remote_worker_t *w )
{
  const char *cert = w->ssap.main.cert;

  if (!strcmp(cert, w->conf.cert) || w->cert_told)
    return;
  if (!w->conf.cert[0]) {
    tvh_str_set(&w->conf.cert, cert);
    w->tv->learned(w->tv->uuid, &w->conf);
    return;
  }
  w->cert_told = 1;
  tvhwarn(LS_REMOTE, "%s: %s", w->conf.name, cert[0] ?
          "the certificate of the TV has changed" : "the TV is only to be reached without encryption");
}

/* now: do not wait after the last failed attempt */
static int
lg_connect ( remote_worker_t *w, int now )
{
  char key[256];
  int r;

  if (w->ssap.registered)
    return 0;
  /* trying again would make the TV ask its viewer each time */
  if (!w->conf.key[0] || w->refused) {
    w->paired = 0;
    return -1;
  }
  if (!now && getmonoclock() < w->next_open)
    return -1;
  r = remote_ssap_open(&w->ssap, w->conf.address, w->conf.pin && w->conf.cert[0] ? w->conf.cert : NULL);
  if (r == -2) {
    /* the key is not for this one */
    w->paired = 0;
    w->refused = 1;
    worker_message(w, "other_tv");
    return -1;
  }
  if (r) {
    w->power = POWER_OFF;
    w->app[0] = '\0';
    w->next_open = getmonoclock() + sec2mono(2);
    return -1;
  }
  strlcpy(key, w->conf.key, sizeof(key));
  r = remote_ssap_register(&w->ssap, key, sizeof(key), 0);
  if (r == REMOTE_PAIR_OK) {
    w->paired = 1;
    lg_check_cert(w);
    return 0;
  }
  if (r == REMOTE_PAIR_REFUSED) {
    w->paired = 0;
    w->refused = 1;
  } else {
    /* in standby some still take the connection, but hang up at once */
    w->power = POWER_OFF;
    w->app[0] = '\0';
  }
  w->next_open = getmonoclock() + sec2mono(3);
  return -1;
}

static int
lg_ok ( htsmsg_t *m )
{
  return m && htsmsg_get_bool_or_default(m, "returnValue", 1);
}

/* 0 = w->power is what the TV says */
static int
lg_poll_power ( remote_worker_t *w, int now )
{
  htsmsg_t *m;
  const char *s;

  if (lg_connect(w, now) ||
      (m = remote_ssap_request(&w->ssap, "ssap://com.webos.service.tvpower/power/getPowerState", NULL)) == NULL)
    return -1;
  s = htsmsg_get_str(m, "state");
  /* "Screen Off" is on: radio plays, the panel rests. Without the service
   * (old TVs) one that answers is on */
  if (!lg_ok(m) || s == NULL)
    w->power = POWER_ON;
  else
    w->power = !strcmp(s, "Active") || !strcmp(s, "Screen Off") ||
               !strcmp(s, "Screen Saver") ? POWER_ON : POWER_OFF;
  htsmsg_destroy(m);
  if (w->power != POWER_ON)
    w->app[0] = '\0';
  return 0;
}

static void
lg_poll_tv ( remote_worker_t *w )
{
  htsmsg_t *m, *v;
  const char *s;
  int muted = -1;
  int64_t volume = -1;

  if (lg_poll_power(w, 0) || w->power != POWER_ON)
    return;

  if ((m = remote_ssap_request(&w->ssap, "ssap://com.webos.applicationManager/getForegroundAppInfo", NULL)) == NULL)
    return;
  strlcpy(w->app, lg_ok(m) ? htsmsg_get_str(m, "appId") ?: "" : "", sizeof(w->app));
  htsmsg_destroy(m);

  if ((m = remote_ssap_request(&w->ssap, "ssap://audio/getVolume", NULL)) == NULL)
    return;
  if (lg_ok(m)) {
    v = htsmsg_get_map(m, "volumeStatus") ?: m;
    s = htsmsg_get_str(v, "soundOutput") ?: htsmsg_get_str(m, "scenario") ?: "";
    muted = htsmsg_get_bool_or_default(v, "muteStatus",
              htsmsg_get_bool_or_default(v, "muted", -1));
    /* with a receiver behind the TV its number only means something if the
     * TV can set it there */
    if (!strstr(s, "external") || htsmsg_get_bool_or_default(v, "adjustVolume", 0))
      volume = htsmsg_get_s64_or_default(v, "volume", -1);
    else
      muted = -1;
  }
  htsmsg_destroy(m);
  tvh_mutex_lock(&w->tv->lock);
  w->tv->volume = volume;
  w->tv->muted  = muted;
  tvh_mutex_unlock(&w->tv->lock);
}

static int
lg_launch ( remote_worker_t *w )
{
  htsmsg_t *m = htsmsg_create_map();
  int ok;

  htsmsg_add_str(m, "id", w->conf.app);
  m = remote_ssap_request(&w->ssap, "ssap://system.launcher/launch", m);
  ok = lg_ok(m);
  htsmsg_destroy(m);
  return ok ? 0 : -1;
}

/* On the way to an LG that is on: 1 = it is, 0 = not yet, -1 = given up */
static int
lg_reach ( remote_worker_t *w )
{
  remote_pending_t *p = &w->pending;
  const int64_t now = getmonoclock();
  const int unknown = w->power == POWER_UNKNOWN;

  if (w->power == POWER_ON)
    return 1;
  if (!p->woken || now >= p->woken + sec2mono(2)) {
    remote_wake(w->conf.mac, w->conf.address);
    p->woken = now;
  }
  if (!unknown)
    p->cold = 1;
  w->next_open = 0;
  lg_poll_tv(w);
  if (w->power == POWER_ON) {
    if (unknown)
      p->woken = 0;                    /* it was on all the time */
    return 1;
  }
  p->cold = 1;
  if (w->paired == 0 || !w->conf.mac[0]) {
    worker_message(w, w->paired == 0 ? "not_paired" : "not_reachable");
    return -1;
  }
  return 0;
}

static void
lg_poll ( remote_worker_t *w )
{
  htsmsg_t *m = NULL;
  int there;

  lg_poll_tv(w);
  /* TVF brings itself to the front if it is asked shortly after the TV was
   * switched on. So ask only while it is there anyway, or has to be */
  there = w->power == POWER_ON && w->paired == 1 && worker_in_front(w);
  if (there)
    m = remote_tvf_playing(&w->tvf);
  /* it may be another version when it is back */
  if (m == NULL)
    w->tvf.no_state = 0;
  /* it takes a while to start: only complain about a longer silence */
  w->silent = m || !there ? 0 : w->silent + 1;
  worker_playing(w, m, !w->silent ? NULL : w->tvf.denied ? "login" : w->silent > 6 ? "silent" : NULL);
}

static void
lg_start ( remote_worker_t *w )
{
  remote_pending_t *p = &w->pending;
  const int64_t now = getmonoclock();

  p->cold = 1;
  if (p->launched && now < p->launched + sec2mono(LAUNCH_AGAIN)) {
    lg_poll_tv(w);
    return;
  }
  p->launched = now;
  if (lg_connect(w, 1) == 0)
    lg_launch(w);
}

/* TVF may play behind another app or an input */
static int
lg_front ( remote_worker_t *w )
{
  remote_pending_t *p = &w->pending;
  const int64_t now = getmonoclock();

  lg_poll_tv(w);
  if (worker_in_front(w))
    return 1;
  if (now >= p->launched + sec2mono(3)) {
    p->launched = now;
    lg_launch(w);
  }
  return 0;
}

static void
lg_key ( remote_worker_t *w, int k )
{
  static const char *const uris[] = { "ssap://audio/volumeUp", "ssap://audio/volumeDown" };
  htsmsg_t *m;
  int r;

  if (!remote_keys[k].tv && worker_in_front(w)) {
    m = htsmsg_create_map();
    htsmsg_add_str(m, "action", remote_keys[k].name);
    r = remote_tvf_do(&w->tvf, "Input.ExecuteAction", m);
    if (r == 0)
      return;
    /* it may still act on it later: do not press the button as well */
    if (r == -2 && !w->tvf.denied) {
      worker_message(w, "failed");
      return;
    }
  }
  if (remote_keys[k].button == NULL) {
    worker_message(w, "failed");
    return;
  }
  if (lg_connect(w, 1)) {
    worker_message(w, w->paired ? "not_reachable" : "not_paired");
    return;
  }
  /* the button first: it is what a receiver behind the TV gets, too */
  if (remote_ssap_button(&w->ssap, remote_keys[k].button) == 0)
    return;
  if (!strncmp(remote_keys[k].name, "volume", 6) && lg_connect(w, 1) == 0) {
    m = remote_ssap_request(&w->ssap, uris[!strcmp(remote_keys[k].name, "volumedown")], NULL);
    if (lg_ok(m)) {
      htsmsg_destroy(m);
      return;
    }
    htsmsg_destroy(m);
  }
  worker_message(w, "failed");
}

static int
lg_is_on ( remote_worker_t *w, int coming )
{
  /* some take the request in standby for one to switch on: ask first */
  if (lg_poll_power(w, 1) == 0)
    return w->power == POWER_ON;
  if (coming)
    return 0;
  worker_message(w, w->paired ? "not_reachable" : "not_paired");
  return -1;
}

static int
lg_off ( remote_worker_t *w )
{
  htsmsg_t *m = remote_ssap_request(&w->ssap, "ssap://system/turnOff", NULL);
  const int ok = m == NULL || lg_ok(m);        /* may well hang up instead */

  htsmsg_destroy(m);
  if (!ok) {
    worker_message(w, "failed");
    return -1;
  }
  w->next_open = getmonoclock() + sec2mono(3);
  remote_ssap_close(&w->ssap);
  return 0;
}

static int
lg_pair ( remote_worker_t *w, char *key, size_t keylen )
{
  int r;

  if (remote_ssap_open(&w->ssap, w->conf.address, NULL))
    return REMOTE_PAIR_ERROR;
  r = remote_ssap_register(&w->ssap, key, keylen, 1);
  if (r == REMOTE_PAIR_OK) {
    tvh_str_set(&w->conf.cert, w->ssap.main.cert);
    w->cert_told = 0;
  }
  return r;
}

const remote_kind_t remote_kind_lg = {
  .needs_key = 1,
  .poll      = lg_poll,
  .reach     = lg_reach,
  .start     = lg_start,
  .front     = lg_front,
  .key       = lg_key,
  .is_on     = lg_is_on,
  .off       = lg_off,
  .pair      = lg_pair,
};
