/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 *  Remote control for TVs - staying signed in
 *
 *  The page has its own sign-in. The one of the browser (HTTP Digest) has to be
 *  completed within seconds, and a page on the home screen of a phone asks again
 *  whenever it is opened.
 *
 *  Users, passwords and rights are those of tvheadend. The password is not sent:
 *  the page answers a challenge with a hash over it. A session is a random token.
 *  The page keeps it and sends it in a header, as an app on the home screen of an
 *  iPhone does not get its cookie back when it is started again. The cookie is
 *  there for browsers that do not let the page store anything. What is kept here
 *  is no use to somebody who reads it, and a session ends when the password
 *  changes or the user is disabled, as the token is checked together with the
 *  current password.
 */
#include <ctype.h>

#include "remote_private.h"
#include "access.h"
#include "htsmsg_json.h"
#include "http.h"
#include "settings.h"
#include "tcp.h"
#include "tvhlog.h"
#include "uuid.h"

#define SESSION_COOKIE     "tvhremote"
#define SESSION_HEADER     "X-Remote-Session"
#define SESSION_MAX        32                  /* for each user */
#define CHALLENGE_USED     32                  /* remembered, so that none works twice */
#define SESSION_TIME       (365 * 24 * 3600)   /* s without being used */
#define SESSION_TOUCH      (24 * 3600)         /* s until the use is saved again */
#define CHALLENGE_TIME     60                  /* s, the page gets one when the password is there */

typedef struct remote_session {
  TAILQ_ENTRY(remote_session) link;
  char   id[33];                       /* start of the hash of the token */
  char   check[65];                    /* hash of token and password */
  char  *username;
  time_t used;
} remote_session_t;

static TAILQ_HEAD(, remote_session) remote_sessions;
static tvh_mutex_t session_lock;       /* never held together with global_lock */
static char session_secret[65];
static struct { char hash[65]; time_t when; } session_used[CHALLENGE_USED];

/* what a password is checked against */
typedef struct session_verify {
  const char *before;                  /* hash("before:password") has to be … */
  const char *hash;                    /* … this */
  char        check[65];               /* for the new session */
  const char *token;
  int         ok;
} session_verify_t;

static void
session_random ( char *hex, size_t size )
{
  uint8_t buf[32];

  uuid_random(buf, sizeof(buf));
  bin2hex(hex, size, buf, sizeof(buf));
}

static void
session_hash ( char out[65], const char *a, const char *b )
{
  size_t len = strlen(a) + strlen(b) + 2;
  char *s = malloc(len), *h;

  snprintf(s, len, "%s:%s", a, b);
  h = sha256sum(s, 1);
  strlcpy(out, h ?: "", 65);
  free(h);
  free(s);
}

static int
session_verify_cb ( void *aux, const char *passwd )
{
  session_verify_t *v = aux;
  char h[65];

  session_hash(h, v->before, passwd);
  if (!h[0] || strcmp(h, v->hash))
    return 0;
  if (v->token)
    session_hash(v->check, v->token, passwd);
  v->ok = 1;
  return 1;
}

/* the rights of the user, NULL if the password does not match */
static access_t *
session_access ( http_connection_t *hc, const char *username, session_verify_t *v )
{
  access_t *a;

  tvh_mutex_lock(&global_lock);
  a = access_get(hc->hc_peer, username, session_verify_cb, v);
  tvh_mutex_unlock(&global_lock);
  /* without a match these are the rights of somebody who did not sign in */
  if (!v->ok || access_verify2(a, ACCESS_WEB_INTERFACE)) {
    access_destroy(a);
    return NULL;
  }
  if (a->aa_username == NULL)          /* the superuser */
    a->aa_username = strdup(username);
  return a;
}

static void
session_save ( remote_session_t *s )
{
  htsmsg_t *m = htsmsg_create_map();

  htsmsg_add_str(m, "username", s->username);
  htsmsg_add_str(m, "check", s->check);
  htsmsg_add_s64(m, "used", s->used);
  hts_settings_save(m, "remote/sessions/%s", s->id);
  htsmsg_destroy(m);
}

static void
session_free ( remote_session_t *s, int forget )
{
  TAILQ_REMOVE(&remote_sessions, s, link);
  if (forget)
    hts_settings_remove("remote/sessions/%s", s->id);
  free(s->username);
  free(s);
}

static remote_session_t *
session_find ( const char *id )
{
  remote_session_t *s;

  TAILQ_FOREACH(s, &remote_sessions, link)
    if (!strcmp(s->id, id))
      return s;
  return NULL;
}

