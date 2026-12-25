/*
 *  Tvheadend - software defined radios: the frontend of a radio
 *
 *  It tunes a mux of an SDR network - a window of the spectrum - and passes
 *  the samples on in the packets of a PID, the way a tuner passes a
 *  transport stream. The sub-muxes of the window take them from there.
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
#include "streaming.h"
#include "sdr_private.h"
#include "input/mpegts/mpegts_dvb.h"

#include <math.h>
#include <tvh_decap_host.h>

/* a read of the radio: 32 ms of samples */
#define SDR_READ_SIZE 131072
#define SDR_READ_WAIT  100     /* ms: the thread looks for a new order this often while it reads */
#define SDR_IDLE_CLOSE 5       /* s: a radio without a mux stays open this long */
#define SDR_SILENT     5       /* s: a radio that sends nothing for this long has failed */
#define SDR_SILENT_END 1       /* s: ... and is not kept for the next mux if it was silent this long */

/*
 * The level, with the automatic gain (the gain control of the tuner itself
 * overdrives the converter on a strong signal): it starts with the highest
 * gain and is judged four times a second, a period after a change left out.
 * A broadband signal is like noise: with a level (RMS, of full scale) of a
 * third, some thousandths of the samples are at the limits, which costs
 * nothing; with more than a hundredth there the gain goes down, the more
 * the faster. It goes up again below a level of a sixth: the largest step
 * of a tuner is 4 dB, which does not reach the limit from there.
 *
 * The samples do not show all that reaches the converter: a station next to
 * the window passes the filter of the tuner and is cut off behind the
 * converter. With a strong one there, the samples stay clear of the limits
 * while the radio is overdriven - and makes copies of that station at other
 * frequencies of the window, which a receiver takes for stations (seen: a
 * station 1.1 MHz from the middle, received a second and a third time, at
 * 40 dB of gain; gone below 30 dB, where the stations of the window came as
 * before). What tells it: an overdriven radio does not follow its gain -
 * 7 dB less gain made the level 1.5 dB less there. So the control starts
 * with a search: down from the highest gain, in steps of 3.5 dB at least,
 * until a step takes the level down by most of what it took off the gain.
 * The lower gain of that step is where it stays, and it does not go up
 * beyond it again - not the one above, though the step showed the radio
 * to be nearly linear there: "most" lets it compress by a fifth of the
 * step, and copies made by the radio, which fall faster than the stations
 * with the gain, are hardly seen in the level. The step below is the
 * reserve against both; so the automatic gain never takes the highest
 * gain of a tuner.
 */
#define SDR_LEVEL_PERIOD  (SDR_SAMPLE_RATE / 2)   /* bytes */
#define SDR_LEVEL_LOW     (65535 / 6)
#define SDR_SEARCH_PERIOD (SDR_SAMPLE_RATE / 4)   /* bytes: while it searches */
#define SDR_SEARCH_STEP   35                      /* tenths of a dB, at least */
#define SDR_SEARCH_FOLLOW 0.8                     /* of the step, in dB */

/* **************************************************************************
 * Reception
 * *************************************************************************/

/* the level of some of the samples and how many of them are at the limits,
 * added to what was counted so far */
typedef struct sdr_level {
  double sum;
  size_t count;
  size_t clipped;
  size_t bytes;         /* looked at since the last judgement */
} sdr_level_t;

static void
sdr_level_add ( sdr_level_t *l, const uint8_t *iq, size_t n )
{
  double sum = 0;
  size_t i;

  for (i = 0; i + 1 < n; i += 64) {
    sum += (iq[i] - 127.5) * (iq[i] - 127.5) + (iq[i + 1] - 127.5) * (iq[i + 1] - 127.5);
    l->clipped += (iq[i] == 0 || iq[i] == 255) + (iq[i + 1] == 0 || iq[i + 1] == 255);
  }
  l->sum += sum;
  l->count += 2 * ((n + 63) / 64);
  l->bytes += n;
}

