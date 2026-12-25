/*
 *  IPTV - HTTP/HTTPS handler
 *
 *  Copyright (C) 2013 Adam Sutton
 *  Copyright (C) 2014,2015 Jaroslav Kysela
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation, either version 3 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#include "tvheadend.h"
#include "iptv_private.h"
#include "http.h"
#include "misc/m3u.h"
#include "openssl/aes.h"

#if AES_BLOCK_SIZE != 16
#error "Wrong openssl!"
#endif

#define HLS_SI_TBL_ANALYZE (4*188)

/* Failed requests in a row that are repeated without a longer pause */
#define HLS_FAST_RETRIES 20
/* The same before the source has worked for the first time */
#define HLS_FIRST_RETRIES 3

typedef struct http_priv {
  iptv_input_t  *mi;
  iptv_mux_t    *im;
  http_client_t *hc;
  gtimer_t       kick_timer;
  uint8_t        shutdown;
  uint8_t        started;       /* the source works */
  uint8_t        unpause;
  sbuf_t         m3u_sbuf;
  sbuf_t         key_sbuf;
  int            m3u_header;
  uint64_t       off;
  char          *host_url;
  int64_t        hls_seq;       /* number of the next segment */
  int64_t        hls_list_seq;  /* number of the first segment in the newest list */
  int            hls_list_back; /* the last list was older than the newest one */
  int            hls_duration;  /* target duration in seconds */
  int            hls_failed;    /* requests that have failed in a row */
  uint8_t        hls_loading;   /* the current request is for a segment */
  uint8_t        hls_waiting;   /* no request, iptv_http_reload() is scheduled */
  char          *hls_url;
  uint8_t        hls_url2;
  uint8_t        hls_encrypted;
  char          *hls_url_after_key;
  char          *hls_key_url;
  htsmsg_t      *hls_m3u;
  htsmsg_t      *hls_key;
  struct {
    char          tmp[AES_BLOCK_SIZE];
    int           tmp_len;
    AES_KEY       key;
    unsigned char iv[AES_BLOCK_SIZE];
  } hls_aes128;
} http_priv_t;

/***/

static int iptv_http_complete ( http_client_t *hc );
static int iptv_http_complete_key ( http_client_t *hc );
static void iptv_http_failed ( http_client_t *hc );

/*
 *
 */
