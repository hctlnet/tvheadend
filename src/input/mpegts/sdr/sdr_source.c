/*
 *  Tvheadend - software defined radios: the radio itself
 *
 *  An RTL-SDR stick at this computer (librtlsdr) or behind an rtl_tcp server:
 *  tuned to a frequency, it delivers unsigned 8-bit I/Q pairs at 2.048 Msps.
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
#include "tcp.h"
#include "sdr_private.h"

#include <poll.h>
#include <unistd.h>

#if ENABLE_SDR_USB
#include <rtl-sdr.h>
#endif

/* a stick is read by a thread of its own into a ring of a second of samples:
 * the stick has next to no buffer, samples that are not fetched at once are
 * lost (and the receiver loses its sync with them) */
#define SDR_USB_RING_SIZE  (4 * 1024 * 1024)
#define SDR_USB_BLOCK_SIZE 65536             /* 16 ms */
#define SDR_USB_GAPS       16                /* places in the ring where blocks were lost */

/* How much may still be on its way from an rtl_tcp server when it receives a
 * command, in ms: the block of 64 ms that it is filling, and the network */
#define SDR_TCP_DELAY      500
/* How long its first answer may take, in seconds. A server that is busy with
 * another client accepts the connection but sends nothing, and the original
 * rtl_tcp stays busy for up to five seconds after its client has left. */
#define SDR_TCP_ANSWER     7

struct sdr_source
{
  int            ss_fd;     /* rtl_tcp: the connection, else -1 */
  uint32_t       ss_tcp_tuner; /* what the server says about its tuner: the type ... */
  int            ss_tcp_gains; /* ... and the number of its gains */
  int64_t        ss_tcp_drop;  /* samples are dropped until this time, 0: none */
  int            ss_tcp_half;  /* the last byte that was read began an I/Q pair */
  int            ss_tcp_skip;  /* the next byte ends a pair that was dropped */
  int            ss_direct; /* direct sampling: the input, 0 the tuner */
  int            ss_ngains; /* the gains the tuner has, 0: not known */
  int            ss_gains[64]; /* each in tenths of a dB, rising ... */
  int            ss_gains_known; /* ... when they are known */
#if ENABLE_SDR_USB
  rtlsdr_dev_t  *ss_dev;
  char          *ss_name;
  pthread_t      ss_thread;
  int            ss_thread_started;
  tvh_mutex_t    ss_lock;   /* the ring */
  tvh_cond_t     ss_cond;
  uint8_t       *ss_ring;
  size_t         ss_rd, ss_fill;
  int            ss_stop;   /* the thread is to end */
  int            ss_idle;   /* no mux: the samples are dropped */
  int            ss_ended;  /* it did: the stick is gone */
  uint64_t       ss_lost;   /* bytes that found no room in the ring */
  /* where they were lost: before the byte "at" of the stream into the ring
   * (ss_wr_total counts what went in, ss_rd_total what came out), so that
   * the reader tells them there (sdr_source_read) */
  uint64_t       ss_wr_total, ss_rd_total;
  struct { uint64_t at, len; } ss_gaps[SDR_USB_GAPS];
  int            ss_ngaps;
  tvhlog_limit_t ss_loglimit;
#endif
};

/* **************************************************************************
 * librtlsdr
 * *************************************************************************/

int
sdr_usb_count ( void )
{
#if ENABLE_SDR_USB
  return (int)rtlsdr_get_device_count();
#else
  return 0;
#endif
}

int
sdr_usb_info
  ( int index, char *serial, size_t serial_size, char *name, size_t name_size )
{
#if ENABLE_SDR_USB
  char manufact[256] = "", product[256] = "", ser[256] = "";

  if (rtlsdr_get_device_usb_strings((uint32_t)index, manufact, product, ser))
    return -1;
  snprintf(serial, serial_size, "%s", ser);
  if (manufact[0] || product[0])
    snprintf(name, name_size, "%s%s%s", manufact, manufact[0] && product[0] ? " " : "", product);
  else
    snprintf(name, name_size, "%s", rtlsdr_get_device_name((uint32_t)index));
  return 0;
#else
  return -1;
#endif
}

/* the gain of the tuner that is nearest to the one asked for, where its
 * gains are known (a stick, an rtl_tcp radio by the type of its tuner);
 * else the one asked for */