/* the step of the gain the level asks for: down by up to three, up by one */
static int
sdr_level_step ( int level, double clip )
{
  if (clip > 0.2)
    return -3;
  if (clip > 0.05)
    return -2;
  if (clip > 0.01)
    return -1;
  return level < SDR_LEVEL_LOW ? 1 : 0;
}

/* the level control: its state between two judgements */
typedef struct sdr_agc {
  int    gains;         /* of the tuner, 0: none to control */
  int    index;         /* the gain it chose, -1 none */
  int    now;           /* that gain in tenths of a dB, SDR_GAIN_UNKNOWN */
  int    ceiling;       /* the gain it does not go beyond */
  int    settle;        /* the period after a change is left out */
  int    search;        /* it searches the highest gain the radio follows */
  double search_rms;    /* the level at the gain before the last step ... */
  int    search_gain;   /* ... and that gain, SDR_GAIN_UNKNOWN before the
                           first step */
  /* the gain of an index in tenths of a dB, SDR_GAIN_UNKNOWN */
  int  (*value)(const void *src, int index);
  const void *src;
} sdr_agc_t;

/* it starts at the highest gain (the open set it), with the search where
 * the gains are known in dB - else there is nothing to compare */
static void
sdr_agc_init ( sdr_agc_t *a, int gains, int (*value)(const void *, int), const void *src )
{
  memset(a, 0, sizeof(*a));
  a->value = value;
  a->src = src;
  a->gains = MAX(gains, 0);
  a->index = a->ceiling = -1;
  a->now = a->search_gain = SDR_GAIN_UNKNOWN;
  a->settle = 1;
  if (a->gains > 0) {
    a->index = a->ceiling = a->gains - 1;
    a->now = value(src, a->index);
    a->search = a->now != SDR_GAIN_UNKNOWN;
  }
}

/* the samples (bytes) of the next judgement */
static size_t
sdr_agc_period ( const sdr_agc_t *a )
{
  return a->search ? SDR_SEARCH_PERIOD : SDR_LEVEL_PERIOD;
}

/*
 * A judgement of the samples of a period (rms of the I/Q values, level of
 * full scale 0..65535, clip the share of them at the limits): the index of
 * the gain to set - the one it has when it stays. It knows nothing of the
 * radio but the gains of the indexes (value), so that it can be tried with
 * levels made up.
 */
static int
sdr_agc_judge ( sdr_agc_t *a, double rms, int level, double clip )
{
  int step = 0, next;

  if (a->gains <= 0)
    return a->index;
  if (!a->settle && a->search) {
    /* did the level follow the last step of the gain? */
    if (a->search_gain != SDR_GAIN_UNKNOWN && rms > 0 && a->search_rms > 0 &&
        20 * log10(a->search_rms / rms) >= SDR_SEARCH_FOLLOW * (a->search_gain - a->now) / 10.0)
      a->search = 0;
    /* no: on, to the next gain that is a step lower */
    for (next = a->index - 1; a->search && next >= 0; next--)
      if (a->value(a->src, next) <= a->now - SDR_SEARCH_STEP)
        break;
    if (a->search && next >= 0) {
      a->search_rms = rms;
      a->search_gain = a->now;
      step = next - a->index;
    } else {
      a->search = 0;
      a->ceiling = a->index;
    }
  } else if (!a->settle) {
    step = sdr_level_step(level, clip);
    if (a->index + step > a->ceiling)
      step = a->ceiling - a->index;
  }
  step = MINMAX(a->index + step, 0, a->gains - 1) - a->index;
  a->settle = 0;
  if (step) {
    a->index += step;
    a->now = a->value(a->src, a->index);
    a->settle = 1;
  }
  return a->index;
}

static int
sdr_frontend_gain_value ( const void *src, int index )
{
  return sdr_source_gain_value(src, index);
}

static void
sdr_frontend_packet ( void *opaque, const uint8_t *ts, size_t len )
{
  sbuf_append(opaque, ts, len);
}

/* the samples of the radio for a mux, until the next order (or the radio
 * fails: -1) */
