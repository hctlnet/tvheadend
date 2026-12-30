/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 *  Remote control - a TV by Samsung
 *
 *  It can be switched and starts TVF, the rest is up to TVF.
 */
#include "remote_worker.h"

#define WAKE_SETTLE      4             /* s in standby after a wake-up: it will not come by itself */
#define OFF_TIME         6             /* s a TV that switches off still says it is on */

/* Samsung's power key. The token may change with every connection */
static int
samsung_key ( remote_worker_t *w, const char *key )
{
  char token[256];
  int r;

  strlcpy(token, w->conf.key, sizeof(token));
  r = remote_samsung_key(w->conf.address, token, sizeof(token), key, &w->tv->cancel);
  if (r == REMOTE_PAIR_REFUSED)
    token[0] = '\0';
  if (r != REMOTE_PAIR_ERROR && strcmp(token, w->conf.key))
    worker_new_key(w, token);
  return r;
}

/* On the way to an open TVF on a Samsung: 1 = it answers, 0 = not yet, -1 = given up */
static int
samsung_reach ( remote_worker_t *w )
{
  remote_pending_t *p = &w->pending;
  const int64_t now = getmonoclock();
  int r;

  if (now < w->hold) {
    p->cold = 1;
    return 0;                          /* let it go off first */
  }
  if (worker_in_front(w) && now < w->answered + ms2mono(1500))
    return 1;
  r = remote_samsung_power(w->conf.address);
  if (r <= 0) {
    w->power = POWER_OFF;
    w->app[0] = '\0';
    p->cold = 1;
    if (r < 0) {
      /* long in standby it leaves the network */
      p->standby = 0;
      if (!w->conf.mac[0]) {
        worker_message(w, "not_reachable");
        return -1;
      }
      if (!p->woken || now >= p->woken + sec2mono(2)) {
        remote_wake(w->conf.mac, w->conf.address);
        p->woken = now;
      }
      return 0;
    }
    /* The key switches off, too: only press it in standby, and not while the
     * TV is coming up because of the last one or the wake-up */
    if (!p->standby)
      p->standby = now;
    if ((p->woken && now < p->standby + sec2mono(WAKE_SETTLE)) ||
        (w->toggled && now < w->toggled + sec2mono(TOGGLE_TIME)))
      return 0;
    worker_publish(w);                 /* the key takes a moment */
    r = samsung_key(w, "KEY_POWER");
    if (r == REMOTE_PAIR_REFUSED) {
      worker_message(w, "not_paired");
      return -1;
    }
    if (r == REMOTE_PAIR_OK)
      w->toggled = getmonoclock();
    return 0;
  }
  w->power = POWER_ON;
  w->tvf.denied = 0;
  if (remote_tvf_do(&w->tvf, "JSONRPC.Ping", NULL) >= 0 || w->tvf.denied) {
    w->answered = getmonoclock();
    if (!p->ready)
      p->ready = w->answered;
    strlcpy(w->app, w->conf.app, sizeof(w->app));
    return 1;
  }
  w->app[0] = '\0';
  p->cold = 1;
  p->ready = 0;
  if (!p->launched || now >= p->launched + sec2mono(LAUNCH_AGAIN)) {
    p->launched = now;
    remote_samsung_launch(w->conf.address);
  }
  return 0;
}

static int
samsung_is_on ( remote_worker_t *w, int coming )
{
  int r = remote_samsung_power(w->conf.address);

  if (r < 0 && w->power == POWER_ON &&
      (r = remote_samsung_power(w->conf.address)) < 0) {
    worker_message(w, "not_reachable");
    return -1;
  }
  return r > 0;
}

static int
samsung_off ( remote_worker_t *w )
{
  const int r = samsung_key(w, "KEY_POWER");

  if (r != REMOTE_PAIR_OK) {
    worker_message(w, r == REMOTE_PAIR_REFUSED ? "not_paired" : "not_reachable");
    return -1;
  }
  w->toggled = 0;
  w->hold = getmonoclock() + sec2mono(OFF_TIME);
  return 0;
}

static int
samsung_pair ( remote_worker_t *w, char *key, size_t keylen )
{
  return remote_samsung_key(w->conf.address, key, keylen, NULL, &w->tv->cancel);
}

const remote_kind_t remote_kind_samsung = {
  .timeout   = REMOTE_TVF_ASLEEP,
  .closed_ms = REMOTE_CLOSED_MS,
  .poll      = worker_tvf_poll,
  .ready     = worker_tvf_ready,
  .reach     = samsung_reach,
  .key       = worker_tvf_key,
  .is_on     = samsung_is_on,
  .off       = samsung_off,
  .pair      = samsung_pair,
  .power     = remote_samsung_power,
};
