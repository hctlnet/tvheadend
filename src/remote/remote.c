/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 *  Remote control for TVs running TVF
 *
 *  The page is at /remote/, its files are in src/webui/static-remote. What it
 *  needs from tvheadend itself (guide of a channel, recordings) it takes from
 *  the common API; here is the list of the TVs, the commands to them and the
 *  channel list with now and next in one piece.
 */
#include <ctype.h>
#include "tvheadend.h"
#include "access.h"
#include "api.h"
#include "channels.h"
#include "dvr/dvr.h"
#include "epg.h"
#include "htsmsg_json.h"
#include "http.h"
#include "imagecache.h"
#include "remote.h"
#include "remote_private.h"
#include "settings.h"
#include "webui/webui.h"

#define REMOTE_STATIC   "src/webui/static-remote"
#define REMOTE_TVF_PORT 8080
#define REMOTE_TVF_APP  "com.lsd.tvf"

typedef struct remote_entry {
  TAILQ_ENTRY(remote_entry) link;
  char              uuid[UUID_HEX_SIZE];
  remote_tv_conf_t  conf;
  remote_tv_t      *tv;
} remote_entry_t;

static TAILQ_HEAD(, remote_entry) remote_entries;
static tvh_mutex_t remote_lock;        /* the list; not taken with global_lock held */

/* **************************************************************************
 * Configuration
 * *************************************************************************/

static const char *const remote_kinds[] = {
  [REMOTE_KIND_LG] = "lg", [REMOTE_KIND_SAMSUNG] = "samsung", [REMOTE_KIND_TVF] = "tvf"
};

static int
remote_kind ( const char *str )
{
  int i;

  for (i = 0; str && i < ARRAY_SIZE(remote_kinds); i++)
    if (!strcmp(remote_kinds[i], str))
      return i;
  return -1;
}

/* The users of a TV are kept one per line: all else may be part of a name */
static htsmsg_t *
remote_users_list ( const char *users )
{
  htsmsg_t *l = htsmsg_create_list();
  char *s, *save = NULL, *buf = tvh_strdupa(users);

  for (s = strtok_r(buf, "\n", &save); s; s = strtok_r(NULL, "\n", &save))
    htsmsg_add_str(l, NULL, s);
  return l;
}

/* a list of names, or as it was at first: one string with commas. Returns NULL
 * if it is not understood: no users would mean everybody */
static char *
remote_users_get ( htsmsg_t *m, const char *key )
{
  htsmsg_t *l = htsmsg_get_list(m, key);
  const char *s = l ? NULL : htsmsg_get_str(m, key);
  htsbuf_queue_t q;
  htsmsg_field_t *f;
  char *buf, *n, *t, *save = NULL;
  int count = 0, empty = 1;

  if (l == NULL && s == NULL)
    return NULL;
  htsbuf_queue_init(&q, 0);
  if (l) {
    HTSMSG_FOREACH(f, l) {
      empty = 0;
      s = htsmsg_field_get_str(f);
      if (strempty(s) || strchr(s, '\n')) {
        count = 0;
        break;
      }
      htsbuf_qprintf(&q, "%s%s", count++ ? "\n" : "", s);
    }
  } else {
    empty = *s == '\0';
    buf = tvh_strdupa(s);
    for (n = strtok_r(buf, ",\n", &save); n; n = strtok_r(NULL, ",\n", &save)) {
      while (*n == ' ')
        n++;
      for (t = n + strlen(n); t > n && t[-1] == ' '; )
        *--t = '\0';
      if (*n)
        htsbuf_qprintf(&q, "%s%s", count++ ? "\n" : "", n);
    }
  }
  buf = count || empty ? htsbuf_to_string(&q) : NULL;
  htsbuf_queue_flush(&q);
  return buf;
}