static int
sdr_frontend_read
  ( sdr_frontend_t *sf, sdr_source_t *src, mpegts_mux_instance_t *mmi,
    uint32_t centre, int gain, int order )
{
  const decap_iq_t iq = { .centre_hz = centre, .rate = SDR_SAMPLE_RATE,
                          .format = DECAP_IQ_CU8 };
  decap_iq_packer_t *packer;
  sdr_level_t lv = { 0, 0, 0, 0 };
  uint8_t *buf = malloc(SDR_READ_SIZE + 1);
  sbuf_t sb;
  size_t have = 0;
  size_t n;
  uint64_t bytes = 0;
  uint64_t lost;
  int64_t last = getfastmonoclock();
  int odd = 0;
  double clip = 0;
  ssize_t r;
  int level = 0;
  sdr_agc_t agc;
  double rms;
  int index;
  int failed = 0;

  sbuf_init(&sb);
  packer = decap_iq_packer_create(&iq, sdr_frontend_packet, &sb);
  /* (the open or the retune set the highest gain; a gain set by hand is
   * not controlled) */
  sdr_agc_init(&agc, gain > 0 ? 0 : sdr_source_gain_count(src),
               sdr_frontend_gain_value, src);

  /* (out of memory: it delivers nothing, the monitor says so) */
  while (buf != NULL && packer != NULL && atomic_get(&sf->sf_order) == order) {
    r = sdr_source_read(src, buf + have, SDR_READ_SIZE, SDR_READ_WAIT, &lost);
    if (lost) {
      /* samples were lost before these: the stages get the jump in the
       * count of the samples. A byte of a pair waiting before is lost with
       * them, and then the byte after them that was its other half (the
       * blocks of the stick are whole pairs: neither happens there) */
      if (have && r > 0)
        memmove(buf, buf + have, (size_t)r);
      lost += have;
      have = 0;
      if (lost & 1) {
        lost++;
        odd = 1;
      }
      decap_iq_packer_skip(packer, lost / 2);
    }
    if (odd && r > 0) {
      memmove(buf, buf + 1, (size_t)r - 1);
      r--;
      odd = 0;
    }
    /* A radio can also fall silent without an error, for example if the
     * computer with the rtl_tcp server is switched off or if all USB transfers
     * of a stick have failed. */
    if (r > 0)
      last = getfastmonoclock();
    if (r < 0 || getfastmonoclock() - last > sec2mono(SDR_SILENT)) {
      failed = 1;
      break;
    }
    have += r;
    n = have & ~(size_t)1;     /* whole I/Q pairs: a byte of a pair waits */
    if (n == 0)
      continue;

    sdr_level_add(&lv, buf, n);
    if (lv.bytes >= sdr_agc_period(&agc)) {
      rms = sqrt(lv.sum / (double)lv.count);
      level = (int)MIN(65535.0, rms / 127.5 * 65535.0);
      clip = (double)lv.clipped / (double)lv.count;
      index = agc.index;
      if (sdr_agc_judge(&agc, rms, level, clip) != index)
        sdr_source_gain_set(src, agc.index);
      memset(&lv, 0, sizeof(lv));
      tvh_mutex_lock(&sf->sf_stats_lock);
      sf->sf_level = level;
      sf->sf_clipped = (int)(clip * 10000);
      sf->sf_gain_index = agc.index;
      sf->sf_gain_now = agc.now;
      tvh_mutex_unlock(&sf->sf_stats_lock);
    }

    decap_iq_packer_samples(packer, buf, n);
    if (sb.sb_ptr)
      mpegts_input_recv_packets(mmi, &sb, 0, NULL);
    bytes += n;
    tvh_mutex_lock(&sf->sf_stats_lock);
    sf->sf_bytes = bytes;
    tvh_mutex_unlock(&sf->sf_stats_lock);

    if (have > n)
      buf[0] = buf[n];
    have -= n;
  }

  /* If the radio was silent at the end, it is opened again for the next mux,
   * which shows at once whether it is still there. Otherwise a scan would try
   * one mux after the other over a dead connection. */
  if (buf == NULL || packer == NULL || getfastmonoclock() - last > sec2mono(SDR_SILENT_END))
    failed = 1;
  if (packer)
    decap_iq_packer_destroy(packer);
  sbuf_free(&sb);
  free(buf);
  return failed ? -1 : 0;
}