static int
sdr_source_nearest_gain ( const sdr_source_t *ss, int gain )
{
  int i, best;

  if (ss->ss_ngains <= 0 || !ss->ss_gains_known)
    return gain;
  best = ss->ss_gains[0];
  for (i = 1; i < ss->ss_ngains; i++)
    if (abs(ss->ss_gains[i] - gain) < abs(best - gain))
      best = ss->ss_gains[i];
  return best;
}

#if ENABLE_SDR_USB

/* the frequency correction and the gain of the tuner (none when the
 * converter samples its input directly): the gain asked for, or - automatic
 * - the highest it has, from where sdr_source_gain_set() controls the level
 * (its own gain control where the gains are not known). The same at the
 * open and at a retune. */
static void
sdr_usb_gain ( sdr_source_t *ss, int gain, int ppm )
{
  rtlsdr_set_freq_correction(ss->ss_dev, ppm);
  if (ss->ss_direct)
    return;
  if (gain != SDR_GAIN_AUTO || ss->ss_ngains > 0) {
    rtlsdr_set_tuner_gain_mode(ss->ss_dev, 1);
    rtlsdr_set_tuner_gain(ss->ss_dev, gain != SDR_GAIN_AUTO ? sdr_source_nearest_gain(ss, gain)
                                                            : ss->ss_gains[ss->ss_ngains - 1]);
  } else {
    rtlsdr_set_tuner_gain_mode(ss->ss_dev, 0);
  }
}

/* a block of the stick into the ring; one that finds no room is lost as a
 * whole, the I/Q pairs stay in step */
static void
sdr_usb_block ( unsigned char *buf, uint32_t len, void *aux )
{
  sdr_source_t *ss = aux;
  size_t wr, part;
  int stop;

  tvh_mutex_lock(&ss->ss_lock);
  stop = ss->ss_stop;
  if (ss->ss_idle) {
    /* nothing */
  } else if (!stop && len <= SDR_USB_RING_SIZE - ss->ss_fill) {
    wr = (ss->ss_rd + ss->ss_fill) % SDR_USB_RING_SIZE;
    part = MIN((size_t)len, SDR_USB_RING_SIZE - wr);
    memcpy(ss->ss_ring + wr, buf, part);
    memcpy(ss->ss_ring, buf + part, len - part);
    ss->ss_fill += len;
    ss->ss_wr_total += len;
    tvh_cond_signal(&ss->ss_cond, 0);
  } else if (!stop) {
    ss->ss_lost += len;
    /* (more places than there is room for: the last one takes the rest,
     * a little early) */
    if (ss->ss_ngaps > 0 && (ss->ss_gaps[ss->ss_ngaps - 1].at == ss->ss_wr_total ||
                             ss->ss_ngaps == SDR_USB_GAPS)) {
      ss->ss_gaps[ss->ss_ngaps - 1].len += len;
    } else {
      ss->ss_gaps[ss->ss_ngaps].at = ss->ss_wr_total;
      ss->ss_gaps[ss->ss_ngaps].len = len;
      ss->ss_ngaps++;
    }
    if (tvhlog_limit(&ss->ss_loglimit, 10))
      tvhwarn(LS_SDR, "%s - the samples are not taken as fast as they come: %"PRIu64" ms of them lost so far",
              ss->ss_name, ss->ss_lost / (2 * SDR_SAMPLE_RATE / 1000));
  }
  tvh_mutex_unlock(&ss->ss_lock);
  if (stop)
    rtlsdr_cancel_async(ss->ss_dev);
}

static void *
sdr_usb_thread ( void *aux )
{
  sdr_source_t *ss = aux;

  /* returns when it is cancelled, or the stick is gone */
  rtlsdr_read_async(ss->ss_dev, sdr_usb_block, ss, 0, SDR_USB_BLOCK_SIZE);
  tvh_mutex_lock(&ss->ss_lock);
  ss->ss_ended = 1;
  tvh_cond_signal(&ss->ss_cond, 1);
  tvh_mutex_unlock(&ss->ss_lock);
  return NULL;
}

