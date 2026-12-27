/*
 *  Tvheadend - Linux DVB blindscan (Neumo driver)
 *
 *  Copyright (C) 2026 L-S-D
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

/*
 * A blindscan of a DVB-S network takes a Neumo frontend whose satconf has
 * the network and reserves it - for a path with DiSEqC switch or plain LNB
 * the RF input alone, since voltage, tone and switch change with band and
 * polarisation; through Unicable each tuner has its own user band. It takes
 * the spectrum of each polarisation in slices: the low and the high band,
 * or narrow overlapping slices through the user band. The slices are merged
 * and the carriers found (dvb_blindscan_detect.c), the result is kept for
 * the network (LB_RESULT).
 *
 * An element with a rotor: the dish is sent to its position before the
 * first slice, and the blindscan waits until it is there.
 *
 * The thread and the global lock. The frontend is reserved - no mux starts
 * on it - but its satconf (the element, its LNB, switch, rotor, Unicable)
 * belongs to global_lock: the web interface changes and frees it, and a
 * Unicable slave looks for its master there. The thread takes global_lock
 * for every look at the satconf and every command through it - the rotor,
 * the bands, the RF path of a slice - with lb_satconf_lock(), which checks
 * that its element is still there. It holds the lock for the commands only:
 * what they ask to wait for (the move of the dish, the command of a
 * polarizer, a busy RF input) and the spectrum of a slice go without it.
 * Who stops the thread - a stop from the API, the end of the network, of
 * the tuner or of tvheadend - holds global_lock, sets lb_cancel and joins:
 * the thread only tries the lock and gives up when it is cancelled. Its end
 * - giving the frontend back, keeping the result - is a tasklet with the
 * global lock.
 *
 * The live view (linuxdvb_blindscan_live) is a blindscan of one narrow
 * window, again and again, to point a dish by hand: each sweep goes to the
 * page as it is (a message "blindscan_live"), nothing is kept. The dish is
 * not sent anywhere - it is moved past the satconf meanwhile, where it
 * stands is not known afterwards (linuxdvb_satconf_blindscan_stay). It runs
 * while the page asks for it (LB_LIVE_IDLE), an hour at most. A second
 * tuner of the RF input may lock to a carrier of the window meanwhile and
 * tell its C/N and level with each sweep: the demods of a Neumo card take
 * what they need from the whole band of their RF input, the spectrum of
 * one does not move the other (stid135: the tuner of the input stays on
 * its LO). It joins the input as a slave - the blindscan's tuner holds it
 * and set it up - and is reserved as the blindscan's tuner is.
 *
 * The alignment of an LNB (linuxdvb_lnb_align_start) reserves a tuner in the
 * same way. The local oscillators of an LNB can be off by anything from some
 * 100 kHz to a few MHz, and they drift with the temperature. For each of them
 * the network has a reference carrier, a transponder whose true frequency is
 * known (lm_lnb_ref). The thread moves the dish if necessary, tunes to these
 * carriers with their known symbol rates and reads the frequency at which the
 * demodulator found them. The difference from the true frequency is the error
 * that the current correction leaves. The new correction is set at every
 * element that uses this LNB (linuxdvb_satconf_set_lnb_corr), so one alignment
 * covers all positions of a dish with a rotor. The carriers that were found
 * are stored for the next alignment (lb_align_keep).
 */

#include "tvheadend.h"
#include "linuxdvb_private.h"
#include "notify.h"
#include "settings.h"
#include "input/mpegts/dvb_blindscan_detect.h"
#include "input/mpegts/mpegts_network_scan.h"

#include <sys/ioctl.h>
#include <poll.h>
#include <linux/dvb/frontend.h>

#if ENABLE_LINUXDVB_NEUMO

#define BS_RESOLUTION 25          /* kHz between spectrum points */
#define BS_FFT_SIZE   512
#define BS_UNI_STEP   20000       /* kHz between the middles of Unicable slices */
#define BS_UNI_WIDTH  45000       /* kHz of a Unicable slice */
#define BS_BAND_OVERLAP 50000     /* kHz each band is taken into the other */
#define BS_POINTS     65536       /* of a slice at most (1638 MHz) */
#define BS_CANDIDATES 512
#define BS_MAX_BW     100000      /* kHz of the widest carrier without Unicable, as for a blind tune */
#define BS_WEIGHT     SUBSCRIPTION_PRIO_SCAN_USER /* what weighs less makes room */

#define LB_LIVE_IDLE_MS   15000   /* the page asks every few seconds: not for this long, the live view ends */
#define LB_LIVE_MAX_MS    3600000 /* it runs an hour at most */
#define LB_LIVE_PAUSE_MS  100     /* between two sweeps at least */
#define LB_LIVE_LEAVE_MS  250     /* a closed device gives the RF input back within a few ms */
#define LB_LIVE_POINTS    1000    /* of a sweep sent at most (the highest of each group) */
#define LB_LIVE_SPAN_MIN  2000    /* kHz of the window */
#define LB_LIVE_SPAN_MAX  200000
#define LB_LOCK_LOST_MS   3000    /* a lock lost this long: tuned again */

#define LB_ALIGN_EACH     10000   /* largest search range on either side of a reference carrier (kHz) */
#define LB_ALIGN_WAIT_MS  8000    /* time for each tune to get a lock */
#define LB_ALIGN_TUNES    3       /* number of measurements, of which the median is used */
#define LB_ALIGN_BESIDE   20000   /* largest difference between the true frequency and that of the mux (kHz) */

typedef enum {
  LB_RUNNING = 1,
  LB_DONE,
  LB_FAILED,
  LB_CANCELLED
} lb_state_t;

static const char *lb_state_str[] = { "", "running", "done", "failed", "cancelled" };

typedef enum {
  LB_REF_WAITING = 0,
  LB_REF_RUNNING,
  LB_REF_FOUND,
  LB_REF_FAILED
} lb_ref_state_t;

static const char *lb_ref_state_str[] = { "waiting", "running", "found", "failed" };

/* A reference carrier of an alignment and the result of its measurement, which
 * the thread writes with lb_lock held. */
typedef struct lb_ref {
  char           mux[UUID_HEX_SIZE];   /* "" if the band has no reference carrier */
  char           name[128];
  uint32_t       freq;                 /* the frequency at which it is transmitted (kHz) */
  int            vertical;
  uint32_t       sr;                   /* symbols/s */
  int            delsys;               /* SYS_DVBS, SYS_DVBS2 */
  int            pls_mode, pls_code;
  lb_ref_state_t state;
  int            dev;                  /* the frequency at which it was received minus freq (kHz) */
  int            corr_old, corr_new;   /* the correction before and after the alignment (kHz) */
  char           error[96];
} lb_ref_t;

typedef struct linuxdvb_blindscan {
  LIST_ENTRY(linuxdvb_blindscan) lb_link;
  uint32_t                lb_id;               /* for the end's tasklet */
  char                    lb_network[UUID_HEX_SIZE];
  char                    lb_name[256];        /* of the frontend */
  linuxdvb_frontend_t    *lb_lfe;              /* NULL once given back */
  linuxdvb_satconf_ele_t *lb_lse;
  char                    lb_lse_uuid[UUID_HEX_SIZE]; /* (an address can be another element's later) */
  char                    lb_lse_name[128];    /* ... its name, for the result */
  int                     lb_unicable;
  char                    lb_pols[3];
  uint32_t                lb_start, lb_end;    /* kHz */
  int                     lb_lock_snr;         /* -1, or lock the new carriers this far above the noise (0.01 dB) */
  int                     lb_path;             /* the way of its element (MM_PATH_*): the tunes of carriers take it */
  pthread_t               lb_thread;
  int                     lb_joined;
  int                     lb_cancel;           /* atomic */
  int                     lb_live;             /* a live view, not a blindscan */
  int                     lb_align;            /* an LNB alignment, not a blindscan */
  /* the second tuner of a live view (global_lock; set before the thread
   * reads it with lb_lock, given back after it is joined) */
  linuxdvb_frontend_t    *lb_lk_lfe;
  linuxdvb_satconf_ele_t *lb_lk_lse;           /* through Unicable its own element, otherwise NULL */
  char                    lb_lk_lse_uuid[UUID_HEX_SIZE];
  char                    lb_lk_name[256];

  /* written by the thread */
  tvh_mutex_t             lb_lock;
  lb_state_t              lb_state;
  int                     lb_slice, lb_slices;
  char                    lb_pol;
  char                    lb_error[128];
  htsmsg_t               *lb_result;

  /* the live view, asked for with lb_lock: the window (kHz) and
   * polarisation, counted when it changes; when the page asked last
   * (mclk); the carrier its second tuner locks to (kHz, symbols/s; 0
   * none), counted when it changes */
  uint32_t                lb_live_freq, lb_live_span;
  char                    lb_live_pol;
  int                     lb_live_gen;
  int64_t                 lb_live_seen;
  uint32_t                lb_lk_freq, lb_lk_sr;
  int                     lb_lk_wait;     /* s its blind tune has to lock */
  int                     lb_spectrum_wait; /* s the spectrum of one slice may take (its tuner's setting) */
  int                     lb_lk_gen;

  /* the LNB alignment (protected by lb_lock): the reference carriers of the
   * low and the high band (lnb_band()), the time at which it ended and the
   * number of elements at which the new correction was set */
  lb_ref_t                lb_refs[2];
  time_t                  lb_align_time;
  int                     lb_align_elements;
} linuxdvb_blindscan_t;

static LIST_HEAD(, linuxdvb_blindscan) linuxdvb_blindscans; /* global_lock */
static uint32_t linuxdvb_blindscan_id;

/* ------------------------------------------------------------------------
 * Thread
 * ----------------------------------------------------------------------*/

static void
lb_notify ( linuxdvb_blindscan_t *lb )
{
  htsmsg_t *m = htsmsg_create_map();

  tvh_mutex_lock(&lb->lb_lock);
  htsmsg_add_str(m, "uuid", lb->lb_network);
  htsmsg_add_str(m, "state", lb_state_str[lb->lb_state]);
  htsmsg_add_s32(m, "slice", lb->lb_slice);
  htsmsg_add_s32(m, "slices", lb->lb_slices);
  htsmsg_add_str(m, "run_pols", lb->lb_pols);
  if (lb->lb_pol)
    htsmsg_add_str(m, "pol", (char []){ lb->lb_pol, 0 });
  if (lb->lb_error[0])
    htsmsg_add_str(m, "error", lb->lb_error);
  tvh_mutex_unlock(&lb->lb_lock);
  notify_by_msg("blindscan", m, 1, 0);
}

/* the end of a live view, for the page (global_lock, the thread joined) */
static void
lb_live_notify_end ( linuxdvb_blindscan_t *lb )
{
  htsmsg_t *m = htsmsg_create_map();

  htsmsg_add_str(m, "uuid", lb->lb_network);
  htsmsg_add_u32(m, "run", lb->lb_id);
  htsmsg_add_str(m, "state", lb_state_str[lb->lb_state]);
  if (lb->lb_error[0])
    htsmsg_add_str(m, "error", lb->lb_error);
  tvhinfo(LS_LINUXDVB, "%s - live view %s%s%s", lb->lb_name, lb_state_str[lb->lb_state],
          lb->lb_error[0] ? ": " : "", lb->lb_error);
  notify_by_msg("blindscan_live", m, 1, 0);
}

/* Tells the web interface that the state of an alignment has changed, so that it
 * calls linuxdvb_lnb_align_status() again. */
static void
lb_align_notify ( linuxdvb_blindscan_t *lb )
{
  htsmsg_t *m = htsmsg_create_map();

  tvh_mutex_lock(&lb->lb_lock);
  htsmsg_add_str(m, "uuid", lb->lb_network);
  htsmsg_add_str(m, "state", lb_state_str[lb->lb_state]);
  tvh_mutex_unlock(&lb->lb_lock);
  notify_by_msg("lnb_align", m, 1, 0);
}

static void
lb_fail ( linuxdvb_blindscan_t *lb, const char *fmt, ... )
{
  va_list ap;

  tvh_mutex_lock(&lb->lb_lock);
  va_start(ap, fmt);
  vsnprintf(lb->lb_error, sizeof(lb->lb_error), fmt, ap);
  va_end(ap);
  tvh_mutex_unlock(&lb->lb_lock);
  tvhwarn(LS_LINUXDVB, "%s - %s: %s", lb->lb_name,
          lb->lb_align ? "LNB alignment" : "blindscan", lb->lb_error);
}

/* the spectrum from ifl to ifh (kHz at the demodulator): its points and
 * levels (0.001 dB); the number of points, or -1. Only on a frontend of the
 * Neumo driver: FE_SET_PROPERTY and FE_GET_PROPERTY are its own here */
static long
lb_acquire ( linuxdvb_blindscan_t *lb, int fd, uint32_t ifl, uint32_t ifh,
             uint32_t *freq, int32_t *level )
{
  struct dtv_property p[7];
  struct dtv_properties ps;
  struct dvb_frontend_event ev;
  struct pollfd pfd;
  struct spectral_peak_t *cand;
  int64_t until = getfastmonoclock() + sec2mono(lb->lb_spectrum_wait);
  int n = 0, done = 0, r;

  memset(p, 0, sizeof(p));
  p[0].cmd = DTV_CLEAR;
  ps.num = 1;
  ps.props = p;
  if (ioctl(fd, FE_SET_PROPERTY, &ps)) {
    lb_fail(lb, "DTV_CLEAR failed (%s)", strerror(errno));
    return -1;
  }
  while (ioctl(fd, FE_GET_EVENT, &ev) >= 0);
  memset(p, 0, sizeof(p));
  p[n].cmd = DTV_DELIVERY_SYSTEM;      p[n++].u.data = SYS_DVBS2;
  p[n].cmd = DTV_SCAN_START_FREQUENCY; p[n++].u.data = ifl;
  p[n].cmd = DTV_SCAN_END_FREQUENCY;   p[n++].u.data = ifh;
  p[n].cmd = DTV_SCAN_RESOLUTION;      p[n++].u.data = BS_RESOLUTION;
  p[n].cmd = DTV_SCAN_FFT_SIZE;        p[n++].u.data = BS_FFT_SIZE;
  p[n].cmd = DTV_SYMBOL_RATE;          p[n++].u.data = 2000000;
  p[n].cmd = DTV_SPECTRUM;
  p[n++].u.data = lb->lb_lfe->lfe_spectrum_fft ? SPECTRUM_METHOD_FFT : SPECTRUM_METHOD_SWEEP;
  ps.num = n;
  ps.props = p;
  if (ioctl(fd, FE_SET_PROPERTY, &ps)) {
    lb_fail(lb, "spectrum request failed (%s)", strerror(errno));
    return -1;
  }
  /* the driver reports the end of the acquisition as an event with SYNC */
  while (!done) {
    if (atomic_get(&lb->lb_cancel))
      return -1;
    if (getfastmonoclock() > until) {
      lb_fail(lb, "no spectrum from %u to %u kHz", ifl, ifh);
      return -1;
    }
    pfd.fd = fd;
    pfd.events = POLLIN | POLLPRI;
    r = poll(&pfd, 1, 500);
    if (r <= 0)
      continue;
    while (ioctl(fd, FE_GET_EVENT, &ev) >= 0) {
      /* The driver could not set the acquisition up (no memory, a bad
       * range): it reports that as FE_TIMEDOUT and leaves no points. */
      if (ev.status & FE_TIMEDOUT) {
        lb_fail(lb, "the spectrum from %u to %u kHz could not be acquired", ifl, ifh);
        return -1;
      }
      if (ev.status & FE_HAS_SYNC)
        done = 1;
    }
  }
  if ((cand = calloc(BS_CANDIDATES, sizeof(*cand))) == NULL)
    return -1;
  memset(p, 0, sizeof(p));
  p[0].cmd = DTV_SPECTRUM;
  p[0].u.spectrum.freq = freq;
  p[0].u.spectrum.rf_level = level;
  p[0].u.spectrum.num_freq = BS_POINTS;
  p[0].u.spectrum.candidates = cand;
  p[0].u.spectrum.num_candidates = BS_CANDIDATES;
  ps.num = 1;
  ps.props = p;
  r = ioctl(fd, FE_GET_PROPERTY, &ps);
  free(cand);
  if (r) {
    lb_fail(lb, "spectrum read failed (%s)", strerror(errno));
    return -1;
  }
  return MIN(p[0].u.spectrum.num_freq, BS_POINTS);
}

/* global_lock for the thread. It only tries: whoever stops the thread (cancel,
 * then join) holds that lock. 0 with it held, -1 when cancelled */
static int
lb_global_lock ( linuxdvb_blindscan_t *lb )
{
  while (tvh_mutex_trylock(&global_lock)) {
    if (atomic_get(&lb->lb_cancel))
      return -1;
    tvh_safe_usleep(5000);
  }
  return 0;
}