static void
sdr_frontend_set_failed ( sdr_frontend_t *sf, int order )
{
  /* (not for a mux that was stopped meanwhile: the next start begins
   * with a clean state, under the same lock) */
  tvh_mutex_lock(&sf->sf_stats_lock);
  if (atomic_get(&sf->sf_order) == order)
    sf->sf_failed = 1;
  tvh_mutex_unlock(&sf->sf_stats_lock);
}

/*
 * The thread of a frontend. It waits for an order (sf_work_lock) and then
 * works with no lock held: for a mux it retunes the radio that is open or
 * opens it, and reads until the next order; without a mux the radio stays
 * open for SDR_IDLE_CLOSE seconds, for the mux that may follow at once (a
 * scan: opening a stick takes most of a second, and an rtl_tcp server can
 * take five seconds to release its last client), and is closed then. Failures
 * are reported in sf_failed; the monitor ends the tune.
 */
static void *
sdr_frontend_thread ( void *aux )
{
  sdr_frontend_t *sf = aux;
  sdr_device_t *sd = sf->sf_device;
  sdr_source_t *src = NULL;
  mpegts_mux_instance_t *mmi;
  int64_t close_at = 0;
  uint32_t freq;
  int order = 0, gain, ppm, direct, r;
  char name[256], err[256];

  tvh_mutex_lock(&sf->sf_work_lock);
  for (;;) {
    while (!sf->sf_quit && atomic_get(&sf->sf_order) == order) {
      if (src == NULL) {
        tvh_cond_wait(&sf->sf_work_cond, &sf->sf_work_lock);
        continue;
      }
      tvh_mutex_unlock(&sf->sf_work_lock);
      r = sdr_source_drop(src, SDR_READ_WAIT);
      tvh_mutex_lock(&sf->sf_work_lock);
      if (r == 0 && !sf->sf_quit && atomic_get(&sf->sf_order) == order)
        tvh_cond_timedwait(&sf->sf_work_cond, &sf->sf_work_lock, close_at);
      if (r < 0 || (getmonoclock() >= close_at && !sf->sf_quit && atomic_get(&sf->sf_order) == order)) {
        /* no mux has followed, or the radio is gone: close it */
        tvh_mutex_unlock(&sf->sf_work_lock);
        sdr_source_close(src);
        src = NULL;
        tvh_mutex_lock(&sf->sf_work_lock);
      }
    }
    if (sf->sf_quit)
      break;
    order  = atomic_get(&sf->sf_order);
    mmi    = sf->sf_mmi;
    freq   = sf->sf_centre;
    gain   = sf->sf_o_gain;
    ppm    = sf->sf_o_ppm;
    direct = sf->sf_o_direct;
    strlcpy(name, sf->sf_o_name, sizeof(name));
    tvh_mutex_unlock(&sf->sf_work_lock);

    if (mmi == NULL) {
      /* stopped */
      if (src)
        sdr_source_idle(src);
      close_at = mclk() + sec2mono(SDR_IDLE_CLOSE);
      tvh_mutex_lock(&sf->sf_work_lock);
      continue;
    }

    if (src && sdr_source_retune(src, freq, gain, ppm, direct)) {
      sdr_source_close(src);
      src = NULL;
    }
    if (src == NULL) {
      err[0] = '\0';
      src = sdr_source_open(sd, freq, gain, ppm, direct, err, sizeof(err));
      tvh_mutex_lock(&sf->sf_stats_lock);
      sd->sd_tcp_retry = src == NULL && sd->sd_tcp ? mclk() + sec2mono(SDR_TCP_RETRY) : 0;
      tvh_mutex_unlock(&sf->sf_stats_lock);
      if (src == NULL) {
        tvherror(LS_SDR, "%s - %s", name, err);
        sdr_frontend_set_failed(sf, order);
        tvh_mutex_lock(&sf->sf_work_lock);
        continue;
      }
    }

    /* read, unless the next order came while the radio was opened: the
     * stop of a mux waits for sf_reading to end, and for nothing else */
    tvh_mutex_lock(&sf->sf_work_lock);
    if (sf->sf_quit || atomic_get(&sf->sf_order) != order)
      continue;
    sf->sf_reading = 1;
    tvh_mutex_lock(&sf->sf_stats_lock);
    sf->sf_open = 1;
    tvh_mutex_unlock(&sf->sf_stats_lock);
    tvh_mutex_unlock(&sf->sf_work_lock);
    r = sdr_frontend_read(sf, src, mmi, freq, gain, order);
    if (r) {
      /* the radio delivers no more: closed, the next mux opens it anew */
      sdr_frontend_set_failed(sf, order);
      sdr_source_close(src);
      src = NULL;
    }
    tvh_mutex_lock(&sf->sf_work_lock);
    sf->sf_reading = 0;
    tvh_cond_signal(&sf->sf_done_cond, 1);
    close_at = mclk() + sec2mono(SDR_IDLE_CLOSE);
  }
  tvh_mutex_unlock(&sf->sf_work_lock);
  sdr_source_close(src);
  return NULL;
}

