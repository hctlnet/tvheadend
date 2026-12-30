/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 *  Remote control - LG's network remote control (SSAP)
 *
 *  webOS TVs take JSON requests over a websocket, port 3001 with TLS and port
 *  3000 without. The certificate is the TV's own, all there is to check is
 *  whether it is still the same. The first registration makes the TV ask its viewer;
 *  the key it hands out then is good for the next ones. Buttons go through
 *  a second websocket whose address the TV tells on request.
 */
#include "remote_private.h"
#include "htsmsg_json.h"
#include "tvhlog.h"

#define SSAP_ANSWER_TIMEOUT  2000      /* ms */
#define SSAP_PAIR_TIMEOUT    60000     /* ms */

/* **************************************************************************
 * SSAP
 * *************************************************************************/

void
remote_ssap_reset ( remote_ssap_t *s, int *cancel )
{
  memset(s, 0, sizeof(*s));
  s->main.cancel = s->input.cancel = cancel;
  s->main.fd = s->input.fd = -1;
}

void
remote_ssap_close ( remote_ssap_t *s )
{
  remote_ws_close(&s->input);
  remote_ws_close(&s->main);
  s->registered = 0;
}

int
remote_ssap_open ( remote_ssap_t *s, const char *address, const char *cert )
{
  remote_ssap_close(s);
  strlcpy(s->address, address, sizeof(s->address));
  s->pin = cert != NULL;
  if (remote_ws_open(&s->main, address, 3001, 1, "/"))
    return cert || remote_ws_open(&s->main, address, 3000, 0, "/") ? -1 : 0;
  if (cert == NULL || !strcmp(cert, s->main.cert))
    return 0;
  remote_ssap_close(s);
  return -2;
}

static int
ssap_send ( remote_ssap_t *s, htsmsg_t *m )
{
  char *str = htsmsg_json_serialize_to_str(m, 0);
  int r = remote_ws_send(&s->main, 1, str, strlen(str));
  free(str);
  htsmsg_destroy(m);
  return r;
}

static htsmsg_t *
ssap_recv ( remote_ssap_t *s, int ms, int *err )
{
  char *str = remote_ws_recv(&s->main, ms, err);
  htsmsg_t *m;

  if (str == NULL)
    return NULL;
  m = htsmsg_json_deserialize(str);
  free(str);
  return m ?: htsmsg_create_map();
}

int
remote_ssap_register ( remote_ssap_t *s, char *key, size_t keylen, int ask )
{
  static const char *const perms[] = {
    "LAUNCH", "CONTROL_AUDIO", "CONTROL_POWER", "CONTROL_INPUT_TV",
    "CONTROL_INPUT_MEDIA_PLAYBACK", "CONTROL_INPUT_TEXT",
    "CONTROL_MOUSE_AND_KEYBOARD", "READ_POWER_STATE", "READ_RUNNING_APPS",
    "READ_INSTALLED_APPS",
  };
  htsmsg_t *m, *p, *mf, *l;
  const char *type, *k;
  int64_t until;
  int i, err, r = REMOTE_PAIR_ERROR;

  l = htsmsg_create_list();
  for (i = 0; i < ARRAY_SIZE(perms); i++)
    htsmsg_add_str(l, NULL, perms[i]);
  mf = htsmsg_create_map();
  htsmsg_add_u32(mf, "manifestVersion", 1);
  htsmsg_add_str(mf, "appVersion", "1.0");
  htsmsg_add_msg(mf, "permissions", l);
  p = htsmsg_create_map();
  htsmsg_add_bool(p, "forcePairing", 0);
  htsmsg_add_str(p, "pairingType", "PROMPT");
  if (key[0])
    htsmsg_add_str(p, "client-key", key);
  htsmsg_add_msg(p, "manifest", mf);
  m = htsmsg_create_map();
  htsmsg_add_str(m, "type", "register");
  htsmsg_add_str(m, "id", "register_0");
  htsmsg_add_msg(m, "payload", p);
  if (ssap_send(s, m))
    goto done;

  until = getmonoclock() + ms2mono(ask ? SSAP_PAIR_TIMEOUT : SSAP_ANSWER_TIMEOUT * 2);
  while (getmonoclock() < until) {
    m = ssap_recv(s, mono2ms(until - getmonoclock()), &err);
    if (m == NULL) {
      if (!err && ask)
        r = REMOTE_PAIR_REFUSED;       /* nobody answered the question */
      break;
    }
    type = htsmsg_get_str(m, "type") ?: "";
    p = htsmsg_get_map(m, "payload");
    if (!strcmp(type, "registered")) {
      if (p && (k = htsmsg_get_str(p, "client-key")) != NULL)
        strlcpy(key, k, keylen);
      s->registered = 1;
      r = REMOTE_PAIR_OK;
    } else if (!strcmp(type, "error")) {
      r = REMOTE_PAIR_REFUSED;
    } else if (!ask && p && htsmsg_get_str(p, "pairingType")) {
      /* the TV shows its question although nobody wants to pair now */
      r = REMOTE_PAIR_REFUSED;
    } else {
      type = NULL;
    }
    htsmsg_destroy(m);
    if (type)
      break;
  }
done:
  if (r != REMOTE_PAIR_OK)
    remote_ssap_close(s);
  return r;
}