/* The satconf of the frontend (its element, LNB, switch, Unicable) belongs
 * to global_lock: the web interface changes and frees it, and the Unicable
 * path of a group slave looks for its master. The thread takes global_lock
 * for the RF path, and checks that its element is still the one it started
 * with: an element of the frontend's satconf with its id (a satconf of
 * another type has new elements, and one of them can have the address),
 * enabled, with an LNB and the network, and through Unicable or not as at
 * the start - the slices, and how the tuner is given back, were chosen for
 * that. This is lb_satconf_lock(); lb_ele_lock() does the same for any tuner
 * reserved for the blindscan and its element. 0 with global_lock held, -1 when
 * cancelled, -2 when the element is gone or changed */
static int
lb_ele_lock ( linuxdvb_blindscan_t *lb, linuxdvb_frontend_t *lfe,
              linuxdvb_satconf_ele_t *ele, const char *uuid )
{
  linuxdvb_satconf_ele_t *lse;
  mpegts_network_t *mn;
  char ubuf[UUID_HEX_SIZE];

  if (lb_global_lock(lb))
    return -1;
  mn = mpegts_network_find(lb->lb_network);
  if (mn && lfe->lfe_satconf)
    TAILQ_FOREACH(lse, &lfe->lfe_satconf->ls_elements, lse_link)
      if (lse == ele && !strcmp(idnode_uuid_as_str(&lse->lse_id, ubuf), uuid) &&
          lse->lse_lnb && lse->lse_enabled && idnode_set_exists(lse->lse_networks, &mn->mn_id) &&
          (lse->lse_en50494 != NULL) == lb->lb_unicable)
        return 0;
  tvh_mutex_unlock(&global_lock);
  return -2;
}

/* (0 with global_lock held, or -1) */
static int
lb_satconf_lock ( linuxdvb_blindscan_t *lb )
{
  int r = lb_ele_lock(lb, lb->lb_lfe, lb->lb_lse, lb->lb_lse_uuid);

  if (r == -2)
    lb_fail(lb, "the satconf of the tuner changed");
  return r ? -1 : 0;
}

/* a time (ms) waited without the global lock: 0, or -1 (cancelled) */
static int
lb_wait ( linuxdvb_blindscan_t *lb, int ms )
{
  int64_t until = mclk() + ms2mono(ms);

  while (mclk() < until) {
    if (atomic_get(&lb->lb_cancel))
      return -1;
    tvh_safe_usleep(MIN(100000, MAX(1000, mono2ms(until - mclk()) * 1000)));
  }
  return 0;
}

/* a window of the spectrum at the demodulator, its RF path set up
 * (lb_window): from ifl to ifh (kHz there); the transponder frequency fref
 * is at ifreq, dir the direction of the LNB's conversion; the tuner tunes
 * fmin to fmax (0: not known) */
typedef struct lb_win {
  uint32_t ifreq, fref, ifl, ifh, fmin, fmax;
  int      dir;
} lb_win_t;

/* a transponder frequency at the demodulator of a window (kHz), 0 none */
static uint32_t
lb_win_if ( const lb_win_t *w, uint32_t freq )
{
  int64_t f = (int64_t)w->ifreq + w->dir * ((int64_t)freq - w->fref);

  return f > 0 && f < UINT32_MAX ? (uint32_t)f : 0;
}

/* ... and the other way */
static uint32_t
lb_win_tp ( const lb_win_t *w, uint32_t ifreq )
{
  int64_t f = (int64_t)w->fref + w->dir * ((int64_t)ifreq - w->ifreq);

  return f > 0 && f < UINT32_MAX ? (uint32_t)f : 0;
}

/* the RF path of a tuner through its element for ref: where ref is at the
 * demodulator then (win, without ifl and ifh); 0, or -1 (err says why, ""
 * when cancelled) */
static int
lb_rf_path ( linuxdvb_blindscan_t *lb, linuxdvb_frontend_t *lfe, linuxdvb_satconf_ele_t *lse,
             const char *uuid, int vertical, uint32_t ref, lb_win_t *win, char *err, size_t errlen )
{
  linuxdvb_blindscan_path_t st = { 0 };
  int w;

  err[0] = '\0';
  /* (what the path waits for - an RF input still busy, the command of a
   * polarizer and the time it tells - is waited without global_lock) */
  for (;;) {
    if ((w = lb_ele_lock(lb, lfe, lse, uuid)) != 0) {
      if (w == -2)
        snprintf(err, errlen, "the satconf of the tuner changed");
      return -1;
    }
    if ((w = linuxdvb_satconf_blindscan_path(lse, lfe, ref, vertical, &win->ifreq, &st)) <= 0)
      break;
    tvh_mutex_unlock(&global_lock);
    if (lb_wait(lb, w))
      return -1;
  }
  if (w) {
    tvh_mutex_unlock(&global_lock);
    snprintf(err, errlen, "RF path for %u kHz %c failed", ref, vertical ? 'V' : 'H');
    return -1;
  }
  /* at the demodulator: the slice around ifreq (the LNB's frequency of
   * ref, or the middle of the Unicable user band); the transponder
   * frequency there (fref) is ref, but through Unicable II the one of the
   * whole MHz in the command, up to 500 kHz off (an LNB frequency of ref
   * that is not a whole MHz: a LO correction in kHz) */
  win->dir = linuxdvb_satconf_blindscan_ele_dir(lse, ref, vertical);
  win->fref = linuxdvb_satconf_blindscan_ele_ref(lse, ref, vertical);
  /* (what the tuner tunes: asked with global_lock, as a tune reads it) */
  if (!linuxdvb_frontend_range(lfe, &win->fmin, &win->fmax))
    win->fmin = win->fmax = 0;
  tvh_mutex_unlock(&global_lock);
  return 0;
}

/* the window from lo to hi: the RF path for ref (in the band of the
 * window, or the middle of a Unicable slice); 0 or -1 */
static int
lb_window ( linuxdvb_blindscan_t *lb, int vertical, uint32_t ref,
            uint32_t lo, uint32_t hi, lb_win_t *win )
{
  uint32_t ifl, ifh;
  char err[96];
  int64_t a, b;

  if (lb_rf_path(lb, lb->lb_lfe, lb->lb_lse, lb->lb_lse_uuid, vertical, ref, win, err, sizeof(err))) {
    if (err[0])
      lb_fail(lb, "%s", err);
    return -1;
  }
  a = (int64_t)win->ifreq + win->dir * ((int64_t)lo - ref);
  b = (int64_t)win->ifreq + win->dir * ((int64_t)hi - ref);
  if (MIN(a, b) <= 0) {
    lb_fail(lb, "no frequency at the tuner for %u to %u kHz", lo, hi);
    return -1;
  }
  ifl = MIN(a, b);
  ifh = MAX(a, b);
  /* only what the tuner tunes: a carrier beyond it shows in the spectrum
   * of the driver, but no tune reaches it */
  {
    if (win->fmax) {
      if (ifl < win->fmin)
        ifl = win->fmin;
      if (ifh > win->fmax)
        ifh = win->fmax;
      if (ifl >= ifh) {
        lb_fail(lb, "%u to %u kHz: not at the tuner (it tunes %u to %u kHz)", lo, hi, win->fmin, win->fmax);
        return -1;
      }
    }
  }
  /* (the driver gives no more points than asked for, the rest is cut:
   * a single band LNB over a wide range) */
  if ((ifh - ifl) / BS_RESOLUTION >= BS_POINTS) {
    tvhwarn(LS_LINUXDVB, "%s - blindscan: %u to %u kHz at the tuner is more than %d points, "
            "taken up to %u kHz", lb->lb_name, ifl, ifh, BS_POINTS,
            ifl + (BS_POINTS - 1) * BS_RESOLUTION);
    ifh = ifl + (BS_POINTS - 1) * BS_RESOLUTION;
  }
  win->ifl = ifl;
  win->ifh = ifh;
  return 0;
}

/* the spectrum of a window: its points ascending in the frequencies of the
 * transponders (fbuf, lbuf: 0.001 dB); their number, or -1 */
static long
lb_window_spectrum ( linuxdvb_blindscan_t *lb, const lb_win_t *w,
                     uint32_t *fbuf, int32_t *lbuf )
{
  long n, i;
  int64_t last, step;
  uint32_t t;
  int32_t v;

  n = lb_acquire(lb, lb->lb_lfe->lfe_fe_fd, w->ifl, w->ifh, fbuf, lbuf);
  if (n <= 0) {
    if (n == 0)
      lb_fail(lb, "empty spectrum from %u to %u kHz", w->ifl, w->ifh);
    return -1;
  }
  /* A driver may give up halfway and still hand over what it has as if it
   * were complete. Nobody would notice that the carriers behind it are
   * missing. (The last point may be a step or two short of the end.) */
  last = fbuf[n - 1];
  step = (last - fbuf[0]) / MAX(1, n - 1);
  if (last + MAX(1000, 2 * step) < w->ifh) {
    lb_fail(lb, "the spectrum from %u to %u kHz ends at %u kHz", w->ifl, w->ifh, fbuf[n - 1]);
    return -1;
  }
  if (w->dir < 0)
    for (i = 0; i < n / 2; i++) {
      t = fbuf[i]; fbuf[i] = fbuf[n - 1 - i]; fbuf[n - 1 - i] = t;
      v = lbuf[i]; lbuf[i] = lbuf[n - 1 - i]; lbuf[n - 1 - i] = v;
    }
  for (i = 0; i < n; i++)
    fbuf[i] = lb_win_tp(w, fbuf[i]);
  return n;
}

/* one slice from lo to hi: the RF path for ref (in the band of the slice,
 * or the middle of a Unicable slice), the spectrum, its points as
 * frequencies of the transponders; 0 or -1 */
static int
lb_slice ( linuxdvb_blindscan_t *lb, int vertical, uint32_t ref,
           uint32_t lo, uint32_t hi, dvb_blindscan_slice_t *s,
           uint32_t *fbuf, int32_t *lbuf )
{
  lb_win_t w;
  double *f, *l;
  long n, i;

  if (lb_window(lb, vertical, ref, lo, hi, &w) ||
      (n = lb_window_spectrum(lb, &w, fbuf, lbuf)) < 0)
    return -1;
  f = malloc(n * sizeof(double));
  l = malloc(n * sizeof(double));
  if (f == NULL || l == NULL) {
    free(f);
    free(l);
    return -1;
  }
  for (i = 0; i < n; i++) {
    f[i] = (double)fbuf[i];
    l[i] = (double)lbuf[i] / 1000.0;
  }
  s->freq_khz = f;
  s->level_db = l;
  s->count = n;
  s->center_khz = lb->lb_unicable ? (double)w.fref : (f[0] + f[n - 1]) / 2;
  return 0;
}

typedef struct lb_band {
  uint32_t lo, hi, ref;
} lb_band_t;

/* the bands of the range, where the LNB's band changes: each taken a bit
 * into the other one, the merge matches their levels there */
static int
lb_bands ( linuxdvb_blindscan_t *lb, int vertical, lb_band_t *bands )
{
  uint32_t lo = lb->lb_start, hi = lb->lb_end, m;
  int b0, b1, bm;

  if (lb_satconf_lock(lb))
    return 0;
  linuxdvb_satconf_blindscan_if(lb->lb_lse, lo, vertical, &b0);
  linuxdvb_satconf_blindscan_if(lb->lb_lse, hi, vertical, &b1);
  if (b0 == b1) {
    tvh_mutex_unlock(&global_lock);
    bands[0].lo = lo;
    bands[0].hi = hi;
    bands[0].ref = lo + (hi - lo) / 2;
    return 1;
  }
  /* the last frequency of the first band, the first of the other */
  while (hi - lo > 1) {
    m = lo + (hi - lo) / 2;
    linuxdvb_satconf_blindscan_if(lb->lb_lse, m, vertical, &bm);
    if (bm == b0)
      lo = m;
    else
      hi = m;
  }
  tvh_mutex_unlock(&global_lock);
  bands[0].lo = lb->lb_start;
  bands[0].hi = MIN(lb->lb_end, lo + BS_BAND_OVERLAP);
  bands[0].ref = lb->lb_start + (lo - lb->lb_start) / 2;
  bands[1].lo = MAX(lb->lb_start, hi - BS_BAND_OVERLAP);
  bands[1].hi = lb->lb_end;
  bands[1].ref = hi + (lb->lb_end - hi) / 2;
  return 2;
}

/* the number of Unicable slices of the range */
static int
lb_uni_slices ( linuxdvb_blindscan_t *lb )
{
  return (lb->lb_end - lb->lb_start + BS_UNI_STEP - 1) / BS_UNI_STEP;
}

static void
lb_free_slices ( dvb_blindscan_slice_t *s, size_t n )
{
  size_t i;

  for (i = 0; i < n; i++) {
    free((double *)s[i].freq_khz);
    free((double *)s[i].level_db);
  }
}

/* the spectrum and carriers of a polarisation, for the result */
static htsmsg_t *
lb_result_pol ( dvb_blindscan_spectrum_t *sp, dvb_blindscan_carrier_t *c, int nc )
{
  htsmsg_t *m = htsmsg_create_map(), *l = htsmsg_create_list(), *e;
  uint32_t *f = malloc(sp->count * sizeof(uint32_t));
  int16_t *lv = malloc(sp->count * sizeof(int16_t));
  double v;
  size_t i;
  int k;

  if (f && lv) {
    for (i = 0; i < sp->count; i++) {
      f[i] = (uint32_t)(sp->freq_khz[i] + 0.5);
      v = sp->level_db[i] * 100.0;
      lv[i] = (int16_t)(v < -32000 ? -32000 : v > 32000 ? 32000 : v);
    }
    htsmsg_add_bin(m, "freq", f, sp->count * sizeof(uint32_t));
    htsmsg_add_bin(m, "level", lv, sp->count * sizeof(int16_t));
  }
  free(f);
  free(lv);
  htsmsg_add_s64(m, "noise", (int64_t)(sp->noise_db * 100));
  /* the noise floor along the band (smooth: a point every 2 MHz) */
  if (sp->floor_count) {
    htsmsg_t *ff = htsmsg_create_list(), *fv = htsmsg_create_list();
    for (i = 0; i < sp->floor_count; i++) {
      v = sp->floor_db[i] * 100.0;
      htsmsg_add_u32(ff, NULL, (uint32_t)(sp->floor_freq_khz[i] + 0.5));
      htsmsg_add_s32(fv, NULL, (int32_t)(v < 0 ? v - 0.5 : v + 0.5));
    }
    htsmsg_add_msg(m, "floor_freq", ff);
    htsmsg_add_msg(m, "floor", fv);
  }
  for (k = 0; k < nc; k++) {
    e = htsmsg_create_map();
    htsmsg_add_u32(e, "freq", (uint32_t)(c[k].freq_khz + 0.5));
    htsmsg_add_u32(e, "bw", (uint32_t)(c[k].bw_khz + 0.5));
    htsmsg_add_u32(e, "sr", (uint32_t)(dvb_blindscan_symbol_rate(&c[k]) + 0.5));
    htsmsg_add_s64(e, "snr", (int64_t)(c[k].snr_db * 100));
    htsmsg_add_s64(e, "peak", (int64_t)(c[k].peak_db * 100));
    htsmsg_add_msg(l, NULL, e);
  }
  htsmsg_add_msg(m, "carriers", l);
  return m;
}

static void lb_end_cb ( void *opaque, int disarmed );
static int lb_lock_new ( struct linuxdvb_blindscan *lb );

/* the rotor of the element to its position (linuxdvb_satconf_blindscan_rotor),
 * the time it takes waited without the global lock, as the time an external
 * command takes to answer; 0, or -1 (failed, or cancelled) */
static int
lb_rotor ( linuxdvb_blindscan_t *lb )
{
  linuxdvb_blindscan_path_t st = { 0 };
  int w, again;

  for (;;) {
    /* (the element belongs to global_lock; without a rotor too: a wait a
     * stopped mux left on the satconf ends there) */
    if (lb_satconf_lock(lb))
      return -1;
    w = linuxdvb_satconf_blindscan_rotor(lb->lb_lse, lb->lb_lfe, &st, &again);
    tvh_mutex_unlock(&global_lock);
    if (w < 0) {
      lb_fail(lb, "the rotor could not be sent to its position");
      return -1;
    }
    /* (stopped meanwhile: a command that has not answered is ended when the
     * tuner goes back - linuxdvb_satconf_blindscan_end; a move is recorded,
     * its wait goes on as that of a stopped mux and books the position at its
     * end) */
    if (lb_wait(lb, w))
      return -1;
    if (!again)
      break;
  }
  if (lb_satconf_lock(lb))
    return -1;
  linuxdvb_satconf_blindscan_rotor_done(lb->lb_lse);
  tvh_mutex_unlock(&global_lock);
  return 0;
}

