/*
 *  Tvheadend - software defined radios: the automatic gain of the tuner
 *
 *  This file works only with samples and a list of gains and does not access
 *  the hardware, so it can be tested with a simulated radio.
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
#include "sdr_private.h"

#include <math.h>

/*
 * The gain control built into the tuners overdrives the converter when a signal
 * is strong. The gain is therefore set from here, depending on the samples.
 * They are evaluated several times a second, without those that arrive right
 * after a change of the gain.
 *
 * Limits: A broadband signal looks like noise. At a level (RMS) of a third of
 * full scale, a few thousandths of the samples reach the limits of the
 * converter, which does no harm. If more than a hundredth of them do, the gain
 * is lowered, in larger steps the more there are.
 *
 * Search: The samples do not show everything that reaches the converter. A
 * station next to the window passes the filter of the tuner and is only cut off
 * after the converter. If it is strong, the radio is overdriven although the
 * samples stay clear of the limits, and copies of that station appear at other
 * frequencies of the window, where a receiver takes them for stations.
 * (Measured: at a gain of 40 dB, a station 1.1 MHz from the centre was received
 * a second and a third time. Below 30 dB the copies were gone, and the stations
 * in the window were received as well as before.) An overdriven radio gives
 * itself away because its level does not follow the gain: in that case, 7 dB
 * less gain lowered the level by only 1.5 dB. The control therefore starts with
 * a search. It goes down from the highest gain in steps of at least 3.5 dB
 * until a step lowers the level by most of its size. The lower gain of that
 * step is used, and the control does not go beyond it later. The higher one
 * would be too much even though the radio was almost linear there: "most of its
 * size" still allows a fifth of the step for compression, and the copies hardly
 * show in the level because they fall faster than the stations. The step in
 * between is the reserve for both. For a tuner with only a few gains this would
 * cost too much. After a step of more than 7 dB that lowered the level by
 * nearly all of it, the next gain above the lower one is used, which is close
 * to the higher one or the same.
 *
 * Tuners that do not follow: Some have a control of their own behind the gain
 * that is set here. (Measured with an FC0012: with 11 dB less gain, the level
 * was 7 dB higher. A search that only looks at the level goes down to the
 * lowest gain there, with which nothing is received.) The level of such a radio
 * says nothing about its gain, but the reception does. Among all gains that
 * were tried and that stay clear of the limits, the search then takes the one
 * with which the signals stand out most clearly from the noise. At the limits
 * this measure would be wrong, because a single strong FM station looks even
 * better there while its neighbours suffer.
 *
 * After the search, the gain is raised again when the level falls below a sixth
 * of full scale, but not beyond the gain that the search has found, and not if
 * the next step is so large that the level would come close to the limits. If
 * the size of the steps is unknown or the tuner behaves differently, this can
 * still turn out to be wrong. The wait before the next attempt then doubles
 * each time, which keeps the gain from swinging back and forth.
 */
#define SDR_SEARCH_PERIOD (SDR_SAMPLE_RATE / 4)   /* bytes: an eighth of a second */
#define SDR_LEVEL_PERIOD  (SDR_SAMPLE_RATE / 2)   /* bytes: a quarter, after the search */
#define SDR_LEVEL_LOW     (1.0 / 6)               /* of full scale (RMS) */
#define SDR_LEVEL_HIGH    (1.0 / 3)
#define SDR_CLIP_SOME     0.01                    /* the share of the samples at the limits */
#define SDR_CLIP_MANY     0.05
#define SDR_CLIP_MOST     0.2
#define SDR_SEARCH_STEP   35                      /* tenths of a dB, at least */
#define SDR_SEARCH_FOLLOW 0.8                     /* of the step, in dB */
#define SDR_SEARCH_LOSS   1.0                     /* dB of a large step that compression may take */
#define SDR_SEARCH_RISE   1.0                     /* dB more with less gain: the tuner has its own control */
#define SDR_CONTRAST_SAME 1.0                     /* dB: as good as the best */
#define SDR_HOLD_FIRST    40                      /* periods: ten seconds */
#define SDR_HOLD_LONGEST  2400                    /* ten minutes */