static char *
iptv_http_get_url( http_priv_t *hp, htsmsg_t *m )
{
  htsmsg_t *items, *item, *inf, *sel = NULL, *key;
  htsmsg_field_t *f;
  int64_t seq, first, bandwidth, sel_bandwidth = 0;
  int num, back, width, height, sel_width = 0, sel_height = 0;
  const char *s;

  items = htsmsg_get_list(m, "items");

  /*
   * sequence sync
   */
  if (!hp->hls_url2) {
    /* RFC 8216, section 4.3.3: a list of segments always has a target duration,
     * and the numbers start at zero if there is no media sequence */
    seq = htsmsg_get_s64_or_default(m, "targetduration", -1) >= 0 ? 0 : -1;
    seq = htsmsg_get_s64_or_default(m, "media-sequence", seq);
    if (seq >= 0) {
      hp->hls_url2 = 1;
      hp->hls_m3u = m;
      if (hp->hls_url == NULL && hp->hc->hc_url != NULL)
        hp->hls_url = strdup(hp->hc->hc_url);
    }
    if (seq >= 0) {
      hp->hls_duration = MINMAX(htsmsg_get_s64_or_default(m, "targetduration", 2), 1, 20);
      num = 0;
      if (items)
        HTSMSG_FOREACH(f, items) num++;
      first = seq;
      /* This list ends before the newest one started. Either it is an old copy
       * (from a cache, or from another server behind the same address), or the
       * server has restarted its numbering. In the second case, the next list
       * looks like this as well. */
      back = num > 0 && seq <= hp->hls_list_seq - num;
      if (back && hp->hls_list_back) {
        tvhdebug(LS_IPTV, "HLS - media sequence went back from %"PRId64" to %"PRId64,
                 hp->hls_seq, seq);
        hp->hls_seq = hp->hls_list_seq = seq;
        back = 0;
      }
      hp->hls_list_back = back;
      /* skip the segments that were already played */
      for (; seq < hp->hls_seq && num > 0; seq++, num--)
        htsmsg_field_destroy(items, HTSMSG_FIRST(items));
      /* this is the first list, or we have missed some segments */
      if (hp->hls_seq < seq)
        hp->hls_seq = seq;
      if (first > hp->hls_list_seq)
        hp->hls_list_seq = first;
    }
    htsmsg_delete_field(m, "media-sequence");
  }

  /*
   * extract the URL
   */
  if (items == NULL)
    return NULL;
  HTSMSG_FOREACH(f, items) {
    if ((item = htsmsg_field_get_map(f)) == NULL) continue;
    inf = htsmsg_get_map(item, "stream-inf");
    if (inf) {
      bandwidth = htsmsg_get_s64_or_default(inf, "BANDWIDTH", 0);
      s = htsmsg_get_str(inf, "RESOLUTION");
      width = height = 0;
      if (s)
        sscanf(s, "%dx%d", &width, &height);
      if (htsmsg_get_str(item, "m3u-url"))
        if ((width == 0 && sel_bandwidth < bandwidth) ||
            (bandwidth > 200000 && sel_width < width && sel_height < height) ||
            (sel == NULL && bandwidth > 1000)) {
          sel = item;
          sel_bandwidth = bandwidth;
          sel_width = width;
          sel_height = height;
        }
    } else {
      s = htsmsg_get_str(item, "m3u-url");
      if (s && s[0]) {
        key = htsmsg_get_map(item, "x-key");
        if (key && strcmp(htsmsg_get_str(key, "METHOD") ?: "NONE", "NONE") != 0)
          key = htsmsg_copy(key);
        else
          key = NULL;
        s = strdup(s);
        htsmsg_field_destroy(items, f);
        if (hp->hls_url) {
          hp->hls_url2 = 1;
          hp->hls_m3u = m;
          htsmsg_destroy(hp->hls_key);
          hp->hls_key = key;
          hp->hls_seq++;
        } else {
          htsmsg_destroy(key);
        }
        return (char *)s;
      }
    }
  }
  if (sel && hp->hls_url == NULL) {
    inf = htsmsg_get_map(sel, "stream-inf");
    bandwidth = htsmsg_get_s64_or_default(inf, "BANDWIDTH", 0);
    tvhdebug(LS_IPTV, "HLS - selected stream %s, %"PRId64"kb/s, %s",
             htsmsg_get_str(inf, "RESOLUTION"),
             bandwidth / 1024,
             htsmsg_get_str(inf, "CODECS"));
    s = htsmsg_get_str(sel, "m3u-url");
    if (s && s[0]) {
      free(hp->hls_url);
      hp->hls_url = strdup(s);
      return strdup(s);
    }
  }
  return NULL;
}

/*
 *
 */
static void
iptv_http_data_aes128 ( http_priv_t *hp, sbuf_t *sb, int off )
{
  unsigned char *in  = sb->sb_data + off;
  unsigned char *out = in;
  size_t size        = sb->sb_ptr - off;

  AES_cbc_encrypt(in, out, size, &hp->hls_aes128.key, hp->hls_aes128.iv, AES_DECRYPT);
}

/*
 *
 */
static void
iptv_http_kick_cb( void *aux )
{
  http_client_t *hc = aux;
  http_priv_t *hp;
  iptv_mux_t *im;

  if (hc == NULL) return;
  hp = hc->hc_aux;
  if (hp == NULL) return;
  im = hp->im;
  if (im == NULL) return;

  if (hp->unpause) {
    hp->unpause = 0;
    if (im->mm_active && !hp->shutdown)
      mtimer_arm_rel(&im->im_pause_timer, iptv_input_unpause, im, sec2mono(1));
  }
}

/*
 * Connected
 */
static int
iptv_http_header ( http_client_t *hc )
{
  http_priv_t *hp = hc->hc_aux;
  iptv_mux_t *im;
  char *argv[3], *s;
  int n;

  if (hp == NULL)
    return 0;
  im = hp->im;
  if (im == NULL)
    return 0;

  /* multiple headers for redirections */
  if (hc->hc_code != HTTP_STATUS_OK)
    return 0;

  s = http_arg_get(&hc->hc_args, "Content-Type");
  if (s) {
    n = http_tokenize(s, argv, ARRAY_SIZE(argv), ';');
    if (n > 0 &&
        (strcasecmp(s, "audio/mpegurl") == 0 ||
         strcasecmp(s, "audio/x-mpegurl") == 0 ||
         strcasecmp(s, "application/x-mpegurl") == 0 ||
         strcasecmp(s, "application/apple.vnd.mpegurl") == 0 ||
         strcasecmp(s, "application/vnd.apple.mpegurl") == 0)) {
      if (hp->m3u_header > 10) {
        hp->m3u_header = 0;
        return 0;
      }
      hp->m3u_header++;
      sbuf_reset(&hp->m3u_sbuf, 8192);
      sbuf_reset(&hp->key_sbuf, 32);
      hp->hls_encrypted = 0;
      return 0;
    }
  }

  hp->m3u_header = 0;
  hp->off = 0;
  tvh_mutex_lock(&iptv_lock);
  iptv_input_recv_flush(im);
  tvh_mutex_unlock(&iptv_lock);

  return 0;
}