static void *
lb_thread ( void *aux )
{
  linuxdvb_blindscan_t *lb = aux;
  dvb_blindscan_params_t prm;
  dvb_blindscan_slice_t *sl = NULL;
  dvb_blindscan_spectrum_t sp;
  dvb_blindscan_carrier_t *car = NULL;
  htsmsg_t *res = htsmsg_create_map(), *pols = htsmsg_create_map();
  uint32_t *fbuf = malloc(BS_POINTS * sizeof(uint32_t));
  int32_t *lbuf = malloc(BS_POINTS * sizeof(int32_t));
  lb_band_t bands[2];
  uint32_t c;
  size_t ns = 0, cap;
  int p, i, nb, nc, failed, total = 0, ok = 0;
  char pol;

  dvb_blindscan_params_default(&prm);
  /* By default, carriers wider than a user band of Unicable are left out.
   * Without Unicable the tuner receives them as well. */
  if (!lb->lb_unicable)
    prm.max_bw_khz = BS_MAX_BW;
  if (fbuf == NULL || lbuf == NULL || lb_rotor(lb))
    goto end;

  /* the number of slices, for the progress */
  for (p = 0; lb->lb_pols[p]; p++)
    if (lb->lb_unicable)
      total += lb_uni_slices(lb);
    else
      total += lb_bands(lb, lb->lb_pols[p] == 'V', bands);
  tvh_mutex_lock(&lb->lb_lock);
  lb->lb_slices = total;
  tvh_mutex_unlock(&lb->lb_lock);

  for (p = 0; (pol = lb->lb_pols[p]) != 0; p++) {
    ns = 0;
    cap = lb->lb_unicable ? (lb->lb_end - lb->lb_start) / BS_UNI_STEP + 2 : 2;
    if ((sl = calloc(cap, sizeof(*sl))) == NULL)
      goto end;
    if (lb->lb_unicable) {
      nb = lb_uni_slices(lb);
      for (i = failed = 0; i < nb && ns < cap; i++) {
        if (atomic_get(&lb->lb_cancel))
          goto end;
        tvh_mutex_lock(&lb->lb_lock);
        lb->lb_pol = pol;
        lb->lb_slice++;
        tvh_mutex_unlock(&lb->lb_lock);
        lb_notify(lb);
        /* the middles a step apart, the last one a half step inside the
         * end: a user band reaches the transponders around it only */
        c = MIN(lb->lb_start + BS_UNI_STEP / 2 + (uint32_t)i * BS_UNI_STEP,
                lb->lb_end - BS_UNI_STEP / 2);
        if (lb_slice(lb, pol == 'V', c, c - BS_UNI_WIDTH / 2, c + BS_UNI_WIDTH / 2, &sl[ns], fbuf, lbuf)) {
          /* a slice that failed leaves a gap, the merge fills it */
          if (atomic_get(&lb->lb_cancel) || ++failed > nb / 10)
            goto end;
          continue;
        }
        ns++;
      }
      if (failed) {
        tvh_mutex_lock(&lb->lb_lock);
        lb->lb_error[0] = '\0';
        tvh_mutex_unlock(&lb->lb_lock);
        tvhwarn(LS_LINUXDVB, "%s - blindscan %c: %d of %d slices failed", lb->lb_name, pol, failed, nb);
      }
    } else {
      if ((nb = lb_bands(lb, pol == 'V', bands)) == 0)
        goto end;
      for (i = 0; i < nb; i++) {
        if (atomic_get(&lb->lb_cancel))
          goto end;
        tvh_mutex_lock(&lb->lb_lock);
        lb->lb_pol = pol;
        lb->lb_slice++;
        tvh_mutex_unlock(&lb->lb_lock);
        lb_notify(lb);
        if (lb_slice(lb, pol == 'V', bands[i].ref, bands[i].lo, bands[i].hi, &sl[ns], fbuf, lbuf))
          goto end;
        ns++;
      }
    }
    if (dvb_blindscan_merge(sl, ns, lb->lb_unicable ? DVB_BLINDSCAN_UNICABLE : DVB_BLINDSCAN_AUTO,
                            &prm, &sp)) {
      lb_fail(lb, "merging the spectrum failed");
      goto end;
    }
    nc = dvb_blindscan_detect(&sp, &prm, &car);
    if (nc >= 0) {
      htsmsg_t *pm = lb_result_pol(&sp, car, nc);
      double flo = sp.noise_db, fhi = sp.noise_db;
      size_t q;
      for (q = 0; q < sp.floor_count; q++) {
        if (q == 0 || sp.floor_db[q] < flo) flo = sp.floor_db[q];
        if (q == 0 || sp.floor_db[q] > fhi) fhi = sp.floor_db[q];
      }
      htsmsg_add_s64(pm, "time", gclk());
      /* (through which element and way: a run takes one, the result
       * keeps the polarisations of other runs) */
      htsmsg_add_str(pm, "element", lb->lb_lse_name);
      htsmsg_add_str(pm, "path", lb->lb_path == MM_PATH_ROTOR ? "rotor" : "fixed");
      htsmsg_add_msg(pols, (char []){ pol, 0 }, pm);
      tvhinfo(LS_LINUXDVB, "%s - blindscan %c: %d carrier(s), noise floor %.1f to %.1f dB, %zu points",
              lb->lb_name, pol, nc, flo, fhi, sp.count);
    }
    free(car);
    car = NULL;
    dvb_blindscan_spectrum_free(&sp);
    lb_free_slices(sl, ns);
    free(sl);
    sl = NULL;
  }
  ok = 1;

end:
  if (sl) {
    lb_free_slices(sl, ns);
    free(sl);
  }
  free(fbuf);
  free(lbuf);
  htsmsg_add_s64(res, "time", gclk());
  htsmsg_add_str(res, "frontend", lb->lb_name);
  htsmsg_add_msg(res, "pols", pols);
  tvh_mutex_lock(&lb->lb_lock);
  lb->lb_state = ok ? LB_DONE : atomic_get(&lb->lb_cancel) ? LB_CANCELLED : LB_FAILED;
  if (ok)
    lb->lb_result = res;
  else
    htsmsg_destroy(res);
  tvh_mutex_unlock(&lb->lb_lock);
  /* the end with the global lock: by its id, the blindscan may be gone */
  tasklet_arm_alloc(lb_end_cb, (void *)(intptr_t)lb->lb_id);
  return NULL;
}

/* ------------------------------------------------------------------------
 * The live view: its thread
 * ----------------------------------------------------------------------*/

/* where the second tuner of a live view stands (the thread's) */
typedef struct lb_lk {
  int      gen, win_gen;        /* the carrier and the window it is tuned for */
  uint32_t freq, sr;            /* ... the carrier (kHz, symbols/s; 0 none) */
  int      reserved;            /* it joined the RF input */
  lb_win_t win;                 /* where its carrier is at the demodulator */
  int      tuned, locked;
  int64_t  tuned_at, lost_at;   /* mclk; lost_at 0: not lost */
  char     found[64];           /* what it locked to */
  uint32_t found_sr, found_freq;
  char     error[96];
} lb_lk_t;

/* the second tuner tunes blind to its carrier, within the search range a
 * blind tune of the blindscan takes for the symbol rate; own_path: it has set
 * up an RF path of its own, which the driver learns with the tune. 0 or -1 */
static int
lb_live_tune ( linuxdvb_frontend_t *lfe, int own_path, lb_lk_t *k )
{
  struct dtv_property p[16];
  struct dtv_property clear = { .cmd = DTV_CLEAR };
  struct dtv_properties ps = { .num = 1, .props = &clear };
  struct dvb_frontend_event ev;
  uint32_t ifreq = lb_win_if(&k->win, k->freq);
  uint32_t range = MIN(20000, MAX(4000, k->sr / 1000 * 2));
  int n = 0;

  if (ifreq == 0) {
    snprintf(k->error, sizeof(k->error), "%u kHz has no frequency at the tuner", k->freq);
    return -1;
  }
  if (linuxdvb_fe_set_property(lfe->lfe_fe_fd, lfe->lfe_neumo_detected, &ps)) {
    snprintf(k->error, sizeof(k->error), "DTV_CLEAR failed (%s)", strerror(errno));
    return -1;
  }
  memset(p, 0, sizeof(p));
#define LKCMD(c, d) do { p[n].cmd = (c); p[n++].u.data = (d); } while (0)
  /* (as a blind tune of the blindscan sets it, linuxdvb_frontend_tune0) */
  LKCMD(DTV_DELIVERY_SYSTEM, SYS_DVBS2);
  LKCMD(DTV_FREQUENCY,       ifreq);
  LKCMD(DTV_INVERSION,       INVERSION_AUTO);
  if (lfe->lfe_supports_bbframes)
    LKCMD(DTV_OUTPUT_BBFRAMES, 0);
  LKCMD(DTV_ALGORITHM,       ALGORITHM_BLIND);
  LKCMD(DTV_DELIVERY_SYSTEM, SYS_AUTO);
  LKCMD(DTV_SEARCH_RANGE,    range * 1000);
  LKCMD(DTV_SYMBOL_RATE,     k->sr);
  LKCMD(DTV_INNER_FEC,       FEC_AUTO);
  LKCMD(DTV_STREAM_ID,       NO_STREAM_ID_FILTER);
  if (own_path && linuxdvb_frontend_rf_port(lfe))
    LKCMD(DTV_SET_SEC_CONFIGURED, 1);
  LKCMD(DTV_TUNE,            0);
#undef LKCMD
  while (ioctl(lfe->lfe_fe_fd, FE_GET_EVENT, &ev) >= 0);
  ps.num = n;
  ps.props = p;
  if (linuxdvb_fe_set_property(lfe->lfe_fe_fd, lfe->lfe_neumo_detected, &ps)) {
    snprintf(k->error, sizeof(k->error), "the tune failed (%s)", strerror(errno));
    return -1;
  }
  k->tuned = 1;
  k->tuned_at = mclk();
  k->locked = 0;
  k->lost_at = 0;
  k->found[0] = '\0';
  return 0;
}

/*
 * The second tuner leaves the RF input before the polarisation changes. The
 * driver switches the LNB voltage only while a single tuner holds the input;
 * with a second one it ignores the change without an error, and the spectrum
 * would go on showing the old polarisation. It frees the reservation when the
 * device is closed, once the thread of the frontend has gone to sleep, which
 * is waited for here. The tuner joins the input again after the next sweep
 * (lb_live_lock). 0, or -1 when cancelled.
 */
static int
lb_live_leave ( linuxdvb_blindscan_t *lb, lb_lk_t *k )
{
  if (!k->reserved || !linuxdvb_frontend_rf_port(lb->lb_lk_lfe))
    return 0;
  if (lb_global_lock(lb))
    return -1;
  linuxdvb_frontend_rf_input_drop(lb->lb_lk_lfe);
  tvh_mutex_unlock(&global_lock);
  k->reserved = 0;
  return lb_wait(lb, LB_LIVE_LEAVE_MS);
}

/*
 * The second tuner of a live view, once a sweep, right after it (the
 * thread, without global_lock: the tuner is reserved for the live view).
 * More often would tell nothing new: the stid135 driver takes the
 * spectrum with the one mutex of the chip held, and the status of another
 * demod (FE_READ_STATUS, which also takes its C/N and level) only tries
 * that mutex - while a spectrum runs it answers with what it had. It joins the RF
 * input as a slave - the input is set up by then, the first spectrum
 * marked it so at the driver - and tunes blind to the carrier asked for;
 * again when it did not lock within the time its tuner gives a blind tune
 * (linuxdvb_frontend_blind_wait), or lost its lock
 * for LB_LOCK_LOST_MS (the dish is being moved). What it has: state,
 * C/N and level (0.01 dB, dBm), and what it locked to. NULL without a
 * second tuner.
 *
 * Through Unicable every tuner hears only its own user band. The second one
 * then has an element of its own, and sends the command for its carrier
 * before each tune.
 */
static htsmsg_t *
lb_live_lock ( linuxdvb_blindscan_t *lb, const lb_win_t *w, int win_gen, int vertical, lb_lk_t *k )
{
  linuxdvb_frontend_t *lfe;
  linuxdvb_satconf_ele_t *lse;
  struct dtv_property p[2];
  struct dtv_properties ps = { .num = 2, .props = p };
  struct dvb_frontend_event ev;
  fe_status_t st = 0;
  htsmsg_t *m;
  uint32_t freq, sr, fi;
  int64_t now = mclk();
  int gen, r, wait;

  tvh_mutex_lock(&lb->lb_lock);
  lfe = lb->lb_lk_lfe;
  lse = lb->lb_lk_lse;
  freq = lb->lb_lk_freq;
  sr = lb->lb_lk_sr;
  gen = lb->lb_lk_gen;
  wait = lb->lb_lk_wait;
  tvh_mutex_unlock(&lb->lb_lock);
  if (lfe == NULL)
    return NULL;
  m = htsmsg_create_map();
  htsmsg_add_str(m, "tuner", lb->lb_lk_name);
  if (gen != k->gen || win_gen != k->win_gen) {
    k->gen = gen;
    k->win_gen = win_gen;
    k->win = *w;
    k->freq = freq;
    k->sr = sr;
    k->tuned = k->locked = 0;
    k->lost_at = 0;
    k->found[0] = k->error[0] = '\0';
  }
  if (k->freq == 0) {
    htsmsg_add_str(m, "state", "off");
    return m;
  }
  htsmsg_add_u32(m, "freq", k->freq);
  htsmsg_add_u32(m, "sr", k->sr);
  if (!k->error[0] && !k->reserved && lse == NULL && lfe->lfe_fe_fd <= 0) {
    /* (it left the input for a change of the polarisation) */
    if (lb_global_lock(lb)) {
      htsmsg_destroy(m);
      return NULL;
    }
    if (linuxdvb_frontend_rf_input_reopen(lfe))
      snprintf(k->error, sizeof(k->error), "the device of the second tuner does not open");
    tvh_mutex_unlock(&global_lock);
  }
  if (!k->error[0] && !k->reserved && lse == NULL) {
    /* (a tuner without an RF input to choose - the slave tuner of the
     * live view's - listens to the cable as it is) */
    r = linuxdvb_frontend_rf_port(lfe)
          ? linuxdvb_frontend_rf_input_set(lfe, FE_RESERVATION_MODE_SLAVE, 0)
          : FE_RESERVATION_NOT_SUPPORTED;
    if (r == FE_RESERVATION_SLAVE || r == FE_RESERVATION_UNCHANGED ||
        r == FE_RESERVATION_NOT_SUPPORTED) {
      k->reserved = 1;
    } else if (r == FE_RESERVATION_RETRY) {
      htsmsg_add_str(m, "state", "waiting");
      return m;
    } else {
      /* (a master: the tuner of the live view does not hold the input) */
      snprintf(k->error, sizeof(k->error), "the RF input did not take it as a slave (%d)", r);
    }
  }
  if (!k->error[0] &&
      (!k->tuned ||
       (!k->locked && !k->lost_at && now - k->tuned_at > sec2mono(wait)) ||
       (k->lost_at && now - k->lost_at > ms2mono(LB_LOCK_LOST_MS)))) {
    if (lse && lb_rf_path(lb, lfe, lse, lb->lb_lk_lse_uuid, vertical, k->freq,
                          &k->win, k->error, sizeof(k->error))) {
      if (!k->error[0]) {       /* (cancelled) */
        htsmsg_destroy(m);
        return NULL;
      }
    } else if (lb_live_tune(lfe, lse != NULL, k) == 0)
      tvhdebug(LS_LINUXDVB, "%s - live view: %s tunes blind to %u kHz (%u sym/s), %d s to lock",
               lb->lb_name, lb->lb_lk_name, k->freq, k->sr, wait);
  }
  if (k->error[0]) {
    htsmsg_add_str(m, "state", "failed");
    htsmsg_add_str(m, "error", k->error);
    return m;
  }
  if (ioctl(lfe->lfe_fe_fd, FE_READ_STATUS, &st) < 0)
    st = 0;
  while (ioctl(lfe->lfe_fe_fd, FE_GET_EVENT, &ev) >= 0);
  if (st & FE_HAS_LOCK) {
    k->lost_at = 0;
    if (!k->locked) {
      k->locked = 1;
      if (linuxdvb_frontend_live_found(lfe, k->found, sizeof(k->found), &k->found_sr, &fi) == 0)
        k->found_freq = lb_win_tp(&k->win, fi);
      else
        k->found[0] = '\0';
    }
  } else if (k->locked) {
    k->locked = 0;
    k->lost_at = now;
  }
  htsmsg_add_str(m, "state", k->locked ? "locked" : k->lost_at ? "lost" : "searching");
  /* (its values only with a lock: a demodulator that reads them itself
   * answers when its search has ended, and the sweeps would wait for it) */
  memset(p, 0, sizeof(p));
  p[0].cmd = DTV_STAT_CNR;
  p[1].cmd = DTV_STAT_SIGNAL_STRENGTH;
  if (k->locked && !linuxdvb_fe_get_property(lfe->lfe_fe_fd, lfe->lfe_neumo_detected, &ps)) {
    if (p[0].u.st.len > 0 && p[0].u.st.stat[0].scale == FE_SCALE_DECIBEL)
      htsmsg_add_s64(m, "cnr", p[0].u.st.stat[0].svalue / 10);
    if (p[1].u.st.len > 0 && p[1].u.st.stat[0].scale == FE_SCALE_DECIBEL)
      htsmsg_add_s64(m, "level", p[1].u.st.stat[0].svalue / 10);
  }
  if (k->locked && k->found[0]) {
    htsmsg_add_str(m, "found", k->found);
    htsmsg_add_u32(m, "found_sr", k->found_sr);
    htsmsg_add_u32(m, "found_freq", k->found_freq);
  }
  return m;
}

