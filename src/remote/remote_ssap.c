/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 *  Remote control - LG's network remote control (SSAP)
 *
 *  webOS TVs take JSON requests over a websocket, port 3001 with TLS (the
 *  certificate is the TV's own, there is nothing to check it against) and
 *  port 3000 without. The first registration makes the TV ask its viewer;
 *  the key it hands out then is good for the next ones. Buttons go through
 *  a second websocket whose address the TV tells on request.
 */
#include <poll.h>
#include <sys/socket.h>

#include "remote_private.h"
#include "tcp.h"
#include "htsmsg_json.h"
#include "tvhlog.h"

#if ENABLE_SSL
#include <openssl/ssl.h>
#include <openssl/rand.h>
#endif

#define SSAP_CONNECT_TIMEOUT 1         /* s */
#define SSAP_IO_TIMEOUT      3         /* s */
#define SSAP_ANSWER_TIMEOUT  2000      /* ms */
#define SSAP_PAIR_TIMEOUT    60000     /* ms */

/* **************************************************************************
 * Websocket client
 * *************************************************************************/

static void
ws_close ( remote_ws_t *ws )
{
#if ENABLE_SSL
  if (ws->ssl)
    SSL_free(ws->ssl);
  if (ws->ctx)
    SSL_CTX_free(ws->ctx);
#endif
  if (ws->fd >= 0)
    close(ws->fd);
  ws->fd = -1;
  ws->ssl = ws->ctx = NULL;
}

static int
ws_write ( remote_ws_t *ws, const void *data, size_t len )
{
  const uint8_t *p = data;
  ssize_t r;

  while (len > 0) {
#if ENABLE_SSL
    if (ws->ssl)
      r = SSL_write(ws->ssl, p, len);
    else
#endif
      r = send(ws->fd, p, len, MSG_NOSIGNAL);
    if (r <= 0)
      return -1;
    p += r;
    len -= r;
  }
  return 0;
}

static int
ws_read ( remote_ws_t *ws, void *data, size_t len )
{
  uint8_t *p = data;
  ssize_t r;

  while (len > 0) {
#if ENABLE_SSL
    if (ws->ssl)
      r = SSL_read(ws->ssl, p, len);
    else
#endif
      r = recv(ws->fd, p, len, 0);
    if (r <= 0)
      return -1;
    p += r;
    len -= r;
  }
  return 0;
}

/* 1 = something to read, 0 = nothing within ms, -1 = error */
static int
ws_wait ( remote_ws_t *ws, int ms )
{
  struct pollfd pfd = { .fd = ws->fd, .events = POLLIN };
  int r;

#if ENABLE_SSL
  if (ws->ssl && SSL_pending(ws->ssl) > 0)
    return 1;
#endif
  r = poll(&pfd, 1, ms);
  if (r < 0)
    return ERRNO_AGAIN(errno) ? 0 : -1;
  return r;
}

static int
ws_open ( remote_ws_t *ws, const char *address, int port, int tls, const char *path )
{
  struct timeval tv = { .tv_sec = SSAP_IO_TIMEOUT };
  char err[128], buf[2048], key64[32];
  uint8_t key[16];
  size_t n = 0;

  ws->ssl = ws->ctx = NULL;
  ws->fd = tcp_connect(address, port, NULL, err, sizeof(err), SSAP_CONNECT_TIMEOUT);
  if (ws->fd < 0)
    return -1;
  setsockopt(ws->fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  setsockopt(ws->fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

  if (tls) {
#if ENABLE_SSL
    if ((ws->ctx = SSL_CTX_new(SSLv23_client_method())) == NULL)
      goto error;
    /* older TVs only have what is weak by today's measure */
    SSL_CTX_set_cipher_list(ws->ctx, "DEFAULT:@SECLEVEL=0");
    SSL_CTX_set_verify(ws->ctx, SSL_VERIFY_NONE, NULL);
    if ((ws->ssl = SSL_new(ws->ctx)) == NULL ||
        !SSL_set_fd(ws->ssl, ws->fd) ||
        SSL_connect(ws->ssl) != 1)
      goto error;
#else
    goto error;
#endif
  }

  uuid_random(key, sizeof(key));
  base64_encode(key64, sizeof(key64), key, sizeof(key));
  snprintf(buf, sizeof(buf),
           "GET %s HTTP/1.1\r\nHost: %s:%d\r\nUpgrade: websocket\r\n"
           "Connection: Upgrade\r\nSec-WebSocket-Key: %s\r\n"
           "Sec-WebSocket-Version: 13\r\n\r\n", path, address, port, key64);
  if (ws_write(ws, buf, strlen(buf)))
    goto error;
  while (1) {
    if (n >= sizeof(buf) - 1 || ws_read(ws, buf + n, 1))
      goto error;
    buf[++n] = '\0';
    if (n >= 4 && !memcmp(buf + n - 4, "\r\n\r\n", 4))
      break;
  }
  if (strncmp(buf, "HTTP/1.1 101", 12))
    goto error;
  return 0;

error:
  ws_close(ws);
  return -1;
}

static int
ws_send ( remote_ws_t *ws, int opcode, const char *data, size_t len )
{
  uint8_t *b, mask[4];
  size_t i, h = 2;
  int r;

  b = malloc(len + 14);
  if (b == NULL)
    return -1;
  uuid_random(mask, sizeof(mask));
  b[0] = 0x80 | opcode;
  if (len < 126) {
    b[1] = 0x80 | len;
  } else if (len < 65536) {
    b[1] = 0x80 | 126;
    b[h++] = len >> 8;
    b[h++] = len;
  } else {
    b[1] = 0x80 | 127;
    for (i = 0; i < 8; i++)
      b[h++] = (uint64_t)len >> (56 - i * 8);
  }
  memcpy(b + h, mask, 4);
  h += 4;
  for (i = 0; i < len; i++)
    b[h + i] = data[i] ^ mask[i & 3];
  r = ws_write(ws, b, h + len);
  free(b);
  return r;
}

/* one text message, NULL with *err = 0: none within ms */
static char *
ws_recv ( remote_ws_t *ws, int ms, int *err )
{
  uint8_t h[8];
  uint64_t len;
  size_t used = 0;
  char *msg = NULL, *m2;
  int64_t until = mclk() + ms2mono(ms);
  int i, r, op, fin;

  *err = 1;
  while (1) {
    if (msg == NULL) {
      /* waiting for a long time (pairing) must not hold up the shutdown */
      int64_t left = mono2ms(until - mclk());
      if (!tvheadend_is_running())
        return NULL;
      r = ws_wait(ws, MINMAX(left, 0, 500));
      if (r < 0)
        return NULL;
      if (r == 0) {
        if (left > 0)
          continue;
        *err = 0;
        return NULL;
      }
    }
    if (ws_read(ws, h, 2))
      break;
    fin = h[0] & 0x80;
    op  = h[0] & 0x0f;
    len = h[1] & 0x7f;
    if (h[1] & 0x80)                   /* a server does not mask */
      break;
    if (len == 126) {
      if (ws_read(ws, h, 2))
        break;
      len = (h[0] << 8) | h[1];
    } else if (len == 127) {
      if (ws_read(ws, h, 8))
        break;
      for (len = 0, i = 0; i < 8; i++)
        len = (len << 8) | h[i];
    }
    if (op >= 8) {                     /* close, ping, pong */
      char ctl[126];
      if (len > 125 || ws_read(ws, ctl, len) || op == 8)
        break;
      if (op == 9 && ws_send(ws, 10, ctl, len))
        break;
      continue;
    }
    if (len > REMOTE_MSG_MAX - used)
      break;
    m2 = realloc(msg, used + len + 1);
    if (m2 == NULL)
      break;
    msg = m2;
    if (ws_read(ws, msg + used, len))
      break;
    used += len;
    msg[used] = '\0';
    if (fin) {
      *err = 0;
      return msg;
    }
  }
  free(msg);
  return NULL;
}

/* **************************************************************************
 * SSAP
 * *************************************************************************/

void
remote_ssap_reset ( remote_ssap_t *s )
{
  memset(s, 0, sizeof(*s));
  s->main.fd = s->input.fd = -1;
}

void
remote_ssap_close ( remote_ssap_t *s )
{
  ws_close(&s->input);
  ws_close(&s->main);
  s->registered = 0;
}

int
remote_ssap_open ( remote_ssap_t *s, const char *address )
{
  remote_ssap_close(s);
  strlcpy(s->address, address, sizeof(s->address));
  if (ws_open(&s->main, address, 3001, 1, "/") &&
      ws_open(&s->main, address, 3000, 0, "/"))
    return -1;
  return 0;
}

static int
ssap_send ( remote_ssap_t *s, htsmsg_t *m )
{
  char *str = htsmsg_json_serialize_to_str(m, 0);
  int r = ws_send(&s->main, 1, str, strlen(str));
  free(str);
  htsmsg_destroy(m);
  return r;
}

static htsmsg_t *
ssap_recv ( remote_ssap_t *s, int ms, int *err )
{
  char *str = ws_recv(&s->main, ms, err);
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

  until = mclk() + ms2mono(ask ? SSAP_PAIR_TIMEOUT : SSAP_ANSWER_TIMEOUT * 2);
  while (mclk() < until) {
    m = ssap_recv(s, mono2ms(until - mclk()), &err);
    if (m == NULL) {
      if (!err)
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
  until = mclk() + ms2mono(SSAP_ANSWER_TIMEOUT);
  while (mclk() < until) {
    m = ssap_recv(s, mono2ms(until - mclk()), &err);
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
        ws_open(&s->input, s->address, port, tls, where);
      }
      htsmsg_destroy(p);
      if (s->input.fd < 0)
        return -1;
    }
    snprintf(buf, sizeof(buf), "type:button\nname:%s\n\n", name);
    /* a connection that the TV has closed meanwhile shows as readable */
    if (ws_wait(&s->input, 0) == 0 && !ws_send(&s->input, 1, buf, strlen(buf)))
      return 0;
    ws_close(&s->input);
  }
  return -1;
}