static void
sdr_frontend_monitor_cb ( void *aux )
{
  sdr_frontend_t *sf = aux;
  mpegts_mux_instance_t *mmi = LIST_FIRST(&sf->mi_mux_active);
  mpegts_mux_t *mm;
  uint64_t bytes;
  int level;
  int clipped;
  int opened;
  int failed;
  int gain_index;
  int gain_now;
  char buf[256];
  char gbuf[48] = "";

  if (mmi == NULL || sf->sf_mmi == NULL)
    return;
  mm = mmi->mmi_mux;
  mtimer_arm_rel(&sf->sf_monitor_timer, sdr_frontend_monitor_cb, sf,
                 mm->mm_scan_state == MM_SCAN_STATE_ACTIVE ? ms2mono(250) : sec2mono(1));

  tvh_mutex_lock(&sf->sf_stats_lock);
  bytes = sf->sf_bytes;
  level = sf->sf_level;
  clipped = sf->sf_clipped;
  gain_index = sf->sf_gain_index;
  gain_now = sf->sf_gain_now;
  opened = sf->sf_open;
  failed = sf->sf_failed;
  sf->sf_failed = failed ? 2 : 0;
  tvh_mutex_unlock(&sf->sf_stats_lock);

  sf->mi_display_name((mpegts_input_t *)sf, buf, sizeof(buf));
  if (failed == 1) {
    /* the radio could not be opened (the thread said why) or stopped
     * delivering: as a tune that fails after its start - the subscriptions
     * of the mux take another tuner, a scan of it fails, the work of one
     * try on it ends. The mux may stop with that: nothing after it */
    tvherror(LS_SDR, "%s - the radio delivers no samples", buf);
    sf->mi_error((mpegts_input_t *)sf, mm, TSS_TUNING);
    mpegts_mux_tune_failed(mm);
    return;
  }
  if (tvhtrace_enabled()) {
    if (gain_now != SDR_GAIN_UNKNOWN)
      snprintf(gbuf, sizeof(gbuf), ", gain %.1f dB", gain_now / 10.0);
    else if (gain_index >= 0)
      snprintf(gbuf, sizeof(gbuf), ", gain #%d", gain_index);
    tvhtrace(LS_SDR, "%s - level %.1f %%, %.2f %% of the samples at the limits%s, %"PRIu64" ms delivered",
             buf, level * 100.0 / 65535, clipped / 100.0, gbuf,
             bytes / (2 * SDR_SAMPLE_RATE / 1000));
  }

  tvh_mutex_lock(&mmi->tii_stats_mutex);
  mmi->tii_stats.signal = level;
  mmi->tii_stats.signal_scale = SIGNAL_STATUS_SCALE_RELATIVE;
  tvh_mutex_unlock(&mmi->tii_stats_mutex);

  /* A window has no tables of its own. Its scan says whether the radio
   * delivers it: yes once the level of the first half second is there, no
   * when nothing came in three seconds - counted from the start of the scan
   * (the window may have been tuned long before, for a station of it), and
   * not while the radio is still being opened, which can take longer. Not
   * before the probe that looks alongside has started: it finds the
   * carriers in the window, and does not start after the scan. It stops
   * the mux, so nothing after it. */
  if (mm->mm_scan_state != MM_SCAN_STATE_ACTIVE) {
    sf->sf_scan_looks = 0;
    return;
  }
  if (!opened && !failed)
    return;
  if (sf->sf_scan_looks++ == 0)
    sf->sf_scan_bytes = bytes;
  if (failed)
    mpegts_mux_scan_done(mm, mm->mm_nicename, 0);
  else if (mm->mm_probe_scan_pending)
    return;
  else if (bytes - sf->sf_scan_bytes >= 2 * SDR_LEVEL_PERIOD)
    mpegts_mux_scan_done(mm, mm->mm_nicename, 1);
  else if (sf->sf_scan_looks > 12)
    mpegts_mux_scan_done(mm, mm->mm_nicename, 0);
}