/*
 * Receive data
 */
static int
iptv_http_data
  ( http_client_t *hc, void *buf, size_t len )
{
  http_priv_t *hp = hc->hc_aux;
  iptv_mux_t *im;
  int pause = 0, off, rem;
  sbuf_t *sb;

  if (hp == NULL || hp->shutdown || hp->im == NULL ||
      hc->hc_code != HTTP_STATUS_OK)
    return 0;

  im = hp->im;

  if (hp->m3u_header) {
    sbuf_append(&hp->m3u_sbuf, buf, len);
    return 0;
  }
  if (hc->hc_data_complete == iptv_http_complete_key) {
    sbuf_append(&hp->key_sbuf, buf, len);
    return 0;
  }

  tvh_mutex_lock(&iptv_lock);

  sb = &im->mm_iptv_buffer;
  if (hp->hls_encrypted) {
    off = sb->sb_ptr;
    if (hp->hls_aes128.tmp_len + len >= AES_BLOCK_SIZE) {
      if (hp->hls_aes128.tmp_len) {
        sbuf_append(sb, hp->hls_aes128.tmp, hp->hls_aes128.tmp_len);
        rem = AES_BLOCK_SIZE - hp->hls_aes128.tmp_len;
        hp->hls_aes128.tmp_len = 0;
        sbuf_append(sb, buf, rem);
        len -= rem;
        buf += rem;
      }
      rem = len % AES_BLOCK_SIZE;
      sbuf_append(sb, buf, len - rem);
      buf += len - rem;
      len = rem;
    }
    memcpy(hp->hls_aes128.tmp + hp->hls_aes128.tmp_len, buf, len);
    hp->hls_aes128.tmp_len += len;
    if (off == sb->sb_ptr) {
      tvh_mutex_unlock(&iptv_lock);
      return 0;
    }
    buf = sb->sb_data + sb->sb_ptr;
    len = sb->sb_ptr - off;
    assert((len % 16) == 0);
    iptv_http_data_aes128(hp, sb, off);
  } else {
    sbuf_append(sb, buf, len);
  }
  hp->off += len;
  hp->started = 1;

  if (len > 0)
    if (iptv_input_recv_packets(im, len) == 1)
      pause = hc->hc_pause = 1;

  if (pause) hp->unpause = 1;
  tvh_mutex_unlock(&iptv_lock);

  if (pause)
    gtimer_arm_rel(&hp->kick_timer, iptv_http_kick_cb, hc, 0);
  return 0;
}

/*
 * Complete data
 */
static int
iptv_http_reconnect ( http_client_t *hc, const char *url )
{
  url_t u;
  int r = -EINVAL;

  urlinit(&u);
  if (!urlparse(url, &u)) {
    tvh_mutex_lock(&hc->hc_mutex);
    hc->hc_keepalive = 0;
    hc->hc_redirects = 0;       /* a new request */
    r = http_client_simple_reconnect(hc, &u, HTTP_VERSION_1_1);
    tvh_mutex_unlock(&hc->hc_mutex);
    if (r < 0)
      tvherror(LS_IPTV, "cannot reopen http client: %d", r);
  } else {
    tvherror(LS_IPTV, "m3u url invalid '%s'", url);
  }
  urlreset(&u);
  return r;
}

/*
 * Fetch the list again. The server may have closed the connection while we were
 * waiting.
 */
static void
iptv_http_reload ( http_client_t *hc )
{
  http_priv_t *hp = hc->hc_aux;

  if (hp == NULL || hp->shutdown || hp->hls_url == NULL)
    return;
  hp->hls_waiting = 0;
  if (hc->hc_efd == NULL)
    http_client_register(hc);
  if (iptv_http_reconnect(hc, hp->hls_url) < 0)
    iptv_http_failed(hc);
}

