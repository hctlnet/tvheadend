/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 *  Remote control - one TV
 *
 *  Each TV has a thread, as every step can block: connecting, asking, waking.
 *  It talks to the TV only while somebody has the page open or a command is
 *  under way, otherwise the connections are closed and it sleeps.
 */
#include "remote_private.h"
#include "tvhlog.h"

#define LOOKED_TIMEOUT   15            /* s without the page: stop asking the TV */
#define POLL_MS          2000
#define PENDING_POLL_MS  700
#define PENDING_TIMEOUT  70            /* s from switching on to the picture */
#define LAUNCH_AGAIN     12            /* s until TVF is started once more */
#define CONFIRM_TIME     6             /* s for a channel to show up after opening it */
#define CMD_MAX          32

enum { POWER_UNKNOWN, POWER_OFF, POWER_ON };
enum { OPEN_NONE, OPEN_CHANNEL, OPEN_RECORDING, OPEN_RECORDING_START };

typedef struct remote_cmd {
  TAILQ_ENTRY(remote_cmd) link;
  char     name[24];
  uint32_t arg;
} remote_cmd_t;

/* the last request that needs the TV on; a newer one replaces it */
typedef struct remote_pending {
  int      active;
  int      kind;                       /* OPEN_xxx */
  uint32_t id;
  int      cold;                       /* the TV or TVF had to be started */
  int      sent;                       /* times opened */
  int64_t  until;
  int64_t  launched;
  int64_t  opened;
  int64_t  woken;
} remote_pending_t;

struct remote_tv {
  char              uuid[UUID_HEX_SIZE];
  pthread_t         thread;
  tvh_mutex_t       lock;              /* all below */
  tvh_cond_t        cond;
  int               stop;
  int               conf_gen;
  remote_tv_conf_t  conf;
  TAILQ_HEAD(, remote_cmd) cmds;
  int               ncmds;
  int64_t           looked;
  void            (*key_changed)(const char *uuid, const char *key);

  /* what the page shows */
  int               power;
  int               paired;            /* -1 = not known yet */
  int               pairing;
  int               starting;
  char              app[128];
  htsmsg_t         *tvf;               /* what TVF plays */
  const char       *tvf_problem;       /* why that is not known */
  int               volume;            /* -1 = the TV does not know */
  int               muted;             /* -1 = the TV does not know */
  uint32_t          msg_seq;
  char              msg[32];
};

/* only for the thread */
typedef struct remote_worker {
  remote_tv_t      *tv;
  remote_tv_conf_t  conf;
  int               conf_gen;
  remote_tvf_t      tvf;
  remote_ssap_t     ssap;
  remote_pending_t  pending;
  int64_t           next_open;
  int               power;
  int               paired;
  int               silent;            /* polls TVF did not answer */
  int               no_state;          /* TVF does not have TVF.GetState */
  char              app[128];
} remote_worker_t;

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
  dst->app          = strdup(src->app ?: "");
  dst->tvf_username = strdup(src->tvf_username ?: "");
  dst->tvf_password = strdup(src->tvf_password ?: "");
  dst->tvf_port     = src->tvf_port;
}

void
remote_tv_conf_free ( remote_tv_conf_t *c )
{
  free(c->name);
  free(c->address);
  free(c->mac);
  free(c->users);
  free(c->key);
  free(c->app);
  free(c->tvf_username);
  free(c->tvf_password);
  memset(c, 0, sizeof(*c));
}

/* **************************************************************************
 * Thread
 * *************************************************************************/

static void
worker_message ( remote_worker_t *w, const char *code )
{
  tvhinfo(LS_REMOTE, "%s: %s", w->conf.name, code);
  tvh_mutex_lock(&w->tv->lock);
  w->tv->msg_seq++;
  strlcpy(w->tv->msg, code, sizeof(w->tv->msg));
  tvh_mutex_unlock(&w->tv->lock);
}

static void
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

static int
worker_in_front ( remote_worker_t *w )
{
  return !strcmp(w->app, w->conf.app);
}

/* now: do not wait after the last failed attempt */
static int
worker_ssap ( remote_worker_t *w, int now )
{
  char key[256];
  int r;

  if (w->ssap.registered)
    return 0;
  if (!w->conf.key[0]) {
    w->paired = 0;
    return -1;
  }
  if (!now && mclk() < w->next_open)
    return -1;
  if (remote_ssap_open(&w->ssap, w->conf.address)) {
    w->power = POWER_OFF;
    w->app[0] = '\0';
    w->next_open = mclk() + sec2mono(2);
    return -1;
  }
  strlcpy(key, w->conf.key, sizeof(key));
  r = remote_ssap_register(&w->ssap, key, sizeof(key), 0);
  if (r == REMOTE_PAIR_OK) {
    w->paired = 1;
    return 0;
  }
  if (r == REMOTE_PAIR_REFUSED)
    w->paired = 0;
  w->next_open = mclk() + sec2mono(r == REMOTE_PAIR_REFUSED ? 30 : 3);
  return -1;
}