static int
sdr_usb_open
  ( sdr_source_t *ss, const sdr_device_t *sd, uint32_t freq, int gain, int ppm,
    int direct, char *err, size_t errsize )
{
  char serial[256], name[256];
  int index = -1, i, n, r;

  /* the stick by its serial number: the index changes with the sticks that
   * are plugged in. Several with one serial number: by their order, as
   * sdr_discover_usb() counts them (a stick that cannot be read counts
   * for none). */
  n = sdr_usb_count();
  for (i = 0, r = 0; i < n; i++) {
    if (sdr_usb_info(i, serial, sizeof(serial), name, sizeof(name)))
      continue;
    if (strcmp(serial, sd->sd_serial ?: "") == 0 && r++ == sd->sd_serial_nth) {
      index = i;
      break;
    }
  }
  if (index < 0) {
    snprintf(err, errsize, "the stick is not there");
    return -1;
  }
  if ((r = rtlsdr_open(&ss->ss_dev, (uint32_t)index)) < 0) {
    snprintf(err, errsize, "cannot open the stick (%d): in use, or no access to the USB device", r);
    ss->ss_dev = NULL;
    return -1;
  }
  ss->ss_direct = direct;
  if (direct && ((r = rtlsdr_set_direct_sampling(ss->ss_dev, direct)) < 0)) {
    snprintf(err, errsize, "the stick cannot sample its input %d directly (%d)", direct, r);
    return -1;
  }
  if ((r = rtlsdr_set_sample_rate(ss->ss_dev, SDR_SAMPLE_RATE)) < 0 ||
      (r = rtlsdr_set_center_freq(ss->ss_dev, freq)) < 0) {
    snprintf(err, errsize, "cannot tune the stick to %u Hz (%d)", freq, r);
    return -1;
  }
  rtlsdr_set_agc_mode(ss->ss_dev, direct ? 1 : 0);
  n = direct ? 0 : rtlsdr_get_tuner_gains(ss->ss_dev, NULL);
  if (n > 0 && n <= (int)ARRAY_SIZE(ss->ss_gains))
    ss->ss_ngains = rtlsdr_get_tuner_gains(ss->ss_dev, ss->ss_gains);
  ss->ss_gains_known = ss->ss_ngains > 0;
  sdr_usb_gain(ss, gain, ppm);
  rtlsdr_reset_buffer(ss->ss_dev);

  ss->ss_name = strdup(sd->sd_name);
  ss->ss_ring = malloc(SDR_USB_RING_SIZE);
  if (ss->ss_ring == NULL) {
    snprintf(err, errsize, "out of memory");
    return -1;
  }
  tvh_mutex_init(&ss->ss_lock, NULL);
  tvh_cond_init(&ss->ss_cond, 1);
  if (tvh_thread_create(&ss->ss_thread, NULL, sdr_usb_thread, ss, "sdr-usb")) {
    tvh_cond_destroy(&ss->ss_cond);
    tvh_mutex_destroy(&ss->ss_lock);
    snprintf(err, errsize, "no thread for the stick");
    return -1;
  }
  ss->ss_thread_started = 1;
  return 0;
}

static ssize_t
sdr_usb_read ( sdr_source_t *ss, uint8_t *buf, size_t len, int timeout_ms, uint64_t *lost )
{
  int64_t until = mclk() + ms2mono(timeout_ms);
  size_t n, part;

  tvh_mutex_lock(&ss->ss_lock);
  while (ss->ss_fill == 0 && !ss->ss_ended && ss->ss_ngaps == 0)
    if (tvh_cond_timedwait(&ss->ss_cond, &ss->ss_lock, until) == ETIMEDOUT)
      break;
  /* the samples lost before what is read now; what is read ends where the
   * next ones were lost */
  if (ss->ss_ngaps > 0 && ss->ss_gaps[0].at <= ss->ss_rd_total) {
    *lost = ss->ss_gaps[0].len;
    memmove(&ss->ss_gaps[0], &ss->ss_gaps[1], (ss->ss_ngaps - 1) * sizeof(ss->ss_gaps[0]));
    ss->ss_ngaps--;
  }
  n = MIN(len, ss->ss_fill);
  if (ss->ss_ngaps > 0 && ss->ss_gaps[0].at - ss->ss_rd_total < n)
    n = ss->ss_gaps[0].at - ss->ss_rd_total;
  if (n) {
    part = MIN(n, SDR_USB_RING_SIZE - ss->ss_rd);
    memcpy(buf, ss->ss_ring + ss->ss_rd, part);
    memcpy(buf + part, ss->ss_ring, n - part);
    ss->ss_rd = (ss->ss_rd + n) % SDR_USB_RING_SIZE;
    ss->ss_fill -= n;
    ss->ss_rd_total += n;
  } else if (ss->ss_ended) {
    tvh_mutex_unlock(&ss->ss_lock);
    return -1;
  }
  tvh_mutex_unlock(&ss->ss_lock);
  return (ssize_t)n;
}