static void
iptv_http_reload_later ( http_client_t *hc, http_priv_t *hp, int ms )
{
  htsmsg_destroy(hp->hls_m3u);
  hp->hls_m3u = NULL;
  hp->hls_url2 = 0;
  hp->hls_waiting = 1;
  http_client_call_later(hc, ms, iptv_http_reload);
}

/*
 * The list contains no new segment, either because the provider is late or
 * because we got an old copy. Fetch it again after half the target duration
 * (RFC 8216, section 6.3.4).
 */
static int
iptv_http_wait_for_segment ( http_client_t *hc, http_priv_t *hp )
{
  if (hp->hls_m3u == NULL || hp->hls_url == NULL)
    return 0;
  if (htsmsg_get_bool_or_default(hp->hls_m3u, "x-endlist", 0)) {
    tvhdebug(LS_IPTV, "HLS - end of the list after segment %"PRId64, hp->hls_seq - 1);
    return 1;
  }
  hp->started = 1;
  tvhdebug(LS_IPTV, "HLS - no new segment after %"PRId64", trying again in %d ms",
           hp->hls_seq - 1, hp->hls_duration * 500);
  iptv_http_reload_later(hc, hp, hp->hls_duration * 500);
  return 1;
}

/*
 * A request has failed. A live playlist is loaded again after a while: the
 * segment may have been late, or another server behind the same name may answer
 * the next time. If nothing has worked so far, the services look for another
 * source. If a stream without a playlist breaks off, nothing is done here: the
 * services notice on their own that there is no more data.
 */
static void
iptv_http_failed ( http_client_t *hc )
{
  http_priv_t *hp = hc->hc_aux;
  int ms;

  if (hp->hls_url && (hp->started || hp->hls_failed < HLS_FIRST_RETRIES)) {
    if (hc->hc_data_complete == iptv_http_complete_key) {
      hc->hc_data_complete = iptv_http_complete;
      free(hp->hls_key_url);
      hp->hls_key_url = NULL;
      free(hp->hls_url_after_key);
      hp->hls_url_after_key = NULL;
    }
    /* repeat this segment unless a part of it has been played */
    if (hp->hls_loading && hp->off == 0)
      hp->hls_seq--;
    hp->hls_loading = 0;
    hp->m3u_header = 0;
    ms = hp->hls_failed < HLS_FAST_RETRIES ? hp->hls_duration * 500 : 20000;
    if (hp->hls_failed++ == 0)
      tvhwarn(LS_IPTV, "HLS - a request to %s has failed, loading the list again", hc->hc_host);
    else
      tvhdebug(LS_IPTV, "HLS - %d requests to %s have failed, trying again in %d ms",
               hp->hls_failed, hc->hc_host, ms);
    iptv_http_reload_later(hc, hp, ms);
    return;
  }
  if (hp->started || http_client_callback_lock(hc, &global_lock))
    return;
  if (!hp->shutdown)
    iptv_input_tune_failed(hp->im);
  tvh_mutex_unlock(&global_lock);
}

/*
 * Check the status of a complete response. A redirection is not the end of the
 * request, and the client follows it.
 */
static int
iptv_http_response_ok ( http_client_t *hc )
{
  if (hc->hc_code == HTTP_STATUS_OK)
    return 1;
  if (!http_client_is_redirected(hc)) {
    tvhlog(((http_priv_t *)hc->hc_aux)->started ? LOG_DEBUG : LOG_ERR, LS_IPTV,
           "%s:%d answers with the status %d", hc->hc_host, hc->hc_port, hc->hc_code);
    iptv_http_failed(hc);
  }
  return 0;
}