/* **************************************************************************
 * The measurement
 * *************************************************************************/

/* Adds up the level of some of the samples and counts how many of them are at
 * the limits. */
static void
sdr_agc_level ( sdr_agc_t *a, const uint8_t *iq, size_t n )
{
  double sum = 0;
  size_t i;

  for (i = 0; i + 1 < n; i += 64) {
    sum += (iq[i] - 127.5) * (iq[i] - 127.5) + (iq[i + 1] - 127.5) * (iq[i + 1] - 127.5);
    a->clipped += (iq[i] == 0 || iq[i] == 255) + (iq[i + 1] == 0 || iq[i + 1] == 255);
  }
  a->sum += sum;
  a->count += 2 * ((n + 63) / 64);
}

/* Adds up the power in each band of the window, with Fourier transforms of
 * SDR_AGC_BANDS samples each. */
static void
sdr_agc_spectrum ( sdr_agc_t *a, const uint8_t *iq, size_t n )
{
  float re[SDR_AGC_BANDS], im[SDR_AGC_BANDS], tr, ti, wr, wi;
  const uint8_t *p;
  size_t at;
  int i, j, k, len;

  /* (every fourth block is enough) */
  for (at = 0; at + 2 * SDR_AGC_BANDS <= n; at += 8 * SDR_AGC_BANDS) {
    p = iq + at;
    /* (in bit-reversed order, which the transform turns into the normal one) */
    for (i = j = 0; i < SDR_AGC_BANDS; i++) {
      re[j] = (p[2 * i] - 127.5f) * a->window[i];
      im[j] = (p[2 * i + 1] - 127.5f) * a->window[i];
      for (k = SDR_AGC_BANDS / 2; k > 0 && (j & k); k >>= 1)
        j ^= k;
      j ^= k;
    }
    for (len = 1; len < SDR_AGC_BANDS; len *= 2)
      for (k = 0; k < len; k++) {
        wr = a->cosine[k * (SDR_AGC_BANDS / 2 / len)];
        wi = a->sine[k * (SDR_AGC_BANDS / 2 / len)];
        for (i = k; i < SDR_AGC_BANDS; i += 2 * len) {
          j = i + len;
          tr = re[j] * wr + im[j] * wi;
          ti = im[j] * wr - re[j] * wi;
          re[j] = re[i] - tr;
          im[j] = im[i] - ti;
          re[i] += tr;
          im[i] += ti;
        }
      }
    for (i = 0; i < SDR_AGC_BANDS; i++)
      a->band[i] += re[i] * re[i] + im[i] * im[i];
  }
}

static int
sdr_agc_band_cmp ( const void *a, const void *b )
{
  const double x = *(const double *)a, y = *(const double *)b;

  return x < y ? -1 : x > y;
}

/* Tells how far the signals stand out from the noise, in dB: the mean power of
 * the bands compared with that of the quiet ones (the lowest tenth). It leaves
 * out the bands in the middle, where many tuners have an offset, and those at
 * the edges, where the filter after the converter falls off. */
static double
sdr_agc_contrast ( const sdr_agc_t *a )
{
  double v[SDR_AGC_BANDS], sum = 0;
  int i, n = 0;

  for (i = 3; i <= SDR_AGC_BANDS / 2 - 6; i++) {
    v[n++] = a->band[i];                    /* above the middle */
    v[n++] = a->band[SDR_AGC_BANDS - i];    /* below it */
  }
  qsort(v, n, sizeof(v[0]), sdr_agc_band_cmp);
  for (i = 0; i < n; i++)
    sum += v[i];
  return v[n / 10] > 0 ? 10 * log10(sum / n / v[n / 10]) : 0;
}

/* **************************************************************************
 * The judgement
 * *************************************************************************/

/* Returns the next gain that is lower than the current one by at least the
 * given step (tenths of a dB). If the gains are not known in dB, it goes down
 * by the given number of places. -1: there is none. */
