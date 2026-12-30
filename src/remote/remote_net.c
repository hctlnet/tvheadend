/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 *  Remote control - connections to the TVs, HTTP requests and Wake-on-LAN
 */
#define _GNU_SOURCE /* strcasestr() */
#include <ctype.h>
#include <netdb.h>
#include <poll.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>

#include "remote_private.h"
#include "tcp.h"
#include "tvhlog.h"

#define CONNECT_TIMEOUT 1              /* s */

int
remote_connect ( const char *address, int port, int timeout )
{
  struct timeval tv = { .tv_sec = timeout };
  char err[128] = "";
  int fd = tcp_connect(address, port, NULL, err, sizeof(err), CONNECT_TIMEOUT);

  if (fd < 0) {
    tvhtrace(LS_REMOTE, "%s:%d: %s", address, port, err);
    return -1;
  }
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
  return fd;
}

/* the parts of a chunked body, put together in place */
static void
http_dechunk ( char *s )
{
  char *d = s, *e;
  size_t n, left = strlen(s);

  while ((n = strtoul(s, &e, 16)) > 0 && (e = strstr(e, "\r\n")) != NULL) {
    left -= e + 2 - s;
    s = e + 2;
    if (n > left)
      n = left;
    memmove(d, s, n);
    d += n;
    s += n;
    left -= n;
    if (left >= 2 && !strncmp(s, "\r\n", 2)) {
      s += 2;
      left -= 2;
    }
  }
  *d = '\0';
}

/* the value of a header, NULL = there is none */
static const char *
http_header ( const char *head, const char *name )
{
  const char *p = strcasestr(head, name);

  if (p)
    for (p += strlen(name); *p == ' ' || *p == '\t'; p++);
  return p;
}

/* waits for something to read: 0 = there is, -1 = the time is over */
static int
http_wait ( int fd, int64_t until )
{
  struct pollfd p = { .fd = fd, .events = POLLIN };
  int64_t left;
  int r;

  do {
    if ((left = until - getmonoclock()) <= 0)
      return -1;
    r = poll(&p, 1, mono2ms(left) + 1);
  } while (r == 0 || (r < 0 && errno == EINTR));
  return r > 0 ? 0 : -1;
}

/* reads an answer until it is complete or the time is over */
static char *
http_read ( int fd, int64_t until, int *status )
{
  size_t size = 4096, used = 0, body = 0;
  int64_t want = -1;                   /* -1 = until the end of the connection */
  int chunked = 0, done = 0;
  char *buf = malloc(size), *b2, *p;
  const char *v;
  ssize_t r;

  while (buf && !done) {
    if (used + 1 >= size) {
      if (size >= REMOTE_MSG_MAX || (b2 = realloc(buf, size *= 2)) == NULL)
        break;
      buf = b2;
    }
    if (http_wait(fd, until) || (r = recv(fd, buf + used, size - used - 1, 0)) < 0)
      break;
    used += r;
    buf[used] = '\0';
    if (!body && (p = strstr(buf, "\r\n\r\n")) != NULL) {
      if (strncmp(buf, "HTTP/1.", 7) || (*status = atoi(buf + 9)) != 200)
        break;
      body = p + 4 - buf;
      *p = '\0';
      if ((v = http_header(buf, "\r\nContent-Length:")) != NULL)
        want = strtoul(v, NULL, 10);
      v = http_header(buf, "\r\nTransfer-Encoding:");
      chunked = v && !strncasecmp(v, "chunked", 7);
    }
    if (body)
      done = chunked ? used - body >= 5 && !strcmp(buf + used - 5, "0\r\n\r\n") :
             want >= 0 ? used - body >= want : r == 0;
    if (r == 0)
      break;
  }
  if (!done) {
    free(buf);
    return NULL;
  }
  if (chunked)
    http_dechunk(buf + body);
  memmove(buf, buf + body, strlen(buf + body) + 1);
  return buf;
}

int
remote_http ( const char *address, int port, int timeout, htsbuf_queue_t *request,
              char **answer, int *status )
{
  const int64_t until = getmonoclock() + sec2mono(CONNECT_TIMEOUT + timeout);
  const int fd = remote_connect(address, port, timeout);

  *status = 0;
  *answer = NULL;
  if (fd >= 0 && tcp_write_queue(fd, request) == 0)
    *answer = http_read(fd, until, status);
  htsbuf_queue_flush(request);
  if (fd < 0)
    return -1;
  close(fd);
  if (*answer == NULL)
    tvhtrace(LS_REMOTE, "%s:%d: no answer, status %d", address, port, *status);
  return *answer ? 0 : -2;
}

/* the address may be a name */
static int
remote_ipv4 ( const char *address, struct in_addr *ip )
{
  struct addrinfo hints = { .ai_family = AF_INET, .ai_socktype = SOCK_STREAM }, *res = NULL;

  if (inet_pton(AF_INET, address, ip) == 1)
    return 0;
  if (getaddrinfo(address, NULL, &hints, &res) || res == NULL)
    return -1;
  *ip = ((struct sockaddr_in *)res->ai_addr)->sin_addr;
  freeaddrinfo(res);
  return 0;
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

int
remote_mac_find ( const char *address, char mac[18] )
{
  char line[256], ip[64], hw[32];
  uint8_t bin[6];
  unsigned int flags;
  struct in_addr want, a;
  FILE *fp;
  int r = -1;

  if (remote_ipv4(address, &want) || (fp = tvh_fopen("/proc/net/arp", "r")) == NULL)
    return -1;
  while (r && fgets(line, sizeof(line), fp))
    if (sscanf(line, "%63s %*s %x %31s", ip, &flags, hw) == 3 && (flags & 2) &&
        inet_pton(AF_INET, ip, &a) == 1 && a.s_addr == want.s_addr && strlen(hw) == 17 && remote_mac_parse(hw, bin) == 0) {
      strlcpy(mac, hw, 18);
      r = 0;
    }
  fclose(fp);
  return r;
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
  if (remote_ipv4(address, &a) == 0) {
    sin.sin_addr.s_addr = a.s_addr | htonl(0xff);
    sendto(fd, pkt, sizeof(pkt), 0, (struct sockaddr *)&sin, sizeof(sin));
  }
  close(fd);
}
