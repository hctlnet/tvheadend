/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 *  Remote control - one TV
 *
 *  Each TV has a thread, as every step can block: connecting, asking, waking.
 *  It talks to the TV only while somebody has the page open or a command is
 *  under way, otherwise the connections are closed and it sleeps.
 */
#include "remote_worker.h"

#define LOOKED_TIMEOUT   15            /* s without the page: stop asking the TV */
#define POLL_MS          2000
#define PENDING_POLL_MS  700
#define PENDING_TIMEOUT  70            /* s from switching on to the picture */
#define CONFIRM_TIME     6             /* s for a channel to show up after opening it */
#define CMD_MAX          32
#define KEY_AGE          2500          /* ms a key may wait for its turn */
#define KEY_REPEAT       3             /* times the same key may wait */
#define COMING_UP        20            /* s a TV may take to come up after a wake-up */
#define LOADING_TIME     10            /* s a TVF just started may not know its channels */

static const remote_kind_t *const remote_kinds[] = {
  [REMOTE_KIND_LG]      = &remote_kind_lg,
  [REMOTE_KIND_SAMSUNG] = &remote_kind_samsung,
  [REMOTE_KIND_TVF]     = &remote_kind_tvf,
};

/* **************************************************************************
 * Configuration
 * *************************************************************************/

void
remote_tv_conf_copy ( remote_tv_conf_t *dst, const remote_tv_conf_t *src )
{
  dst->name         = strdup(src->name ?: "");
  dst->address      = strdup(src->address ?: "");
  dst->mac          = strdup(src->mac ?: "");
  dst->users        = strdup(src->users ?: "");
  dst->key          = strdup(src->key ?: "");
  dst->cert         = strdup(src->cert ?: "");
  dst->app          = strdup(src->app ?: "");
  dst->tvf_username = strdup(src->tvf_username ?: "");
  dst->tvf_password = strdup(src->tvf_password ?: "");
  dst->tvf_port     = src->tvf_port;
  dst->kind         = src->kind;
  dst->mac_learned  = src->mac_learned;
  dst->pin          = src->pin;
}

void
remote_tv_conf_free ( remote_tv_conf_t *c )
{
  free(c->name);
  free(c->address);
  free(c->mac);
  free(c->users);
  free(c->key);
  free(c->cert);
  free(c->app);
  free(c->tvf_username);
  free(c->tvf_password);
  memset(c, 0, sizeof(*c));
}

/* **************************************************************************
 * Thread
 * *************************************************************************/

void
worker_message ( remote_worker_t *w, const char *code )
{
  tvhinfo(LS_REMOTE, "%s: %s", w->conf.name, code);
  tvh_mutex_lock(&w->tv->lock);
  w->tv->msg_seq++;
  strlcpy(w->tv->msg, code, sizeof(w->tv->msg));
  tvh_mutex_unlock(&w->tv->lock);
}

void
worker_publish ( remote_worker_t *w )
{
  remote_tv_t *tv = w->tv;

  tvh_mutex_lock(&tv->lock);
  tv->power    = w->power;
  tv->paired   = w->paired;
  tv->starting = w->pending.active && w->pending.cold;
  strlcpy(tv->app, w->app, sizeof(tv->app));
  if (w->power != POWER_ON) {
    htsmsg_destroy(tv->tvf);
    tv->tvf = NULL;
    tv->volume = tv->muted = -1;
  }
  tvh_mutex_unlock(&tv->lock);
}

int
worker_in_front ( remote_worker_t *w )
{
  return !strcmp(w->app, w->conf.app);
}

void
worker_new_key ( remote_worker_t *w, const char *key )
{
  free(w->conf.key);
  w->conf.key = strdup(key);
  tvh_mutex_lock(&w->tv->lock);
  if (w->conf_gen == w->tv->conf_gen)
    tvh_str_set(&w->tv->conf.key, key);
  tvh_mutex_unlock(&w->tv->lock);
  w->tv->learned(w->tv->uuid, &w->conf);
}

void
worker_playing ( remote_worker_t *w, htsmsg_t *m, const char *problem )
{
  htsmsg_t *old;

  tvh_mutex_lock(&w->tv->lock);
  old = w->tv->tvf;
  w->tv->tvf = m;
  w->tv->tvf_problem = problem;
  tvh_mutex_unlock(&w->tv->lock);
  htsmsg_destroy(old);
}