static void
remote_save ( remote_entry_t *e )
{
  htsmsg_t *m = htsmsg_create_map();
  char *s, *users = tvh_strdupa(e->conf.users);

  htsmsg_add_str(m, "name", e->conf.name);
  htsmsg_add_str(m, "address", e->conf.address);
  htsmsg_add_str(m, "mac", e->conf.mac);
  /* "users" is for versions that do not know the list: without it they would
   * let everybody in */
  for (s = users; (s = strchr(s, '\n')) != NULL; )
    *s = ',';
  htsmsg_add_str(m, "users", users);
  htsmsg_add_msg(m, "userlist", remote_users_list(e->conf.users));
  htsmsg_add_str(m, "key", e->conf.key);
  htsmsg_add_str(m, "cert", e->conf.cert);
  htsmsg_add_bool(m, "pin", e->conf.pin);
  htsmsg_add_str(m, "app", e->conf.app);
  htsmsg_add_u32(m, "tvf_port", e->conf.tvf_port);
  htsmsg_add_str(m, "kind", remote_kinds[e->conf.kind]);
  htsmsg_add_bool(m, "mac_learned", e->conf.mac_learned);
  htsmsg_add_str(m, "tvf_username", e->conf.tvf_username);
  htsmsg_add_str(m, "tvf_password", e->conf.tvf_password);
  hts_settings_save(m, "remote/tvs/%s", e->uuid);
  htsmsg_destroy(m);
}

static remote_entry_t *
remote_find ( const char *uuid )
{
  remote_entry_t *e;

  if (uuid)
    TAILQ_FOREACH(e, &remote_entries, link)
      if (!strcmp(e->uuid, uuid))
        return e;
  return NULL;
}

/* what is said about another TV than the one that is there now does not count */
static void
remote_learned ( const char *uuid, const remote_tv_conf_t *conf )
{
  remote_entry_t *e;

  tvh_mutex_lock(&remote_lock);
  if ((e = remote_find(uuid)) != NULL && e->conf.kind == conf->kind &&
      !strcmp(e->conf.address, conf->address)) {
    tvh_str_set(&e->conf.key, conf->key);
    tvh_str_set(&e->conf.cert, conf->cert);
    if (!e->conf.mac[0] || e->conf.mac_learned) {
      tvh_str_set(&e->conf.mac, conf->mac);
      e->conf.mac_learned = conf->mac_learned;
    }
    remote_save(e);
  }
  tvh_mutex_unlock(&remote_lock);
}

static void
remote_load ( void )
{
  htsmsg_t *l, *m;
  htsmsg_field_t *f;
  remote_entry_t *e;
  remote_tv_conf_t c;
  char *users;

  if ((l = hts_settings_load("remote/tvs")) == NULL)
    return;
  HTSMSG_FOREACH(f, l) {
    if ((m = htsmsg_get_map_by_field(f)) == NULL ||
        !uuid_hexvalid(htsmsg_field_name(f)))
      continue;
    c.name         = (char *)htsmsg_get_str(m, "name");
    c.address      = (char *)htsmsg_get_str(m, "address");
    c.mac          = (char *)htsmsg_get_str(m, "mac");
    users          = remote_users_get(m, "userlist") ?: remote_users_get(m, "users");
    if (users == NULL && htsmsg_field_find(m, "users") != NULL)
      users        = strdup("\n");     /* not understood: nobody but administrators */
    c.users        = users;
    c.cert         = (char *)htsmsg_get_str(m, "cert");
    c.pin          = htsmsg_get_bool_or_default(m, "pin", 0);
    c.key          = (char *)htsmsg_get_str(m, "key");
    c.app          = (char *)htsmsg_get_str(m, "app") ?: (char *)REMOTE_TVF_APP;
    c.tvf_username = (char *)htsmsg_get_str(m, "tvf_username");
    c.tvf_password = (char *)htsmsg_get_str(m, "tvf_password");
    c.tvf_port     = htsmsg_get_u32_or_default(m, "tvf_port", REMOTE_TVF_PORT);
    c.kind         = remote_kind(htsmsg_get_str(m, "kind"));
    if (c.kind < 0)                    /* as it was written at first */
      c.kind = !htsmsg_get_bool_or_default(m, "tvf_only", 0) ? REMOTE_KIND_LG :
               htsmsg_get_bool_or_default(m, "samsung", 0) ? REMOTE_KIND_SAMSUNG : REMOTE_KIND_TVF;
    c.mac_learned  = htsmsg_get_bool_or_default(m, "mac_learned", 0);
    e = calloc(1, sizeof(*e));
    strlcpy(e->uuid, htsmsg_field_name(f), sizeof(e->uuid));
    remote_tv_conf_copy(&e->conf, &c);
    free(users);
    e->tv = remote_tv_start(e->uuid, &e->conf, remote_learned);
    TAILQ_INSERT_TAIL(&remote_entries, e, link);
  }
  htsmsg_destroy(l);
}