/* a sweep to the page: at most LB_LIVE_POINTS points (the highest level of
 * each group: a narrow carrier stays), levels in 0.01 dB */
static void
lb_live_send ( linuxdvb_blindscan_t *lb, uint32_t freq, uint32_t span, char pol,
               const uint32_t *f, const int32_t *l, long n, int64_t ms, htsmsg_t *lock )
{
  htsmsg_t *m = htsmsg_create_map(), *fl = htsmsg_create_list(), *ll = htsmsg_create_list();
  long i, j, step = n > LB_LIVE_POINTS ? (n + LB_LIVE_POINTS - 1) / LB_LIVE_POINTS : 1;
  uint32_t at;
  int32_t mx;

  for (i = 0; i < n; i += step) {
    at = f[i];
    mx = l[i];
    for (j = i + 1; j < i + step && j < n; j++)
      if (l[j] > mx) {
        mx = l[j];
        at = f[j];
      }
    htsmsg_add_u32(fl, NULL, at);
    htsmsg_add_s32(ll, NULL, mx / 10);
  }
  htsmsg_add_str(m, "uuid", lb->lb_network);
  htsmsg_add_u32(m, "run", lb->lb_id);
  htsmsg_add_str(m, "state", "running");
  htsmsg_add_str(m, "frontend", lb->lb_name);
  htsmsg_add_u32(m, "center", freq);
  htsmsg_add_u32(m, "span", span);
  htsmsg_add_str(m, "pol", (char []){ pol, 0 });
  htsmsg_add_s64(m, "ms", ms);
  htsmsg_add_msg(m, "freq", fl);
  htsmsg_add_msg(m, "level", ll);
  if (lock)
    htsmsg_add_msg(m, "lock", lock);
  notify_by_msg("blindscan_live", m, 1, 0);
}

/*
 * The live view: the window asked for, again and again, LB_LIVE_PAUSE_MS
 * apart at least. Its RF path is set up once - again when another window
 * is asked for, or a spectrum failed - in the band of its middle: the LNB
 * puts some 100 MHz beyond the change of band within reach of the tuner
 * too (a blindscan takes 50 MHz of the other band so). Through Unicable only
 * the user band around its middle is there, so a wider window has points in
 * its middle only. It ends when the page has not asked for LB_LIVE_IDLE_MS,
 * after LB_LIVE_MAX_MS, or is stopped.
 */
static void *
lb_live_thread ( void *aux )
{
  linuxdvb_blindscan_t *lb = aux;
  uint32_t *fbuf = malloc(BS_POINTS * sizeof(uint32_t));
  int32_t *lbuf = malloc(BS_POINTS * sizeof(int32_t));
  lb_win_t win = { 0 };
  lb_lk_t lk = { 0 };
  uint32_t freq = 0, span = 0, half, nfreq, nspan;
  int64_t started = mclk(), seen, t0;
  int gen = -1, ngen, win_gen = 0, failed = 0, ok = 0;
  char pol = 'H', npol;
  htsmsg_t *lock;
  long n;

  if (fbuf == NULL || lbuf == NULL)
    goto end;
  lk.gen = -1;
  while (!atomic_get(&lb->lb_cancel)) {
    tvh_mutex_lock(&lb->lb_lock);
    ngen = lb->lb_live_gen;
    nfreq = lb->lb_live_freq;
    nspan = lb->lb_live_span;
    npol = lb->lb_live_pol;
    seen = lb->lb_live_seen;
    tvh_mutex_unlock(&lb->lb_lock);
    if (mclk() - seen > ms2mono(LB_LIVE_IDLE_MS) || mclk() - started > ms2mono(LB_LIVE_MAX_MS)) {
      /* (an end, no error: why, for the page) */
      tvh_mutex_lock(&lb->lb_lock);
      if (mclk() - seen > ms2mono(LB_LIVE_IDLE_MS))
        snprintf(lb->lb_error, sizeof(lb->lb_error), "the page has not asked for it for %d s",
                 LB_LIVE_IDLE_MS / 1000);
      else
        snprintf(lb->lb_error, sizeof(lb->lb_error), "ended after %d minutes",
                 LB_LIVE_MAX_MS / 60000);
      tvh_mutex_unlock(&lb->lb_lock);
      ok = 1;
      break;
    }
    if (ngen != gen) {
      if (npol != pol && lb_live_leave(lb, &lk))
        goto end;
      freq = nfreq;
      span = nspan;
      pol = npol;
      half = (lb->lb_unicable ? MIN(span, BS_UNI_WIDTH) : span) / 2;
      if (lb_window(lb, pol == 'V', freq, freq - half, freq + half, &win)) {
        if (atomic_get(&lb->lb_cancel) || ++failed > 3)
          goto end;
        if (lb_wait(lb, 1000))
          goto end;
        continue;
      }
      gen = ngen;
      win_gen++;
    }
    t0 = getfastmonoclock();
    n = lb_window_spectrum(lb, &win, fbuf, lbuf);
    if (n < 0) {
      /* (the path once more) */
      if (atomic_get(&lb->lb_cancel) || ++failed > 3)
        goto end;
      gen = -1;
      if (lb_wait(lb, 1000))
        goto end;
      continue;
    }
    failed = 0;
    tvh_mutex_lock(&lb->lb_lock);
    lb->lb_error[0] = '\0';
    tvh_mutex_unlock(&lb->lb_lock);
    lock = lb_live_lock(lb, &win, win_gen, pol == 'V', &lk);
    lb_live_send(lb, freq, span, pol, fbuf, lbuf, n, mono2ms(getfastmonoclock() - t0), lock);
    if (lb_wait(lb, LB_LIVE_PAUSE_MS))
      break;
  }
  if (atomic_get(&lb->lb_cancel))
    ok = 1;

end:
  free(fbuf);
  free(lbuf);
  tvh_mutex_lock(&lb->lb_lock);
  lb->lb_state = atomic_get(&lb->lb_cancel) ? LB_CANCELLED : ok ? LB_DONE : LB_FAILED;
  tvh_mutex_unlock(&lb->lb_lock);
  tasklet_arm_alloc(lb_end_cb, (void *)(intptr_t)lb->lb_id);
  return NULL;
}

/* ------------------------------------------------------------------------
 * LNB alignment: the thread
 * ----------------------------------------------------------------------*/

/* The search range on either side of a reference carrier (kHz). It has to be
 * wide because an LNB that was never aligned may be off by several MHz. But the
 * neighbouring carriers often have the same symbol rate and must not be mistaken
 * for the reference carrier. They are usually at least 1.2 times the symbol rate
 * away, so within 0.6 times the symbol rate one of them can only be found if the
 * reference carrier itself is out of range. */
static uint32_t
lb_align_each ( const lb_ref_t *ref )
{
  return MIN(LB_ALIGN_EACH, ref->sr / 1000 * 6 / 10);
}

/* Tunes to a reference carrier in the normal way: the symbol rate is known, and
 * the demodulator searches for the frequency around the expected one. Returns 0,
 * or -1 with errno set. */
static int
lb_align_tune ( linuxdvb_frontend_t *lfe, const lb_ref_t *ref, uint32_t ifreq )
{
  struct dtv_property p[20];
  struct dtv_property clear = { .cmd = DTV_CLEAR };
  struct dtv_properties ps = { .num = 1, .props = &clear };
  struct dvb_frontend_event ev;
  int n = 0;

  if (linuxdvb_fe_set_property(lfe->lfe_fe_fd, lfe->lfe_neumo_detected, &ps))
    return -1;
  memset(p, 0, sizeof(p));
#define LACMD(c, d) do { p[n].cmd = (c); p[n++].u.data = (d); } while (0)
  /* These are the properties that linuxdvb_frontend_tune0() sets for a viewer,
   * but those that may be wrong in the settings of the mux are left to the
   * driver. */
  LACMD(DTV_DELIVERY_SYSTEM, ref->delsys);
  LACMD(DTV_FREQUENCY,       ifreq);
  LACMD(DTV_INVERSION,       INVERSION_AUTO);
  if (lfe->lfe_supports_bbframes)
    LACMD(DTV_OUTPUT_BBFRAMES, 0);
  LACMD(DTV_ALGORITHM,       ALGORITHM_COLD);
  LACMD(DTV_SEARCH_RANGE,    lb_align_each(ref) * 2 * 1000);
  LACMD(DTV_SYMBOL_RATE,     ref->sr);
  LACMD(DTV_INNER_FEC,       FEC_AUTO);
  LACMD(DTV_PILOT,           PILOT_AUTO);
  LACMD(DTV_ROLLOFF,         ref->delsys == SYS_DVBS ? ROLLOFF_35 : ROLLOFF_AUTO);
  LACMD(DTV_PLS_MODE,        ref->pls_mode);
  LACMD(DTV_PLS_CODE,        ref->pls_code);
  LACMD(DTV_STREAM_ID,       NO_STREAM_ID_FILTER);
  /* The RF path is set up, so the tuners of the other demodulators may join. */
  if (linuxdvb_frontend_rf_port(lfe))
    LACMD(DTV_SET_SEC_CONFIGURED, 1);
  LACMD(DTV_TUNE,            0);
#undef LACMD
  while (ioctl(lfe->lfe_fe_fd, FE_GET_EVENT, &ev) >= 0);
  ps.num = n;
  ps.props = p;
  return linuxdvb_fe_set_property(lfe->lfe_fe_fd, lfe->lfe_neumo_detected, &ps);
}

/* Tunes to a reference carrier once and stores in *dev how far off its true
 * frequency it was received (kHz). Returns 0, or -1 if it was not found (err
 * says why) or the alignment was cancelled. */
static int
lb_align_find ( linuxdvb_blindscan_t *lb, const lb_ref_t *ref, const lb_win_t *w,
                int *dev, char *err, size_t errlen )
{
  linuxdvb_frontend_t *lfe = lb->lb_lfe;
  struct dvb_frontend_event ev;
  struct pollfd pfd;
  int64_t until;
  uint32_t sr = 0, ifreq = 0;
  char found[64];
  int locked = 0;

  if (lb_align_tune(lfe, ref, lb_win_if(w, ref->freq))) {
    snprintf(err, errlen, "the tune failed (%s)", strerror(errno));
    return -1;
  }
  /* Wait for the event that reports the lock of this tune. The status that can
   * be read in the meantime may still be that of the previous tune. */
  until = mclk() + ms2mono(LB_ALIGN_WAIT_MS);
  while (!locked) {
    if (atomic_get(&lb->lb_cancel))
      return -1;
    if (mclk() > until) {
      snprintf(err, errlen, "no lock within %d s (searched up to %u kHz on either side)",
               LB_ALIGN_WAIT_MS / 1000, lb_align_each(ref));
      return -1;
    }
    pfd.fd = lfe->lfe_fe_fd;
    pfd.events = POLLIN | POLLPRI;
    pfd.revents = 0;
    if (poll(&pfd, 1, 200) <= 0)
      continue;
    if (pfd.revents & (POLLERR | POLLNVAL)) {
      snprintf(err, errlen, "the tuner is gone");
      return -1;
    }
    while (ioctl(lfe->lfe_fe_fd, FE_GET_EVENT, &ev) >= 0)
      locked = (ev.status & FE_HAS_LOCK) != 0;
  }
  if (linuxdvb_frontend_live_found(lfe, found, sizeof(found), &sr, &ifreq) || ifreq == 0) {
    snprintf(err, errlen, "the tuner does not report the frequency it locked to");
    return -1;
  }
  /* This is another carrier nearby. */
  if (deltaU32(sr, ref->sr) > ref->sr / 50) {
    snprintf(err, errlen, "found a carrier with %u kBd instead of %u kBd",
             sr / 1000, ref->sr / 1000);
    return -1;
  }
  *dev = (int)((int64_t)lb_win_tp(w, ifreq) - ref->freq);
  tvhdebug(LS_LINUXDVB, "%s - LNB alignment: %s found %+d kHz off %u kHz (%s, %u Bd)",
           lb->lb_name, ref->name, *dev, ref->freq, found, sr);
  return 0;
}

static int
lb_int_cmp ( const void *a, const void *b )
{
  return *(const int *)a - *(const int *)b;
}

/* Measures the reference carrier of a band. Returns 0 whether it was found or
 * not (see its state), or -1 if the RF path could not be set up or the alignment
 * was cancelled. */
static int
lb_align_measure ( linuxdvb_blindscan_t *lb, int band )
{
  lb_ref_t *ref = &lb->lb_refs[band];
  lb_win_t win;
  char err[96] = "";
  int dev[LB_ALIGN_TUNES], corr, i, n = 0;

  tvh_mutex_lock(&lb->lb_lock);
  ref->state = LB_REF_RUNNING;
  tvh_mutex_unlock(&lb->lb_lock);
  lb_align_notify(lb);
  /* the current correction, on which the RF path below is based */
  if (lb_satconf_lock(lb))
    return -1;
  linuxdvb_lnb_lo(lb->lb_lse->lse_lnb, band, &corr);
  tvh_mutex_unlock(&global_lock);
  if (lb_window(lb, ref->vertical, ref->freq, ref->freq - 1000, ref->freq + 1000, &win))
    return -1;
  for (i = 0; i < LB_ALIGN_TUNES; i++) {
    if (lb_align_find(lb, ref, &win, &dev[n], err, sizeof(err)) == 0) {
      n++;
      continue;
    }
    if (atomic_get(&lb->lb_cancel))
      return -1;
    /* If the first attempt fails, the carrier is not received at all. */
    if (n == 0)
      break;
  }
  qsort(dev, n, sizeof(dev[0]), lb_int_cmp);
  tvh_mutex_lock(&lb->lb_lock);
  if (n) {
    ref->state = LB_REF_FOUND;
    ref->dev = dev[(n - 1) / 2];
    ref->corr_old = corr;
    /* If the carrier is received above its true frequency, the oscillator runs
     * lower than assumed by the same amount. */
    ref->corr_new = corr - ref->dev;
  } else {
    ref->state = LB_REF_FAILED;
    strlcpy(ref->error, err, sizeof(ref->error));
  }
  tvh_mutex_unlock(&lb->lb_lock);
  if (n == 0)
    tvhwarn(LS_LINUXDVB, "%s - LNB alignment: %s band: %s at %u kHz: %s", lb->lb_name,
            band ? "high" : "low", ref->name, ref->freq, err);
  lb_align_notify(lb);
  return 0;
}

static inline int
lb_vertical ( const dvb_mux_t *lm )
{
  return dvb_polarisation_same_side(lm->lm_tuning.u.dmc_fe_qpsk.polarisation,
                                    DVB_POLARISATION_VERTICAL);
}

/* Returns the DVB-S mux if it can be a reference carrier, otherwise NULL. A
 * sub-mux cannot be one because it has no carrier of its own. */
static dvb_mux_t *
lb_transponder ( mpegts_mux_t *mm )
{
  dvb_mux_t *lm = (dvb_mux_t *)mm;

  return idnode_is_instance(&mm->mm_id, &dvb_mux_class) && !mpegts_mux_is_submux(mm) &&
         lm->lm_tuning.dmc_fe_type == DVB_TYPE_S ? lm : NULL;
}

/* Stores the carriers that were found as the reference carriers of their bands,
 * in place of the previous ones. A band whose carrier was not found or that was
 * left out keeps the one it has. This is called with global_lock held; reading
 * lb_refs needs no lock here because only this thread writes them. */