/* **************************************************************************
 * Input
 * *************************************************************************/

static int
sdr_frontend_get_grace ( mpegts_input_t *mi, mpegts_mux_t *mm )
{
  /* Opening a stick takes most of a second. The connection to an rtl_tcp server
   * may take five seconds and its first answer another seven. If either fails,
   * the monitor reports it at once. */
  return ((sdr_frontend_t *)mi)->sf_device->sd_tcp ? 15 : 5;
}

/* a radio is tuned to a window of the spectrum; a carrier is received in
 * one, by its chain (the sub-mux input) - and one whose kind is not known
 * yet by nothing */
static int
sdr_frontend_is_enabled
  ( mpegts_input_t *mi, mpegts_mux_t *mm, int flags, int weight )
{
  if (mm && idnode_is_instance(&mm->mm_id, &dvb_mux_sdr_class) &&
      !((dvb_mux_t *)mm)->lm_sdr_window)
    return MI_IS_ENABLED_NEVER;
  return mpegts_input_is_enabled(mi, mm, flags, weight);
}

static idnode_set_t *
sdr_frontend_network_list ( mpegts_input_t *mi )
{
  return dvb_network_list_by_fe_type(DVB_TYPE_SDR);
}

static void
sdr_frontend_stop_mux ( mpegts_input_t *mi, mpegts_mux_instance_t *mmi )
{
  sdr_frontend_t *sf = (sdr_frontend_t *)mi;
  char buf[256];

  mi->mi_display_name(mi, buf, sizeof(buf));
  tvhdebug(LS_SDR, "%s - stopping %s", buf, mmi->mmi_mux->mm_nicename);

  mtimer_disarm(&sf->sf_monitor_timer);
  /* the order to the thread; it must not deliver to the mux after this
   * returns. While it reads it sees the order within SDR_READ_WAIT; while
   * it opens the radio (seconds) it delivers nothing, and will not start
   * to. What becomes of the radio is its business */
  tvh_mutex_lock(&sf->sf_work_lock);
  sf->sf_mmi = NULL;
  atomic_add(&sf->sf_order, 1);
  tvh_cond_signal(&sf->sf_work_cond, 0);
  while (sf->sf_reading)
    tvh_cond_wait(&sf->sf_done_cond, &sf->sf_work_lock);
  tvh_mutex_unlock(&sf->sf_work_lock);
}