htsmsg_t *
remote_ssap_request ( remote_ssap_t *s, const char *uri, htsmsg_t *payload )
{
  htsmsg_t *m, *p;
  htsmsg_field_t *f;
  char id[32];
  const char *mid;
  int64_t until;
  int err = 1;

  if (!s->registered) {
    htsmsg_destroy(payload);
    return NULL;
  }
  snprintf(id, sizeof(id), "tvh_%d", ++s->seq);
  m = htsmsg_create_map();
  htsmsg_add_str(m, "type", "request");
  htsmsg_add_str(m, "id", id);
  htsmsg_add_str(m, "uri", uri);
  htsmsg_add_msg(m, "payload", payload ?: htsmsg_create_map());
  if (ssap_send(s, m))
    goto lost;
  until = getmonoclock() + ms2mono(SSAP_ANSWER_TIMEOUT);
  while (getmonoclock() < until) {
    m = ssap_recv(s, mono2ms(until - getmonoclock()), &err);
    if (m == NULL)
      break;
    mid = htsmsg_get_str(m, "id");
    if (mid == NULL || strcmp(mid, id)) {
      htsmsg_destroy(m);
      continue;
    }
    f = htsmsg_field_find(m, "payload");
    p = f && f->hmf_type == HMF_MAP ? htsmsg_detach_submsg(f) : htsmsg_create_map();
    if (!strcmp(htsmsg_get_str(m, "type") ?: "", "error") &&
        htsmsg_field_find(p, "returnValue") == NULL)
      htsmsg_add_bool(p, "returnValue", 0);
    htsmsg_destroy(m);
    return p;
  }
lost:
  tvhdebug(LS_REMOTE, "%s: no answer to %s", s->address, uri);
  remote_ssap_close(s);
  return NULL;
}

int
remote_ssap_button ( remote_ssap_t *s, const char *name )
{
  htsmsg_t *p;
  const char *path = NULL, *t;
  char buf[128], where[512];
  int tls, port, attempt;

  for (attempt = 0; attempt < 2; attempt++) {
    if (s->input.fd < 0) {
      p = remote_ssap_request(s, "ssap://com.webos.service.networkinput/getPointerInputSocket", NULL);
      if (p == NULL)
        return -1;
      path = htsmsg_get_str(p, "socketPath");
      /* only port and path: the host is the TV anyway */
      tls = path && !strncmp(path, "wss://", 6);
      if (path && (tls || !strncmp(path, "ws://", 5))) {
        path += tls ? 6 : 5;
        t = strchr(path, '/');
        strlcpy(where, t ?: "/", sizeof(where));
        t = strchr(path, ':');
        port = t ? atoi(t + 1) : 0;
        if (port <= 0 || port > 65535)
          port = tls ? 3001 : 3000;
        if (!remote_ws_open(&s->input, s->address, port, tls, where) &&
            s->pin && tls && strcmp(s->input.cert, s->main.cert))
          remote_ws_close(&s->input);
      }
      htsmsg_destroy(p);
      if (s->input.fd < 0)
        return -1;
    }
    snprintf(buf, sizeof(buf), "type:button\nname:%s\n\n", name);
    /* a connection that the TV has closed meanwhile shows as readable */
    if (remote_ws_wait(&s->input, 0) == 0 && !remote_ws_send(&s->input, 1, buf, strlen(buf)))
      return 0;
    remote_ws_close(&s->input);
  }
  return -1;
}
