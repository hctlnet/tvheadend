/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 *  Remote control - Samsung's network remote control (Tizen)
 *
 *  Port 8001 tells without pairing whether the TV is on and starts an
 *  application. Keys go through a websocket on port 8002, with TLS and the
 *  TV's own certificate. The first connection makes the TV ask its viewer;
 *  the token it hands out then is good for the next ones.
 */
#include "remote_private.h"
#include "htsmsg_json.h"
#include "tvhlog.h"

#define SAMSUNG_APP          "TvfUi00001.TVFUi"
#define SAMSUNG_NAME         "dHZoZWFkZW5k"    /* tvheadend */
#define SAMSUNG_NO_TOKEN     "none"            /* paired, but the TV has none */
#define SAMSUNG_TIMEOUT      2                 /* s */
#define SAMSUNG_KEY_TIMEOUT  4000              /* ms */
#define SAMSUNG_PAIR_TIMEOUT 60000             /* ms */

static char *
samsung_http ( const char *address, const char *cmd, const char *path )
{
  htsbuf_queue_t q;
  char *answer;
  int status;

  htsbuf_queue_init(&q, 0);
  htsbuf_qprintf(&q, "%s %s HTTP/1.1\r\nHost: %s:8001\r\n%s"
                 "Connection: close\r\n\r\n", cmd, path, address,
                 !strcmp(cmd, "POST") ? "Content-Length: 0\r\n" : "");
  remote_http(address, 8001, SAMSUNG_TIMEOUT, &q, &answer, &status);
  return answer;
}

int
remote_samsung_power ( const char *address )
{
  char *str = samsung_http(address, "GET", "/api/v2/");
  htsmsg_t *m, *d;
  const char *s;
  int r = -1;

  if (str == NULL)
    return -1;
  if ((m = htsmsg_json_deserialize(str)) != NULL) {
    d = htsmsg_get_map(m, "device");
    s = d ? htsmsg_get_str(d, "PowerState") : NULL;
    /* models that do not tell are on when they answer */
    r = s == NULL || !strcmp(s, "on");
    htsmsg_destroy(m);
  }
  free(str);
  return r;
}

/* Never ask for this address with GET: that keeps the service from answering
 * anything for a minute */
int
remote_samsung_launch ( const char *address )
{
  char *str = samsung_http(address, "POST", "/api/v2/applications/" SAMSUNG_APP);
  int r = str && strstr(str, "true") ? 0 : -1;

  free(str);
  return r;
}

int
remote_samsung_key ( const char *address, char *token, size_t tokenlen,
                     const char *key, int *cancel )
{
  char path[512], *str, *t;
  const char *ev, *s;
  htsmsg_t *m, *d;
  remote_ws_t ws = { .cancel = cancel };
  int64_t until;
  int err, r = REMOTE_PAIR_ERROR, seen;

  if (key && !token[0])
    return REMOTE_PAIR_REFUSED;
  if (key && strcmp(token, SAMSUNG_NO_TOKEN)) {
    t = url_encode(token);
    snprintf(path, sizeof(path), "/api/v2/channels/samsung.remote.control?name=%s&token=%s", SAMSUNG_NAME, t);
    free(t);
  } else {
    strlcpy(path, "/api/v2/channels/samsung.remote.control?name=" SAMSUNG_NAME, sizeof(path));
  }
  if (remote_ws_open(&ws, address, 8002, 1, path))
    return REMOTE_PAIR_ERROR;
  until = getmonoclock() + ms2mono(key ? SAMSUNG_KEY_TIMEOUT : SAMSUNG_PAIR_TIMEOUT);
  while (r == REMOTE_PAIR_ERROR && getmonoclock() < until) {
    str = remote_ws_recv(&ws, mono2ms(until - getmonoclock()), &err);
    if (str == NULL) {
      if (!err && !key)
        r = REMOTE_PAIR_REFUSED;       /* nobody answered the question */
      break;
    }
    m = htsmsg_json_deserialize(str);
    free(str);
    if (m == NULL)
      continue;
    ev = htsmsg_get_str(m, "event") ?: "";
    if (!strcmp(ev, "ms.channel.connect")) {
      d = htsmsg_get_map(m, "data");
      s = d ? htsmsg_get_str(d, "token") : NULL;
      if (!strempty(s))
        strlcpy(token, s, tokenlen);
      else if (!token[0])
        strlcpy(token, SAMSUNG_NO_TOKEN, tokenlen);
      r = REMOTE_PAIR_OK;
    } else if (!strcmp(ev, "ms.channel.unauthorized") ||
               (!key && !strcmp(ev, "ms.channel.timeOut"))) {
      r = REMOTE_PAIR_REFUSED;
    }
    htsmsg_destroy(m);
  }
  if (r == REMOTE_PAIR_OK && key) {
    snprintf(path, sizeof(path),
             "{\"method\":\"ms.remote.control\",\"params\":{\"Cmd\":\"Click\","
             "\"DataOfCmd\":\"%s\",\"Option\":\"false\",\"TypeOfRemote\":\"SendRemoteKey\"}}", key);
    if (remote_ws_send(&ws, 1, path, strlen(path)))
      r = REMOTE_PAIR_ERROR;
    /* one that hangs up at once takes the key with it */
    for (seen = 0; r == REMOTE_PAIR_OK && seen < 5; seen++) {
      str = remote_ws_recv(&ws, 500, &err);
      if (str == NULL)
        break;
      free(str);
    }
  }
  remote_ws_close(&ws);
  tvhdebug(LS_REMOTE, "%s: %s: %d", address, key ?: "pairing", r);
  return r;
}