static void
lb_align_keep ( linuxdvb_blindscan_t *lb, mpegts_network_t *mn )
{
  const lb_ref_t *refs = lb->lb_refs;
  mpegts_mux_t *mm;
  dvb_mux_t *lm;
  char uuid[UUID_HEX_SIZE];
  uint32_t freq;
  int band;

  LIST_FOREACH(mm, &mn->mn_muxes, mm_network_link) {
    if ((lm = lb_transponder(mm)) == NULL)
      continue;
    idnode_uuid_as_str(&mm->mm_id, uuid);
    freq = lm->lm_lnb_ref;
    if (freq && linuxdvb_satconf_blindscan_if(lb->lb_lse, freq, lb_vertical(lm), &band) &&
        refs[band].state == LB_REF_FOUND)
      freq = 0;
    for (band = 0; band < 2; band++)
      if (refs[band].state == LB_REF_FOUND && !strcmp(uuid, refs[band].mux))
        freq = refs[band].freq;
    if (lm->lm_lnb_ref == freq)
      continue;
    lm->lm_lnb_ref = freq;
    idnode_changed(&mm->mm_id);
  }
}

/* The alignment: moves the dish into position, measures the reference carrier of
 * each band and then sets the new corrections. They are set together at the end,
 * so an alignment that is cancelled changes nothing. */
static void *
lb_align_thread ( void *aux )
{
  linuxdvb_blindscan_t *lb = aux;
  lb_ref_t *ref;
  int band, corr, found = 0, elements = 0, ok = 0;

  if (lb_rotor(lb))
    goto end;
  for (band = 0; band < 2; band++) {
    if (lb->lb_refs[band].mux[0] == '\0')
      continue;
    if (lb_align_measure(lb, band))
      goto end;
    if (lb->lb_refs[band].state == LB_REF_FOUND)
      found++;
  }
  if (found == 0) {
    lb_fail(lb, "no reference carrier was found");
    goto end;
  }
  if (lb_satconf_lock(lb))
    goto end;
  /* The measurements are relative to the correction that was set at the time. */
  for (band = 0; band < 2; band++) {
    linuxdvb_lnb_lo(lb->lb_lse->lse_lnb, band, &corr);
    if (lb->lb_refs[band].state == LB_REF_FOUND && lb->lb_refs[band].corr_old != corr) {
      tvh_mutex_unlock(&global_lock);
      lb_fail(lb, "the correction of the LNB was changed in the meantime");
      goto end;
    }
  }
  for (band = 0; band < 2; band++) {
    ref = &lb->lb_refs[band];
    if (ref->state != LB_REF_FOUND)
      continue;
    elements = linuxdvb_satconf_set_lnb_corr(lb->lb_lse, band, ref->corr_new);
    tvhinfo(LS_LINUXDVB, "%s - LNB alignment: '%s' receives %s %+d kHz off %u kHz: correction of the "
            "%s band oscillator %d -> %d kHz, set at %d satconf element(s)",
            lb->lb_name, lb->lb_lse_name, ref->name, ref->dev, ref->freq,
            band ? "high" : "low", ref->corr_old, ref->corr_new, elements);
  }
  lb_align_keep(lb, mpegts_network_find(lb->lb_network));
  tvh_mutex_unlock(&global_lock);
  ok = 1;

end:
  tvh_mutex_lock(&lb->lb_lock);
  lb->lb_align_time = gclk();
  lb->lb_align_elements = elements;
  lb->lb_state = ok ? LB_DONE : atomic_get(&lb->lb_cancel) ? LB_CANCELLED : LB_FAILED;
  tvh_mutex_unlock(&lb->lb_lock);
  tasklet_arm_alloc(lb_end_cb, (void *)(intptr_t)lb->lb_id);
  return NULL;
}

/* ------------------------------------------------------------------------
 * Start, end (global_lock)
 * ----------------------------------------------------------------------*/

static linuxdvb_blindscan_t *
lb_find_id ( uint32_t id )
{
  linuxdvb_blindscan_t *lb;

  LIST_FOREACH(lb, &linuxdvb_blindscans, lb_link)
    if (lb->lb_id == id)
      return lb;
  return NULL;
}

static linuxdvb_blindscan_t *
lb_find ( const char *uuid )
{
  linuxdvb_blindscan_t *lb;

  LIST_FOREACH(lb, &linuxdvb_blindscans, lb_link)
    if (!strcmp(lb->lb_network, uuid))
      return lb;
  return NULL;
}

/* the frontend back to tuning, the thread joined */
static void
lb_release ( linuxdvb_blindscan_t *lb )
{
  linuxdvb_frontend_t *lfe = lb->lb_lfe;

  if (!lb->lb_joined) {
    pthread_join(lb->lb_thread, NULL);
    lb->lb_joined = 1;
  }
  /* the second tuner of a live view first: it is on the input as a slave (or
   * has, through Unicable, an RF path of its own as the first one) */
  if (lb->lb_lk_lfe) {
    lb->lb_lk_lfe->lfe_blindscan = NULL;
    if (lb->lb_lk_lse)
      linuxdvb_frontend_blindscan_close(lb->lb_lk_lfe, 0);
    else
      linuxdvb_frontend_live_close(lb->lb_lk_lfe);
    lb->lb_lk_lfe = NULL;
    lb->lb_lk_lse = NULL;
  }
  if (lfe) {
    lfe->lfe_blindscan = NULL;
    lfe->lfe_blindscan_rf = 0;
    /* (the dish of a live view may have been moved meanwhile) */
    if (lb->lb_live && lfe->lfe_satconf)
      linuxdvb_satconf_rotor_unknown(lfe->lfe_satconf);
    linuxdvb_frontend_blindscan_close(lfe, !lb->lb_unicable);
    lb->lb_lfe = NULL;
  }
}

static void
lb_destroy ( linuxdvb_blindscan_t *lb )
{
  atomic_set(&lb->lb_cancel, 1);
  lb_release(lb);
  LIST_REMOVE(lb, lb_link);
  htsmsg_destroy(lb->lb_result);
  tvh_mutex_destroy(&lb->lb_lock);
  free(lb);
}

/* the spectrum of a result kept for the network: hts_settings_save()
 * writes JSON, binary fields go as base64 text (to_text), and back */
static void
lb_result_convert ( htsmsg_t *res, int to_text )
{
  static const char *names[] = { "freq", "level" };
  htsmsg_t *pols, *p;
  htsmsg_field_t *f;
  const void *bin;
  const char *s;
  size_t len, i;
  char *txt;
  uint8_t *buf;
  int n;

  if ((pols = htsmsg_get_map(res, "pols")) == NULL)
    return;
  HTSMSG_FOREACH(f, pols) {
    if ((p = htsmsg_field_get_map(f)) == NULL)
      continue;
    for (i = 0; i < ARRAY_SIZE(names); i++) {
      if (to_text && !htsmsg_get_bin(p, names[i], &bin, &len)) {
        if ((txt = malloc(BASE64_SIZE(len))) == NULL)
          continue;
        base64_encode(txt, BASE64_SIZE(len), bin, len);
        htsmsg_delete_field(p, names[i]);
        htsmsg_add_str(p, names[i], txt);
        free(txt);
      } else if (!to_text && (s = htsmsg_get_str(p, names[i])) != NULL) {
        len = strlen(s) / 4 * 3 + 3;
        if ((buf = malloc(len)) == NULL)
          continue;
        n = base64_decode(buf, s, len);
        htsmsg_delete_field(p, names[i]);
        if (n > 0)
          htsmsg_add_bin(p, names[i], buf, n);
        free(buf);
      }
    }
  }
}

/* the result of a network's last blindscan: apart from the network's
 * directory, whose files tvheadend reads at each start (dvb_network_init);
 * one kept there before is read until the next blindscan replaces it */
#define LB_RESULT     "input/dvb/blindscan/%s"
#define LB_RESULT_OLD "input/dvb/networks/%s/blindscan"

static htsmsg_t *
lb_result_load ( const char *uuid )
{
  htsmsg_t *r;

  if ((r = hts_settings_load(LB_RESULT, uuid)) == NULL &&
      (r = hts_settings_load(LB_RESULT_OLD, uuid)) == NULL)
    return NULL;
  lb_result_convert(r, 0);
  return r;
}

/* the result of a blindscan that ended goes with its network (global_lock,
 * the thread joined) */
static void
lb_save ( linuxdvb_blindscan_t *lb )
{
  tvh_mutex_lock(&lb->lb_lock);
  /* (not for a network that is gone) */
  if (lb->lb_result && mpegts_network_find(lb->lb_network)) {
    htsmsg_t *save, *old, *pols, *oldpols, *p;
    htsmsg_field_t *f;
    /* a polarisation this run did not take stays as it was */
    if ((old = lb_result_load(lb->lb_network)) != NULL) {
      if ((oldpols = htsmsg_get_map(old, "pols")) != NULL &&
          (pols = htsmsg_get_map(lb->lb_result, "pols")) != NULL)
        HTSMSG_FOREACH(f, oldpols)
          if ((p = htsmsg_field_get_map(f)) != NULL && !htsmsg_get_map(pols, htsmsg_field_name(f)))
            htsmsg_add_msg(pols, htsmsg_field_name(f), htsmsg_copy(p));
      htsmsg_destroy(old);
    }
    save = htsmsg_copy(lb->lb_result);
    lb_result_convert(save, 1);
    hts_settings_save(save, LB_RESULT, lb->lb_network);
    hts_settings_remove(LB_RESULT_OLD, lb->lb_network);
    htsmsg_destroy(save);
  }
  tvh_mutex_unlock(&lb->lb_lock);
}

static void
lb_end_cb ( void *opaque, int disarmed )
{
  linuxdvb_blindscan_t *lb;

  /* (at the end of tvheadend linuxdvb_blindscan_done() saved it) */
  if (disarmed)
    return;
  tvh_mutex_lock(&global_lock);
  if ((lb = lb_find_id((intptr_t)opaque)) != NULL) {
    lb_release(lb);
    if (lb->lb_live) {
      lb_live_notify_end(lb);
    } else if (lb->lb_align) {
      tvhinfo(LS_LINUXDVB, "%s - LNB alignment %s", lb->lb_name, lb_state_str[lb->lb_state]);
      lb_align_notify(lb);
    } else {
      lb_save(lb);
      tvhinfo(LS_LINUXDVB, "%s - blindscan %s", lb->lb_name, lb_state_str[lb->lb_state]);
      lb_notify(lb);
      if (lb->lb_state == LB_DONE && lb->lb_lock_snr >= 0)
        tvhinfo(LS_LINUXDVB, "%s - blindscan: %d new carrier(s) to lock", lb->lb_name, lb_lock_new(lb));
    }
  }
  tvh_mutex_unlock(&global_lock);
}

/* lfe and lfe2 share the RF input, or the demod */
static int
lb_rf_shared ( linuxdvb_frontend_t *lfe, linuxdvb_frontend_t *lfe2 )
{
  return linuxdvb_frontend_shares_input(lfe, lfe2) ||
         linuxdvb_frontend_same_demod(lfe, lfe2);
}

/* how much the use of a tuner weighs for a blindscan: 0 = free, INT_MAX =
 * not to be taken (a blindscan, a tune being set up), -1 = its device is
 * kept by a tuner that tunes through it (a slave on its RF input) */
static int
lb_weight ( linuxdvb_frontend_t *lfe )
{
  int w;

  if (lfe->lfe_blindscan != NULL || lfe->lfe_in_setup)
    return INT_MAX;
  if (LIST_FIRST(&lfe->mi_mux_active) == NULL)
    return lfe->lfe_refcount > 0 ? -1 : 0;
  w = mpegts_input_get_weight((mpegts_input_t *)lfe, NULL, 0, 0);
  return MAX(w, 1);
}

/* Stops the muxes of a tuner for a blindscan or an LNB alignment (overridden).
 * Their subscriptions move to another tuner or end; an EPG grab is queued again. */
static void
lb_evict ( linuxdvb_frontend_t *lfe, int align )
{
  mpegts_mux_instance_t *mmi;
  char name[256];

  while ((mmi = LIST_FIRST(&lfe->mi_mux_active)) != NULL) {
    lfe->mi_display_name((mpegts_input_t *)lfe, name, sizeof(name));
    tvhinfo(LS_LINUXDVB, "%s - %s stops for %s", name, mmi->mmi_mux->mm_nicename,
            align ? "an LNB alignment" : "a blindscan");
    mmi->mmi_mux->mm_stop(mmi->mmi_mux, 1, SM_CODE_SUBSCRIPTION_OVERRIDDEN);
    if (LIST_FIRST(&lfe->mi_mux_active) == mmi)
      break;
  }
}

/* lfe2 is in the way of a blindscan by lfe through lse: for a DiSEqC/LNB
 * path a tuner on its RF input or its demod; through Unicable each tuner
 * has its own user band, but the demod is one - a frontend of another RF
 * input of it may stream */
static int
lb_in_the_way
  ( linuxdvb_frontend_t *lfe, linuxdvb_satconf_ele_t *lse, linuxdvb_frontend_t *lfe2 )
{
  if (lfe2 == lfe)
    return 0;
  return lse->lse_en50494 ? linuxdvb_frontend_same_demod(lfe, lfe2)
                          : lb_rf_shared(lfe, lfe2);
}

/* Whether the tuner can measure the spectrum for a blindscan. The tuners of one
 * card may differ in this: of the eight demodulators of an stid135, only the
 * first four reach its FFT. The others would have to measure point by point,
 * which takes many minutes for a single band, so a blindscan does not use them.
 * On a card without any FFT, every tuner measures that way. */
static int
lb_has_spectrum ( const linuxdvb_frontend_t *lfe )
{
  tvh_hardware_t *th;
  linuxdvb_adapter_t *la;
  linuxdvb_frontend_t *lfe2;

  if (lfe->lfe_spectrum_fft)
    return 1;
  LINUXDVB_FOREACH_FRONTEND(th, la, lfe2)
    if (lfe2->lfe_neumo_supported && lfe2->lfe_spectrum_fft &&
        lfe2->lfe_card_id == lfe->lfe_card_id)
      return 0;
  return 1;
}

/* a Neumo DVB-S frontend with the network in its satconf that a blindscan
 * may have: for a DiSEqC/LNB path its RF input alone. A tuner (and what is
 * in its way) used only for what weighs less than a user scan - an EPG
 * grab, a background scan, a mux kept warm - counts as free and is emptied
 * for it; a really free one is taken first. Without this the blindscan of
 * a tour found the tuners busy with the EPG grab of the very network.
 *
 * Any way (MM_PATH_NONE) at a position a fixed dish and the rotor both
 * reach: the rotor first - its dish is the bigger one, a blindscan sees
 * more through it - and the fixed dish only when no tuner can take the
 * rotor's way (where a tune prefers the fixed dish: linuxdvb_satconf).
 *
 * live: for the live view, which takes an element behind Unicable only when no
 * tuner has another one: the user band limits the width of its window
 *
 * lnb: for the alignment of the LNB that this element uses, otherwise NULL. Only
 * elements that use the same LNB are considered then, and any tuner will do
 * because no spectrum is needed. */