static int
iptv_http_complete
  ( http_client_t *hc )
{
  http_priv_t *hp = hc->hc_aux;
  const char *s;
  char *url;
  htsmsg_t *m, *m2;
  int64_t seq;
  int r = -EINVAL, i;

  if (hp == NULL || hp->shutdown || hp->im == NULL || !iptv_http_response_ok(hc))
    return 0;

  if (hp->hls_loading) {
    hp->hls_loading = 0;
    if (hp->hls_failed > 0)
      tvhdebug(LS_IPTV, "HLS - segment %"PRId64" arrived after %d failed requests",
               hp->hls_seq - 1, hp->hls_failed);
    hp->hls_failed = 0;
  }

  if (hp->m3u_header) {
    hp->m3u_header = 0;

    sbuf_append(&hp->m3u_sbuf, "", 1);

    if (hc->hc_url) {
      free(hp->host_url);
      hp->host_url = tvh_strdup(hc->hc_url);
    }
    m = parse_m3u((char *)hp->m3u_sbuf.sb_data, NULL, hp->host_url);
    sbuf_free(&hp->m3u_sbuf);
url:
    url = iptv_http_get_url(hp, m);
    if (hp->hls_m3u == m)
      m = NULL;
    if (url == NULL) {
      /* the key belongs to the previous segment */
      htsmsg_destroy(hp->hls_key);
      hp->hls_key = NULL;
      if (!iptv_http_wait_for_segment(hc, hp)) {
        tvherror(LS_IPTV, "m3u contents parsing failed");
        iptv_http_failed(hc);
      }
      goto fin;
    }
    if (hp->hls_url2) {
      hp->hls_loading = 1;
      hp->off = 0;
    }
    /* An encrypted segment may be followed by a clear one (an advertisement) */
    hp->hls_encrypted = 0;
    hp->hls_aes128.tmp_len = 0;
    if (hp->hls_key) {
      s = htsmsg_get_str(hp->hls_key, "METHOD");
      if (s == NULL || strcmp(s, "AES-128")) {
        tvherror(LS_IPTV, "unknown crypto method '%s'", s);
        goto end;
      }
      memset(&hp->hls_aes128.iv, 0, sizeof(hp->hls_aes128.iv));
      s = htsmsg_get_str(hp->hls_key, "IV");
      if (s != NULL) {
        if (s[0] != '0' || (s[1] != 'x' && s[1] != 'X') ||
            strlen(s) != (AES_BLOCK_SIZE * 2) + 2) {
          tvherror(LS_IPTV, "unknown IV type or length (%s)", s);
          goto end;
        }
        hex2bin(hp->hls_aes128.iv, sizeof(hp->hls_aes128.iv), s + 2);
      } else {
        /* RFC 8216, section 5.2: use the number of the segment */
        seq = hp->hls_seq - 1;
        for (i = AES_BLOCK_SIZE - 1; i >= AES_BLOCK_SIZE - 8; i--, seq >>= 8)
          hp->hls_aes128.iv[i] = seq & 0xff;
      }
      s = htsmsg_get_str(hp->hls_key, "URI");
      if (s == NULL) {
        tvherror(LS_IPTV, "no URI in KEY attribute");
        goto end;
      }
      hp->hls_encrypted = 1;
      if (strcmp(hp->hls_key_url ?: "", s)) {
        free(hp->hls_key_url);
        hp->hls_key_url = strdup(s);
        free(hp->hls_url_after_key);
        hp->hls_url_after_key = url;
        url = strdup(s);
        hc->hc_data_complete = iptv_http_complete_key;
        sbuf_reset(&hp->key_sbuf, 32);
      }
    }
    tvhtrace(LS_IPTV, "m3u url: '%s'", url);
new_m3u:
    r = iptv_http_reconnect(hc, url);
end:
    if (r < 0)
      iptv_http_failed(hc);
    free(url);
fin:
    htsmsg_destroy(m);
  } else {
    if (hp->hls_url && hp->hls_m3u) {
      m = hp->hls_m3u;
      hp->hls_m3u = NULL;
      m2 = htsmsg_get_list(m, "items");
      if (m2 && htsmsg_is_empty(m2)) {
        r = htsmsg_get_bool_or_default(m, "x-endlist", 0);
        hp->hls_url2 = 0;
        if (r == 0) {
          url = tvh_strdup(hp->hls_url);
          goto new_m3u;
        }
        htsmsg_destroy(m);
      } else {
        goto url;
      }
    }
  }
  return 0;
}

static int
iptv_http_complete_key
  ( http_client_t *hc )
{
  http_priv_t *hp = hc->hc_aux;

  if (hp == NULL || hp->shutdown || !iptv_http_response_ok(hc))
    return 0;
  tvhtrace(LS_IPTV, "received key len %d", hp->key_sbuf.sb_ptr);
  if (hp->key_sbuf.sb_ptr != AES_BLOCK_SIZE) {
    tvherror(LS_IPTV, "AES-128 key wrong length (%d)", hp->key_sbuf.sb_ptr);
    iptv_http_failed(hc);
    return 0;
  }
  AES_set_decrypt_key(hp->key_sbuf.sb_data, 128, &hp->hls_aes128.key);
  hc->hc_data_complete = iptv_http_complete;
  if (iptv_http_reconnect(hc, hp->hls_url_after_key) < 0)
    iptv_http_failed(hc);
  free(hp->hls_url_after_key);
  hp->hls_url_after_key = NULL;
  htsmsg_destroy(hp->hls_key);
  hp->hls_key = NULL;
  return 0;
}