/* What it takes to switch the TV on later. Only known while it is on, so
 * remember it as soon as it answers. One that somebody typed in stays */
static void
worker_learn_mac ( remote_worker_t *w )
{
  char mac[18];

  if (w->mac_known || w->power != POWER_ON || remote_mac_find(w->conf.address, mac))
    return;
  w->mac_known = 1;
  if (!strcasecmp(mac, w->conf.mac))
    return;
  tvh_str_set(&w->conf.mac, mac);
  w->conf.mac_learned = 1;
  w->tv->learned(w->tv->uuid, &w->conf);
}

static void
worker_pend ( remote_worker_t *w, int kind, uint32_t id )
{
  remote_pending_t *p = &w->pending;
  int was = p->active;

  p->kind = kind;
  p->id = id;
  p->sent = 0;
  p->opened = 0;
  p->until = getmonoclock() + sec2mono(PENDING_TIMEOUT);
  if (!was) {
    p->active = 1;
    p->cold = 0;
    p->launched = p->woken = p->standby = p->ready = 0;
  }
  w->off_until = 0;
}

static int
worker_open ( remote_worker_t *w )
{
  remote_pending_t *p = &w->pending;
  htsmsg_t *m = htsmsg_create_map(), *it = htsmsg_create_map();

  htsmsg_add_u32(it, p->kind == OPEN_CHANNEL ? "channelid" : "recordingid", p->id);
  htsmsg_add_msg(m, "item", it);
  return remote_tvf_do(&w->tvf, "Player.Open", m);
}

/* does TVF show what was asked for? */
static int
worker_confirmed ( remote_worker_t *w )
{
  htsmsg_t *m = remote_tvf_playing(&w->tvf);
  const char *type;
  int r;

  if (m == NULL)
    return 0;
  type = htsmsg_get_str(m, "type") ?: "";
  r = !strcmp(type, w->pending.kind == OPEN_CHANNEL ? "channel" : "recording") &&
      htsmsg_get_u32_or_default(m, "id", 0) == w->pending.id;
  htsmsg_destroy(m);
  return r;
}

/* message: NULL = done */
static void
worker_pending_end ( remote_worker_t *w, const char *message )
{
  if (message)
    worker_message(w, message);
  w->pending.active = 0;
}

/* asks TVF to play it: 1 = go on, 0 = that was all for now */
static int
worker_pending_open ( remote_worker_t *w )
{
  remote_pending_t *p = &w->pending;
  const int64_t now = getmonoclock();
  int r = worker_open(w);

  if (w->tvf.denied) {
    worker_pending_end(w, "tvf_login");
    return 0;
  }
  if (r > 0) {
    /* one that has just started may still be loading its lists */
    if (!p->ready)
      p->ready = now;
    if (!p->cold || now >= p->ready + sec2mono(LOADING_TIME))
      worker_pending_end(w, "not_found");
    return 0;
  }
  if (r < 0) {
    w->answered = 0;
    if (!w->kind->reach)
      worker_pending_end(w, "tvf_closed");
    return w->kind->start != NULL;
  }
  p->opened = getmonoclock();
  p->sent++;
  if (!p->cold && worker_in_front(w) && p->kind != OPEN_RECORDING_START) {
    worker_pending_end(w, NULL);
    return 0;
  }
  return 1;
}

/* TVF has taken it. Does it show it, and does the TV show TVF? */
static void
worker_pending_confirm ( remote_worker_t *w )
{
  remote_pending_t *p = &w->pending;
  const int64_t now = getmonoclock();
  htsmsg_t *m;

  if (!worker_confirmed(w)) {
    if (now < p->opened + sec2mono(CONFIRM_TIME))
      return;
    if (p->sent >= 3)
      worker_pending_end(w, "failed");
    p->opened = 0;
    return;
  }
  /* not done before it is the one to be seen */
  if (!(w->kind->front ? w->kind->front(w) : worker_in_front(w)))
    return;
  /* TVF goes on where the recording was left */
  if (p->kind == OPEN_RECORDING_START) {
    m = htsmsg_create_map();
    htsmsg_add_u32(m, "playerid", 1);
    htsmsg_add_u32(m, "value", 0);
    remote_tvf_do(&w->tvf, "Player.Seek", m);
  }
  worker_pending_end(w, NULL);
}