static linuxdvb_frontend_t *
lb_frontend
  ( mpegts_network_t *mn, int path, int live, linuxdvb_satconf_ele_t *lnb,
    linuxdvb_satconf_ele_t **lsep, const char **err )
{
  tvh_hardware_t *th, *th2;
  linuxdvb_adapter_t *la, *la2;
  linuxdvb_frontend_t *lfe, *lfe2, *best = NULL;
  linuxdvb_satconf_ele_t *lse, *lse2, *best_lse = NULL;
  int found = 0, no_spectrum = 0, better, w, w2, best_w = 0;

  LINUXDVB_FOREACH_FRONTEND(th, la, lfe) {
    if (lfe->lfe_type != DVB_TYPE_S || !lfe->lfe_neumo_supported || !lfe->mi_enabled ||
        lfe->lfe_satconf == NULL)
      continue;
    /* (an element of the way asked for: a fixed dish or the rotor; any
     * way: one with a rotor, else the first) */
    lse2 = NULL;
    TAILQ_FOREACH(lse, &lfe->lfe_satconf->ls_elements, lse_link)
      if (lse->lse_enabled && idnode_set_exists(lse->lse_networks, &mn->mn_id)) {
        if (path != MM_PATH_NONE && path != linuxdvb_path_of_ele(lse))
          continue;
        if (lnb && !linuxdvb_satconf_same_lnb(lnb, lse))
          continue;
        if ((path != MM_PATH_NONE || lse->lse_rotor) && !(live && lse->lse_en50494))
          break;
        if (lse2 == NULL || (live && lse2->lse_en50494 && !lse->lse_en50494))
          lse2 = lse;
      }
    if (lse == NULL)
      lse = lse2;
    if (lse == NULL)
      continue;
    if (lnb == NULL && !lb_has_spectrum(lfe)) {
      tvhdebug(LS_LINUXDVB, "blindscan: %s cannot take a spectrum, other tuners of its card can",
               lfe->lfe_fe_path);
      no_spectrum = 1;
      continue;
    }
    found = 1;
    w = lb_weight(lfe);
    /* kept by a tuner on its RF input: that one is weighed below; through
     * Unicable the others on the input stay, so the tuner stays theirs */
    if (w < 0)
      w = lse->lse_en50494 ? INT_MAX : 1;
    /* one in the way whose device a tuner keeps that tunes through it: on
     * the RF input of a DiSEqC path the tuners that keep it are on that
     * input, they are weighed here and give it up. Otherwise it is a
     * frontend of another RF input of the demod - the master of that
     * input, kept by slaves that stream there on other demods: they are
     * not in the way and stay, it does not become free (through Unicable
     * always, on a DiSEqC path the sibling of the blindscan's frontend) */
    LINUXDVB_FOREACH_FRONTEND(th2, la2, lfe2)
      if (lb_in_the_way(lfe, lse, lfe2)) {
        w2 = lb_weight(lfe2);
        if (w2 < 0)
          w2 = !lse->lse_en50494 && linuxdvb_frontend_shares_input(lfe, lfe2) ? 1 : INT_MAX;
        w = MAX(w, w2);
      }
    tvhdebug(LS_LINUXDVB, "blindscan: %s at '%s': its use weighs %d", lfe->lfe_fe_path,
             lse->lse_name ?: "", w);
    if (w >= BS_WEIGHT)
      continue;
    /* (any way: the rotor's before a fixed dish's; the live view: without
     * Unicable before Unicable; then the lighter) */
    if (best == NULL)
      better = 1;
    else if (path == MM_PATH_NONE && (lse->lse_rotor != NULL) != (best_lse->lse_rotor != NULL))
      better = lse->lse_rotor != NULL;
    else if (live && (lse->lse_en50494 != NULL) != (best_lse->lse_en50494 != NULL))
      better = lse->lse_en50494 == NULL;
    else
      better = w < best_w;
    if (better) {
      best = lfe;
      best_lse = lse;
      best_w = w;
    }
  }
  if (best == NULL) {
    *err = found && no_spectrum
                 ? "all tuners for this network that can take a spectrum are busy (or their RF input is)"
                 : found ? "all tuners for this network are busy (or their RF input is)"
                 : no_spectrum
                 ? "the tuners for this network cannot take a spectrum, only other tuners of their card can"
                 : path != MM_PATH_NONE ? "no Neumo DVB-S tuner has this network through that way"
                 : "no Neumo DVB-S tuner has this network";
    return NULL;
  }
  if (best_w > 0) {
    lb_evict(best, lnb != NULL);
    LINUXDVB_FOREACH_FRONTEND(th2, la2, lfe2)
      if (lb_in_the_way(best, best_lse, lfe2))
        lb_evict(lfe2, lnb != NULL);
  }
  /* what was in the way has gone (an emptied tuner may still be kept) */
  w = lb_weight(best) != 0;
  LINUXDVB_FOREACH_FRONTEND(th2, la2, lfe2)
    if (lb_in_the_way(best, best_lse, lfe2) && lb_weight(lfe2) != 0)
      w = 1;
  if (w) {
    *err = best_w > 0 ? "the tuner (or its RF input) did not become free"
                      : "all tuners for this network are busy (or their RF input is)";
    return NULL;
  }
  *lsep = best_lse;
  return best;
}

/* a blindscan or live view of the network with the tuner, through the
 * element (not in the list yet) */
static linuxdvb_blindscan_t *
lb_create ( mpegts_network_t *mn, linuxdvb_frontend_t *lfe, linuxdvb_satconf_ele_t *lse )
{
  linuxdvb_blindscan_t *lb = calloc(1, sizeof(*lb));

  lb->lb_id = ++linuxdvb_blindscan_id;
  idnode_uuid_as_str(&mn->mn_id, lb->lb_network);
  lfe->mi_display_name((mpegts_input_t *)lfe, lb->lb_name, sizeof(lb->lb_name));
  lb->lb_lfe = lfe;
  lb->lb_spectrum_wait = MINMAX((int)lfe->lfe_spectrum_wait, 5, 3600);
  lb->lb_lse = lse;
  idnode_uuid_as_str(&lse->lse_id, lb->lb_lse_uuid);
  strlcpy(lb->lb_lse_name, lse->lse_name ?: "", sizeof(lb->lb_lse_name));
  lb->lb_unicable = lse->lse_en50494 != NULL;
  lb->lb_path = linuxdvb_path_of_ele(lse);
  tvh_mutex_init(&lb->lb_lock, NULL);
  lb->lb_state = LB_RUNNING;
  return lb;
}

/* what is running on the network, as the reason why nothing else can start */
static const char *
lb_runs ( const linuxdvb_blindscan_t *lb )
{
  return lb->lb_align ? "an LNB alignment is running on this network" :
         lb->lb_live ? "the live view of this network is running" :
                       "a blindscan is running on this network";
}

int
linuxdvb_blindscan_start
  ( mpegts_network_t *mn, const char *pols, uint32_t start, uint32_t end, int lock_snr,
    int path, const char **err )
{
  linuxdvb_blindscan_t *lb;
  linuxdvb_frontend_t *lfe;
  linuxdvb_satconf_ele_t *lse = NULL;
  char uuid[UUID_HEX_SIZE];
  int i;

  lock_assert(&global_lock);
  *err = NULL;
  idnode_uuid_as_str(&mn->mn_id, uuid);
  if ((lb = lb_find(uuid)) != NULL) {
    if (lb->lb_lfe != NULL) {
      *err = lb_runs(lb);
      return EBUSY;
    }
    lb_destroy(lb);
  }
  /* the range: a part of the satellite bands (1 to 30 GHz, as a tune),
   * 3 GHz at most - its slices are done one after another */
  if (start == 0)
    start = 10700000;
  if (end == 0)
    end = start < 12750000 ? 12750000 : 0;
  if (start < 1000000 || end > 30000000 || end <= start || end - start > 3000000) {
    *err = "the range (kHz) must be within 1 to 30 GHz, start below end, 3 GHz at most";
    return EINVAL;
  }
  if ((lfe = lb_frontend(mn, path, 0, NULL, &lse, err)) == NULL)
    return EBUSY;
  if (linuxdvb_frontend_blindscan_open(lfe)) {
    *err = "the tuner's device does not open";
    return EIO;
  }
  lb = lb_create(mn, lfe, lse);
  for (i = 0; pols && *pols && i < 2; pols++)
    if ((*pols == 'H' || *pols == 'V') && !strchr(lb->lb_pols, *pols))
      lb->lb_pols[i++] = *pols;
  if (i == 0)
    strcpy(lb->lb_pols, "HV");
  lb->lb_lock_snr = lock_snr;
  lb->lb_start = start;
  lb->lb_end = end;
  LIST_INSERT_HEAD(&linuxdvb_blindscans, lb, lb_link);
  /* reserved: no tuning, the device stays open; a DiSEqC path keeps the RF
   * input, idle tuners holding it give it up */
  lfe->lfe_blindscan = lb;
  lfe->lfe_blindscan_rf = !lb->lb_unicable;
  if (!lb->lb_unicable)
    linuxdvb_frontend_rf_input_release(lfe, 1);
  tvhinfo(LS_LINUXDVB, "%s - blindscan of %s (%s) from %u to %u kHz%s",
          lb->lb_name, mn->mn_network_name ?: uuid, lb->lb_pols, lb->lb_start, lb->lb_end,
          lb->lb_unicable ? " through Unicable" : "");
  if (tvh_thread_create(&lb->lb_thread, NULL, lb_thread, lb, "blindscan")) {
    /* nothing to join: the frontend and its RF input go back */
    lb->lb_joined = 1;
    lb_destroy(lb);
    *err = "the blindscan thread could not be started";
    return EAGAIN;
  }
  lb_notify(lb);
  return 0;
}

/* a second tuner for the live view: a free Neumo frontend on the cable of
 * its tuner - on its RF input, or linked to it as master and slave where
 * the tuners have no RF input to choose (linuxdvb_frontend_shares_input) -
 * of another demod, all frontends of that demod free. Through Unicable the
 * cable does not matter, because each tuner has its own user band: one that
 * has the network through Unicable the same way, with this element (*lsep) */
static linuxdvb_frontend_t *
lb_lock_frontend
  ( linuxdvb_blindscan_t *lb, mpegts_network_t *mn, linuxdvb_satconf_ele_t **lsep, const char **err )
{
  tvh_hardware_t *th, *th2;
  linuxdvb_adapter_t *la, *la2;
  linuxdvb_frontend_t *lfe, *lfe2;
  linuxdvb_satconf_ele_t *lse;
  int free;

  *lsep = NULL;
  LINUXDVB_FOREACH_FRONTEND(th, la, lfe) {
    if (lfe->lfe_type != DVB_TYPE_S || !lfe->lfe_neumo_supported || !lfe->mi_enabled ||
        linuxdvb_frontend_same_demod(lfe, lb->lb_lfe))
      continue;
    lse = NULL;
    if (lb->lb_unicable) {
      if (lfe->lfe_satconf)
        TAILQ_FOREACH(lse, &lfe->lfe_satconf->ls_elements, lse_link)
          if (lse->lse_enabled && lse->lse_en50494 && lse->lse_lnb &&
              idnode_set_exists(lse->lse_networks, &mn->mn_id) &&
              linuxdvb_path_of_ele(lse) == lb->lb_path)
            break;
      if (lse == NULL)
        continue;
    } else if (!linuxdvb_frontend_shares_input(lb->lb_lfe, lfe)) {
      continue;
    }
    free = 1;
    LINUXDVB_FOREACH_FRONTEND(th2, la2, lfe2)
      if (linuxdvb_frontend_same_demod(lfe2, lfe) && lb_weight(lfe2) != 0)
        free = 0;
    if (free) {
      *lsep = lse;
      return lfe;
    }
  }
  *err = lb->lb_unicable
           ? "no second tuner that has this network through Unicable is free"
           : "no second tuner on the RF input is free (without RF inputs: a slave tuner of this one)";
  return NULL;
}

/* what the page is told about the live view that runs */
static void
lb_live_run ( const linuxdvb_blindscan_t *lb, linuxdvb_live_run_t *run )
{
  run->id = lb->lb_id;
  run->path = lb->lb_path;
  run->span_max = lb->lb_unicable ? BS_UNI_WIDTH : LB_LIVE_SPAN_MAX;
}

int
linuxdvb_blindscan_live
  ( mpegts_network_t *mn, uint32_t freq, uint32_t span, const char *pol, int path,
    linuxdvb_live_run_t *run, const char **err )
{
  linuxdvb_blindscan_t *lb;
  linuxdvb_frontend_t *lfe;
  linuxdvb_satconf_ele_t *lse = NULL;
  char uuid[UUID_HEX_SIZE];
  int running = 0;

  lock_assert(&global_lock);
  *err = NULL;
  memset(run, 0, sizeof(*run));
  if (!idnode_is_instance(&mn->mn_id, &dvb_network_dvbs_class)) {
    *err = "not a DVB-S network";
    return EINVAL;
  }
  if (pol == NULL || (pol[0] != 'H' && pol[0] != 'V') || pol[1] ||
      freq < 1000000 || freq > 30000000 || span < LB_LIVE_SPAN_MIN || span > LB_LIVE_SPAN_MAX) {
    *err = "frequency (kHz), polarisation (H or V) and a width of 2 to 200 MHz needed";
    return EINVAL;
  }
  idnode_uuid_as_str(&mn->mn_id, uuid);
  if ((lb = lb_find(uuid)) != NULL) {
    if (lb->lb_lfe != NULL && !lb->lb_live) {
      *err = lb_runs(lb);
      return EBUSY;
    }
    /* running: the window, and it goes on */
    tvh_mutex_lock(&lb->lb_lock);
    if (lb->lb_lfe != NULL && lb->lb_state == LB_RUNNING && atomic_get(&lb->lb_cancel)) {
      /* (stopped, the sweep it is in is not over: not this one again, and
       * no waiting for it here, a wide sweep takes seconds) */
      tvh_mutex_unlock(&lb->lb_lock);
      *err = "the live view before has not ended yet";
      return EINPROGRESS;
    }
    if (lb->lb_lfe != NULL && lb->lb_state == LB_RUNNING) {
      if (lb->lb_live_freq != freq || lb->lb_live_span != span || lb->lb_live_pol != pol[0]) {
        lb->lb_live_freq = freq;
        lb->lb_live_span = span;
        lb->lb_live_pol = pol[0];
        lb->lb_live_gen++;
      }
      lb->lb_live_seen = mclk();
      running = 1;
    }
    tvh_mutex_unlock(&lb->lb_lock);
    if (running) {
      lb_live_run(lb, run);
      return 0;
    }
    /* (ended, its end has not come yet: it is the one waited for here) */
    lb_destroy(lb);
  }
  if ((lfe = lb_frontend(mn, path, 1, NULL, &lse, err)) == NULL)
    return EBUSY;
  if (linuxdvb_frontend_blindscan_open(lfe)) {
    *err = "the tuner's device does not open";
    return EIO;
  }
  lb = lb_create(mn, lfe, lse);
  lb->lb_live = 1;
  lb->lb_lock_snr = -1;
  lb->lb_pols[0] = pol[0];
  lb->lb_start = freq - span / 2;
  lb->lb_end = freq + span / 2;
  lb->lb_live_freq = freq;
  lb->lb_live_span = span;
  lb->lb_live_pol = pol[0];
  lb->lb_live_gen = 1;
  lb->lb_live_seen = mclk();
  LIST_INSERT_HEAD(&linuxdvb_blindscans, lb, lb_link);
  /* reserved as for a blindscan (the RF input alone, but not through
   * Unicable); the dish stays */
  lfe->lfe_blindscan = lb;
  lfe->lfe_blindscan_rf = !lb->lb_unicable;
  if (!lb->lb_unicable)
    linuxdvb_frontend_rf_input_release(lfe, 1);
  linuxdvb_satconf_blindscan_stay(lse, lfe);
  tvhinfo(LS_LINUXDVB, "%s - live view of %s at %u kHz %c, %u kHz wide%s; the dish stays where it stands",
          lb->lb_name, mn->mn_network_name ?: uuid, freq, pol[0], span,
          lb->lb_unicable ? ", through Unicable" : "");
  if (tvh_thread_create(&lb->lb_thread, NULL, lb_live_thread, lb, "bs-live")) {
    lb->lb_joined = 1;
    lb_destroy(lb);
    *err = "the thread of the live view could not be started";
    return EAGAIN;
  }
  lb_live_run(lb, run);
  return 0;
}

int
linuxdvb_blindscan_live_lock
  ( mpegts_network_t *mn, uint32_t freq, uint32_t sr, const char **err )
{
  linuxdvb_blindscan_t *lb;
  linuxdvb_frontend_t *lfe;
  linuxdvb_satconf_ele_t *lse;
  char uuid[UUID_HEX_SIZE];
  int running, wait;

  lock_assert(&global_lock);
  *err = NULL;
  lb = lb_find(idnode_uuid_as_str(&mn->mn_id, uuid));
  running = lb && lb->lb_live && lb->lb_lfe;
  if (running) {
    tvh_mutex_lock(&lb->lb_lock);
    running = lb->lb_state == LB_RUNNING;
    tvh_mutex_unlock(&lb->lb_lock);
  }
  if (!running) {
    *err = "no live view of this network runs";
    return ENOENT;
  }
  if (freq && (freq < 1000000 || freq > 30000000 || sr < 100000 || sr > 100000000)) {
    *err = "frequency (kHz) and symbol rate (symbols/s) needed";
    return EINVAL;
  }
  if (freq && lb->lb_lk_lfe == NULL) {
    if ((lfe = lb_lock_frontend(lb, mn, &lse, err)) == NULL)
      return EBUSY;
    if (linuxdvb_frontend_blindscan_open(lfe)) {
      *err = "the device of the second tuner does not open";
      return EIO;
    }
    lfe->lfe_blindscan = lb;
    if (lse) {
      idnode_uuid_as_str(&lse->lse_id, lb->lb_lk_lse_uuid);
      linuxdvb_satconf_blindscan_stay(lse, lfe);
    }
    lfe->mi_display_name((mpegts_input_t *)lfe, lb->lb_lk_name, sizeof(lb->lb_lk_name));
    tvhinfo(LS_LINUXDVB, "%s - live view: %s locks to the carriers", lb->lb_name, lb->lb_lk_name);
    tvh_mutex_lock(&lb->lb_lock);
    lb->lb_lk_lfe = lfe;
    lb->lb_lk_lse = lse;
    tvh_mutex_unlock(&lb->lb_lock);
  }
  wait = lb->lb_lk_lfe ? linuxdvb_frontend_blind_wait(lb->lb_lk_lfe) : LINUXDVB_BLIND_WAIT;
  tvh_mutex_lock(&lb->lb_lock);
  lb->lb_lk_wait = wait;
  lb->lb_lk_freq = freq;
  lb->lb_lk_sr = freq ? sr : 0;
  lb->lb_lk_gen++;
  lb->lb_live_seen = mclk();
  tvh_mutex_unlock(&lb->lb_lock);
  return 0;
}

