/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 *  Remote control - TVF's JSON-RPC over HTTP and Wake-on-LAN
 */
#define _GNU_SOURCE /* strcasestr() */
#include <ctype.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>

#include "remote_private.h"
#include "tcp.h"
#include "htsmsg_json.h"
#include "tvhlog.h"

#define TVF_CONNECT_TIMEOUT 1          /* s */
#define TVF_IO_TIMEOUT      3          /* s */

static int
tvf_read_all ( int fd, char **out, int *status )
{
  size_t size = 4096, used = 0, body = 0, want = 0;
  char *buf = malloc(size), *b2, *p;
  ssize_t r;

  while (buf) {
    if (used + 1 >= size) {
      if (size >= REMOTE_MSG_MAX)
        break;
      if ((b2 = realloc(buf, size *= 2)) == NULL)
        break;
      buf = b2;
    }
    r = recv(fd, buf + used, size - used - 1, 0);
    if (r < 0)
      break;
    used += r;
    buf[used] = '\0';
    if (!body && (p = strstr(buf, "\r\n\r\n")) != NULL) {
      if (strncmp(buf, "HTTP/1.", 7) || (*status = atoi(buf + 9)) != 200)
        break;
      body = p + 4 - buf;
      *p = '\0';
      p = strcasestr(buf, "\r\nContent-Length:");
      want = p ? strtoul(p + 17, NULL, 10) : 0;
    }
    if (body && ((want && used - body >= want) || r == 0)) {
      *out = strdup(buf + body);
      free(buf);
      return *out ? 0 : -1;
    }
    if (r == 0)
      break;
  }
  free(buf);
  return -1;
}

htsmsg_t *
remote_tvf_call ( remote_tvf_t *t, htsmsg_t *calls )
{
  struct timeval tv = { .tv_sec = TVF_IO_TIMEOUT };
  htsmsg_field_t *f;
  htsmsg_t *m, *res = NULL;
  htsbuf_queue_t q;
  char err[128], cred[130], cred64[256], *str, *answer = NULL;
  int fd, status = 0, id = 0;

  t->denied = 0;

  HTSMSG_FOREACH(f, calls)
    if ((m = htsmsg_get_map_by_field(f)) != NULL) {
      htsmsg_add_str(m, "jsonrpc", "2.0");
      htsmsg_add_u32(m, "id", ++id);
    }
  str = htsmsg_json_serialize_to_str(calls, 0);
  htsmsg_destroy(calls);
  fd = tcp_connect(t->address, t->port, NULL, err, sizeof(err), TVF_CONNECT_TIMEOUT);
  if (fd < 0) {
    free(str);
    return NULL;
  }
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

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
  if (tcp_write_queue(fd, &q) == 0 && tvf_read_all(fd, &answer, &status) == 0) {
    res = htsmsg_json_deserialize(answer);
    if (res && !res->hm_islist) {
      htsmsg_destroy(res);
      res = NULL;
    }
    free(answer);
  }
  t->denied = status == 401 || status == 403;
  htsbuf_queue_flush(&q);
  close(fd);
  return res;
}

int
remote_tvf_do ( remote_tvf_t *t, const char *method, htsmsg_t *params )
{
  htsmsg_t *l = htsmsg_create_list(), *m = htsmsg_create_map(), *res;
  int r = -1;

  htsmsg_add_str(m, "method", method);
  htsmsg_add_msg(m, "params", params ?: htsmsg_create_map());
  htsmsg_add_msg(l, NULL, m);
  res = remote_tvf_call(t, l);
  if (res) {
    m = htsmsg_get_map_in_list(res, 1);
    r = m && htsmsg_field_find(m, "error") == NULL ? 0 : 1;
    htsmsg_destroy(res);
  }
  return r;
}

int
remote_mac_parse ( const char *str, uint8_t mac[6] )
{
  int i, d, hi = -1, n = 0;

  for (i = 0; str && str[i]; i++) {
    if (str[i] == ':' || str[i] == '-' || str[i] == ' ')
      continue;
    if (!isxdigit((unsigned char)str[i]) || n >= 6)
      return -1;
    d = str[i] <= '9' ? str[i] - '0' : (str[i] | 32) - 'a' + 10;
    if (hi < 0) {
      hi = d;
    } else {
      mac[n++] = (hi << 4) | d;
      hi = -1;
    }
  }
  return n == 6 && hi < 0 ? 0 : -1;
}

void
remote_wake ( const char *macstr, const char *address )
{
  struct sockaddr_in sin = { .sin_family = AF_INET, .sin_port = htons(9) };
  uint8_t mac[6], pkt[102];
  struct in_addr a;
  int i, fd, on = 1;

  if (remote_mac_parse(macstr, mac))
    return;
  memset(pkt, 0xff, 6);
  for (i = 0; i < 16; i++)
    memcpy(pkt + 6 + i * 6, mac, 6);
  fd = tvh_socket(AF_INET, SOCK_DGRAM, 0);
  if (fd < 0)
    return;
  setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &on, sizeof(on));
  sin.sin_addr.s_addr = htonl(INADDR_BROADCAST);
  if (sendto(fd, pkt, sizeof(pkt), 0, (struct sockaddr *)&sin, sizeof(sin)) < 0)
    tvhdebug(LS_REMOTE, "%s: Wake-on-LAN failed: %s", address, strerror(errno));
  /* with several interfaces the limited broadcast takes the default one;
   * the TV's own network is the other guess, home networks are a /24 */
  if (inet_pton(AF_INET, address, &a) == 1) {
    sin.sin_addr.s_addr = a.s_addr | htonl(0xff);
    sendto(fd, pkt, sizeof(pkt), 0, (struct sockaddr *)&sin, sizeof(sin));
  }
  close(fd);
}