/* token of the request, id = under which it is kept */
static int
session_token ( http_connection_t *hc, char token[65], char id[33] )
{
  const char *p = http_arg_get(&hc->hc_args, SESSION_HEADER);
  const size_t len = strlen(SESSION_COOKIE);
  char h[65];
  int i;

  if (strempty(p)) {
    for (p = http_arg_get(&hc->hc_args, "Cookie"); p; p = strchr(p, ';')) {
      p += strspn(p, "; ");
      if (!strncmp(p, SESSION_COOKIE "=", len + 1))
        break;
    }
    if (p == NULL)
      return 0;
    p += len + 1;
  }
  for (i = 0; i < 64 && isxdigit((unsigned char)p[i]); i++)
    token[i] = p[i];
  token[i] = '\0';
  if (i != 64)
    return 0;
  session_hash(h, "session", token);
  strlcpy(id, h, 33);
  return 1;
}

static void
session_cookie ( http_connection_t *hc, const char *token, int age )
{
  http_arg_list_t args;
  const char *proto = http_arg_get(&hc->hc_args, "X-Forwarded-Proto");
  char buf[256];

  snprintf(buf, sizeof(buf), SESSION_COOKIE "=%s; Path=%s/remote; Max-Age=%d; HttpOnly; SameSite=Strict%s",
           token, tvheadend_webroot ?: "", age, proto && !strcmp(proto, "https") ? "; Secure" : "");
  http_arg_init(&args);
  http_arg_set(&args, "Set-Cookie", buf);
  http_send_begin(hc);
  http_send_header(hc, HTTP_STATUS_OK, "application/json; charset=UTF-8",
                   hc->hc_reply.hq_size, NULL, NULL, 0, NULL, NULL, &args);
  tcp_write_queue(hc->hc_fd, &hc->hc_reply);
  http_send_end(hc);
  http_arg_flush(&args);
}

access_t *
remote_session_access ( http_connection_t *hc )
{
  char token[65], id[33], check[65], *username = NULL;
  session_verify_t v = { 0 };
  remote_session_t *s;
  access_t *a;

  if (!session_token(hc, token, id))
    return NULL;
  tvh_mutex_lock(&session_lock);
  if ((s = session_find(id)) != NULL && s->used + SESSION_TIME < gclk()) {
    session_free(s, 1);
    s = NULL;
  }
  if (s) {
    username = strdup(s->username);
    strlcpy(check, s->check, sizeof(check));
  }
  tvh_mutex_unlock(&session_lock);
  if (username == NULL)
    return NULL;
  v.before = token;
  v.hash = check;
  a = session_access(hc, username, &v);
  free(username);
  if (a) {
    tvh_mutex_lock(&session_lock);
    if ((s = session_find(id)) != NULL && s->used + SESSION_TOUCH < gclk()) {
      s->used = gclk();
      session_save(s);
    }
    tvh_mutex_unlock(&session_lock);
  }
  return a;
}

void
remote_session_challenge ( http_connection_t *hc )
{
  char stamp[24], h[65], c[96];
  htsmsg_t *m = htsmsg_create_map();

  snprintf(stamp, sizeof(stamp), "%"PRItime_t, gclk());
  session_hash(h, session_secret, stamp);
  h[32] = '\0';
  htsmsg_add_bool(m, "login", 1);
  snprintf(c, sizeof(c), "%s-%s", stamp, h);
  htsmsg_add_str(m, "challenge", c);
  htsmsg_json_serialize(m, &hc->hc_reply, 0);
  htsmsg_destroy(m);
  http_output_content(hc, "application/json; charset=UTF-8");
}

static int
session_challenge_valid ( const char *c )
{
  char stamp[24], h[65];
  const char *p = strchr(c, '-');
  int64_t t;

  if (p == NULL || p - c >= sizeof(stamp))
    return 0;
  strlcpy(stamp, c, p - c + 1);
  session_hash(h, session_secret, stamp);
  h[32] = '\0';
  t = strtoll(stamp, NULL, 10);
  return !strcmp(h, p + 1) && t <= gclk() && t + CHALLENGE_TIME > gclk();
}

/* An <img> can not say who asks, so the address of a logo carries a hash that only
 * tvheadend can make. It is good until the next start. */
void
remote_logo_hash ( char out[65], int id )
{
  char s[24];

  snprintf(s, sizeof(s), "logo%d", id);
  session_hash(out, session_secret, s);
  out[32] = '\0';
}