void
linuxdvb_blindscan_stop ( mpegts_network_t *mn, uint32_t run )
{
  linuxdvb_blindscan_t *lb;
  char uuid[UUID_HEX_SIZE];

  lock_assert(&global_lock);
  if ((lb = lb_find(idnode_uuid_as_str(&mn->mn_id, uuid))) != NULL &&
      (run == 0 || run == lb->lb_id))
    atomic_set(&lb->lb_cancel, 1);
}

void
linuxdvb_blindscan_network_gone ( mpegts_network_t *mn )
{
  linuxdvb_blindscan_t *lb;
  char uuid[UUID_HEX_SIZE];

  lock_assert(&global_lock);
  /* (the thread gives global_lock up when cancelled: joined here) */
  if ((lb = lb_find(idnode_uuid_as_str(&mn->mn_id, uuid))) != NULL) {
    if (lb->lb_lfe)
      tvhinfo(LS_LINUXDVB, "%s - blindscan stopped: its network is deleted", lb->lb_name);
    lb_destroy(lb);
  }
  /* (one in the old place goes with the network's directory) */
  hts_settings_remove(LB_RESULT, uuid);
}

void
linuxdvb_blindscan_frontend_gone ( linuxdvb_frontend_t *lfe )
{
  linuxdvb_blindscan_t *lb = lfe->lfe_blindscan;

  lock_assert(&global_lock);
  if (lb)
    lb_destroy(lb);
}

/* the end of tvheadend, before the networks go (mpegts_done): a running
 * blindscan stops; one that has ended and whose end - a tasklet, they run
 * no more now - did not come yet (it still holds its frontend) saves its
 * result */
void
linuxdvb_blindscan_done ( void )
{
  linuxdvb_blindscan_t *lb;
  int unsaved;

  tvh_mutex_lock(&global_lock);
  while ((lb = LIST_FIRST(&linuxdvb_blindscans)) != NULL) {
    /* (its end did not come: running, or it has just ended - only that
     * one has a result) */
    unsaved = lb->lb_lfe != NULL;
    atomic_set(&lb->lb_cancel, 1);
    lb_release(lb);
    if (unsaved)
      lb_save(lb);
    lb_destroy(lb);
  }
  tvh_mutex_unlock(&global_lock);
}

/* ------------------------------------------------------------------------
 * A tune at a frequency (global_lock)
 * ----------------------------------------------------------------------*/

/* the mux of the network a carrier (freq, sr: symbols/s, 0 if not known)
 * is: the transponder (not one of its sub-muxes) where each one's middle is
 * in the band of the other (symbol rate, rolloff 0.35; for an error of
 * the estimate 1 MHz at least, a narrow one less: dvb_carrier_tolerance) -
 * two carriers of one satellite and polarisation do not overlap; a narrow
 * carrier in the band of a wide transponder (an outdated one) is not it */
static dvb_mux_t *
lb_mux_at ( mpegts_network_t *mn, uint32_t freq, uint32_t sr, int pol )
{
  mpegts_mux_t *mm;
  dvb_mux_t *lm, *best = NULL;
  uint32_t d, tol, msr, bestd = UINT32_MAX;

  LIST_FOREACH(mm, &mn->mn_muxes, mm_network_link) {
    if (!idnode_is_instance(&mm->mm_id, &dvb_mux_class) || mpegts_mux_is_submux(mm))
      continue;
    lm = (dvb_mux_t *)mm;
    if (lm->lm_tuning.dmc_fe_type != DVB_TYPE_S ||
        !dvb_polarisation_same_side(lm->lm_tuning.u.dmc_fe_qpsk.polarisation, pol))
      continue;
    d = deltaU32(lm->lm_tuning.dmc_fe_freq, freq);
    msr = lm->lm_tuning.u.dmc_fe_qpsk.symbol_rate;
    if (sr && (msr == 0 || sr < msr))
      msr = sr;
    tol = dvb_carrier_tolerance(msr, 675);
    if (d <= tol && d < bestd) {
      best = lm;
      bestd = d;
    }
  }
  return best;
}

/* the transponder of the network a blind tune names by its uuid; NULL
 * (*err says why): it is none */
static dvb_mux_t *
lb_mux_named ( mpegts_network_t *mn, const char *uuid, const char **err )
{
  mpegts_mux_t *mm = mpegts_mux_find(uuid);

  if (mm == NULL) {
    *err = "the mux is not there";
    return NULL;
  }
  if (mm->mm_network != mn || mpegts_mux_is_submux(mm) ||
      !idnode_is_instance(&mm->mm_id, &dvb_mux_class)) {
    *err = "the mux is not a transponder of this network";
    return NULL;
  }
  if (((dvb_mux_t *)mm)->lm_tuning.dmc_fe_type != DVB_TYPE_S) {
    *err = "not a DVB-S mux";
    return NULL;
  }
  return (dvb_mux_t *)mm;
}

int
linuxdvb_blindscan_tune
  ( mpegts_network_t *mn, const char *mux, uint32_t freq, const char *pols,
    uint32_t sr, uint32_t range, int path, const char **err, char *muxuuid )
{
  dvb_mux_t *lm = NULL;
  mpegts_mux_t *mm;
  htsmsg_t *conf, *m;
  char ubuf[UUID_HEX_SIZE];
  int pol, flags = DVB_MUX_BLINDSCAN_TUNE;

  lock_assert(&global_lock);
  *err = NULL;
  if (!idnode_is_instance(&mn->mn_id, &dvb_network_dvbs_class)) {
    *err = "not a DVB-S network";
    return EINVAL;
  }
  /* the mux that is meant is named: what is not said of the carrier is as
   * the mux has it. Its polarisation is its own */
  if (mux != NULL) {
    if ((lm = lb_mux_named(mn, mux, err)) == NULL)
      return ENOENT;
    pol = dvb_polarisation_same_side(lm->lm_tuning.u.dmc_fe_qpsk.polarisation,
                                     DVB_POLARISATION_VERTICAL);
    if (pols != NULL && strcmp(pols, pol ? "V" : "H")) {
      *err = "the mux is of the other polarisation";
      return EINVAL;
    }
    pols = pol ? "V" : "H";
    if (freq == 0)
      freq = lm->lm_tuning.dmc_fe_freq;
    if (sr == 0)
      sr = lm->lm_tuning.u.dmc_fe_qpsk.symbol_rate;
  }
  if (pols == NULL || (pols[0] != 'H' && pols[0] != 'V') || pols[1] ||
      freq < 1000000 || freq > 30000000 || sr < 100000 || sr > 100000000) {
    *err = "frequency (kHz), polarisation (H or V) and symbol rate (symbols/s) needed";
    return EINVAL;
  }
  pol = pols[0] == 'V' ? DVB_POLARISATION_VERTICAL : DVB_POLARISATION_HORIZONTAL;
  if (range == 0)
    range = MIN(20000, MAX(4000, sr / 1000 * 2));
  /* kHz around the frequency; the stid135 driver refuses anything below
   * 100 kHz or above 70 MHz */
  range = MINMAX(range, 100, 70000);
  /* (not named: the one at the frequency, of several the nearest) */
  if (lm == NULL)
    lm = lb_mux_at(mn, freq, sr, pol);
  if (lm != NULL) {
    mm = (mpegts_mux_t *)lm;
    if (mm->mm_enabled != MM_ENABLE) {
      *err = mm->mm_enabled == MM_IGNORE ? "the mux there is ignored" : "the mux there is disabled";
      return EINVAL;
    }
    /* a blind tune of it waits, runs, or ends: that one tells (taking its
     * flags over, a new mux lost NEW - not deleted when it failed - and a
     * running one its LOCKED) */
    if (lm->lm_blindscan_tune) {
      *err = (lm->lm_blindscan_tune & DVB_MUX_BLINDSCAN_TUNE)
             ? "a blind tune of the mux there is under way"
             : "the mux there is being deleted";
      return EBUSY;
    }
    /* a blind tune tunes the mux anew. One that is tuned would not be - the
     * scan of a tuned mux joins it - and its frequency would be moved under
     * the tune that runs, whose lock then corrects it from the wrong base.
     * What holds the mux and weighs less than a scan of the user (its
     * background scan, an EPG grab, a keep) stops for it, as a tuner is
     * emptied for a blindscan (lb_frontend); a mux in heavier use stays as
     * it is */
    if (mm->mm_active) {
      mpegts_input_t *mi = mm->mm_active->mmi_input;
      int w;

      tvh_mutex_lock(&mi->mi_output_lock);
      w = mpegts_mux_instance_weight(mm->mm_active);
      tvh_mutex_unlock(&mi->mi_output_lock);
      if (w < BS_WEIGHT) {
        tvhinfo(LS_LINUXDVB, "blindscan: %s (in use, weight %d) stops for its blind tune",
                mm->mm_nicename, w);
        mm->mm_stop(mm, 1, SM_CODE_SUBSCRIPTION_OVERRIDDEN);
      }
      if (mm->mm_active) {
        *err = "the mux there is in use";
        return EBUSY;
      }
    }
    /* an outdated mux off by more than a quarter of the range: tuned where
     * the carrier is (a carrier 9.9 MHz off in a 20 MHz range was not
     * found; a wider range does not help - the demodulator searches 24 MHz
     * at most, stid135); its frequency goes back when the search there
     * fails (dvb_mux_blindscan_done) */
    lm->lm_blindscan_freq0 = 0;
    if (deltaU32(lm->lm_tuning.dmc_fe_freq, freq) > range / 4) {
      tvhinfo(LS_LINUXDVB, "blindscan: tune %s blind at %u kHz, %u kHz wide (it was at %u kHz)",
              mm->mm_nicename, freq, range, lm->lm_tuning.dmc_fe_freq);
      lm->lm_blindscan_freq0 = lm->lm_tuning.dmc_fe_freq;
      lm->lm_tuning.dmc_fe_freq = freq;
    } else {
      tvhinfo(LS_LINUXDVB, "blindscan: tune %s blind, %u kHz wide (asked for %u kHz)",
              mm->mm_nicename, range, freq);
    }
  } else {
    conf = htsmsg_create_map();
    htsmsg_add_str(conf, "delsys", "DVB-S2");
    htsmsg_add_u32(conf, "frequency", freq);
    htsmsg_add_u32(conf, "symbolrate", sr);
    htsmsg_add_str(conf, "polarisation", pols);
    htsmsg_add_str(conf, "modulation", "AUTO");
    htsmsg_add_str(conf, "fec", "AUTO");
    mm = mn->mn_mux_create2(mn, conf);
    htsmsg_destroy(conf);
    if (mm == NULL) {
      *err = "the mux cannot be created";
      return EIO;
    }
    lm = (dvb_mux_t *)mm;
    flags |= DVB_MUX_BLINDSCAN_NEW;
    tvhinfo(LS_LINUXDVB, "blindscan: new mux %s, tuned blind", mm->mm_nicename);
  }
  lm->lm_blindscan_tune = flags;
  lm->lm_blindscan_range = range;
  lm->lm_blindscan_wait = 0;
  /* (through the way asked for - that of the blindscan's element: its
   * result is that way's, the way the carrier was found through) */
  if (mm->mm_scan_state != MM_SCAN_STATE_ACTIVE)
    mm->mm_scan_paths = path > MM_PATH_NONE ? 1 << path : 0;
  mpegts_network_scan_queue_add(mm, SUBSCRIPTION_PRIO_SCAN_USER, SUBSCRIPTION_USERSCAN, 0);
  /* (not queued: nothing would end the tune - a new mux goes again) */
  if (mm->mm_scan_state == MM_SCAN_STATE_IDLE) {
    lm->lm_blindscan_tune = 0;
    if (lm->lm_blindscan_freq0) {
      lm->lm_tuning.dmc_fe_freq = lm->lm_blindscan_freq0;
      lm->lm_blindscan_freq0 = 0;
    }
    if (flags & DVB_MUX_BLINDSCAN_NEW)
      mm->mm_delete(mm, 1);
    *err = "the scan of the mux could not be queued";
    return EIO;
  }
  idnode_uuid_as_str(&mm->mm_id, muxuuid);
  m = htsmsg_create_map();
  htsmsg_add_str(m, "uuid", idnode_uuid_as_str(&mn->mn_id, ubuf));
  htsmsg_add_str(m, "mux", muxuuid);
  htsmsg_add_str(m, "state", "tuning");
  htsmsg_add_u32(m, "freq", freq);
  htsmsg_add_str(m, "pol", pols);
  htsmsg_add_u32(m, "sr", sr);
  notify_by_msg("blindscan", m, 1, 0);
  return 0;
}

/* after a blindscan: a tune at each carrier it found (in the polarisations
 * it took, not those kept from earlier runs) where the network has no
 * transponder, at least lock_snr above the noise floor; how many */
static int
lb_lock_new ( linuxdvb_blindscan_t *lb )
{
  mpegts_network_t *mn = mpegts_network_find(lb->lb_network);
  htsmsg_t *pols, *carriers, *c;
  htsmsg_field_t *f, *g;
  const char *pol, *err;
  char muxuuid[UUID_HEX_SIZE];
  uint32_t freq, sr;
  int64_t snr;
  int n = 0;

  if (mn == NULL || lb->lb_result == NULL || (pols = htsmsg_get_map(lb->lb_result, "pols")) == NULL)
    return 0;
  HTSMSG_FOREACH(f, pols) {
    pol = htsmsg_field_name(f);
    if (!pol[0] || pol[1] || !strchr(lb->lb_pols, pol[0]) ||
        (c = htsmsg_field_get_map(f)) == NULL || (carriers = htsmsg_get_list(c, "carriers")) == NULL)
      continue;
    HTSMSG_FOREACH(g, carriers) {
      if ((c = htsmsg_field_get_map(g)) == NULL ||
          htsmsg_get_u32(c, "freq", &freq) || htsmsg_get_u32(c, "sr", &sr) ||
          htsmsg_get_s64(c, "snr", &snr) || snr < lb->lb_lock_snr)
        continue;
      if (lb_mux_at(mn, freq, sr, pol[0] == 'V' ? DVB_POLARISATION_VERTICAL
                                                : DVB_POLARISATION_HORIZONTAL))
        continue;
      if (linuxdvb_blindscan_tune(mn, NULL, freq, pol, sr, 0, lb->lb_path, &err, muxuuid) == 0)
        n++;
    }
  }
  return n;
}

/* ------------------------------------------------------------------------
 * Result (global_lock)
 * ----------------------------------------------------------------------*/

/* a spectrum for display: at most points points, the highest level of each
 * group (a narrow carrier stays visible) */
static htsmsg_t *
lb_display ( htsmsg_t *pol, int points )
{
  htsmsg_t *m = htsmsg_create_map(), *fl = htsmsg_create_list(), *ll = htsmsg_create_list(), *c;
  const void *fb, *lbb;
  size_t fsz, lsz, n, i, j, step;
  const uint32_t *f;
  const int16_t *l;
  const char *s;
  int16_t mx;
  int64_t noise;

  if (!htsmsg_get_bin(pol, "freq", &fb, &fsz) && !htsmsg_get_bin(pol, "level", &lbb, &lsz)) {
    f = fb;
    l = lbb;
    n = MIN(fsz / sizeof(uint32_t), lsz / sizeof(int16_t));
    step = points > 0 && n > (size_t)points ? (n + points - 1) / points : 1;
    for (i = 0; i < n; i += step) {
      mx = l[i];
      for (j = i + 1; j < i + step && j < n; j++)
        if (l[j] > mx)
          mx = l[j];
      htsmsg_add_u32(fl, NULL, f[i]);
      htsmsg_add_s32(ll, NULL, mx);
    }
  }
  htsmsg_add_msg(m, "freq", fl);
  htsmsg_add_msg(m, "level", ll);
  if (!htsmsg_get_s64(pol, "noise", &noise))
    htsmsg_add_s64(m, "noise", noise);
  if (!htsmsg_get_s64(pol, "time", &noise))
    htsmsg_add_s64(m, "time", noise);
  if ((s = htsmsg_get_str(pol, "element")) != NULL)
    htsmsg_add_str(m, "element", s);
  if ((s = htsmsg_get_str(pol, "path")) != NULL)
    htsmsg_add_str(m, "path", s);
  if ((c = htsmsg_get_list(pol, "floor_freq")) != NULL)
    htsmsg_add_msg(m, "floor_freq", htsmsg_copy(c));
  if ((c = htsmsg_get_list(pol, "floor")) != NULL)
    htsmsg_add_msg(m, "floor", htsmsg_copy(c));
  if ((c = htsmsg_get_list(pol, "carriers")) != NULL)
    htsmsg_add_msg(m, "carriers", htsmsg_copy(c));
  return m;
}