static void
sdr_usb_close ( sdr_source_t *ss )
{
  if (ss->ss_thread_started) {
    /* the reading is cancelled here if it runs already, else by its first
     * block */
    tvh_mutex_lock(&ss->ss_lock);
    ss->ss_stop = 1;
    tvh_mutex_unlock(&ss->ss_lock);
    rtlsdr_cancel_async(ss->ss_dev);
    pthread_join(ss->ss_thread, NULL);
    tvh_cond_destroy(&ss->ss_cond);
    tvh_mutex_destroy(&ss->ss_lock);
  }
  if (ss->ss_dev)
    rtlsdr_close(ss->ss_dev);
  free(ss->ss_ring);
  free(ss->ss_name);
}
#endif

/* **************************************************************************
 * rtl_tcp: a command is its number and a parameter of 32 bits, big endian;
 * the server starts with "RTL0", the type of the tuner and the number of its
 * gains, then sends the samples
 * *************************************************************************/

/* The gains of the tuners as librtlsdr has them, in tenths of a dB, by the
 * type of the tuner in the head of rtl_tcp (as in librtlsdr 2.0.1:
 * rtlsdr_get_tuner_gains(), whose table rtl_tcp sets by index) */
static const int sdr_tcp_e4000_gains[] =
  { -10, 15, 40, 65, 90, 115, 140, 165, 190, 215, 240, 290, 340, 420 };
static const int sdr_tcp_fc0012_gains[] = { -99, -40, 71, 179, 192 };
static const int sdr_tcp_fc0013_gains[] =
  { -99, -73, -65, -63, -60, -58, -54, 58, 61, 63, 65, 67, 68, 70, 71,
    179, 181, 182, 184, 186, 188, 191, 197 };
static const int sdr_tcp_r82xx_gains[] =
  { 0, 9, 14, 27, 37, 77, 87, 125, 144, 157, 166, 197, 207, 229, 254,
    280, 297, 328, 338, 364, 372, 386, 402, 421, 434, 439, 445, 480, 496 };

/* the gains of the server's tuner, where the type has a table of as many
 * gains as the server tells (a librtlsdr of other tables: not known) */
static void
sdr_tcp_gains ( sdr_source_t *ss )
{
  const int *g = NULL;
  int n = 0;

  switch (ss->ss_tcp_tuner) {
  case 1: g = sdr_tcp_e4000_gains;  n = ARRAY_SIZE(sdr_tcp_e4000_gains);  break;
  case 2: g = sdr_tcp_fc0012_gains; n = ARRAY_SIZE(sdr_tcp_fc0012_gains); break;
  case 3: g = sdr_tcp_fc0013_gains; n = ARRAY_SIZE(sdr_tcp_fc0013_gains); break;
  case 5: /* R820T */
  case 6: /* R828D */
          g = sdr_tcp_r82xx_gains;  n = ARRAY_SIZE(sdr_tcp_r82xx_gains);  break;
  }
  if (g == NULL || n != ss->ss_ngains || n > (int)ARRAY_SIZE(ss->ss_gains))
    return;
  memcpy(ss->ss_gains, g, n * sizeof(*g));
  ss->ss_gains_known = 1;
}

static int
sdr_tcp_command ( int fd, uint8_t cmd, uint32_t param )
{
  uint8_t b[5] = { cmd, param >> 24, param >> 16, param >> 8, param };

  return tvh_write(fd, b, sizeof(b));
}

/*
 * Tunes the radio of the server, both when the connection is opened and later
 * over the same connection. Connecting again for every mux would mean waiting
 * each time until the server has released the previous connection. all: send
 * every setting, even if it should not have changed. The server keeps its stick
 * open between connections, so what one of them has set still applies to the
 * next. Direct sampling and the gain control of the RTL2832 are therefore always
 * sent at the start, also to switch them off (sdr_usb_open() does the same for
 * a stick). They come first because they decide what the frequency means.
 */