/* each answer counts once: 0 = it is new */
static int
session_answer_used ( const char *response )
{
  int i, at = 0, r = 0;

  tvh_mutex_lock(&session_lock);
  for (i = 0; i < CHALLENGE_USED && !r; i++) {
    r = !strcmp(session_used[i].hash, response) && session_used[i].hash[0];
    if (session_used[i].when < session_used[at].when)
      at = i;
  }
  if (!r) {
    strlcpy(session_used[at].hash, response, sizeof(session_used[at].hash));
    session_used[at].when = gclk();
  }
  tvh_mutex_unlock(&session_lock);
  return r;
}

void
remote_session_login ( http_connection_t *hc )
{
  const char *user = http_arg_get(&hc->hc_req_args, "username"),
             *chal = http_arg_get(&hc->hc_req_args, "challenge"),
             *resp = http_arg_get(&hc->hc_req_args, "response");
  char token[65], before[512], h[65], was[65], id[33];
  session_verify_t v = { 0 };
  remote_session_t *s, *old;
  access_t *a = NULL;
  int count = 0;

  if (!strempty(user) && strlen(user) < 256 && chal && resp && session_challenge_valid(chal)) {
    session_random(token, sizeof(token));
    snprintf(before, sizeof(before), "%s:%s", chal, user);
    v.before = before;
    v.hash = resp;
    v.token = token;
    a = session_access(hc, user, &v);
  }
  if (a && session_answer_used(resp)) {
    access_destroy(a);
    a = NULL;
  }
  if (a == NULL) {
    tvhwarn(LS_REMOTE, "%s: sign-in failed", hc->hc_peer_ipstr);
    tvh_safe_usleep(1000000);          /* no quick guessing */
    remote_session_challenge(hc);
    return;
  }
  access_destroy(a);

  s = calloc(1, sizeof(*s));
  session_hash(h, "session", token);
  strlcpy(s->id, h, sizeof(s->id));
  strlcpy(s->check, v.check, sizeof(s->check));
  s->username = strdup(user);
  s->used = gclk();
  tvh_mutex_lock(&session_lock);
  /* the one that this phone had until now */
  if (session_token(hc, was, id) && (old = session_find(id)) != NULL)
    session_free(old, 1);
  TAILQ_INSERT_TAIL(&remote_sessions, s, link);
  session_save(s);
  old = s;
  TAILQ_FOREACH(s, &remote_sessions, link) {
    if (strcmp(s->username, user))
      continue;
    count++;
    if (s->used < old->used)
      old = s;
  }
  if (count > SESSION_MAX)
    session_free(old, 1);
  tvh_mutex_unlock(&session_lock);
  tvhinfo(LS_REMOTE, "%s: '%s' has signed in", hc->hc_peer_ipstr, user);
  htsbuf_qprintf(&hc->hc_reply, "{\"session\":\"%s\"}", token);
  session_cookie(hc, token, SESSION_TIME);
}

void
remote_session_logout ( http_connection_t *hc )
{
  char token[65], id[33];
  remote_session_t *s;

  if (session_token(hc, token, id)) {
    tvh_mutex_lock(&session_lock);
    if ((s = session_find(id)) != NULL)
      session_free(s, 1);
    tvh_mutex_unlock(&session_lock);
  }
  htsbuf_append_str(&hc->hc_reply, "{}");
  session_cookie(hc, "", 0);
}

void
remote_session_init ( void )
{
  htsmsg_t *l, *m;
  htsmsg_field_t *f;
  remote_session_t *s;

  tvh_mutex_init(&session_lock, NULL);
  TAILQ_INIT(&remote_sessions);
  session_random(session_secret, sizeof(session_secret));
  if ((l = hts_settings_load("remote/sessions")) == NULL)
    return;
  HTSMSG_FOREACH(f, l) {
    if ((m = htsmsg_get_map_by_field(f)) == NULL ||
        strlen(htsmsg_field_name(f)) != 32 ||
        strempty(htsmsg_get_str(m, "username")) || strempty(htsmsg_get_str(m, "check")))
      continue;
    s = calloc(1, sizeof(*s));
    strlcpy(s->id, htsmsg_field_name(f), sizeof(s->id));
    strlcpy(s->check, htsmsg_get_str(m, "check"), sizeof(s->check));
    s->username = strdup(htsmsg_get_str(m, "username"));
    s->used = htsmsg_get_s64_or_default(m, "used", 0);
    TAILQ_INSERT_TAIL(&remote_sessions, s, link);
  }
  htsmsg_destroy(l);
}

void
remote_session_done ( void )
{
  remote_session_t *s;

  tvh_mutex_lock(&session_lock);
  while ((s = TAILQ_FIRST(&remote_sessions)) != NULL)
    session_free(s, 0);
  tvh_mutex_unlock(&session_lock);
}