static int
remote_is_admin ( access_t *perm )
{
  return access_verify2(perm, ACCESS_ADMIN) == 0;
}

/* may this user control the TV? */
static int
remote_allowed ( remote_entry_t *e, access_t *perm )
{
  char *users, *s, *save = NULL;
  int r = 0;

  if (!e->conf.users[0] || remote_is_admin(perm))
    return 1;
  if (strempty(perm->aa_username))
    return 0;
  users = tvh_strdupa(e->conf.users);
  for (s = strtok_r(users, "\n", &save); s && !r; s = strtok_r(NULL, "\n", &save))
    r = !strcmp(s, perm->aa_username);
  return r;
}

/* **************************************************************************
 * API
 * *************************************************************************/

static int
api_remote_status
  ( access_t *perm, void *opaque, const char *op, htsmsg_t *args, htsmsg_t **resp )
{
  htsmsg_t *l = htsmsg_create_list(), *m;
  remote_entry_t *e;

  tvh_mutex_lock(&remote_lock);
  TAILQ_FOREACH(e, &remote_entries, link) {
    if (!remote_allowed(e, perm))
      continue;
    m = htsmsg_create_map();
    htsmsg_add_str(m, "uuid", e->uuid);
    htsmsg_add_str(m, "name", e->conf.name);
    remote_tv_status(e->tv, m, 1);
    htsmsg_add_msg(l, NULL, m);
  }
  tvh_mutex_unlock(&remote_lock);
  *resp = htsmsg_create_map();
  htsmsg_add_s64(*resp, "now", gclk());
  htsmsg_add_bool(*resp, "admin", remote_is_admin(perm));
  htsmsg_add_bool(*resp, "recorder", access_verify2(perm, ACCESS_RECORDER) == 0);
  htsmsg_add_msg(*resp, "tvs", l);
  return 0;
}

/* channel or recording as TVF counts them */
static int
remote_resolve ( access_t *perm, const char *cmd, const char *id, uint32_t *arg )
{
  channel_t *ch;
  dvr_entry_t *de;
  int64_t num;
  int r = 0;

  tvh_mutex_lock(&global_lock);
  if (!strcmp(cmd, "channel")) {
    ch = channel_find_by_uuid(id);
    if (ch == NULL || !channel_access(ch, perm, 0)) {
      r = ENOENT;
    } else {
      num = channel_get_number(ch);
      if (num <= 0 || channel_get_minor(num))
        r = EINVAL;                    /* TVF has whole numbers only */
      *arg = channel_get_major(num);
    }
  } else {
    de = dvr_entry_find_by_uuid(id);
    if (access_verify2(perm, ACCESS_OR | ACCESS_RECORDER | ACCESS_HTSP_RECORDER) ||
        de == NULL || dvr_entry_verify(de, perm, 1))
      r = ENOENT;
    else
      *arg = idnode_get_short_uuid(&de->de_id);
  }
  tvh_mutex_unlock(&global_lock);
  return r;
}

static int
api_remote_command
  ( access_t *perm, void *opaque, const char *op, htsmsg_t *args, htsmsg_t **resp )
{
  const char *cmd = htsmsg_get_str(args, "cmd"), *id = htsmsg_get_str(args, "id");
  remote_entry_t *e;
  uint32_t arg = 0;
  int r;

  if (cmd == NULL)
    return EINVAL;
  if (!strcmp(cmd, "pair") && !remote_is_admin(perm))
    return EPERM;
  if (!strcmp(cmd, "channel") || !strncmp(cmd, "recording", 9)) {
    if (id == NULL)
      return EINVAL;
    if ((r = remote_resolve(perm, cmd, id, &arg)) != 0)
      return r;
  } else if (!strcmp(cmd, "audio") || !strcmp(cmd, "subtitle")) {
    if (id == NULL || !isdigit((unsigned char)id[0]))
      return EINVAL;
    arg = strtoul(id, NULL, 10);
  }
  tvh_mutex_lock(&remote_lock);
  e = remote_find(htsmsg_get_str(args, "tv"));
  if (e == NULL || !remote_allowed(e, perm))
    r = ENOENT;
  else
    r = remote_tv_command(e->tv, cmd, arg);
  tvh_mutex_unlock(&remote_lock);
  return r;
}