static int
sdr_tcp_tune ( sdr_source_t *ss, uint32_t freq, int gain, int ppm, int direct, int all )
{
  const int fd = ss->ss_fd;

  all |= direct != ss->ss_direct;
  ss->ss_direct = direct;
  /* (direct sampling: the gain control of the RTL2832, no tuner gain) */
  ss->ss_ngains = direct ? 0 : ss->ss_tcp_gains;
  ss->ss_gains_known = 0;
  if (!direct)
    sdr_tcp_gains(ss);
  if ((all && (sdr_tcp_command(fd, 0x09, (uint32_t)direct) ||
               sdr_tcp_command(fd, 0x08, direct ? 1 : 0) ||
               sdr_tcp_command(fd, 0x02, SDR_SAMPLE_RATE))) ||
      sdr_tcp_command(fd, 0x01, freq) ||
      sdr_tcp_command(fd, 0x05, (uint32_t)ppm))
    return -1;
  if (!direct) {
    if (sdr_tcp_command(fd, 0x03, gain != SDR_GAIN_AUTO || ss->ss_ngains > 0 ? 1 : 0))
      return -1;
    if (gain != SDR_GAIN_AUTO) {
      if (sdr_tcp_command(fd, 0x04, (uint32_t)sdr_source_nearest_gain(ss, gain)))
        return -1;
    } else if (ss->ss_ngains > 0) {
      if (sdr_tcp_command(fd, 0x0d, (uint32_t)ss->ss_ngains - 1))
        return -1;
    }
  }
  /* Samples that were taken before the server has tuned arrive first. They
   * belong to another window, whose stations would be taken for stations of
   * this one. */
  ss->ss_tcp_drop = getfastmonoclock() + ms2mono(SDR_TCP_DELAY);
  return 0;
}

static ssize_t
sdr_tcp_read ( sdr_source_t *ss, uint8_t *buf, size_t len, int timeout_ms )
{
  struct pollfd pfd;
  ssize_t r;

  pfd.fd = ss->ss_fd;
  pfd.events = POLLIN;
  r = poll(&pfd, 1, timeout_ms);
  if (r == 0 || (r < 0 && ERRNO_AGAIN(errno)))
    return 0;
  if (r < 0)
    return -1;
  r = read(ss->ss_fd, buf, len);
  if (r < 0 && ERRNO_AGAIN(errno))
    return 0;
  if (r <= 0)
    return -1;                 /* 0: the server closed the connection */
  /* (a read may end in the middle of a pair) */
  ss->ss_tcp_half ^= r & 1;
  if (ss->ss_tcp_drop) {
    if (getfastmonoclock() >= ss->ss_tcp_drop) {
      ss->ss_tcp_drop = 0;
      ss->ss_tcp_skip = ss->ss_tcp_half;
    }
    return 0;
  }
  if (ss->ss_tcp_skip) {
    ss->ss_tcp_skip = 0;
    memmove(buf, buf + 1, --r);
  }
  return r;
}

static int
sdr_tcp_open
  ( sdr_source_t *ss, const sdr_device_t *sd, uint32_t freq, int gain, int ppm,
    int direct, char *err, size_t errsize )
{
  uint8_t hdr[12];
  size_t got = 0;
  struct pollfd pfd;
  ssize_t r;
  int64_t end;
  int ms;

  ss->ss_fd = tcp_connect(sd->sd_host, sd->sd_port, NULL, err, errsize, 5);
  if (ss->ss_fd < 0)
    return -1;
  /* the header */
  end = getfastmonoclock() + sec2mono(SDR_TCP_ANSWER);
  while (got < sizeof(hdr)) {
    pfd.fd = ss->ss_fd;
    pfd.events = POLLIN;
    ms = (int)((end - getfastmonoclock()) / 1000);
    if (ms <= 0 || poll(&pfd, 1, ms) <= 0 ||
        (r = read(ss->ss_fd, hdr + got, sizeof(hdr) - got)) <= 0) {
      snprintf(err, errsize, "no answer of an rtl_tcp server");
      return -1;
    }
    got += r;
  }
  if (memcmp(hdr, "RTL0", 4)) {
    snprintf(err, errsize, "not an rtl_tcp server");
    return -1;
  }
  /* The gains of the tuner are set by their index. How much they are in dB
   * follows from the type of the tuner. */
  ss->ss_tcp_tuner = ((uint32_t)hdr[4] << 24) | (hdr[5] << 16) | (hdr[6] << 8) | hdr[7];
  ss->ss_tcp_gains = (int)MIN(((uint32_t)hdr[8] << 24) | (hdr[9] << 16) | (hdr[10] << 8) | hdr[11], 1024u);
  if (sdr_tcp_tune(ss, freq, gain, ppm, direct, 1)) {
    snprintf(err, errsize, "the rtl_tcp server closed the connection");
    return -1;
  }
  return 0;
}

/* **************************************************************************
 * Either
 * *************************************************************************/