static void
worker_pending_step ( remote_worker_t *w )
{
  remote_pending_t *p = &w->pending;
  const int64_t now = getmonoclock();
  int r;

  if (now > p->until) {
    worker_pending_end(w, w->power == POWER_ON ? "tvf_timeout" : "wake_timeout");
    return;
  }

  r = w->kind->reach ? w->kind->reach(w) : 1;
  if (r < 0)
    p->active = 0;
  if (r <= 0)
    return;

  /* the quick way: TVF runs and takes it, also to the front */
  if (p->kind != OPEN_NONE && !p->opened && !worker_pending_open(w))
    return;
  if (p->kind == OPEN_NONE && worker_in_front(w)) {
    worker_pending_end(w, NULL);
    return;
  }
  if (p->opened) {
    worker_pending_confirm(w);
    return;
  }

  if (w->kind->start)
    w->kind->start(w);
  if (w->paired == 0)
    worker_pending_end(w, "not_paired");
}

static void
worker_pair ( remote_worker_t *w )
{
  char key[256] = "";
  int r;

  tvh_mutex_lock(&w->tv->lock);
  w->tv->pairing = 1;
  tvh_mutex_unlock(&w->tv->lock);
  r = w->kind->pair(w, key, sizeof(key));
  if (r == REMOTE_PAIR_OK && key[0]) {
    w->paired = 1;
    w->refused = 0;
    worker_new_key(w, key);
    worker_message(w, "pair_ok");
  } else if (!atomic_get(&w->tv->cancel)) {
    worker_message(w, r == REMOTE_PAIR_REFUSED ? "pair_refused" : "not_reachable");
  }
  tvh_mutex_lock(&w->tv->lock);
  w->tv->pairing = 0;
  tvh_mutex_unlock(&w->tv->lock);
}

const remote_key_t remote_keys[] = {
  { "up", "UP" }, { "down", "DOWN" }, { "left", "LEFT" }, { "right", "RIGHT" },
  { "select", "ENTER" }, { "back", "BACK" }, { "info", "INFO" },
  { "red", "RED" }, { "green", "GREEN" }, { "yellow", "YELLOW" }, { "blue", "BLUE" },
  { "channelup", "CHANNELUP" }, { "channeldown", "CHANNELDOWN" },
  { "playpause", "PLAY" }, { "play", "PLAY" }, { "pause", "PAUSE" },
  { "stop", "STOP" }, { "rewind", "REWIND" }, { "fastforward", "FASTFORWARD" },
  { "number0", "0" }, { "number1", "1" }, { "number2", "2" }, { "number3", "3" },
  { "number4", "4" }, { "number5", "5" }, { "number6", "6" }, { "number7", "7" },
  { "number8", "8" }, { "number9", "9" },
  /* TVF only. hbbtv.*: for the HbbTV application, never for TVF itself */
  { "teletext", NULL },
  { "hbbtv.red", NULL }, { "hbbtv.green", NULL }, { "hbbtv.yellow", NULL }, { "hbbtv.blue", NULL },
  { "text", "TELETEXT", 1 }, { "home", "HOME", 1 },
  { "volumeup", "VOLUMEUP", 1 }, { "volumedown", "VOLUMEDOWN", 1 }, { "mute", "MUTE", 1 },
};

static int
remote_key_find ( const char *name )
{
  int i;
  for (i = 0; i < ARRAY_SIZE(remote_keys); i++)
    if (!strcmp(remote_keys[i].name, name))
      return i;
  return -1;
}

static void
worker_off ( remote_worker_t *w )
{
  const int coming = w->pending.active && w->pending.woken;
  const int64_t now = getmonoclock();
  int r;

  w->pending.active = 0;
  w->off_until = 0;
  if (now < w->hold || (r = w->kind->is_on(w, coming)) < 0)
    return;
  if (r > 0) {
    if (w->kind->off(w))
      return;
  } else if (coming || (w->toggled && now < w->toggled + sec2mono(TOGGLE_TIME))) {
    /* on its way up it can not be stopped yet */
    w->off_until = now + sec2mono(COMING_UP);
  }
  w->power = POWER_OFF;
  w->app[0] = '\0';
}