/* Reads the settings of TVF, or changes them: "values" (JSON) and "restart".
 * The answer is that of TVF or "error". What there is to set is up to TVF. For
 * administrators: it lasts, holds for everybody and may start TVF anew. */
static int
api_remote_tvf_settings
  ( access_t *perm, void *opaque, const char *op, htsmsg_t *args, htsmsg_t **resp )
{
  const char *lang = htsmsg_get_str(args, "language"), *str = htsmsg_get_str(args, "values");
  const int restart = htsmsg_get_bool_or_default(args, "restart", 0);
  const char *error = "silent";
  htsmsg_t *values = NULL, *call, *params, *list, *res, *m, *r;
  remote_entry_t *e;
  remote_tvf_t tvf = { .denied = 0 };
  int front = 0;

  if (str && ((values = htsmsg_json_deserialize(str)) == NULL || values->hm_islist)) {
    htsmsg_destroy(values);
    return EINVAL;
  }
  tvh_mutex_lock(&remote_lock);
  e = remote_find(htsmsg_get_str(args, "tv"));
  if (e && !remote_allowed(e, perm))
    e = NULL;
  if (e && (front = remote_tv_in_front(e->tv)) != 0) {
    strlcpy(tvf.address, e->conf.address, sizeof(tvf.address));
    strlcpy(tvf.username, e->conf.tvf_username, sizeof(tvf.username));
    strlcpy(tvf.password, e->conf.tvf_password, sizeof(tvf.password));
    tvf.port = e->conf.tvf_port;
  }
  tvh_mutex_unlock(&remote_lock);
  if (e == NULL) {
    htsmsg_destroy(values);
    return ENOENT;
  }
  *resp = htsmsg_create_map();
  if (!front) {
    htsmsg_destroy(values);
    htsmsg_add_str(*resp, "error", "closed");
    return 0;
  }
  params = htsmsg_create_map();
  call = htsmsg_create_map();
  if (values || restart) {
    htsmsg_add_str(call, "method", "TVF.SetSettings");
    if (values)
      htsmsg_add_msg(params, "values", values);
    htsmsg_add_bool(params, "restart", restart);
  } else {
    htsmsg_add_str(call, "method", "TVF.GetSettings");
    if (lang)
      htsmsg_add_str(params, "language", lang);
  }
  htsmsg_add_msg(call, "params", params);
  list = htsmsg_create_list();
  htsmsg_add_msg(list, NULL, call);
  res = remote_tvf_call(&tvf, list);     /* without a lock, this may take seconds */
  if (res && (m = htsmsg_get_map_in_list(res, 1)) != NULL) {
    if ((r = htsmsg_get_map(m, "result")) != NULL) {
      htsmsg_add_msg(*resp, "result", htsmsg_copy(r));
      error = NULL;
    } else if ((r = htsmsg_get_map(m, "error")) != NULL) {
      error = htsmsg_get_s32_or_default(r, "code", 0) == -32601 ? "old" : "refused";
    }
  }
  htsmsg_destroy(res);
  if (error)
    htsmsg_add_str(*resp, "error", error);
  return 0;
}

static void
remote_add_event ( htsmsg_t *out, const char *key, epg_broadcast_t *b,
                   const access_t *perm )
{
  const char *s;
  htsmsg_t *m;

  if (b == NULL)
    return;
  m = htsmsg_create_map();
  htsmsg_add_u32(m, "id", b->id);
  htsmsg_add_s64(m, "start", b->start);
  htsmsg_add_s64(m, "stop", b->stop);
  if ((s = epg_broadcast_get_title(b, perm->aa_lang)) != NULL)
    htsmsg_add_str(m, "title", s);
  htsmsg_add_msg(out, key, m);
}

