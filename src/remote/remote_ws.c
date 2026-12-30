/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 *  Remote control - websocket client for the TVs' own remote controls
 */
#include <poll.h>
#include <sys/socket.h>

#include "remote_private.h"

#if ENABLE_SSL
#include <openssl/evp.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#endif

#define WS_TIMEOUT 3                   /* s, for a message that has begun */

void
remote_ws_close ( remote_ws_t *ws )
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
    if (getmonoclock() > ws->until)
      return -1;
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
int
remote_ws_wait ( remote_ws_t *ws, int ms )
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

#if ENABLE_SSL
static int
ws_cert ( remote_ws_t *ws )
{
  X509 *x = SSL_get_peer_certificate(ws->ssl);
  uint8_t md[EVP_MAX_MD_SIZE];
  unsigned int len = 0;
  int r = x && X509_digest(x, EVP_sha256(), md, &len) && len == 32 ? 0 : -1;

  if (r == 0)
    bin2hex(ws->cert, sizeof(ws->cert), md, len);
  X509_free(x);
  return r;
}
#endif

int
remote_ws_open ( remote_ws_t *ws, const char *address, int port, int tls, const char *path )
{
  char buf[2048], key64[32];
  uint8_t key[16];
  size_t n = 0;

  ws->ssl = ws->ctx = NULL;
  ws->cert[0] = '\0';
  ws->fd = remote_connect(address, port, WS_TIMEOUT);
  if (ws->fd < 0)
    return -1;

  if (tls) {
#if ENABLE_SSL
    if ((ws->ctx = SSL_CTX_new(SSLv23_client_method())) == NULL)
      goto error;
    /* older TVs only have what is weak by today's measure */
    SSL_CTX_set_cipher_list(ws->ctx, "DEFAULT:@SECLEVEL=0");
    SSL_CTX_set_verify(ws->ctx, SSL_VERIFY_NONE, NULL);
    if ((ws->ssl = SSL_new(ws->ctx)) == NULL ||
        !SSL_set_fd(ws->ssl, ws->fd) ||
        SSL_connect(ws->ssl) != 1 || ws_cert(ws))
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
  ws->until = getmonoclock() + sec2mono(WS_TIMEOUT);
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
  remote_ws_close(ws);
  return -1;
}

int
remote_ws_send ( remote_ws_t *ws, int opcode, const char *data, size_t len )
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
char *
remote_ws_recv ( remote_ws_t *ws, int ms, int *err )
{
  uint8_t h[8];
  uint64_t len;
  size_t used = 0;
  char *msg = NULL, *m2;
  int64_t until = getmonoclock() + ms2mono(ms);
  int i, r, op, fin;

  *err = 1;
  while (1) {
    if (msg == NULL) {
      /* waiting for a long time (pairing) must not hold up others */
      int64_t left = mono2ms(until - getmonoclock());
      if (!tvheadend_is_running() || (ws->cancel && atomic_get(ws->cancel)))
        return NULL;
      r = remote_ws_wait(ws, MINMAX(left, 0, 500));
      if (r < 0)
        return NULL;
      if (r == 0) {
        if (left > 0)
          continue;
        *err = 0;
        return NULL;
      }
      ws->until = getmonoclock() + sec2mono(WS_TIMEOUT);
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
      if (op == 9 && remote_ws_send(ws, 10, ctl, len))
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