static void
worker_poll ( remote_worker_t *w )
{
  w->kind->poll(w);
  worker_learn_mac(w);
  if (w->off_until && getmonoclock() >= w->off_until)
    w->off_until = 0;
  if (w->off_until && w->power == POWER_ON)
    worker_off(w);
}

static void
worker_command ( remote_worker_t *w, const remote_cmd_t *c )
{
  htsmsg_t *m;
  int k;

  if ((!w->kind->pair && !strcmp(c->name, "pair")) ||
      (!w->kind->reach && !strcmp(c->name, "on")) ||
      (!w->kind->off && !strcmp(c->name, "off"))) {
    worker_message(w, "failed");
    return;
  }
  /* keys look for themselves, and what can be switched on needs not be there
   * for the rest */
  k = !strcmp(c->name, "audio") || !strcmp(c->name, "subtitle") ||
      (!w->kind->reach && remote_key_find(c->name) < 0);
  /* somebody goes on by hand: do not open it once more */
  if (w->pending.active && w->pending.opened && remote_key_find(c->name) >= 0)
    w->pending.active = 0;
  if (w->kind->ready && k && !w->kind->ready(w))
    return;
  if (!strcmp(c->name, "pair")) {
    worker_pair(w);
  } else if (!strcmp(c->name, "off")) {
    worker_off(w);
  } else if (!strcmp(c->name, "on")) {
    worker_pend(w, OPEN_NONE, 0);
  } else if (!strcmp(c->name, "channel")) {
    worker_pend(w, OPEN_CHANNEL, c->arg);
  } else if (!strcmp(c->name, "recording")) {
    worker_pend(w, OPEN_RECORDING, c->arg);
  } else if (!strcmp(c->name, "recording_start")) {
    worker_pend(w, OPEN_RECORDING_START, c->arg);
  } else if (!strcmp(c->name, "audio") || !strcmp(c->name, "subtitle")) {
    k = c->name[0] == 's';
    m = htsmsg_create_map();
    htsmsg_add_u32(m, "playerid", 1);
    if (k && c->arg == 0)
      htsmsg_add_str(m, "subtitle", "off");
    else
      htsmsg_add_u32(m, k ? "subtitle" : "stream", c->arg ? c->arg - 1 : 0);
    if (k && c->arg)
      htsmsg_add_bool(m, "enable", 1);
    if (!worker_in_front(w)) {
      htsmsg_destroy(m);
      worker_message(w, "tvf_closed");
    } else if (remote_tvf_do(&w->tvf, k ? "Player.SetSubtitle" : "Player.SetAudioStream", m))
      worker_message(w, "failed");
  } else if ((k = remote_key_find(c->name)) >= 0) {
    w->kind->key(w, k);
  }
}

static void
worker_configure ( remote_worker_t *w )
{
  remote_tv_t *tv = w->tv;

  /* tv->lock held */
  remote_tv_conf_free(&w->conf);
  remote_tv_conf_copy(&w->conf, &tv->conf);
  w->conf_gen = tv->conf_gen;
  w->kind = remote_kinds[w->conf.kind];
  if (!tv->stop)
    atomic_set(&tv->cancel, 0);
  strlcpy(w->tvf.address, w->conf.address, sizeof(w->tvf.address));
  strlcpy(w->tvf.username, w->conf.tvf_username, sizeof(w->tvf.username));
  strlcpy(w->tvf.password, w->conf.tvf_password, sizeof(w->tvf.password));
  w->tvf.port = w->conf.tvf_port;
  w->tvf.timeout = w->kind->timeout;
  w->power = POWER_UNKNOWN;
  w->paired = !w->kind->needs_key ? 1 : w->conf.key[0] ? -1 : 0;
  w->silent = 0;
  w->hold = w->answered = w->toggled = w->off_until = 0;
  w->next_open = 0;
  w->refused = w->cert_told = 0;
  w->mac_known = w->conf.mac[0] && !w->conf.mac_learned;
  w->tvf.no_state = 0;
  w->app[0] = '\0';
  w->pending.active = 0;
}