/* Does the channel come with an HbbTV application? If it is being received,
 * what counts is the service in use: another one may differ */
static int
remote_has_hbbtv ( channel_t *ch )
{
  idnode_list_mapping_t *ilm;
  service_t *s;
  int any = 0, running = 0, app;

  LIST_FOREACH(ilm, &ch->ch_services, ilm_in2_link) {
    s = (service_t *)ilm->ilm_in1;
    tvh_mutex_lock(&s->s_stream_mutex);
    app = s->s_hbbtv != NULL;
    tvh_mutex_unlock(&s->s_stream_mutex);
    any |= app;
    if (s->s_status == SERVICE_RUNNING)
      running |= app ? 2 : 1;
  }
  return running ? running > 1 : any;
}

static int
api_remote_channels
  ( access_t *perm, void *opaque, const char *op, htsmsg_t *args, htsmsg_t **resp )
{
  const int recorder = access_verify2(perm, ACCESS_RECORDER) == 0;
  char buf[128], ibuf[64], logo[96], hash[65], ubuf[UUID_HEX_SIZE];
  htsmsg_field_t *f;
  htsmsg_t *l = htsmsg_create_list(), *tags = htsmsg_create_list(), *m, *t;
  channel_t **list, *ch;
  channel_tag_t **ctlist, *ct;
  idnode_list_mapping_t *ilm;
  dvr_entry_t *de;
  const char *s;
  int i, id, count;

  tvh_mutex_lock(&global_lock);
  ctlist = channel_tag_get_sorted_list(NULL, &count);
  for (i = 0; i < count; i++) {
    ct = ctlist[i];
    if (!channel_tag_access(ct, perm, 0))
      continue;
    m = htsmsg_create_map();
    htsmsg_add_uuid(m, "uuid", &ct->ct_id.in_uuid);
    htsmsg_add_str(m, "name", ct->ct_name ?: "");
    htsmsg_add_msg(tags, NULL, m);
  }
  free(ctlist);

  list = channel_get_sorted_list("numname", 0, &count);
  for (i = 0; i < count; i++) {
    ch = list[i];
    if (!channel_access(ch, perm, 0))
      continue;
    m = htsmsg_create_map();
    htsmsg_add_str(m, "uuid", idnode_uuid_as_str(&ch->ch_id, ubuf));
    if (channel_get_number(ch) > 0)
      htsmsg_add_str(m, "number", channel_get_number_as_str(ch, buf, sizeof(buf)));
    htsmsg_add_str(m, "name", channel_get_name(ch, ""));
    if (!strempty(s = channel_get_icon(ch)) &&
        (s = imagecache_get_propstr(s, ibuf, sizeof(ibuf))) != NULL) {
      if (sscanf(s, "imagecache/%d", &id) == 1)
        htsmsg_add_s32(m, "logo", id);
      else
        htsmsg_add_str(m, "icon", s);
    }
    t = htsmsg_create_list();
    LIST_FOREACH(ilm, &ch->ch_ctms, ilm_in2_link) {
      ct = (channel_tag_t *)ilm->ilm_in1;
      if (channel_tag_access(ct, perm, 0))
        htsmsg_add_uuid(t, NULL, &ct->ct_id.in_uuid);
    }
    htsmsg_add_msg(m, "tags", t);
    if (remote_has_hbbtv(ch))
      htsmsg_add_bool(m, "hbbtv", 1);
    remote_add_event(m, "now", ch->ch_epg_now, perm);
    remote_add_event(m, "next", ch->ch_epg_next, perm);
    if (recorder)
      LIST_FOREACH(de, &ch->ch_dvrs, de_channel_link)
        if (de->de_sched_state == DVR_RECORDING && !dvr_entry_verify(de, perm, 1)) {
          htsmsg_add_uuid(m, "rec", &de->de_id.in_uuid);
          break;
        }
    htsmsg_add_msg(l, NULL, m);
  }
  free(list);
  tvh_mutex_unlock(&global_lock);

  /* takes a while with many channels, so not under the lock */
  HTSMSG_FOREACH(f, l)
    if ((m = htsmsg_get_map_by_field(f)) != NULL && !htsmsg_get_s32(m, "logo", &id)) {
      remote_logo_hash(hash, id);
      snprintf(logo, sizeof(logo), "logo/%d-%s", id, hash);
      htsmsg_delete_field(m, "logo");
      htsmsg_add_str(m, "icon", logo);
    }

  *resp = htsmsg_create_map();
  htsmsg_add_s64(*resp, "now", gclk());
  htsmsg_add_msg(*resp, "tags", tags);
  htsmsg_add_msg(*resp, "channels", l);
  return 0;
}