static int
sdr_agc_lower ( const sdr_agc_t *a, int step, int places )
{
  int i;

  if (a->now == SDR_GAIN_UNKNOWN)
    return MAX(a->index - places, -1);
  for (i = a->index - 1; i >= 0; i--)
    if (a->value(a->src, i) <= a->now - step)
      return i;
  return -1;
}

/* ends the search */
static int
sdr_agc_found ( sdr_agc_t *a, int index )
{
  a->search = 0;
  a->ceiling = index;
  return index;
}

/* Chooses a gain by the reception, from those that were tried (the highest one
 * first). If several are as good as the best one, it takes the highest of them
 * for the sake of weak stations. */
static int
sdr_agc_best ( const sdr_agc_t *a )
{
  const sdr_agc_try_t *t, *end = a->tried + a->ntried;
  const sdr_agc_try_t *best = NULL, *clear = a->tried;

  for (t = a->tried; t < end; t++) {
    if (t->clip < clear->clip)
      clear = t;
    if (t->clip <= SDR_CLIP_SOME && (best == NULL || t->contrast > best->contrast))
      best = t;
  }
  /* (overdriven at every gain: take the one with the fewest at the limits) */
  if (best == NULL)
    return clear->index;
  for (t = a->tried; t < best; t++)
    if (t->clip <= SDR_CLIP_SOME && t->contrast >= best->contrast - SDR_CONTRAST_SAME)
      break;
  return t->index;
}

/* Evaluates a gain of the search. Returns the next one to try, or the one that
 * is used from now on. */
static int
sdr_agc_search ( sdr_agc_t *a, double level, double clip )
{
  sdr_agc_try_t *last = a->ntried > 0 ? &a->tried[a->ntried - 1] : NULL;
  sdr_agc_try_t *t = &a->tried[a->ntried++];
  double change, step;
  int next;

  t->index    = a->index;
  t->gain     = a->now;
  t->level    = level;
  t->clip     = clip;
  t->contrast = sdr_agc_contrast(a);

  if (last && level > 0 && last->level > 0) {
    change = 20 * log10(level / last->level);
    step = (last->gain - t->gain) / 10.0;
    if (-change >= SDR_SEARCH_FOLLOW * step) {
      /* It follows: use this gain, or after a large step the one above it,
       * which is close to the previous one or the same. */
      if (last->gain - t->gain > 2 * SDR_SEARCH_STEP && last->clip <= SDR_CLIP_SOME &&
          step + change <= SDR_SEARCH_LOSS)
        return sdr_agc_found(a, t->index + 1);
      return sdr_agc_found(a, t->index);
    }
    if (change > SDR_SEARCH_RISE)
      return sdr_agc_found(a, sdr_agc_best(a));
  }
  next = -1;
  if (a->ntried < SDR_AGC_TRIES)
    next = sdr_agc_lower(a, clip > SDR_CLIP_MOST ? 2 * SDR_SEARCH_STEP : SDR_SEARCH_STEP, 1);
  return next >= 0 ? next : sdr_agc_found(a, sdr_agc_best(a));
}

/* adjusts the gain after the search */
static int
sdr_agc_follow ( sdr_agc_t *a, double level, double clip )
{
  int next = a->index, gain;

  if (clip > SDR_CLIP_SOME && a->risen > 0) {
    /* the last step up was wrong: go back, and wait longer before the next one
     * */
    a->risen = 0;
    a->hold = a->hold_next;
    a->hold_next = MIN(2 * a->hold_next, SDR_HOLD_LONGEST);
    return next - 1;
  }
  if (clip > SDR_CLIP_SOME) {
    if (clip > SDR_CLIP_MOST)
      next = sdr_agc_lower(a, 60, 3);
    else if (clip > SDR_CLIP_MANY)
      next = sdr_agc_lower(a, SDR_SEARCH_STEP, 2);
    else
      next--;
    return MAX(next, 0);
  }
  if (level >= SDR_LEVEL_LOW || a->index >= a->ceiling || a->hold > 0)
    return next;
  gain = a->value(a->src, next + 1);
  if (a->now != SDR_GAIN_UNKNOWN && gain != SDR_GAIN_UNKNOWN &&
      level * pow(10, (gain - a->now) / 200.0) > SDR_LEVEL_HIGH)
    return next;
  a->risen = SDR_HOLD_FIRST;
  return next + 1;
}

