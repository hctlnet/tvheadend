/*
 *  Tvheadend - software defined radios (RTL-SDR) as an input of I/Q samples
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

#ifndef __TVH_SDR_PRIVATE_H__
#define __TVH_SDR_PRIVATE_H__

#include "input.h"
#include "sdr.h"

typedef struct sdr_device   sdr_device_t;
typedef struct sdr_frontend sdr_frontend_t;
typedef struct sdr_source   sdr_source_t;

/*
 * A radio: an RTL-SDR stick at this computer (librtlsdr), or one that an
 * rtl_tcp server at another computer serves. It has one frontend.
 */
struct sdr_device
{
  tvh_hardware_t;

  int             sd_tcp;        /* served by rtl_tcp */
  char           *sd_serial;     /* USB: its serial number */
  int             sd_serial_nth; /* USB: which of the sticks with that
                                    number (0 the first, sdr_discover_usb) */
  char           *sd_host;       /* rtl_tcp: the server */
  int             sd_port;
  int64_t         sd_tcp_retry;  /* rtl_tcp: no new try before (mclk) */
  char           *sd_name;       /* what it calls itself */

  sdr_frontend_t *sd_frontend;
};

/*
 * Its frontend tunes the muxes of SDR networks: a mux there is a window of
 * the spectrum, and what the frontend delivers of it are the samples, in
 * the packets of a PID (DECAP_IQ_PID). What is in a window - a DAB block,
 * FM stations - the stages of its sub-muxes know, not the frontend.
 */
struct sdr_frontend
{
  mpegts_input_t;

  sdr_device_t          *sf_device;

  /* settings */
  int                    sf_auto_gain;  /* the gain is controlled (sdr_agc.c) ... */
  int                    sf_gain;       /* ... or it is this one, in tenths of a dB */
  int                    sf_ppm;        /* frequency correction of its crystal */
  int                    sf_hf_input;   /* below SDR_DIRECT_BELOW: the input of the converter, 1 I,
                                           2 Q; 0: the tuner (a stick with an upconverter) */

  /*
   * Reception: one thread per frontend does everything with the radio - it
   * opens, retunes, reads and closes it, and holds no lock of tvheadend
   * while it does (a name is looked up, a server is connected, a stick is
   * opened and closed: seconds each). A start and a stop of a mux leave it
   * an order and return.
   */
  pthread_t              sf_thread;
  int                    sf_thread_started;
  tvh_mutex_t            sf_work_lock;  /* the order and what the thread says of itself */
  tvh_cond_t             sf_work_cond;  /* a new order */
  tvh_cond_t             sf_done_cond;  /* the thread reads no more for the mux it read for */
  int                    sf_order;      /* counted up by every start and stop (atomic: the thread looks at it while it reads) */
  int                    sf_quit;
  mpegts_mux_instance_t *sf_mmi;        /* the order: the mux to deliver, NULL: none */
  uint32_t               sf_centre;     /*   its frequency */
  int                    sf_o_gain;     /*   gain (or SDR_GAIN_AUTO), correction and input as they
                                             were at the start */
  int                    sf_o_ppm;
  int                    sf_o_direct;
  char                   sf_o_name[256]; /*  the name of the frontend at the start, for the
                                             log of the thread (mi_name is renamed and freed
                                             under global_lock) */
  int                    sf_reading;    /* the thread delivers to a mux */
  mtimer_t               sf_monitor_timer;
  int                    sf_scan_looks; /* of the monitor in its scan, 0 = none */
  uint64_t               sf_scan_bytes; /* delivered as its scan started */

  /* what the input thread last found, for the monitor */
  tvh_mutex_t            sf_stats_lock;
  uint64_t               sf_bytes;      /* samples delivered, in bytes */
  int                    sf_level;      /* of the samples, 0..65535 of full scale */
  int                    sf_clipped;    /* of 10000 samples, at the limits of the converter */
  int                    sf_gain_index; /* the gain the level control chose, -1: none */
  int                    sf_gain_now;   /* in tenths of a dB, SDR_GAIN_UNKNOWN */
  int                    sf_open;       /* the radio is open for the mux and is being read */
  int                    sf_failed;     /* the radio could not be opened or stopped delivering */
};

extern const idclass_t sdr_device_class;
extern const idclass_t sdr_frontend_class;

static inline void sdr_device_changed ( sdr_device_t *sd )
  { idnode_changed(&sd->th_id); }

sdr_frontend_t *sdr_frontend_create ( sdr_device_t *sd, htsmsg_t *conf );
void sdr_frontend_delete ( sdr_frontend_t *sf );
void sdr_frontend_save ( sdr_frontend_t *sf, htsmsg_t *m );

/*
 * The radio itself (sdr_source.c): opened for a frequency, read in blocks of
 * unsigned 8-bit I/Q pairs
 */
#define SDR_SAMPLE_RATE 2048000
/* The tuner of a stick starts at about 24 MHz. Below, the converter of the
 * RTL2832 takes the antenna itself, at one of its two inputs ("direct
 * sampling"): long, medium and short wave. */
#define SDR_DIRECT_BELOW 24000000

/* the seconds after an rtl_tcp server did not answer before it is asked again */
#define SDR_TCP_RETRY 30

