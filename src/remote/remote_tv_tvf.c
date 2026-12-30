/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 *  Remote control - a TV that nobody but its TVF tells about
 */
#include "remote_worker.h"

/* A TV other than an LG: TVF did not answer. What does it do then?
 * r: what power() just said, a TV that nobody knows is off */
static void
tvf_gone ( remote_worker_t *w, int r )
{
  /* a single answer may get lost */
  if (w->power == POWER_ON && (r != 0 || !w->kind->power) && ++w->silent < 2)
    return;
  w->silent = 0;
  w->power = r > 0 ? POWER_ON : POWER_OFF;
  w->app[0] = '\0';
  w->tvf.no_state = 0;
}

static int
tvf_tv_power ( remote_worker_t *w )
{
  return w->kind->power ? w->kind->power(w->conf.address) : 0;
}

/* A TV other than an LG: only TVF tells what it shows, and it is in front
 * while it answers. The system stops it in the background. The rest of the time
 * a Samsung tells whether it is on; of others nobody knows, "off" stands for
 * that */
void
worker_tvf_poll ( remote_worker_t *w )
{
  htsmsg_t *m = NULL, *v;
  int volume = -1, muted = -1, asked = 1, r = -2;

  if (getmonoclock() < w->hold)
    return;
  /* A TVF that has been stopped takes connections and works them off when it
   * wakes up: leave it alone while the TV is off */
  if (w->kind->power && !worker_in_front(w))
    asked = (r = w->kind->power(w->conf.address)) > 0;
  w->tvf.denied = 0;
  if (asked)
    m = remote_tvf_playing(&w->tvf);
  if (m || w->tvf.denied) {
    w->silent = 0;
    w->power = POWER_ON;
    w->answered = getmonoclock();
    strlcpy(w->app, w->conf.app, sizeof(w->app));
  } else if (!asked) {
    w->power = POWER_OFF;
  } else {
    tvf_gone(w, r == -2 ? tvf_tv_power(w) : r);
    if (worker_in_front(w))
      return;                          /* keep what is known for now */
  }
  /* only where TVF can set it */
  if (m && (v = htsmsg_get_map(m, "state")) != NULL &&
      (v = htsmsg_get_map(v, "volume")) != NULL) {
    volume = htsmsg_get_s32_or_default(v, "level", -1);
    muted = htsmsg_get_bool_or_default(v, "muted", -1);
  }
  tvh_mutex_lock(&w->tv->lock);
  w->tv->volume = volume;
  w->tv->muted = muted;
  tvh_mutex_unlock(&w->tv->lock);
  worker_playing(w, m, w->tvf.denied ? "login" : NULL);
}

/* Is TVF there for a command? One that sleeps must not get it: it would find
 * it when it wakes up, long after somebody pressed the key. So ask one that
 * has not answered just now with something that does no harm */
int
worker_tvf_ready ( remote_worker_t *w )
{
  if (worker_in_front(w) && !w->tvf.denied) {
    if (getmonoclock() < w->answered + ms2mono(700))
      return 1;
    if (remote_tvf_do(&w->tvf, "JSONRPC.Ping", NULL) >= 0) {
      w->answered = getmonoclock();
      return 1;
    }
    if (!w->tvf.denied) {
      w->silent = 1;
      tvf_gone(w, tvf_tv_power(w));
    }
  } else {
    worker_tvf_poll(w);
    if (worker_in_front(w) && !w->tvf.denied)
      return 1;
  }
  worker_message(w, w->tvf.denied ? "tvf_login" : "tvf_closed");
  return 0;
}

void
worker_tvf_key ( remote_worker_t *w, int k )
{
  htsmsg_t *m;
  int r;

  if (!worker_tvf_ready(w))
    return;
  m = htsmsg_create_map();
  htsmsg_add_str(m, "action", remote_keys[k].name);
  if ((r = remote_tvf_do(&w->tvf, "Input.ExecuteAction", m)) != 0)
    worker_message(w, r > 0 ? "failed" : "tvf_closed");
}

const remote_kind_t remote_kind_tvf = {
  .timeout   = REMOTE_TVF_ASLEEP,
  .closed_ms = REMOTE_CLOSED_MS,
  .poll      = worker_tvf_poll,
  .ready     = worker_tvf_ready,
  .key       = worker_tvf_key,
};