static int
api_remote_tv_list
  ( access_t *perm, void *opaque, const char *op, htsmsg_t *args, htsmsg_t **resp )
{
  htsmsg_t *l = htsmsg_create_list(), *m;
  remote_entry_t *e;

  tvh_mutex_lock(&remote_lock);
  TAILQ_FOREACH(e, &remote_entries, link) {
    m = htsmsg_create_map();
    htsmsg_add_str(m, "uuid", e->uuid);
    htsmsg_add_str(m, "name", e->conf.name);
    htsmsg_add_str(m, "address", e->conf.address);
    htsmsg_add_str(m, "mac", e->conf.mac);
    htsmsg_add_msg(m, "users", remote_users_list(e->conf.users));
    htsmsg_add_u32(m, "tvf_port", e->conf.tvf_port);
    htsmsg_add_str(m, "kind", remote_kinds[e->conf.kind]);
    htsmsg_add_str(m, "tvf_username", e->conf.tvf_username);
    /* the secrets stay here */
    htsmsg_add_bool(m, "has_password", e->conf.tvf_password[0] != '\0');
    htsmsg_add_bool(m, "has_key", e->conf.key[0] != '\0');
    htsmsg_add_bool(m, "has_cert", e->conf.cert[0] != '\0');
    htsmsg_add_bool(m, "pin", e->conf.pin);
    htsmsg_add_msg(l, NULL, m);
  }
  tvh_mutex_unlock(&remote_lock);
  *resp = htsmsg_create_map();
  htsmsg_add_msg(*resp, "entries", l);
  return 0;
}

static void
remote_arg ( htsmsg_t *args, const char *key, char **dst )
{
  const char *s = htsmsg_get_str(args, key);
  if (s)
    tvh_str_set(dst, s);
}

static int
api_remote_tv_save
  ( access_t *perm, void *opaque, const char *op, htsmsg_t *args, htsmsg_t **resp )
{
  const char *uuid = htsmsg_get_str(args, "uuid"), *kind;
  remote_entry_t *e;
  remote_tv_conf_t c, def = { .app = (char *)REMOTE_TVF_APP, .tvf_port = REMOTE_TVF_PORT };
  const remote_tvf_t *tvf;             /* what fits there */
  tvh_uuid_t u;
  uint8_t mac[6];
  int64_t port;
  char *users = NULL;

  if (htsmsg_field_find(args, "users") && (users = remote_users_get(args, "users")) == NULL)
    return EINVAL;

  tvh_mutex_lock(&remote_lock);
  e = remote_find(uuid);
  if (!strempty(uuid) && e == NULL) {
    tvh_mutex_unlock(&remote_lock);
    free(users);
    return ENOENT;
  }
  remote_tv_conf_copy(&c, e ? &e->conf : &def);
  remote_arg(args, "name", &c.name);
  remote_arg(args, "address", &c.address);
  remote_arg(args, "mac", &c.mac);
  if (users) {
    free(c.users);
    c.users = users;
  }
  c.pin = htsmsg_get_bool_or_default(args, "pin", c.pin);
  remote_arg(args, "tvf_username", &c.tvf_username);
  remote_arg(args, "tvf_password", &c.tvf_password);
  if (!htsmsg_get_s64(args, "tvf_port", &port))
    c.tvf_port = port;
  if ((kind = htsmsg_get_str(args, "kind")) != NULL)
    c.kind = remote_kind(kind);
  if (!e || strcmp(c.mac, e->conf.mac))
    c.mac_learned = 0;
  if (!c.name[0] || !c.address[0] || strpbrk(c.address, "/@ \r\n") ||
      c.tvf_port <= 0 || c.tvf_port > 65535 || c.kind < 0 ||
      strlen(c.address) >= sizeof(tvf->address) ||
      strlen(c.tvf_username) >= sizeof(tvf->username) ||
      strlen(c.tvf_password) >= sizeof(tvf->password) ||
      (c.mac[0] && remote_mac_parse(c.mac, mac))) {
    remote_tv_conf_free(&c);
    tvh_mutex_unlock(&remote_lock);
    return EINVAL;
  }
  /* another TV: the key was not made for it */
  if (e && ((strcmp(c.address, e->conf.address) && strcmp(c.mac, e->conf.mac)) ||
            c.kind != e->conf.kind)) {
    tvh_str_set(&c.key, "");
    tvh_str_set(&c.cert, "");
  }
  if (e) {
    remote_tv_conf_free(&e->conf);
    e->conf = c;
    remote_tv_configure(e->tv, &e->conf);
  } else {
    e = calloc(1, sizeof(*e));
    uuid_set(&u, NULL);
    uuid_get_hex(&u, e->uuid);
    e->conf = c;
    e->tv = remote_tv_start(e->uuid, &e->conf, remote_learned);
    TAILQ_INSERT_TAIL(&remote_entries, e, link);
  }
  remote_save(e);
  *resp = htsmsg_create_map();
  htsmsg_add_str(*resp, "uuid", e->uuid);
  tvh_mutex_unlock(&remote_lock);
  return 0;
}