static void *
remote_tv_thread ( void *aux )
{
  remote_worker_t w = { .tv = aux };
  remote_tv_t *tv = aux;
  remote_cmd_t *c;
  int64_t next = 0, polled = 0, now;
  int looked, pending;

  remote_ssap_reset(&w.ssap, &tv->cancel);
  tvh_mutex_lock(&tv->lock);
  worker_configure(&w);
  while (!tv->stop) {
    if (w.conf_gen != tv->conf_gen) {
      worker_configure(&w);
      next = 0;
      tvh_mutex_unlock(&tv->lock);
      remote_ssap_close(&w.ssap);
      worker_publish(&w);
      tvh_mutex_lock(&tv->lock);
      continue;
    }
    if ((c = TAILQ_FIRST(&tv->cmds)) != NULL) {
      TAILQ_REMOVE(&tv->cmds, c, link);
      tv->ncmds--;
      tvh_mutex_unlock(&tv->lock);
      /* late keys would surprise whoever pressed them */
      if (remote_key_find(c->name) >= 0 && getmonoclock() > c->queued + ms2mono(KEY_AGE))
        worker_message(&w, "failed");
      else
        worker_command(&w, c);
      free(c);
      if (w.pending.active)
        worker_pending_step(&w);
      worker_publish(&w);
      /* see soon what came of it, also while a key is held */
      now = getmonoclock();
      next = MIN(now + ms2mono(250), MAX(now, polled + ms2mono(1000)));
      tvh_mutex_lock(&tv->lock);
      continue;
    }
    looked = tv->looked && getmonoclock() < tv->looked + sec2mono(LOOKED_TIMEOUT);
    if (!looked && !w.pending.active && !w.off_until) {
      if (w.ssap.registered || w.power != POWER_UNKNOWN) {
        tvh_mutex_unlock(&tv->lock);
        remote_ssap_close(&w.ssap);
        w.power = POWER_UNKNOWN;       /* look again before the next command */
        w.app[0] = '\0';
        worker_publish(&w);
        tvh_mutex_lock(&tv->lock);
        continue;
      }
      next = 0;
      tvh_cond_wait(&tv->cond, &tv->lock);
      continue;
    }
    if (getmonoclock() < next) {
      tvh_cond_timedwait(&tv->cond, &tv->lock, next);
      continue;
    }
    tvh_mutex_unlock(&tv->lock);
    if ((pending = w.pending.active) != 0)
      worker_pending_step(&w);
    else
      worker_poll(&w);
    worker_publish(&w);
    polled = getmonoclock();
    /* done: show at once what is on now */
    next = polled + ms2mono(w.pending.active ? PENDING_POLL_MS : pending ? 0 :
                            w.kind->closed_ms && !worker_in_front(&w) ? w.kind->closed_ms : POLL_MS);
    tvh_mutex_lock(&tv->lock);
  }
  tvh_mutex_unlock(&tv->lock);
  remote_ssap_close(&w.ssap);
  remote_tv_conf_free(&w.conf);
  return NULL;
}

/* **************************************************************************
 * For the API
 * *************************************************************************/

remote_tv_t *
remote_tv_start ( const char *uuid, const remote_tv_conf_t *conf,
                  remote_learned_t *learned )
{
  remote_tv_t *tv = calloc(1, sizeof(*tv));

  strlcpy(tv->uuid, uuid, sizeof(tv->uuid));
  tvh_mutex_init(&tv->lock, NULL);
  tvh_cond_init(&tv->cond, 1);
  TAILQ_INIT(&tv->cmds);
  remote_tv_conf_copy(&tv->conf, conf);
  tv->learned = learned;
  tv->paired = -1;
  tv->volume = tv->muted = -1;
  tvh_thread_create(&tv->thread, NULL, remote_tv_thread, tv, "remote-tv");
  return tv;
}

void
remote_tv_configure ( remote_tv_t *tv, const remote_tv_conf_t *conf )
{
  tvh_mutex_lock(&tv->lock);
  remote_tv_conf_free(&tv->conf);
  remote_tv_conf_copy(&tv->conf, conf);
  tv->conf_gen++;
  atomic_set(&tv->cancel, 1);
  tvh_cond_signal(&tv->cond, 0);
  tvh_mutex_unlock(&tv->lock);
}

void
remote_tv_stop_begin ( remote_tv_t *tv )
{
  tvh_mutex_lock(&tv->lock);
  tv->stop = 1;
  atomic_set(&tv->cancel, 1);
  tvh_cond_signal(&tv->cond, 0);
  tvh_mutex_unlock(&tv->lock);
}

