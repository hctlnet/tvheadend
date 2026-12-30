/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 *  Remote control - TVF's JSON-RPC over HTTP
 */
#include "remote_private.h"
#include "htsmsg_json.h"

#define TVF_TIMEOUT 3                  /* s */

htsmsg_t *
remote_tvf_call ( remote_tvf_t *t, htsmsg_t *calls )
{
  htsmsg_field_t *f;
  htsmsg_t *m, *res = NULL;
  htsbuf_queue_t q;
  char cred[130], cred64[256], *str, *answer;
  int r, status, id = 0;

  t->denied = t->sent = 0;

  HTSMSG_FOREACH(f, calls)
    if ((m = htsmsg_get_map_by_field(f)) != NULL) {
      htsmsg_add_str(m, "jsonrpc", "2.0");
      htsmsg_add_u32(m, "id", ++id);
    }
  str = htsmsg_json_serialize_to_str(calls, 0);
  htsmsg_destroy(calls);
  htsbuf_queue_init(&q, 0);
  htsbuf_qprintf(&q, "POST /jsonrpc HTTP/1.1\r\nHost: %s:%d\r\n"
                     "Content-Type: application/json\r\nContent-Length: %zu\r\n"
                     "Connection: close\r\n", t->address, t->port, strlen(str));
  if (t->username[0]) {
    snprintf(cred, sizeof(cred), "%s:%s", t->username, t->password);
    base64_encode(cred64, sizeof(cred64), (uint8_t *)cred, strlen(cred));
    htsbuf_qprintf(&q, "Authorization: Basic %s\r\n", cred64);
  }
  htsbuf_append_str(&q, "\r\n");
  htsbuf_append_str(&q, str);
  free(str);
  r = remote_http(t->address, t->port, t->timeout ?: TVF_TIMEOUT, &q, &answer, &status);
  t->sent = r != -1;
  if (r == 0) {
    res = htsmsg_json_deserialize(answer);
    if (res && !res->hm_islist) {
      htsmsg_destroy(res);
      res = NULL;
    }
    free(answer);
  }
  t->denied = status == 401 || status == 403;
  return res;
}

int
remote_tvf_do ( remote_tvf_t *t, const char *method, htsmsg_t *params )
{
  htsmsg_t *l = htsmsg_create_list(), *m = htsmsg_create_map(), *res;
  int r;

  htsmsg_add_str(m, "method", method);
  htsmsg_add_msg(m, "params", params ?: htsmsg_create_map());
  htsmsg_add_msg(l, NULL, m);
  res = remote_tvf_call(t, l);
  r = t->sent ? -2 : -1;
  if (res) {
    m = htsmsg_get_map_in_list(res, 1);
    r = m && htsmsg_field_find(m, "error") == NULL ? 0 : 1;
    htsmsg_destroy(res);
  }
  return r;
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

/* The tracks to choose from: [ { name, on, http } ],
 * http = plays without timeshift, teletext, subtitles and HbbTV. They are
 * numbered from 0 on, in the order of the list. A TVF that can not change them
 * names a single audio track without a codec and no subtitles: nothing is
 * added then. */
static void
tvf_tracks ( htsmsg_t *out, htsmsg_t *props )
{
  htsmsg_t *audio = htsmsg_get_list(props, "audiostreams"),
           *subs = htsmsg_get_list(props, "subtitles"), *l, *t, *cur, *m;
  htsmsg_field_t *f;
  const char *name;
  int i, on, known = subs && TAILQ_FIRST(&subs->hm_fields);

  if (audio)
    HTSMSG_FOREACH(f, audio)
      if ((t = htsmsg_get_map_by_field(f)) != NULL &&
          !strempty(htsmsg_get_str(t, "codec")))
        known = 1;
  if (!known)
    return;
  for (i = 0; i < 2; i++) {
    l = i ? subs : audio;
    if (l == NULL)
      continue;
    cur = htsmsg_get_map(props, i ? "currentsubtitle" : "currentaudiostream");
    on = cur ? htsmsg_get_s32_or_default(cur, "index", -1) : -1;
    if (i && !htsmsg_get_bool_or_default(props, "subtitleenabled", 0))
      on = -1;
    m = htsmsg_create_list();
    HTSMSG_FOREACH(f, l) {
      if ((t = htsmsg_get_map_by_field(f)) == NULL)
        continue;
      name = htsmsg_get_str(t, "name");
      if (strempty(name))
        name = htsmsg_get_str(t, "language");
      cur = htsmsg_create_map();
      htsmsg_add_u32(cur, "id", htsmsg_get_u32_or_default(t, "index", 0));
      htsmsg_add_str(cur, "name", name ?: "");
      if (on >= 0 && htsmsg_get_s32_or_default(t, "index", -1) == on)
        htsmsg_add_bool(cur, "on", 1);
      if (htsmsg_get_bool_or_default(t, "http", 0))
        htsmsg_add_bool(cur, "http", 1);
      htsmsg_add_msg(m, NULL, cur);
    }
    htsmsg_add_msg(out, i ? "subtitles" : "audio", m);
  }
}

/* what TVF plays: { type, id, title, speed, percentage[, audio, subtitles][, state] } */
htsmsg_t *
remote_tvf_playing ( remote_tvf_t *t )
{
  static const char *const p_item[] = { "title", NULL };
  static const char *const p_prop[] = {
    "speed", "percentage", "time", "totaltime", "audiostreams", "currentaudiostream",
    "subtitles", "currentsubtitle", "subtitleenabled", NULL
  };
  htsmsg_t *l = htsmsg_create_list(), *res, *out, *m, *r;
  const char *s;
  uint32_t u32;
  double d;

  tvf_add_call(l, "Player.GetItem", p_item);
  tvf_add_call(l, "Player.GetProperties", p_prop);
  if (!t->no_state)
    tvf_add_call(l, "TVF.GetState", NULL);
  res = remote_tvf_call(t, l);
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
    tvf_tracks(out, r);
  }
  /* what the keys of an open HbbTV application do; not every TVF tells */
  if (!t->no_state && (m = htsmsg_get_map_in_list(res, 3)) != NULL) {
    if ((r = htsmsg_get_map(m, "result")) != NULL)
      htsmsg_add_msg(out, "state", htsmsg_copy(r));
    else
      t->no_state = 1;
  }
  htsmsg_destroy(res);
  return out;
}