/* how many sticks librtlsdr sees, and the serial number and name of one
 * (0, -1 without librtlsdr) */
int sdr_usb_count ( void );
int sdr_usb_info ( int index, char *serial, size_t serial_size, char *name, size_t name_size );

/* gain: of the tuner in tenths of a dB; SDR_GAIN_AUTO: the highest it has,
 * to be controlled by sdr_source_gain_set() (its own gain control where the
 * gains are not known). direct: 0 the tuner, 1 or 2 the input of the
 * converter that is sampled directly (no gain then, but the gain control of
 * the RTL2832, which lifts weak signals over the 8 bits of its output). err:
 * why it failed */
#define SDR_GAIN_AUTO INT_MAX
sdr_source_t *sdr_source_open
  ( const sdr_device_t *sd, uint32_t freq, int gain, int ppm, int direct, char *err, size_t errsize );
/* up to len bytes, waiting timeout_ms at most: the number read, 0 when none
 * came in that time, -1 when the radio is gone */
/* lost: the bytes lost before what was read (a stick whose samples were not
 * fetched in time), 0 none */
ssize_t sdr_source_read ( sdr_source_t *ss, uint8_t *buf, size_t len, int timeout_ms, uint64_t *lost );
/* a gain in tenths of a dB that is not known (gains below 0 dB are real:
 * the E4000 and the FC001x have them) */
#define SDR_GAIN_UNKNOWN INT_MIN
/* the gains the tuner has (0: not known), rising with their index; one of
 * them set by its index */
int sdr_source_gain_count ( const sdr_source_t *ss );
void sdr_source_gain_set ( sdr_source_t *ss, int index );
/* what the gain of an index is, in tenths of a dB; SDR_GAIN_UNKNOWN where
 * that is not known (an rtl_tcp server with a tuner of other gains than
 * librtlsdr has) */
int sdr_source_gain_value ( const sdr_source_t *ss, int index );
void sdr_source_close ( sdr_source_t *ss );
/* For how many ms after a command of the frontend (such as a new gain) samples
 * may still arrive that were taken before it. 0: almost none */
int sdr_source_delay ( const sdr_source_t *ss );
/* A radio stays open between muxes, because a scan of a band tunes one after
 * the other. While it is idle, its samples are dropped. Those of an rtl_tcp
 * server have to be read for that by calling sdr_source_drop() again and again.
 * It waits for timeout_ms at most and returns 1, or 0 if this radio does not
 * need these calls, or -1 if it is gone. */
void sdr_source_idle ( sdr_source_t *ss );
int sdr_source_drop ( sdr_source_t *ss, int timeout_ms );
/* Tunes an open radio, with the same arguments as for opening it. -1: not
 * possible, it has to be closed and opened again. */
int sdr_source_retune ( sdr_source_t *ss, uint32_t freq, int gain, int ppm, int direct );

/*
 * The automatic gain of the tuner (sdr_agc.c). It evaluates the samples of
 * each period and chooses the gain to set.
 */
#define SDR_AGC_BANDS 128             /* of the window, for its spectrum (a power of two) */
#define SDR_AGC_TRIES 16              /* the most gains that a search tries */

typedef struct sdr_agc_try {
  int    index;         /* the gain ... */
  int    gain;          /* ... in tenths of a dB */
  double level;         /* with it: the level (RMS) as a part of full scale, */
  double clip;          /* the share of the samples at the limits, */
  double contrast;      /* and how far the signals stand out of the noise, in dB */
} sdr_agc_try_t;

typedef struct sdr_agc {
  /* the results */
  int           level;        /* of the last period, 0..65535 of full scale */
  double        clip;         /* the share of its samples at the limits */
  int           index;        /* the gain it chose, -1: none to control */
  int           now;          /* that gain in tenths of a dB, or SDR_GAIN_UNKNOWN */
  int           search;       /* it is still looking for the first gain */
  sdr_agc_try_t tried[SDR_AGC_TRIES]; /* what the search has tried */
  int           ntried;

  /* the tuner */
  int           gains;        /* 0: none to control */
  int           delay;        /* ms until a change shows in the samples */
  int         (*value)(const void *src, int index);
  const void   *src;

  /* the state between two periods */
  int           ceiling;      /* the gain it does not go beyond */
  int           settle;       /* the periods left out after a change */
  int           risen;        /* periods in which the last step up may still prove wrong */
  int           hold;         /* periods until the next step up is allowed, ... */
  int           hold_next;    /* ... and until the one after that if it proves wrong */

  /* the period */
  double        sum;
  size_t        count, clipped, bytes;
  double        band[SDR_AGC_BANDS];

  float         window[SDR_AGC_BANDS], cosine[SDR_AGC_BANDS / 2], sine[SDR_AGC_BANDS / 2];
} sdr_agc_t;

void sdr_agc_init
  ( sdr_agc_t *a, int gains, int delay, int (*value)(const void *src, int index), const void *src );
int sdr_agc_samples ( sdr_agc_t *a, const uint8_t *iq, size_t n );
void sdr_agc_describe ( const sdr_agc_t *a, char *buf, size_t size );

#endif /* __TVH_SDR_PRIVATE_H__ */