static int
sdr_frontend_start_mux
  ( mpegts_input_t *mi, mpegts_mux_instance_t *mmi, int weight )
{
  sdr_frontend_t *sf = (sdr_frontend_t *)mi;
  mpegts_mux_t *mm = mmi->mmi_mux;
  char buf[256];
  uint32_t freq;
  int64_t retry;

  mi->mi_display_name(mi, buf, sizeof(buf));
  if (!idnode_is_instance(&mm->mm_id, &dvb_mux_sdr_class)) {
    tvherror(LS_SDR, "%s - %s is no window of an SDR network", buf, mm->mm_nicename);
    return SM_CODE_TUNING_FAILED;
  }
  freq = ((dvb_mux_t *)mm)->lm_tuning.dmc_fe_freq;
  tvhdebug(LS_SDR, "%s - starting %s (%u Hz)", buf, mm->mm_nicename, freq);

  /* an rtl_tcp server that did not answer is not asked again at once: a
   * scan tunes all windows of the network one after the other, and each
   * would wait for it */
  tvh_mutex_lock(&sf->sf_stats_lock);
  retry = sf->sf_device->sd_tcp ? sf->sf_device->sd_tcp_retry : 0;
  tvh_mutex_unlock(&sf->sf_stats_lock);
  if (retry > mclk()) {
    tvherror(LS_SDR, "%s - the rtl_tcp server did not answer, next try in %"PRId64" s",
             buf, mono2sec(retry - mclk()) + 1);
    return SM_CODE_TUNING_FAILED;
  }

  if (!sf->sf_thread_started) {
    if (tvh_thread_create(&sf->sf_thread, NULL, sdr_frontend_thread, sf, "sdr-front")) {
      tvherror(LS_SDR, "%s - no thread for %s", buf, mm->mm_nicename);
      return SM_CODE_TUNING_FAILED;
    }
    sf->sf_thread_started = 1;
  }

  /* the order to the thread: it retunes the radio or opens it. A failure
   * comes later, through the monitor */
  tvh_mutex_lock(&sf->sf_work_lock);
  tvh_mutex_lock(&sf->sf_stats_lock);
  sf->sf_bytes = 0;
  sf->sf_level = sf->sf_clipped = sf->sf_open = sf->sf_failed = 0;
  sf->sf_gain_index = -1;
  sf->sf_gain_now = SDR_GAIN_UNKNOWN;
  atomic_add(&sf->sf_order, 1);
  tvh_mutex_unlock(&sf->sf_stats_lock);
  sf->sf_scan_looks = 0;
  sf->sf_mmi      = mmi;
  sf->sf_centre   = freq;
  sf->sf_o_gain   = sf->sf_gain;
  sf->sf_o_ppm    = sf->sf_ppm;
  strlcpy(sf->sf_o_name, buf, sizeof(sf->sf_o_name));
  /* below what the tuner reaches the converter samples the antenna itself */
  sf->sf_o_direct = freq < SDR_DIRECT_BELOW ? (sf->sf_hf_input == 1 ? 1 : 2) : 0;
  tvh_cond_signal(&sf->sf_work_cond, 0);
  tvh_mutex_unlock(&sf->sf_work_lock);

  mtimer_arm_rel(&sf->sf_monitor_timer, sdr_frontend_monitor_cb, sf, ms2mono(250));
  return 0;
}

/* **************************************************************************
 * Class
 * *************************************************************************/

static void
sdr_frontend_class_changed ( idnode_t *in )
{
  sdr_device_changed(((sdr_frontend_t *)in)->sf_device);
}

static htsmsg_t *
sdr_frontend_class_hf_input_list ( void *o, const char *lang )
{
  static const struct strtab tab[] = {
    { N_("Q"),  2 },
    { N_("I"),  1 },
  };
  return strtab2htsmsg(tab, 1, lang);
}