/*
 * The connection is closed, or it could not be made
 */
static void
iptv_http_closed ( http_client_t *hc, int err )
{
  http_priv_t *hp = hc->hc_aux;

  if (err != 0 && !hp->shutdown && !hp->hls_waiting)
    iptv_http_failed(hc);
}

/*
 * Custom headers
 */
static void
iptv_http_create_header
  ( http_client_t *hc, http_arg_list_t *h, const url_t *url, int keepalive )
{
  http_priv_t *hp = hc->hc_aux;

  if (hp == NULL || hp->shutdown || hp->im == NULL)
    return;
  http_client_basic_args(hc, h, url, keepalive);
  http_client_add_args(hc, h, hp->im->mm_iptv_hdr);
}

/*
 *
 */
static void
iptv_http_free( http_priv_t *hp )
{
  hp->shutdown = 1;
  if (hp->hc)
    http_client_close(hp->hc);
  sbuf_free(&hp->m3u_sbuf);
  sbuf_free(&hp->key_sbuf);
  htsmsg_destroy(hp->hls_m3u);
  htsmsg_destroy(hp->hls_key);
  free(hp->hls_url);
  free(hp->hls_url_after_key);
  free(hp->hls_key_url);
  free(hp->host_url);
  free(hp);
}

/*
 * Setup HTTP(S) connection
 */
static int
iptv_http_start
  ( iptv_input_t *mi, iptv_mux_t *im, const char *raw, const url_t *u )
{
  http_priv_t *hp;
  http_client_t *hc;
  int r;

  sbuf_reset_and_alloc(&im->mm_iptv_buffer, IPTV_BUF_SIZE);

  hp = tvh_calloc(1, sizeof(*hp));
  hp->mi = mi;
  hp->im = im;
  hp->hls_duration = 2;
  if (!(hc = http_client_create(hp, HTTP_VERSION_1_1, u->scheme,
                                u->host, u->port, NULL))) {
    iptv_http_free(hp);
    return SM_CODE_TUNING_FAILED;
  }
  hc->hc_hdr_create      = iptv_http_create_header;
  hc->hc_hdr_received    = iptv_http_header;
  hc->hc_data_received   = iptv_http_data;
  hc->hc_data_complete   = iptv_http_complete;
  hc->hc_conn_closed     = iptv_http_closed;
  hc->hc_handle_location = 1;        /* allow redirects */
  hc->hc_io_size         = 128*1024; /* increase buffering */
  hp->hc = hc;
  im->im_data = hp;
  sbuf_init(&hp->m3u_sbuf);
  sbuf_init(&hp->key_sbuf);
  iptv_input_mux_started(hp->mi, im, 1);
  http_client_register(hc);          /* register to the HTTP thread */
  r = http_client_simple(hc, u);
  if (r < 0) {
    iptv_http_free(hp);
    im->im_data = NULL;
    return SM_CODE_TUNING_FAILED;
  }

  return 0;
}

/*
 * Stop connection
 */
static void
iptv_http_stop
  ( iptv_input_t *mi, iptv_mux_t *im )
{
  http_priv_t *hp = im->im_data;

  hp->shutdown = 1;
  tvh_mutex_unlock(&iptv_lock);
  http_client_close(hp->hc);
  tvh_mutex_lock(&iptv_lock);
  /* The last data may have armed this timer. */
  gtimer_disarm(&hp->kick_timer);
  hp->hc = NULL;
  im->im_data = NULL;
  iptv_http_free(hp);
}


/*
 * Pause/Unpause
 */
static void
iptv_http_pause
  ( iptv_input_t *mi, iptv_mux_t *im, int pause )
{
  http_priv_t *hp = im->im_data;

  assert(pause == 0);
  http_client_unpause(hp->hc);
}

/*
 * Initialise HTTP handler
 */

void
iptv_http_init ( void )
{
  static iptv_handler_t ih[] = {
    {
      .scheme = "http",
      .buffer_limit = 5000,
      .start  = iptv_http_start,
      .stop   = iptv_http_stop,
      .pause  = iptv_http_pause
    },
    {
      .scheme  = "https",
      .buffer_limit = 5000,
      .start  = iptv_http_start,
      .stop   = iptv_http_stop,
      .pause  = iptv_http_pause
    }
  };
  iptv_handler_register(ih, 2);
}