htsmsg_t *
linuxdvb_blindscan_result ( mpegts_network_t *mn, int points )
{
  linuxdvb_blindscan_t *lb;
  htsmsg_t *r = htsmsg_create_map(), *res = NULL, *pols, *out = htsmsg_create_map(), *p;
  htsmsg_field_t *f;
  char uuid[UUID_HEX_SIZE];
  int64_t t;
  const char *s;
  int running = 0;

  lock_assert(&global_lock);
  idnode_uuid_as_str(&mn->mn_id, uuid);
  /* During a live view or an LNB alignment, the result of the last blindscan is
   * shown. */
  if ((lb = lb_find(uuid)) != NULL && !lb->lb_live && !lb->lb_align) {
    tvh_mutex_lock(&lb->lb_lock);
    running = lb->lb_state == LB_RUNNING;
    htsmsg_add_str(r, "state", lb_state_str[lb->lb_state]);
    htsmsg_add_s32(r, "slice", lb->lb_slice);
    htsmsg_add_s32(r, "slices", lb->lb_slices);
    htsmsg_add_str(r, "run_pols", lb->lb_pols);
    if (lb->lb_pol)
      htsmsg_add_str(r, "pol", (char []){ lb->lb_pol, 0 });
    if (lb->lb_error[0])
      htsmsg_add_str(r, "error", lb->lb_error);
    if (lb->lb_result)
      res = htsmsg_copy(lb->lb_result);
    tvh_mutex_unlock(&lb->lb_lock);
  }
  /* (a look at the progress of a run - a few points, every 1.5 s from
   * the dialog - does not load and decode the saved spectra of the run
   * before, with global_lock held) */
  if (res == NULL && !(running && points < 100))
    res = lb_result_load(uuid);
  if (res) {
    if (!htsmsg_get_s64(res, "time", &t))
      htsmsg_add_s64(r, "time", t);
    if ((s = htsmsg_get_str(res, "frontend")) != NULL)
      htsmsg_add_str(r, "frontend", s);
    if ((pols = htsmsg_get_map(res, "pols")) != NULL)
      HTSMSG_FOREACH(f, pols)
        if ((p = htsmsg_field_get_map(f)) != NULL)
          htsmsg_add_msg(out, htsmsg_field_name(f), lb_display(p, points));
    htsmsg_destroy(res);
  }
  htsmsg_add_msg(r, "pols", out);
  return r;
}

/* ------------------------------------------------------------------------
 * LNB alignment: start and state (global_lock)
 * ----------------------------------------------------------------------*/

#define LB_LNBS 16   /* the largest number of LNBs listed for a network */

/* Collects the LNBs that receive the network. Each of them is represented by the
 * first element found that uses it; elements with a rotor come first, as in
 * lb_frontend(). Returns the number of LNBs. */
static int
lb_lnbs ( mpegts_network_t *mn, linuxdvb_satconf_ele_t *lnbs[LB_LNBS] )
{
  tvh_hardware_t *th;
  linuxdvb_adapter_t *la;
  linuxdvb_frontend_t *lfe;
  linuxdvb_satconf_ele_t *lse;
  int rotor, i, n = 0;

  for (rotor = 1; rotor >= 0; rotor--)
    LINUXDVB_FOREACH_FRONTEND(th, la, lfe) {
      if (lfe->lfe_type != DVB_TYPE_S || !lfe->lfe_neumo_supported || !lfe->mi_enabled ||
          lfe->lfe_satconf == NULL)
        continue;
      TAILQ_FOREACH(lse, &lfe->lfe_satconf->ls_elements, lse_link) {
        if (!lse->lse_enabled || lse->lse_lnb == NULL || (lse->lse_rotor != NULL) != rotor ||
            !idnode_set_exists(lse->lse_networks, &mn->mn_id))
          continue;
        for (i = 0; i < n; i++)
          if (linuxdvb_satconf_same_lnb(lnbs[i], lse))
            break;
        if (i == n && n < LB_LNBS)
          lnbs[n++] = lse;
      }
    }
  return n;
}

/* Returns the index of the LNB that is represented by the element with this uuid.
 * Without a uuid, the LNB of a fixed dish is preferred because the alignment of
 * the other one moves a dish. Returns -1 if there is none. */
static int
lb_lnb_find ( linuxdvb_satconf_ele_t *lnbs[LB_LNBS], int n, const char *uuid )
{
  char ubuf[UUID_HEX_SIZE];
  int i;

  for (i = 0; i < n; i++)
    if (uuid && *uuid ? !strcmp(idnode_uuid_as_str(&lnbs[i]->lse_id, ubuf), uuid)
                      : lnbs[i]->lse_rotor == NULL)
      return i;
  return n > 0 && !(uuid && *uuid) ? 0 : -1;
}

/* Checks the reference carrier requested for a band and copies it to ref. Returns
 * NULL, or the reason why it cannot be used. */
static const char *
lb_align_ref
  ( mpegts_network_t *mn, linuxdvb_satconf_ele_t *lse, int band,
    const linuxdvb_lnb_ref_t *want, lb_ref_t *ref )
{
  const char *err = NULL;
  dvb_mux_t *lm;
  int b = -1;

  if ((lm = lb_mux_named(mn, want->mux, &err)) == NULL)
    return err;
  if (lm->mm_enabled != MM_ENABLE)
    return "the mux of the reference carrier is not enabled";
  if (want->freq < 1000000 || want->freq > 30000000 ||
      deltaU32(want->freq, lm->lm_tuning.dmc_fe_freq) > LB_ALIGN_BESIDE)
    return "the true frequency of the reference carrier (kHz) does not match its mux";
  if (lm->lm_tuning.u.dmc_fe_qpsk.symbol_rate < 100000)
    return "the symbol rate of the reference carrier is not known";
  linuxdvb_satconf_blindscan_if(lse, want->freq, lb_vertical(lm), &b);
  if (b != band)
    return band ? "the LNB does not receive the reference carrier of the high band in its high band"
                : "the LNB does not receive the reference carrier of the low band in its low band";
  idnode_uuid_as_str(&lm->mm_id, ref->mux);
  strlcpy(ref->name, lm->mm_nicename ?: "", sizeof(ref->name));
  ref->freq = want->freq;
  ref->vertical = lb_vertical(lm);
  ref->sr = lm->lm_tuning.u.dmc_fe_qpsk.symbol_rate;
  ref->delsys = lm->lm_tuning.dmc_fe_delsys == DVB_SYS_DVBS ? SYS_DVBS : SYS_DVBS2;
  ref->pls_mode = lm->lm_tuning.dmc_fe_pls_mode;
  ref->pls_code = lm->lm_tuning.dmc_fe_pls_code;
  return NULL;
}

int
linuxdvb_lnb_align_start
  ( mpegts_network_t *mn, const char *lnb, const linuxdvb_lnb_ref_t want[2], const char **err )
{
  linuxdvb_blindscan_t *lb;
  linuxdvb_frontend_t *lfe;
  linuxdvb_satconf_ele_t *lnbs[LB_LNBS], *lse = NULL;
  lb_ref_t refs[2];
  char uuid[UUID_HEX_SIZE];
  int band, n = 0, l;

  lock_assert(&global_lock);
  *err = NULL;
  if (!idnode_is_instance(&mn->mn_id, &dvb_network_dvbs_class)) {
    *err = "not a DVB-S network";
    return EINVAL;
  }
  idnode_uuid_as_str(&mn->mn_id, uuid);
  if ((lb = lb_find(uuid)) != NULL && lb->lb_lfe != NULL) {
    *err = lb_runs(lb);
    return EBUSY;
  }
  if ((l = lb_lnb_find(lnbs, lb_lnbs(mn, lnbs), lnb)) < 0) {
    *err = lnb && *lnb ? "the satconf element of this LNB does not receive this network (any more)"
                       : "no Neumo DVB-S tuner has this network";
    return ENOENT;
  }
  memset(refs, 0, sizeof(refs));
  for (band = 0; band < 2; band++) {
    if (want[band].mux == NULL || *want[band].mux == '\0')
      continue;
    if ((*err = lb_align_ref(mn, lnbs[l], band, &want[band], &refs[band])) != NULL)
      return EINVAL;
    n++;
  }
  if (n == 0) {
    *err = "no reference carrier selected";
    return EINVAL;
  }
  /* The previous alignment has ended; its result is kept until this one starts. */
  if (lb)
    lb_destroy(lb);
  if ((lfe = lb_frontend(mn, MM_PATH_NONE, 0, lnbs[l], &lse, err)) == NULL)
    return EBUSY;
  if (linuxdvb_frontend_blindscan_open(lfe)) {
    *err = "the tuner's device does not open";
    return EIO;
  }
  lb = lb_create(mn, lfe, lse);
  lb->lb_align = 1;
  lb->lb_lock_snr = -1;
  memcpy(lb->lb_refs, refs, sizeof(refs));
  LIST_INSERT_HEAD(&linuxdvb_blindscans, lb, lb_link);
  /* The tuner is reserved as for a blindscan. */
  lfe->lfe_blindscan = lb;
  lfe->lfe_blindscan_rf = !lb->lb_unicable;
  if (!lb->lb_unicable)
    linuxdvb_frontend_rf_input_release(lfe, 1);
  tvhinfo(LS_LINUXDVB, "%s - LNB alignment of '%s' at %s: %s%s%s", lb->lb_name, lb->lb_lse_name,
          mn->mn_network_name ?: "", refs[0].name, refs[0].mux[0] && refs[1].mux[0] ? ", " : "",
          refs[1].name);
  if (tvh_thread_create(&lb->lb_thread, NULL, lb_align_thread, lb, "lnb-align")) {
    lb->lb_joined = 1;
    lb_destroy(lb);
    *err = "the thread of the alignment could not be started";
    return EAGAIN;
  }
  lb_align_notify(lb);
  return 0;
}

/* Describes the current or last alignment for the web interface. It is called
 * with lb_lock held. lnb is the element that represents the LNB in the list sent
 * to the web interface, or NULL if the LNB no longer receives the network. */
static htsmsg_t *
lb_align_run ( const linuxdvb_blindscan_t *lb, const linuxdvb_satconf_ele_t *lnb )
{
  htsmsg_t *m = htsmsg_create_map(), *l = htsmsg_create_list(), *e;
  const lb_ref_t *ref;
  char ubuf[UUID_HEX_SIZE];
  int band;

  if (lnb)
    htsmsg_add_str(m, "lnb", idnode_uuid_as_str(&lnb->lse_id, ubuf));
  htsmsg_add_str(m, "state", lb_state_str[lb->lb_state]);
  if (lb->lb_error[0])
    htsmsg_add_str(m, "error", lb->lb_error);
  htsmsg_add_str(m, "tuner", lb->lb_name);
  htsmsg_add_str(m, "element", lb->lb_lse_name);
  htsmsg_add_str(m, "path", lb->lb_path == MM_PATH_ROTOR ? "rotor" : "fixed");
  if (lb->lb_state != LB_RUNNING) {
    htsmsg_add_s64(m, "time", lb->lb_align_time);
    htsmsg_add_s32(m, "elements", lb->lb_align_elements);
  }
  for (band = 0; band < 2; band++) {
    ref = &lb->lb_refs[band];
    if (ref->mux[0] == '\0')
      continue;
    e = htsmsg_create_map();
    htsmsg_add_s32(e, "band", band);
    htsmsg_add_str(e, "mux", ref->mux);
    htsmsg_add_u32(e, "freq", ref->freq);
    htsmsg_add_str(e, "state", lb_ref_state_str[ref->state]);
    if (ref->state == LB_REF_FOUND) {
      htsmsg_add_s32(e, "dev", ref->dev);
      htsmsg_add_s32(e, "corr_old", ref->corr_old);
      htsmsg_add_s32(e, "corr_new", ref->corr_new);
    } else if (ref->error[0]) {
      htsmsg_add_str(e, "error", ref->error);
    }
    htsmsg_add_msg(l, NULL, e);
  }
  htsmsg_add_msg(m, "refs", l);
  return m;
}

htsmsg_t *
linuxdvb_lnb_align_status ( mpegts_network_t *mn, const char *lnb )
{
  linuxdvb_blindscan_t *lb;
  linuxdvb_satconf_ele_t *lnbs[LB_LNBS], *lse, *of_run = NULL;
  linuxdvb_frontend_t *lfe;
  htsmsg_t *r = htsmsg_create_map(), *l, *e, *lo, *co;
  mpegts_mux_t *mm;
  dvb_mux_t *lm;
  char ubuf[UUID_HEX_SIZE], name[256];
  int i, n, sel, band, path, corr;

  lock_assert(&global_lock);
  n = lb_lnbs(mn, lnbs);
  sel = lb_lnb_find(lnbs, n, lnb);
  if ((lb = lb_find(idnode_uuid_as_str(&mn->mn_id, ubuf))) != NULL && !lb->lb_align)
    lb = NULL;
  if (lb && (lse = idnode_find(lb->lb_lse_uuid, &linuxdvb_satconf_ele_class, NULL)) != NULL)
    for (i = 0; i < n && of_run == NULL; i++)
      if (linuxdvb_satconf_same_lnb(lnbs[i], lse)) {
        of_run = lnbs[i];
        /* If no LNB was requested, show the one that is being aligned. */
        if (lb->lb_lfe && !(lnb && *lnb))
          sel = i;
      }
  l = htsmsg_create_list();
  for (i = 0; i < n; i++) {
    lse = lnbs[i];
    lfe = (linuxdvb_frontend_t *)lse->lse_parent->ls_frontend;
    lfe->mi_display_name((mpegts_input_t *)lfe, name, sizeof(name));
    e = htsmsg_create_map();
    htsmsg_add_str(e, "uuid", idnode_uuid_as_str(&lse->lse_id, ubuf));
    htsmsg_add_str(e, "name", lse->lse_name ?: "");
    htsmsg_add_str(e, "tuner", name);
    htsmsg_add_str(e, "path", linuxdvb_path_of_ele(lse) == MM_PATH_ROTOR ? "rotor" : "fixed");
    htsmsg_add_str(e, "type", lse->lse_lnb->ld_type);
    /* the nominal frequency and the correction of its low and its high
     * oscillator (kHz) */
    lo = htsmsg_create_list();
    co = htsmsg_create_list();
    for (band = 0; band < 2; band++) {
      htsmsg_add_s32(lo, NULL, linuxdvb_lnb_lo(lse->lse_lnb, band, &corr));
      htsmsg_add_s32(co, NULL, corr);
    }
    htsmsg_add_msg(e, "lo", lo);
    htsmsg_add_msg(e, "corr", co);
    htsmsg_add_msg(l, NULL, e);
  }
  htsmsg_add_msg(r, "lnbs", l);
  if (sel >= 0) {
    /* the transponders of the network, each with the band of this LNB in which
     * it is received */
    lse = lnbs[sel];
    path = linuxdvb_path_of_ele(lse);
    htsmsg_add_str(r, "lnb", idnode_uuid_as_str(&lse->lse_id, ubuf));
    l = htsmsg_create_list();
    LIST_FOREACH(mm, &mn->mn_muxes, mm_network_link) {
      if ((lm = lb_transponder(mm)) == NULL || mm->mm_enabled != MM_ENABLE)
        continue;
      linuxdvb_satconf_blindscan_if(lse, lm->lm_lnb_ref ?: lm->lm_tuning.dmc_fe_freq,
                                    lb_vertical(lm), &band);
      e = htsmsg_create_map();
      htsmsg_add_str(e, "uuid", idnode_uuid_as_str(&mm->mm_id, ubuf));
      htsmsg_add_u32(e, "freq", lm->lm_tuning.dmc_fe_freq);
      htsmsg_add_str(e, "pol", dvb_pol2str(lm->lm_tuning.u.dmc_fe_qpsk.polarisation) ?: "");
      htsmsg_add_u32(e, "sr", lm->lm_tuning.u.dmc_fe_qpsk.symbol_rate);
      htsmsg_add_str(e, "delsys", dvb_delsys2str(lm->lm_tuning.dmc_fe_delsys) ?: "");
      htsmsg_add_s32(e, "band", band);
      htsmsg_add_bool(e, "received", mm->mm_scan_result == MM_SCAN_OK ||
                                     mm->mm_scan_result == MM_SCAN_PARTIAL);
      if (lm->lm_cn[path].last_t && lm->lm_cn[path].last_fec == DVB_MUX_CN_FEC)
        htsmsg_add_s32(e, "cn", lm->lm_cn[path].last);
      if (lm->lm_lnb_ref)
        htsmsg_add_u32(e, "ref", lm->lm_lnb_ref);
      htsmsg_add_msg(l, NULL, e);
    }
    htsmsg_add_msg(r, "carriers", l);
  }
  if (lb) {
    tvh_mutex_lock(&lb->lb_lock);
    htsmsg_add_msg(r, "run", lb_align_run(lb, of_run));
    tvh_mutex_unlock(&lb->lb_lock);
  }
  return r;
}

#endif /* ENABLE_LINUXDVB_NEUMO */