static void
sdr_agc_judge ( sdr_agc_t *a, double level, double clip )
{
  int next;

  if (a->hold > 0)
    a->hold--;
  if (a->risen > 0 && --a->risen == 0)
    a->hold_next = SDR_HOLD_FIRST;       /* the last step up was right */
  if (a->settle > 0) {
    a->settle--;
    return;
  }
  next = a->search ? sdr_agc_search(a, level, clip) : sdr_agc_follow(a, level, clip);
  if (next == a->index)
    return;
  a->index  = next;
  a->now    = a->value(a->src, next);
  a->settle = a->delay / (a->search ? 125 : 250) + 1;
}

/* **************************************************************************
 * Interface for the frontend
 * *************************************************************************/

/*
 * Starts with the highest gain, which has to be set already, and with the
 * search if the gains are known in dB (otherwise there is nothing to compare).
 * gains: the number of gains of the tuner; with 0 it is measured, but not
 * controlled. value: returns the gain of an index in tenths of a dB, or
 * SDR_GAIN_UNKNOWN. delay: for how many ms after a change the samples may
 * still have the old gain.
 */
void
sdr_agc_init
  ( sdr_agc_t *a, int gains, int delay, int (*value)(const void *src, int index), const void *src )
{
  int i;

  memset(a, 0, sizeof(*a));
  a->value     = value;
  a->src       = src;
  a->gains     = MAX(gains, 0);
  a->delay     = delay;
  a->index     = a->ceiling = -1;
  a->now       = SDR_GAIN_UNKNOWN;
  a->settle    = 1;
  a->hold_next = SDR_HOLD_FIRST;
  if (a->gains == 0)
    return;
  a->index  = a->ceiling = a->gains - 1;
  a->now    = value(src, a->index);
  a->search = a->now != SDR_GAIN_UNKNOWN;
  for (i = 0; i < SDR_AGC_BANDS; i++)
    a->window[i] = 0.5 - 0.5 * cos(2 * M_PI * i / SDR_AGC_BANDS);
  for (i = 0; i < SDR_AGC_BANDS / 2; i++) {
    a->cosine[i] = cos(2 * M_PI * i / SDR_AGC_BANDS);
    a->sine[i]   = sin(2 * M_PI * i / SDR_AGC_BANDS);
  }
}

/*
 * Takes samples of the radio (whole I/Q pairs). Returns 1 when a period is
 * complete: level and clip then describe it, and index is the gain to set.
 */
int
sdr_agc_samples ( sdr_agc_t *a, const uint8_t *iq, size_t n )
{
  double level;

  sdr_agc_level(a, iq, n);
  if (a->search && a->settle == 0)
    sdr_agc_spectrum(a, iq, n);
  a->bytes += n;
  if (a->bytes < (a->search ? SDR_SEARCH_PERIOD : SDR_LEVEL_PERIOD))
    return 0;
  level   = sqrt(a->sum / (double)a->count) / 127.5;
  a->clip = (double)a->clipped / (double)a->count;
  a->level = (int)MIN(65535.0, level * 65535.0);
  if (a->gains > 0)
    sdr_agc_judge(a, level, a->clip);
  a->sum = 0;
  a->count = a->clipped = a->bytes = 0;
  memset(a->band, 0, sizeof(a->band));
  return 1;
}

/* describes for the log what the search has tried */
void
sdr_agc_describe ( const sdr_agc_t *a, char *buf, size_t size )
{
  const sdr_agc_try_t *t;
  size_t l = 0;

  buf[0] = '\0';
  for (t = a->tried; t < a->tried + a->ntried; t++)
    tvh_strlcatf(buf, size, l, "%s%.1f dB: level %.1f %%, %.2f %% at the limits, contrast %.1f dB",
                 l ? "; " : "", t->gain / 10.0, 100 * t->level, 100 * t->clip, t->contrast);
}