sdr_source_t *
sdr_source_open
  ( const sdr_device_t *sd, uint32_t freq, int gain, int ppm, int direct, char *err, size_t errsize )
{
  sdr_source_t *ss = calloc(1, sizeof(*ss));
  int r;

  ss->ss_fd = -1;
  if (sd->sd_tcp) {
    r = sdr_tcp_open(ss, sd, freq, gain, ppm, direct, err, errsize);
  } else {
#if ENABLE_SDR_USB
    r = sdr_usb_open(ss, sd, freq, gain, ppm, direct, err, errsize);
#else
    snprintf(err, errsize, "built without librtlsdr");
    r = -1;
#endif
  }
  if (r) {
    sdr_source_close(ss);
    return NULL;
  }
  return ss;
}

int
sdr_source_delay ( const sdr_source_t *ss )
{
  return ss->ss_fd >= 0 ? SDR_TCP_DELAY : 0;
}

void
sdr_source_idle ( sdr_source_t *ss )
{
#if ENABLE_SDR_USB
  if (ss->ss_thread_started) {
    tvh_mutex_lock(&ss->ss_lock);
    ss->ss_idle = 1;
    ss->ss_rd = ss->ss_fill = 0;
    ss->ss_rd_total = ss->ss_wr_total;
    ss->ss_ngaps = 0;
    tvh_mutex_unlock(&ss->ss_lock);
  }
#endif
}

int
sdr_source_drop ( sdr_source_t *ss, int timeout_ms )
{
  uint8_t buf[16384];

  if (ss->ss_fd < 0)
    return 0;
  return sdr_tcp_read(ss, buf, sizeof(buf), timeout_ms) < 0 ? -1 : 1;
}

int
sdr_source_retune ( sdr_source_t *ss, uint32_t freq, int gain, int ppm, int direct )
{
  if (ss->ss_fd >= 0)
    return sdr_tcp_tune(ss, freq, gain, ppm, direct, 0);
#if ENABLE_SDR_USB
  /* from the tuner to direct sampling or back: opened anew */
  if (ss->ss_thread_started && direct == ss->ss_direct) {
    tvh_mutex_lock(&ss->ss_lock);
    if (ss->ss_ended) {
      tvh_mutex_unlock(&ss->ss_lock);
      return -1;
    }
    tvh_mutex_unlock(&ss->ss_lock);
    if (rtlsdr_set_center_freq(ss->ss_dev, freq) < 0)
      return -1;
    sdr_usb_gain(ss, gain, ppm);
    /* what was read before is of the other frequency */
    tvh_mutex_lock(&ss->ss_lock);
    ss->ss_rd = ss->ss_fill = 0;
    ss->ss_rd_total = ss->ss_wr_total;
    ss->ss_ngaps = 0;
    ss->ss_idle = 0;
    tvh_mutex_unlock(&ss->ss_lock);
    return 0;
  }
#endif
  return -1;
}

int
sdr_source_gain_count ( const sdr_source_t *ss )
{
  return ss->ss_ngains;
}

int
sdr_source_gain_value ( const sdr_source_t *ss, int index )
{
  if (index < 0 || index >= ss->ss_ngains || !ss->ss_gains_known)
    return SDR_GAIN_UNKNOWN;
  return ss->ss_gains[index];
}

void
sdr_source_gain_set ( sdr_source_t *ss, int index )
{
  if (index < 0 || index >= ss->ss_ngains)
    return;
  if (ss->ss_fd >= 0) {
    sdr_tcp_command(ss->ss_fd, 0x0d, (uint32_t)index);
    return;
  }
#if ENABLE_SDR_USB
  if (ss->ss_dev)
    rtlsdr_set_tuner_gain(ss->ss_dev, ss->ss_gains[index]);
#endif
}

ssize_t
sdr_source_read ( sdr_source_t *ss, uint8_t *buf, size_t len, int timeout_ms, uint64_t *lost )
{
  *lost = 0;

  if (ss->ss_fd >= 0)
    return sdr_tcp_read(ss, buf, len, timeout_ms);
#if ENABLE_SDR_USB
  if (ss->ss_thread_started)
    return sdr_usb_read(ss, buf, len, timeout_ms, lost);
#endif
  return -1;
}

void
sdr_source_close ( sdr_source_t *ss )
{
  if (ss == NULL)
    return;
  if (ss->ss_fd >= 0)
    close(ss->ss_fd);
#if ENABLE_SDR_USB
  sdr_usb_close(ss);
#endif
  free(ss);
}