void
remote_tv_stop ( remote_tv_t *tv )
{
  remote_cmd_t *c;

  remote_tv_stop_begin(tv);
  pthread_join(tv->thread, NULL);
  while ((c = TAILQ_FIRST(&tv->cmds)) != NULL) {
    TAILQ_REMOVE(&tv->cmds, c, link);
    free(c);
  }
  htsmsg_destroy(tv->tvf);
  remote_tv_conf_free(&tv->conf);
  tvh_cond_destroy(&tv->cond);
  tvh_mutex_destroy(&tv->lock);
  free(tv);
}

int
remote_tv_command ( remote_tv_t *tv, const char *cmd, uint32_t arg )
{
  const int key = remote_key_find(cmd) >= 0;
  remote_cmd_t *c, *next;
  int same = 0, r = 0;

  if (!key && strcmp(cmd, "on") && strcmp(cmd, "off") && strcmp(cmd, "pair") &&
      strcmp(cmd, "channel") && strcmp(cmd, "recording") &&
      strcmp(cmd, "recording_start") && strcmp(cmd, "audio") &&
      strcmp(cmd, "subtitle"))
    return EINVAL;
  tvh_mutex_lock(&tv->lock);
  for (c = TAILQ_FIRST(&tv->cmds); c; c = next) {
    next = TAILQ_NEXT(c, link);
    if (key) {
      same += !strcmp(c->name, cmd);
    } else if (remote_key_find(c->name) >= 0) {
      /* what somebody asks for now counts, not the keys before it */
      TAILQ_REMOVE(&tv->cmds, c, link);
      tv->ncmds--;
      free(c);
    }
  }
  if (tv->ncmds >= CMD_MAX) {
    r = EAGAIN;
  } else if (same < KEY_REPEAT || !strncmp(cmd, "number", 6)) {
    c = calloc(1, sizeof(*c));
    strlcpy(c->name, cmd, sizeof(c->name));
    c->arg = arg;
    c->queued = getmonoclock();
    TAILQ_INSERT_TAIL(&tv->cmds, c, link);
    tv->ncmds++;
    tvh_cond_signal(&tv->cond, 0);
  }
  tvh_mutex_unlock(&tv->lock);
  return r;
}

int
remote_tv_in_front ( remote_tv_t *tv )
{
  int r;

  tvh_mutex_lock(&tv->lock);
  r = tv->power == POWER_ON && tv->app[0] && !strcmp(tv->app, tv->conf.app);
  tvh_mutex_unlock(&tv->lock);
  return r;
}

void
remote_tv_status ( remote_tv_t *tv, htsmsg_t *out, int looked )
{
  static const char *const powers[] = { "unknown", "off", "on" };

  tvh_mutex_lock(&tv->lock);
  if (looked) {
    tv->looked = getmonoclock();
    tvh_cond_signal(&tv->cond, 0);
  }
  htsmsg_add_str(out, "power", tv->starting ? "starting" : powers[tv->power]);
  if (tv->conf.kind == REMOTE_KIND_SAMSUNG) {
    htsmsg_add_bool(out, "samsung", 1);
    /* without it only the power key is missing */
    if (!tv->conf.key[0])
      htsmsg_add_bool(out, "needsPair", 1);
  } else if (tv->conf.kind == REMOTE_KIND_TVF) {
    htsmsg_add_bool(out, "tvfOnly", 1);
  }
  if (tv->paired >= 0)
    htsmsg_add_bool(out, "paired", tv->paired);
  if (tv->pairing)
    htsmsg_add_bool(out, "pairing", 1);
  if (tv->app[0]) {
    htsmsg_add_str(out, "app", tv->app);
    htsmsg_add_bool(out, "tvf", !strcmp(tv->app, tv->conf.app));
  }
  if (tv->tvf)
    htsmsg_add_msg(out, "play", htsmsg_copy(tv->tvf));
  if (tv->tvf_problem && tv->power == POWER_ON)
    htsmsg_add_str(out, "tvfProblem", tv->tvf_problem);
  if (tv->volume >= 0)
    htsmsg_add_u32(out, "volume", tv->volume);
  if (tv->muted >= 0)
    htsmsg_add_bool(out, "muted", tv->muted);
  if (tv->msg_seq) {
    htsmsg_add_u32(out, "msgSeq", tv->msg_seq);
    htsmsg_add_str(out, "msg", tv->msg);
  }
  tvh_mutex_unlock(&tv->lock);
}