static int
ssap_ok ( htsmsg_t *m )
{
  return m && htsmsg_get_bool_or_default(m, "returnValue", 1);
}

static void
worker_poll_tv ( remote_worker_t *w )
{
  htsmsg_t *m, *v;
  const char *s;
  int muted = -1;
  int64_t volume = -1;

  if (worker_ssap(w, 0))
    return;

  if ((m = remote_ssap_request(&w->ssap, "ssap://com.webos.service.tvpower/power/getPowerState", NULL)) == NULL)
    return;
  s = htsmsg_get_str(m, "state");
  /* "Screen Off" is on: radio plays, the panel rests. Without the service
   * (old TVs) one that answers is on */
  if (!ssap_ok(m) || s == NULL)
    w->power = POWER_ON;
  else
    w->power = !strcmp(s, "Active") || !strcmp(s, "Screen Off") ||
               !strcmp(s, "Screen Saver") ? POWER_ON : POWER_OFF;
  htsmsg_destroy(m);
  if (w->power != POWER_ON) {
    w->app[0] = '\0';
    return;
  }

  if ((m = remote_ssap_request(&w->ssap, "ssap://com.webos.applicationManager/getForegroundAppInfo", NULL)) == NULL)
    return;
  strlcpy(w->app, ssap_ok(m) ? htsmsg_get_str(m, "appId") ?: "" : "", sizeof(w->app));
  /* TVF may have been updated while it was closed */
  if (!worker_in_front(w))
    w->no_state = 0;
  htsmsg_destroy(m);

  if ((m = remote_ssap_request(&w->ssap, "ssap://audio/getVolume", NULL)) == NULL)
    return;
  if (ssap_ok(m)) {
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

static void
tvf_add_call ( htsmsg_t *l, const char *method, const char *const *props )
{
  htsmsg_t *m = htsmsg_create_map(), *p = htsmsg_create_map(), *a;

  if (props) {
    a = htsmsg_create_list();
    for (; *props; props++)
      htsmsg_add_str(a, NULL, *props);
    htsmsg_add_u32(p, "playerid", 1);
    htsmsg_add_msg(p, "properties", a);
  }
  htsmsg_add_str(m, "method", method);
  htsmsg_add_msg(m, "params", p);
  htsmsg_add_msg(l, NULL, m);
}

/* what TVF plays: { type, id, title, speed, percentage[, state] } */
static htsmsg_t *
worker_poll_tvf ( remote_worker_t *w )
{
  static const char *const p_item[] = { "title", NULL };
  static const char *const p_prop[] = { "speed", "percentage", "time", "totaltime", NULL };
  htsmsg_t *l = htsmsg_create_list(), *res, *out, *m, *r;
  const char *s;
  uint32_t u32;
  double d;

  tvf_add_call(l, "Player.GetItem", p_item);
  tvf_add_call(l, "Player.GetProperties", p_prop);
  if (!w->no_state)
    tvf_add_call(l, "TVF.GetState", NULL);
  res = remote_tvf_call(&w->tvf, l);
  if (res == NULL)
    return NULL;
  out = htsmsg_create_map();
  if ((m = htsmsg_get_map_in_list(res, 1)) != NULL &&
      (r = htsmsg_get_map(m, "result")) != NULL &&
      (r = htsmsg_get_map(r, "item")) != NULL) {
    htsmsg_add_str2(out, "type", htsmsg_get_str(r, "type"));
    htsmsg_add_u32(out, "id", htsmsg_get_u32_or_default(r, "id", 0));
    if ((s = htsmsg_get_str(r, "title")) != NULL)
      htsmsg_add_str(out, "title", s);
  }
  if ((m = htsmsg_get_map_in_list(res, 2)) != NULL &&
      (r = htsmsg_get_map(m, "result")) != NULL) {
    if (!htsmsg_get_u32(r, "speed", &u32))
      htsmsg_add_u32(out, "speed", u32);
    if (!htsmsg_get_dbl(r, "percentage", &d))
      htsmsg_add_u32(out, "percentage", MINMAX(d, 0, 100));
  }
  /* what the keys of an open HbbTV application do; not every TVF tells */
  if (!w->no_state && (m = htsmsg_get_map_in_list(res, 3)) != NULL) {
    if ((r = htsmsg_get_map(m, "result")) != NULL)
      htsmsg_add_msg(out, "state", htsmsg_copy(r));
    else
      w->no_state = 1;
  }
  htsmsg_destroy(res);
  return out;
}

static int
worker_launch ( remote_worker_t *w )
{
  htsmsg_t *m = htsmsg_create_map();
  int ok;

  htsmsg_add_str(m, "id", w->conf.app);
  m = remote_ssap_request(&w->ssap, "ssap://system.launcher/launch", m);
  ok = ssap_ok(m);
  htsmsg_destroy(m);
  return ok ? 0 : -1;
}

static void
worker_poll ( remote_worker_t *w )
{
  htsmsg_t *m = NULL, *old;

  worker_poll_tv(w);
  /* TVF brings itself to the front if it is asked shortly after the TV was
   * switched on. So ask only while it is there anyway, or has to be */
  if (w->power == POWER_ON && w->paired == 1 && worker_in_front(w))
    m = worker_poll_tvf(w);
  tvh_mutex_lock(&w->tv->lock);
  old = w->tv->tvf;
  w->tv->tvf = m;
  /* it takes a while to start: only complain about a longer silence */
  w->silent = m || w->power != POWER_ON || w->paired != 1 || !worker_in_front(w) ? 0 : w->silent + 1;
  w->tv->tvf_problem = !w->silent ? NULL : w->tvf.denied ? "login" : w->silent > 6 ? "silent" : NULL;
  tvh_mutex_unlock(&w->tv->lock);
  htsmsg_destroy(old);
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
  p->until = mclk() + sec2mono(PENDING_TIMEOUT);
  if (!was) {
    p->active = 1;
    p->cold = 0;
    p->launched = p->woken = 0;
  }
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
  htsmsg_t *m = worker_poll_tvf(w);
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

static void
worker_pending_step ( remote_worker_t *w )
{
  remote_pending_t *p = &w->pending;
  int64_t now = mclk();
  htsmsg_t *m;
  int r;

  if (now > p->until) {
    worker_message(w, w->power == POWER_ON ? "tvf_timeout" : "wake_timeout");
    p->active = 0;
    return;
  }

  if (w->power != POWER_ON) {
    p->cold = 1;
    if (now >= p->woken + sec2mono(2) || !p->woken) {
      remote_wake(w->conf.mac, w->conf.address);
      p->woken = now;
    }
    w->next_open = 0;
    worker_poll_tv(w);
    if (w->power != POWER_ON)
      return;
  }

  /* the quick way: TVF runs and takes it, also to the front */
  if (p->kind != OPEN_NONE && !p->opened) {
    r = worker_open(w);
    if (r > 0 || w->tvf.denied) {
      worker_message(w, r > 0 ? "not_found" : "tvf_login");
      p->active = 0;
      return;
    }
    if (r == 0) {
      p->opened = mclk();
      p->sent++;
      if (!p->cold && worker_in_front(w) && p->kind != OPEN_RECORDING_START) {
        p->active = 0;
        return;
      }
    }
  }

  if (p->kind == OPEN_NONE && worker_in_front(w)) {
    p->active = 0;
    return;
  }

  if (p->opened) {
    /* a TVF that has just started may still be loading its channels */
    if (worker_confirmed(w)) {
      /* it may do so behind another app or an input: not done before it is
       * the one to be seen */
      worker_poll_tv(w);
      if (!worker_in_front(w)) {
        if (now >= p->launched + sec2mono(3)) {
          p->launched = now;
          worker_launch(w);
        }
        return;
      }
      /* TVF goes on where the recording was left */
      if (p->kind == OPEN_RECORDING_START) {
        m = htsmsg_create_map();
        htsmsg_add_u32(m, "playerid", 1);
        htsmsg_add_u32(m, "value", 0);
        remote_tvf_do(&w->tvf, "Player.Seek", m);
      }
      p->active = 0;
    } else if (p->sent >= 3) {
      p->active = 0;
    } else if (now >= p->opened + sec2mono(CONFIRM_TIME)) {
      p->opened = 0;
    }
    return;
  }

  p->cold = 1;
  if (!p->launched || now >= p->launched + sec2mono(LAUNCH_AGAIN)) {
    p->launched = now;
    if (worker_ssap(w, 1) == 0)
      worker_launch(w);
  } else {
    worker_poll_tv(w);
  }
}

static void
worker_pair ( remote_worker_t *w )
{
  char key[256] = "";
  int r = REMOTE_PAIR_ERROR;

  tvh_mutex_lock(&w->tv->lock);
  w->tv->pairing = 1;
  tvh_mutex_unlock(&w->tv->lock);
  if (remote_ssap_open(&w->ssap, w->conf.address) == 0)
    r = remote_ssap_register(&w->ssap, key, sizeof(key), 1);
  if (r == REMOTE_PAIR_OK && key[0]) {
    w->paired = 1;
    free(w->conf.key);
    w->conf.key = strdup(key);
    tvh_mutex_lock(&w->tv->lock);
    free(w->tv->conf.key);
    w->tv->conf.key = strdup(key);
    tvh_mutex_unlock(&w->tv->lock);
    w->tv->key_changed(w->tv->uuid, key);
    worker_message(w, "pair_ok");
  } else {
    worker_message(w, r == REMOTE_PAIR_REFUSED ? "pair_refused" : "not_reachable");
  }
  tvh_mutex_lock(&w->tv->lock);
  w->tv->pairing = 0;
  tvh_mutex_unlock(&w->tv->lock);
}

/* name: as TVF knows it, button: as the TV knows it, NULL = has none */
static const struct {
  const char *name;
  const char *button;
  int         tv;                      /* always the TV's own */
} remote_keys[] = {
  { "up", "UP" }, { "down", "DOWN" }, { "left", "LEFT" }, { "right", "RIGHT" },
  { "select", "ENTER" }, { "back", "BACK" }, { "info", "INFO" },
  { "red", "RED" }, { "green", "GREEN" }, { "yellow", "YELLOW" }, { "blue", "BLUE" },
  { "channelup", "CHANNELUP" }, { "channeldown", "CHANNELDOWN" },
  { "playpause", "PLAY" }, { "play", "PLAY" }, { "pause", "PAUSE" },
  { "stop", "STOP" }, { "rewind", "REWIND" }, { "fastforward", "FASTFORWARD" },
  { "number0", "0" }, { "number1", "1" }, { "number2", "2" }, { "number3", "3" },
  { "number4", "4" }, { "number5", "5" }, { "number6", "6" }, { "number7", "7" },
  { "number8", "8" }, { "number9", "9" },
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
worker_key ( remote_worker_t *w, int k )
{
  static const char *const uris[] = { "ssap://audio/volumeUp", "ssap://audio/volumeDown" };
  htsmsg_t *m;

  if (!remote_keys[k].tv && worker_in_front(w)) {
    m = htsmsg_create_map();
    htsmsg_add_str(m, "action", remote_keys[k].name);
    if (remote_tvf_do(&w->tvf, "Input.ExecuteAction", m) == 0)
      return;
  }
  if (worker_ssap(w, 1)) {
    worker_message(w, w->paired ? "not_reachable" : "not_paired");
    return;
  }
  /* the button first: it is what a receiver behind the TV gets, too */
  if (remote_ssap_button(&w->ssap, remote_keys[k].button) == 0)
    return;
  if (!strncmp(remote_keys[k].name, "volume", 6) && worker_ssap(w, 1) == 0) {
    m = remote_ssap_request(&w->ssap, uris[!strcmp(remote_keys[k].name, "volumedown")], NULL);
    if (ssap_ok(m)) {
      htsmsg_destroy(m);
      return;
    }
    htsmsg_destroy(m);
  }
  worker_message(w, "failed");
}

static void
worker_command ( remote_worker_t *w, const remote_cmd_t *c )
{
  htsmsg_t *m;
  int k;

  if (!strcmp(c->name, "pair")) {
    worker_pair(w);
  } else if (!strcmp(c->name, "off")) {
    w->pending.active = 0;
    if (worker_ssap(w, 1)) {
      worker_message(w, w->paired ? "not_reachable" : "not_paired");
      return;
    }
    m = remote_ssap_request(&w->ssap, "ssap://system/turnOff", NULL);
    if (ssap_ok(m) || m == NULL) {     /* may well hang up instead */
      w->power = POWER_OFF;
      w->app[0] = '\0';
      w->next_open = mclk() + sec2mono(3);
      remote_ssap_close(&w->ssap);
    } else {
      worker_message(w, "failed");
    }
    htsmsg_destroy(m);
  } else if (!strcmp(c->name, "on")) {
    worker_pend(w, OPEN_NONE, 0);
  } else if (!strcmp(c->name, "channel")) {
    worker_pend(w, OPEN_CHANNEL, c->arg);
  } else if (!strcmp(c->name, "recording")) {
    worker_pend(w, OPEN_RECORDING, c->arg);
  } else if (!strcmp(c->name, "recording_start")) {
    worker_pend(w, OPEN_RECORDING_START, c->arg);
  } else if ((k = remote_key_find(c->name)) >= 0) {
    worker_key(w, k);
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
  strlcpy(w->tvf.address, w->conf.address, sizeof(w->tvf.address));
  strlcpy(w->tvf.username, w->conf.tvf_username, sizeof(w->tvf.username));
  strlcpy(w->tvf.password, w->conf.tvf_password, sizeof(w->tvf.password));
  w->tvf.port = w->conf.tvf_port;
  w->power = POWER_UNKNOWN;
  w->paired = w->conf.key[0] ? -1 : 0;
  w->next_open = 0;
  w->no_state = 0;
  w->app[0] = '\0';
  w->pending.active = 0;
}

static void *
remote_tv_thread ( void *aux )
{
  remote_worker_t w = { .tv = aux };
  remote_tv_t *tv = aux;
  remote_cmd_t *c;
  int64_t next = 0;
  int looked;

  remote_ssap_reset(&w.ssap);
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
      worker_command(&w, c);
      free(c);
      if (w.pending.active)
        worker_pending_step(&w);
      worker_publish(&w);
      next = mclk() + ms2mono(250);    /* see soon what came of it */
      tvh_mutex_lock(&tv->lock);
      continue;
    }
    looked = tv->looked && mclk() < tv->looked + sec2mono(LOOKED_TIMEOUT);
    if (!looked && !w.pending.active) {
      if (w.ssap.registered) {
        tvh_mutex_unlock(&tv->lock);
        remote_ssap_close(&w.ssap);
        tvh_mutex_lock(&tv->lock);
        continue;
      }
      next = 0;
      tvh_cond_wait(&tv->cond, &tv->lock);
      continue;
    }
    if (mclk() < next) {
      tvh_cond_timedwait(&tv->cond, &tv->lock, next);
      continue;
    }
    tvh_mutex_unlock(&tv->lock);
    if (w.pending.active)
      worker_pending_step(&w);
    else
      worker_poll(&w);
    worker_publish(&w);
    next = mclk() + ms2mono(w.pending.active ? PENDING_POLL_MS : POLL_MS);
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
                  void (*key_changed)(const char *uuid, const char *key) )
{
  remote_tv_t *tv = calloc(1, sizeof(*tv));

  strlcpy(tv->uuid, uuid, sizeof(tv->uuid));
  tvh_mutex_init(&tv->lock, NULL);
  tvh_cond_init(&tv->cond, 1);
  TAILQ_INIT(&tv->cmds);
  remote_tv_conf_copy(&tv->conf, conf);
  tv->key_changed = key_changed;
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
  tvh_cond_signal(&tv->cond, 0);
  tvh_mutex_unlock(&tv->lock);
}

void
remote_tv_stop ( remote_tv_t *tv )
{
  remote_cmd_t *c;

  tvh_mutex_lock(&tv->lock);
  tv->stop = 1;
  tvh_cond_signal(&tv->cond, 0);
  tvh_mutex_unlock(&tv->lock);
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
  remote_cmd_t *c;
  int r = 0;

  if (strcmp(cmd, "on") && strcmp(cmd, "off") && strcmp(cmd, "pair") &&
      strcmp(cmd, "channel") && strcmp(cmd, "recording") &&
      strcmp(cmd, "recording_start") && remote_key_find(cmd) < 0)
    return EINVAL;
  tvh_mutex_lock(&tv->lock);
  if (tv->ncmds >= CMD_MAX) {
    r = EAGAIN;
  } else {
    c = calloc(1, sizeof(*c));
    strlcpy(c->name, cmd, sizeof(c->name));
    c->arg = arg;
    TAILQ_INSERT_TAIL(&tv->cmds, c, link);
    tv->ncmds++;
    tvh_cond_signal(&tv->cond, 0);
  }
  tvh_mutex_unlock(&tv->lock);
  return r;
}

void
remote_tv_status ( remote_tv_t *tv, htsmsg_t *out, int looked )
{
  static const char *const powers[] = { "unknown", "off", "on" };

  tvh_mutex_lock(&tv->lock);
  if (looked) {
    tv->looked = mclk();
    tvh_cond_signal(&tv->cond, 0);
  }
  htsmsg_add_str(out, "power", tv->starting ? "starting" : powers[tv->power]);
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