static int
api_remote_tv_delete
  ( access_t *perm, void *opaque, const char *op, htsmsg_t *args, htsmsg_t **resp )
{
  remote_entry_t *e;

  tvh_mutex_lock(&remote_lock);
  e = remote_find(htsmsg_get_str(args, "uuid"));
  if (e) {
    TAILQ_REMOVE(&remote_entries, e, link);
    hts_settings_remove("remote/tvs/%s", e->uuid);
  }
  tvh_mutex_unlock(&remote_lock);
  if (e == NULL)
    return ENOENT;
  /* without the lock: its thread may be about to save a key */
  remote_tv_stop(e->tv);
  remote_tv_conf_free(&e->conf);
  free(e);
  return 0;
}

/* **************************************************************************
 * Page
 * *************************************************************************/

/* what the page may ask for with its own sign-in. The rights that each of
 * these needs are checked as usual */
static const char *const remote_page_api[] = {
  "remote/status", "remote/command", "remote/channels", "remote/tvf/settings",
  "remote/tv/list", "remote/tv/save", "remote/tv/delete",
  "epg/events/grid", "epg/content_type/list",
  "dvr/entry/grid_upcoming", "dvr/entry/grid_finished", "dvr/entry/create_by_event",
  "dvr/entry/stop", "dvr/entry/cancel", "dvr/entry/remove",
};

static int
page_remote_api ( http_connection_t *hc, const char *op )
{
  access_t *own = NULL, *a = hc->hc_access;
  htsmsg_t *args, *resp = NULL;
  http_arg_t *ha;
  int i, r;

  if (hc->hc_cmd != HTTP_CMD_POST)
    return HTTP_STATUS_BAD_REQUEST;
  if (!strcmp(op, "session/login")) {
    remote_session_login(hc);
    return 0;
  }
  if (!strcmp(op, "session/logout")) {
    remote_session_logout(hc);
    return 0;
  }
  for (i = 0; i < ARRAY_SIZE(remote_page_api); i++)
    if (!strcmp(op, remote_page_api[i]))
      break;
  if (i >= ARRAY_SIZE(remote_page_api))
    return HTTP_STATUS_NOT_FOUND;
  /* somebody who signed in here is that user, even where tvheadend lets
   * everybody in */
  own = remote_session_access(hc);
  if (own)
    a = own;
  else if (a == NULL || access_verify2(a, ACCESS_WEB_INTERFACE)) {
    /* no 401: the browser would ask, too */
    remote_session_challenge(hc);
    return 0;
  }
  args = htsmsg_create_map();
  TAILQ_FOREACH(ha, &hc->hc_req_args, link)
    if (ha->val && strlen(ha->key) < 256)
      htsmsg_add_str(args, ha->key, ha->val);
  r = api_exec(a, op, args, &resp);
  htsmsg_destroy(args);
  if (r == 0) {
    if (resp == NULL)
      resp = htsmsg_create_map();
    if (!strcmp(op, "remote/status"))
      htsmsg_add_str(resp, "session", own ? own->aa_username ?: "" : "");
    htsmsg_json_serialize(resp, &hc->hc_reply, 0);
    http_output_content(hc, "application/json; charset=UTF-8");
  }
  htsmsg_destroy(resp);
  access_destroy(own);
  switch (r) {
    case 0:       return 0;
    case EPERM:
    case EACCES:  return HTTP_STATUS_FORBIDDEN;
    case ENOENT:
    case ENOSYS:  return HTTP_STATUS_NOT_FOUND;
    default:      return HTTP_STATUS_BAD_REQUEST;
  }
}