const idclass_t sdr_frontend_class =
{
  .ic_super      = &mpegts_input_class,
  .ic_class      = "sdr_frontend",
  .ic_caption    = N_("SDR radio frontend"),
  .ic_changed    = sdr_frontend_class_changed,
  .ic_properties = (const property_t[]) {
    {
      .type     = PT_INT,
      .id       = "gain",
      .name     = N_("Tuner gain (0.1 dB)"),
      .desc     = N_("The gain of the tuner in tenths of a dB (the nearest "
                     "one the tuner has is used), 0 for an automatic one: "
                     "the highest gain that does not overdrive the radio. "
                     "Applied when a mux is tuned."),
      .off      = offsetof(sdr_frontend_t, sf_gain),
    },
    {
      .type     = PT_INT,
      .id       = "ppm",
      .name     = N_("Frequency correction (ppm)"),
      .desc     = N_("The error of the crystal of the radio in parts per "
                     "million. Applied when a mux is tuned."),
      .off      = offsetof(sdr_frontend_t, sf_ppm),
      .opts     = PO_ADVANCED,
    },
    {
      .type     = PT_INT,
      .id       = "hf_input",
      .name     = N_("Input below 24 MHz"),
      .desc     = N_("Long, medium and short wave are below what the tuner "
                     "of a stick reaches: the converter samples the antenna "
                     "directly, at one of its two inputs. Which one the "
                     "antenna is at depends on the stick (most: Q)."),
      .off      = offsetof(sdr_frontend_t, sf_hf_input),
      .list     = sdr_frontend_class_hf_input_list,
      .def.i    = 2,
      .opts     = PO_ADVANCED,
    },
    {}
  }
};

void
sdr_frontend_save ( sdr_frontend_t *sf, htsmsg_t *fe )
{
  char ubuf[UUID_HEX_SIZE];
  htsmsg_t *m = htsmsg_create_map();

  mpegts_input_save((mpegts_input_t *)sf, m);
  htsmsg_add_str(m, "uuid", idnode_uuid_as_str(&sf->ti_id, ubuf));
  htsmsg_add_msg(fe, "Radio #0", m);
}

void
sdr_frontend_delete ( sdr_frontend_t *sf )
{
  lock_assert(&global_lock);

  mpegts_input_stop_all((mpegts_input_t *)sf);
  mtimer_disarm(&sf->sf_monitor_timer);
  /* the thread ends and closes the radio. (It is not waited for anywhere
   * else; here it may take the seconds of an open that just runs) */
  if (sf->sf_thread_started) {
    tvh_mutex_lock(&sf->sf_work_lock);
    sf->sf_quit = 1;
    tvh_cond_signal(&sf->sf_work_cond, 0);
    tvh_mutex_unlock(&sf->sf_work_lock);
    pthread_join(sf->sf_thread, NULL);
    sf->sf_thread_started = 0;
  }
  sf->sf_device->sd_frontend = NULL;
  tvh_cond_destroy(&sf->sf_work_cond);
  tvh_cond_destroy(&sf->sf_done_cond);
  tvh_mutex_destroy(&sf->sf_work_lock);
  tvh_mutex_destroy(&sf->sf_stats_lock);
  mpegts_input_delete((mpegts_input_t *)sf, 0);
}

sdr_frontend_t *
sdr_frontend_create ( sdr_device_t *sd, htsmsg_t *conf )
{
  sdr_frontend_t *sf;
  const char *uuid = NULL;
  char name[256];

  if (conf)
    conf = htsmsg_get_map(conf, "Radio #0");
  if (conf)
    uuid = htsmsg_get_str(conf, "uuid");

  sf = calloc(1, sizeof(*sf));
  sf->sf_device = sd;
  sf->sf_hf_input = 2;
  /* (a failed create frees sf; it does not take the lock) */
  if (!mpegts_input_create0((mpegts_input_t *)sf, &sdr_frontend_class, uuid, conf))
    return NULL;
  tvh_mutex_init(&sf->sf_stats_lock, NULL);
  tvh_mutex_init(&sf->sf_work_lock, NULL);
  tvh_cond_init(&sf->sf_work_cond, 1);
  tvh_cond_init(&sf->sf_done_cond, 1);

  if (!sf->mi_name) {
    snprintf(name, sizeof(name), "%s radio", sd->sd_name);
    sf->mi_name = strdup(name);
  }

  sf->mi_get_grace    = sdr_frontend_get_grace;
  sf->mi_is_enabled   = sdr_frontend_is_enabled;
  sf->mi_start_mux    = sdr_frontend_start_mux;
  sf->mi_stop_mux     = sdr_frontend_stop_mux;
  sf->mi_network_list = sdr_frontend_network_list;
  sf->mi_empty_status = mpegts_input_empty_status;

  sd->sd_frontend = sf;
  return sf;
}