static int
page_remote_logo ( http_connection_t *hc, const char *name )
{
  char hash[65], fname[PATH_MAX];
  int id, len = 0;

  if (sscanf(name, "%d-%n", &id, &len) != 1 || len == 0)
    return HTTP_STATUS_NOT_FOUND;
  remote_logo_hash(hash, id);
  if (strcmp(name + len, hash) || imagecache_filename(id, fname, sizeof(fname)))
    return HTTP_STATUS_NOT_FOUND;
  return http_serve_file(hc, fname, 0, NULL, NULL, NULL, NULL, NULL);
}

static int
page_remote ( http_connection_t *hc, const char *remain, void *opaque )
{
  if (remain == NULL) {
    /* the page's own links are relative to the directory */
    http_redirect(hc, "/remote/", NULL, 0);
    return 0;
  }
  if (!strncmp(remain, "api/", 4))
    return page_remote_api(hc, remain + 4);
  if (!strncmp(remain, "logo/", 5))
    return page_remote_logo(hc, remain + 5);
  if (*remain == '\0')
    remain = "index.html";
  return page_static_file(hc, remain, (void *)REMOTE_STATIC);
}

/* **************************************************************************
 * Start and end
 * *************************************************************************/

void
remote_init ( void )
{
  static api_hook_t ah[] = {
    { "remote/status",    ACCESS_WEB_INTERFACE, api_remote_status,    NULL },
    { "remote/command",   ACCESS_WEB_INTERFACE, api_remote_command,   NULL },
    { "remote/tvf/settings", ACCESS_ADMIN, api_remote_tvf_settings, NULL },
    { "remote/channels",  ACCESS_WEB_INTERFACE, api_remote_channels,  NULL },
    { "remote/tv/list",   ACCESS_ADMIN,         api_remote_tv_list,   NULL },
    { "remote/tv/save",   ACCESS_ADMIN,         api_remote_tv_save,   NULL },
    { "remote/tv/delete", ACCESS_ADMIN,         api_remote_tv_delete, NULL },
    { NULL },
  };

  tvh_mutex_init(&remote_lock, NULL);
  TAILQ_INIT(&remote_entries);
  remote_load();
  api_register_all(ah);
  remote_session_init();
  /* the files of the page hold nothing to protect; it has its own sign-in */
  http_path_add("/remote", NULL, page_remote, ACCESS_ANONYMOUS);
}

void
remote_done ( void )
{
  remote_entry_t *e;

  remote_session_done();

  tvh_mutex_lock(&remote_lock);
  TAILQ_FOREACH(e, &remote_entries, link)
    remote_tv_stop_begin(e->tv);
  tvh_mutex_unlock(&remote_lock);
  while (1) {
    tvh_mutex_lock(&remote_lock);
    if ((e = TAILQ_FIRST(&remote_entries)) != NULL)
      TAILQ_REMOVE(&remote_entries, e, link);
    tvh_mutex_unlock(&remote_lock);
    if (e == NULL)
      break;
    remote_tv_stop(e->tv);
    remote_tv_conf_free(&e->conf);
    free(e);
  }
}
