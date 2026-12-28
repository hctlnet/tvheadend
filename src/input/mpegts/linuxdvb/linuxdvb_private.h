/*
 *  Tvheadend - Linux DVB private data
 *
 *  Copyright (C) 2013 Adam Sutton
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

#ifndef __TVH_LINUXDVB_PRIVATE_H__
#define __TVH_LINUXDVB_PRIVATE_H__

#include "input.h"
#include "../dvb_path_meter.h"

#if ENABLE_LINUXDVB
#include <linux/dvb/version.h>
#endif

#if ENABLE_LINUXDVB_CA
#include "../en50221/en50221.h"
#include <linux/dvb/ca.h>
#endif

#define DVB_VER_INT(maj,min) (((maj) << 16) + (min))

#define DVB_VER_ATLEAST(maj, min) \
 (DVB_VER_INT(DVB_API_VERSION,  DVB_API_VERSION_MINOR) >= DVB_VER_INT(maj, min))

typedef struct linuxdvb_hardware    linuxdvb_hardware_t;
typedef struct linuxdvb_adapter     linuxdvb_adapter_t;
typedef struct linuxdvb_frontend    linuxdvb_frontend_t;
#if ENABLE_LINUXDVB_CA
typedef struct linuxdvb_transport   linuxdvb_transport_t;
typedef struct linuxdvb_ca          linuxdvb_ca_t;
typedef struct linuxdvb_ca_write    linuxdvb_ca_write_t;
#endif
#if ENABLE_DDCI
typedef struct linuxdvb_ddci        linuxdvb_ddci_t;
#endif
typedef struct linuxdvb_satconf     linuxdvb_satconf_t;
typedef struct linuxdvb_satconf_ele linuxdvb_satconf_ele_t;
typedef struct linuxdvb_diseqc      linuxdvb_diseqc_t;
typedef struct linuxdvb_lnb         linuxdvb_lnb_t;
typedef struct linuxdvb_network     linuxdvb_network_t;
typedef struct linuxdvb_en50494     linuxdvb_en50494_t;
typedef struct linuxdvb_unicable_group linuxdvb_unicable_group_t;

typedef LIST_HEAD(,linuxdvb_hardware) linuxdvb_hardware_list_t;
typedef TAILQ_HEAD(linuxdvb_satconf_ele_list,linuxdvb_satconf_ele) linuxdvb_satconf_ele_list_t;
#if ENABLE_LINUXDVB_CA
typedef TAILQ_HEAD(linuxdvb_ca_write_queue,linuxdvb_ca_write) linuxdvb_ca_write_queue_t;
#endif

struct linuxdvb_adapter
{
  tvh_hardware_t;

  /*
   * Adapter info
   */
  char    *la_name;
  char    *la_rootpath;
  int      la_dvb_number;

  /*
   * Frontends
   */
  LIST_HEAD(,linuxdvb_frontend) la_frontends;

  /*
   *  CA devices
   */
#if ENABLE_LINUXDVB_CA
  LIST_HEAD(,linuxdvb_transport) la_ca_transports;
#endif
  /*
  * Functions
  */
  int (*la_is_enabled) ( linuxdvb_adapter_t *la );
};

/* The C/N of a tune is reported as the mean over this many parts of
 * LINUXDVB_MODCOD_EVERY seconds each. That is as long as it takes to rate the
 * data of a way as bad (DVB_MUX_Q_MIN windows, dvb_path_meter.h), because both
 * are used together */
#define LINUXDVB_CN_PARTS     3

struct linuxdvb_frontend
{
  mpegts_input_t;

  /*
   * Adapter
   */
  linuxdvb_adapter_t           *lfe_adapter;
  LIST_ENTRY(linuxdvb_frontend) lfe_link;

  /*
   * Frontend info
   */
  int                       lfe_number;
  dvb_fe_type_t             lfe_type;
  char                     *lfe_name;
  char                     *lfe_fe_path;
  char                     *lfe_dmx_path;
  char                     *lfe_dvr_path;
  char                     *lfe_sysfs;

  /*
   * Reception
   */
  int                       lfe_fe_fd;
  pthread_t                 lfe_dvr_thread;
  th_pipe_t                 lfe_dvr_pipe;
  tvh_mutex_t           lfe_dvr_lock;
  tvh_cond_t                lfe_dvr_cond;
  mpegts_apids_t            lfe_pids;
  int                       lfe_pids_max;
  int                       lfe_pids_use_all;
 
  /*
   * Tuning
   */
  int                       lfe_refcount;
  int                       lfe_ready;
  int                       lfe_in_setup;
  int                       lfe_locked;
  int                       lfe_status;
  int                       lfe_status2;
  int                       lfe_ioctls;
  int                       lfe_nodata;
  int                       lfe_nodata_hold;    /* Neumo: the tuner has no lock (it searches anew): the
                                                 * input thread expects no data and waits for the first
                                                 * of them again from its next lock */
  int64_t                   lfe_search_failed;  /* Neumo: mclk() since the search has not locked */
  int                       lfe_search_status;  /* the status seen then */
  int                       lfe_search_fails;   /* Neumo: searches that ended without the carrier */
  int                       lfe_blind_narrow;   /* Neumo: a blind tune of a narrow carrier */
  int                       lfe_blind;          /* Neumo: a blind tune */
  int                       lfe_blind_moved;    /* this start of the mux is a blind tune at another
                                                 * frequency than the mux had: until it locks there,
                                                 * it says nothing about the ways of the mux */
  int                       lfe_pls_list;       /* Neumo: how many PLS codes the tune gave the driver to try */
  uint32_t                  lfe_pls_gold[64];   /* their gold codes (LINUXDVB_PLS_CANDIDATES) */
  int                       lfe_range_read;     /* FE_GET_INFO was asked for the range below */
  uint32_t                  lfe_range_min;      /* the frequencies the tuner tunes (kHz for a */
  uint32_t                  lfe_range_max;      /* satellite tuner), 0 0: not known */
  int64_t                   lfe_other_retry;    /* Neumo: mclk() of the next search after another carrier */
  int                       lfe_other_hold;     /* Neumo: locked again, on another carrier: the input
                                                 * thread drops its packets */
  int                       lfe_freq;
  int64_t                   lfe_monitor;
  int64_t                   lfe_tune_start;     /* mclk() of the tune (after DiSEqC) */
  int64_t                   lfe_lost;           /* mclk() since when a tune that had its lock is
                                                 * without one (0: it has one, or never had) */
  mtimer_t                  lfe_monitor_timer;
  tvhlog_limit_t            lfe_status_log;

  /*
   * Configuration
   */
  char                     *lfe_master;
  char                      lfe_master_used[UUID_HEX_SIZE]; /* the master tuner it is counted
                                                           on while its mux runs ("": none) -
                                                           the setting above may change meanwhile */
  int                       lfe_powersave;
  int                       lfe_tune_repeats;
  uint32_t                  lfe_skip_bytes;
  uint32_t                  lfe_ibuf_size;
  uint32_t                  lfe_status_period;
  int                       lfe_old_status;
  int                       lfe_lna;
  uint32_t                  lfe_sig_multiplier;
  uint32_t                  lfe_snr_multiplier;
  uint32_t                  lfe_grace_period;
  uint32_t                  lfe_narrow_grace;   /* Neumo: seconds a scan of a narrow carrier gets on top */
  uint32_t                  lfe_blind_wait;     /* Neumo: seconds a blind tune of a blindscan has to lock */
  uint32_t                  lfe_spectrum_wait;  /* Neumo: seconds the spectrum of one slice of a blindscan may take */

  /*
   * Neumo DVB driver support
   * Set when RF input is configured, to include DTV_SET_SEC_CONFIGURED in tune
   */
  int                       lfe_sec_configured;
  int                       lfe_rf_slave;           /* its reservation of the RF input is a slave's ("unchanged" keeps it) */

  /*
   * Neumo DVB driver detection (from FE_GET_EXTENDED_INFO)
   */
  int                       lfe_neumo_detected;     /* 1 if the DVB core is the Neumo one (it answered) */
  int                       lfe_neumo_supported;    /* 1 if driver supports Neumo extensions */
  int                       lfe_supports_bbframes;  /* the driver puts out the BBFrames of a transponder */
  int                       lfe_spectrum_fft;       /* it measures a spectrum with an FFT, not point by point */
  int                       lfe_bbframes;           /* tuned so: the PID filters read the frames */
  int                       lfe_matype_tries;       /* reads of the MATYPE left at this tune */
  int64_t                   lfe_modcod_next;        /* mclk: the MODCODs read next (0: not at this tune) */
  /* the C/N of this tune (DVB-S, a way of a satconf), for dvb_mux_cn_seen:
   * the samples of the last seconds, in parts of LINUXDVB_MODCOD_EVERY
   * seconds each. They count from a moment after the demodulator has found
   * the carrier */
  struct {
    int64_t                 sum;                    /* 0.001 dB */
    int                     n;
    int                     fec;                    /* the FEC was locked in one of them */
  }                         lfe_cn_part[LINUXDVB_CN_PARTS];
  int                       lfe_cn_now;             /* the part that is being filled */
  int                       lfe_cn_n;               /* the samples of the whole tune */
  int64_t                   lfe_cn_from;            /* mclk: samples count from then (0: no carrier yet) */
  int64_t                   lfe_cn_next;            /* mclk: told next (0: not at this tune) */
  int64_t                   lfe_cn_start;           /* mclk: its first tune (0: none yet) */
  int                       lfe_cn_carrier;         /* the demodulator found a carrier at it */
  /* the data of this tune through its way (DVB-S, a satconf with ways), for
   * dvb_mux_quality_seen */
  dvb_path_meter_t          lfe_q;
  int64_t                   lfe_card_id;            /* card_mac_address: the same for the demods of a card */

  /*
   * Virtual frontend RF input binding (for multi-RF-input adapters)
   * -1 = not bound (legacy/standard frontend)
   * 0+ = bound to specific RF input
   */
  int8_t                    lfe_rf_input;

#if ENABLE_LINUXDVB_NEUMO
  /*
   * A blindscan has the frontend (linuxdvb_blindscan.c): it is busy for
   * tuning, and its device stays open
   */
  struct linuxdvb_blindscan *lfe_blindscan;
  int                       lfe_blindscan_rf;       /* ... and the RF input alone (DiSEqC, LNB) */
#endif

  /*
   * Satconf (DVB-S only)
   */
  linuxdvb_satconf_t       *lfe_satconf;
};

#if ENABLE_LINUXDVB_CA
struct linuxdvb_transport
{
  LIST_ENTRY(linuxdvb_transport)  lcat_link;
  LIST_ENTRY(linuxdvb_transport)  lcat_all_link;
  en50221_transport_t            *lcat_transport;
  LIST_HEAD(, linuxdvb_ca)        lcat_slots;
  char                           *lcat_name;

  /*
   * Adapter
   */
  linuxdvb_adapter_t             *lcat_adapter;
  int                             lcat_number;
  char                           *lcat_ca_path;
  int                             lcat_ca_fd;
  int                             lcat_fatal;
  int                             lcat_enabled;
  int64_t                         lcat_fatal_time;
  int64_t                         lcat_close_time;

#if ENABLE_DDCI
  linuxdvb_ddci_t                *lddci;
#endif
};

struct linuxdvb_ca
{
  idnode_t                  lca_id;

  /*
   * Transport
   */
  LIST_ENTRY(linuxdvb_ca)   lca_link;
  LIST_ENTRY(linuxdvb_ca)   lca_all_link;
  linuxdvb_transport_t     *lca_transport;

  /*
   * CA handling
   */
  int                       lca_enabled;
  int                       lca_phys_layer;
  int                       lca_high_bitrate_mode;
  int                       lca_capmt_query;
  int                       lca_capmt_interval;
  int                       lca_capmt_query_interval;
  int64_t                   lca_capmt_blocked;
  pthread_t                 lca_en50221_thread;
  int                       lca_en50221_thread_running;

  /*
   * EN50221
   */

  /*
   * CA info
   */
  int                       lca_adapnum;
  uint8_t                   lca_slotnum;
  char                     *lca_name;
  int                       lca_state;
  char                     *lca_modulename;
  linuxdvb_ca_write_queue_t lca_write_queue;

  /*
   * CAM module info
   */
  int                       lca_pin_reply;
  char                     *lca_pin_str;
  char                     *lca_pin_match_str;
};
#endif

struct linuxdvb_satconf
{
  idnode_t               ls_id;
  const char            *ls_type;

  /*
   * MPEG-TS hooks
   */
  mpegts_input_t        *ls_frontend; ///< Frontend we're proxying for
  mpegts_input_t        *ls_drive;    ///< Frontend sending the LNB and DiSEqC
                                      ///  commands now: a slave tuner setting
                                      ///  up a free RF input of a Neumo card,
                                      ///  NULL = ls_frontend
  mpegts_mux_instance_t *ls_mmi;      ///< Used within delay diseqc handler
  /* the element the LNB was set up through for ls_mmi: the way it was
   * tuned (it holds after that tune stopped while other tuners still use
   * the LNB - the mux of ls_mmi may be tuned through another way by then,
   * or not at all) */
  linuxdvb_satconf_ele_t *ls_mmi_lse;

  /*
   * Tuning
   */
  int                    ls_early_tune;

  /*
   * Diseqc handling
   */
  mtimer_t               ls_diseqc_timer;
  int                    ls_diseqc_idx;
  int                    ls_diseqc_again;  /* a device asks to be called again after its wait
                                              (LINUXDVB_AGAIN_...) */
  linuxdvb_satconf_ele_t *ls_diseqc_lse;   /* the element ls_diseqc_timer goes on with */
  mpegts_input_t        *ls_diseqc_fe;     /* the tuner the commands of that wait went
                                              through (ls_drive then, or ls_frontend):
                                              linuxdvb_satconf_wait_fe() */
  int                    ls_diseqc_orphan; /* the mux of that wait is gone, ls_mmi is the
                                              one of a tuner sharing the LNB: the wait's
                                              end sets the LNB up, tunes nothing */
  int                    ls_rf_retries;    /* FE_SET_RF_INPUT: RF input busy, tried again */
  mtimer_t               ls_rf_timer;      /* ... the next try, for ls_mmi */
  int                    ls_diseqc_repeats;
  int                    ls_diseqc_full;
  int                    ls_switch_rotor;

  /*
   * LNB settings
   */
  int                    ls_lnb_poweroff;
  int                    ls_lnb_highvol;
  uint32_t               ls_max_rotor_move;
  uint32_t               ls_min_rotor_move;
  double                 ls_site_lat;
  double                 ls_site_lon;
  uint32_t               ls_motor_rate;
  int                    ls_site_lat_south;
  int                    ls_site_lon_west;
  int                    ls_site_altitude;
  char                  *ls_rotor_extcmd;
  
  /*
   * Satconf elements
   */
  linuxdvb_satconf_ele_list_t ls_elements;
  linuxdvb_satconf_ele_t *ls_last_switch;
  linuxdvb_diseqc_t     *ls_active_diseqc;
  int                    ls_last_switch_pol;
  int                    ls_last_switch_band;
  int                    ls_last_vol;
  int                    ls_last_toneburst;
  int                    ls_last_tone_off;
  int                    ls_last_orbital_pos;
  int                    ls_last_rotor_slot; /* ... and the stored position there (GOTOX,
                                              external rotor; -1 USALS) */
  /* a move that was sent (by a DiSEqC command, or told by the external
   * command) and is not booked as the position yet: where to, and when the
   * rotor is there. It outlives the mux whose tune sent it */
  int                    ls_last_queued_pos;
  int                    ls_last_queued_slot;
  int64_t                ls_rotor_arrival; /* mclk() the rotor reaches ls_last_queued_pos */
  /* the external rotor command started, whose answer is still read (-1:
   * none): not waited for with the global lock held */
  int                    ls_ext_rd;
  pid_t                  ls_ext_pid;          /* its process (group), until it answered */
  uint32_t               ls_ext_cmd_position; /* started for this position */
  int64_t                ls_ext_started;      /* mclk() it started */
  /* the arrival of the dish, which the external command confirms */
  int                    ls_ext_check;        /* the command has sent the dish to the position that
                                                 the satconf assumes, but has not confirmed its
                                                 arrival yet; while a command runs: it only has to
                                                 confirm the arrival */
  int                    ls_ext_tells;        /* > 0: it has answered 0 (the dish is there) before;
                                                 < 0: the number of arrivals at which it did not */
  int                    ls_ext_waits;        /* how often the running tune has waited for the dish */
  int                    ls_ext_left;         /* ... the seconds it was to wait the last time */
};

/* ls_diseqc_again: why a device wants to be called again */
#define LINUXDVB_AGAIN_ANSWER  1  /* its command has not answered yet */
#define LINUXDVB_AGAIN_ARRIVED 2  /* the dish has had the time it needs: is it there? */

/*
 * Elementary satconf entry
 */
struct linuxdvb_satconf_ele
{
  idnode_t               lse_id;
  /*
   * Parent
   */
  linuxdvb_satconf_t               *lse_parent;
  TAILQ_ENTRY(linuxdvb_satconf_ele)  lse_link;

  /*
   * Config
   */
  int                    lse_enabled;
  int                    lse_priority;
  char                  *lse_name;

  /*
   * Assigned networks to this SAT configuration
   */
  idnode_set_t          *lse_networks;

  /*
   * Diseqc kit
   */
  linuxdvb_lnb_t        *lse_lnb;
  linuxdvb_diseqc_t     *lse_switch;
  linuxdvb_diseqc_t     *lse_rotor;
  linuxdvb_diseqc_t     *lse_en50494;
};

struct linuxdvb_diseqc
{
  idnode_t              ld_id;
  const char           *ld_type;
  linuxdvb_satconf_ele_t   *ld_satconf;
  int (*ld_grace) (linuxdvb_diseqc_t *ld, dvb_mux_t *lm);
  int (*ld_freq)  (linuxdvb_diseqc_t *ld, dvb_mux_t *lm, int freq);
  int (*ld_match) (linuxdvb_diseqc_t *ld, dvb_mux_t *lm1, dvb_mux_t *lm2);
  int (*ld_start) (linuxdvb_diseqc_t *ld, dvb_mux_t *lm,
                   linuxdvb_satconf_t *lsp, linuxdvb_satconf_ele_t *ls);
  int (*ld_tune)  (linuxdvb_diseqc_t *ld, dvb_mux_t *lm,
                   linuxdvb_satconf_t *lsp, linuxdvb_satconf_ele_t *ls,
                   int vol, int pol, int band, int freq);
  int (*ld_post)  (linuxdvb_diseqc_t *ld,
                   linuxdvb_satconf_t *lsp, linuxdvb_satconf_ele_t *ls);
};

struct linuxdvb_lnb
{
  linuxdvb_diseqc_t;
  uint32_t  (*lnb_freq) (linuxdvb_lnb_t*, dvb_mux_t*);
  int       (*lnb_match)(linuxdvb_lnb_t*, dvb_mux_t*, dvb_mux_t*);
  int       (*lnb_band) (linuxdvb_lnb_t*, dvb_mux_t*);
  int       (*lnb_pol)  (linuxdvb_lnb_t*, dvb_mux_t*);
  /* voltage to use (0 = 13 V, 1 = 18 V), -1 = from the polarisation (NULL: same) */
  int       (*lnb_vol)  (linuxdvb_lnb_t*, dvb_mux_t*);
};

#define UNICABLE_EN50494     50494
#define UNICABLE_EN50607     50607

struct linuxdvb_en50494
{
  linuxdvb_diseqc_t;

  /* wait times */
  uint32_t  le_powerup_time;  /* time to wait for power up in milliseconds */
  uint32_t  le_cmd_time;      /* time to wait for command to complete in milliseconds */

  /* en50494 configuration */
  uint16_t  le_id;            /* user band ID (0-7 for EN50494, 0-31 for EN50607) */
  uint16_t  le_frequency;     /* user band frequency in MHz */
  uint16_t  le_pin;           /* 0-255 or LINUXDVB_EN50494_NOPIN */
  uint16_t  le_position;      /* satelitte position (0-1 for EN50494, 0-63 for EN50607) */

  /* runtime */
  uint32_t  le_tune_freq; /* the real frequency to tune to */
  /* the LNB IF le_tune_freq is the one of (kHz): the requested one (EN
   * 50494, le_tune_freq has the rest of its rounding), or the one of the
   * whole MHz of the command (EN 50607, the middle of the user band) */
  uint32_t  le_tune_if;

  /*
   * Unicable master/slave support
   * For multi-frontend setups where DiSEqC commands must be sent via a
   * designated "master" frontend (e.g., when some adapters lack DiSEqC output)
   */
  uint16_t  le_group_id;    /* unicable group ID (0=standalone, 1-15=group number) */
  int       le_is_master;   /* 1 if this element is the master for its group */
};

/*
 * Unicable group - runtime tracking for master/slave coordination
 */
struct linuxdvb_unicable_group
{
  TAILQ_ENTRY(linuxdvb_unicable_group) lug_link;
  uint16_t                             lug_group_id;
  tvh_mutex_t                          lug_lock;       /* per-group lock for command serialization */
  tvhlog_limit_t                       lug_nomaster_log; /* the warnings about its master */
};

typedef TAILQ_HEAD(,linuxdvb_unicable_group) linuxdvb_unicable_group_list_t;

/*
 * Classes
 */

extern const idclass_t linuxdvb_adapter_class;
extern const idclass_t linuxdvb_ca_class;

/* each frontend of each linuxdvb adapter: lfe, with th and la as the
 * variables of the adapter loop (break and continue act on the frontends
 * of one adapter, as in two loops written out) */
#define LINUXDVB_FOREACH_FRONTEND(th, la, lfe) \
  LIST_FOREACH(th, &tvh_hardware, th_link) \
    if (!idnode_is_instance(&(th)->th_id, &linuxdvb_adapter_class) || \
        ((la) = (linuxdvb_adapter_t *)(th)) == NULL) {} else \
      LIST_FOREACH(lfe, &(la)->la_frontends, lfe_link)

extern const idclass_t linuxdvb_frontend_dvbt_class;
extern const idclass_t linuxdvb_frontend_class;
extern const idclass_t linuxdvb_frontend_dvbs_class;
extern const idclass_t linuxdvb_frontend_dvbs_slave_class;
extern const idclass_t linuxdvb_frontend_dvbc_class;
extern const idclass_t linuxdvb_frontend_atsc_t_class;
extern const idclass_t linuxdvb_frontend_atsc_c_class;
extern const idclass_t linuxdvb_frontend_isdb_t_class;
extern const idclass_t linuxdvb_frontend_isdb_c_class;
extern const idclass_t linuxdvb_frontend_isdb_s_class;
extern const idclass_t linuxdvb_frontend_dab_class;

extern const idclass_t linuxdvb_lnb_class;
extern const idclass_t linuxdvb_rotor_class;
extern const idclass_t linuxdvb_rotor_gotox_class;
extern const idclass_t linuxdvb_rotor_usals_class;
extern const idclass_t linuxdvb_en50494_class;
extern const idclass_t linuxdvb_switch_class;
extern const idclass_t linuxdvb_diseqc_class;

extern const idclass_t linuxdvb_satconf_class;
extern const idclass_t linuxdvb_satconf_lnbonly_class;
extern const idclass_t linuxdvb_satconf_2port_class;
extern const idclass_t linuxdvb_satconf_4port_class;
extern const idclass_t linuxdvb_satconf_en50494_class;
extern const idclass_t linuxdvb_satconf_advanced_class;
extern const idclass_t linuxdvb_satconf_ele_class;

/*
 * Methods
 */
  
#define LINUXDVB_SUBSYS_FE  0x01
#define LINUXDVB_SUBSYS_DVR 0x02

void linuxdvb_adapter_init ( void );

void linuxdvb_adapter_done ( void );

static inline void linuxdvb_adapter_changed ( linuxdvb_adapter_t *la )
  { idnode_changed(&la->th_id); }

int  linuxdvb_adapter_current_weight ( linuxdvb_adapter_t *la );

const void *linuxdvb_frontend_class_active_get ( void *obj );

/* ext_info: what FE_GET_EXTENDED_INFO told of the device (Neumo driver),
 * NULL without it */
struct dvb_frontend_extended_info;
linuxdvb_frontend_t *
linuxdvb_frontend_create
  ( htsmsg_t *conf, linuxdvb_adapter_t *la, int number,
    const char *fe_path, const char *dmx_path, const char *dvr_path,
    dvb_fe_type_t type, const char *name, int8_t rf_input,
    const struct dvb_frontend_extended_info *ext_info );

void linuxdvb_frontend_save ( linuxdvb_frontend_t *lfe, htsmsg_t *m );

void linuxdvb_frontend_destroy ( linuxdvb_frontend_t *lfe );

void linuxdvb_frontend_add_network
  ( linuxdvb_frontend_t *lfe, linuxdvb_network_t *net );

int linuxdvb_frontend_clear
  ( linuxdvb_frontend_t *lfe, mpegts_mux_instance_t *mmi );
int linuxdvb_frontend_tune0
  ( linuxdvb_frontend_t *lfe, mpegts_mux_instance_t *mmi, uint32_t freq );
int linuxdvb_frontend_tune1
  ( linuxdvb_frontend_t *lfe, mpegts_mux_instance_t *mmi, uint32_t freq );

int linuxdvb2tvh_delsys ( int delsys );

#if ENABLE_LINUXDVB_CA

linuxdvb_transport_t *
linuxdvb_transport_create( linuxdvb_adapter_t *la, int number, int slots,
                           const char *ca_path, const char *ci_path );
void linuxdvb_transport_destroy( linuxdvb_transport_t *lcat );
void linuxdvb_transport_save( linuxdvb_transport_t *lcat, htsmsg_t *m );

linuxdvb_ca_t * linuxdvb_ca_create
  ( htsmsg_t *conf, linuxdvb_transport_t *lcat, int slotnum );

void linuxdvb_ca_enqueue_capmt
  (linuxdvb_ca_t *lca, const uint8_t *capmt, size_t capmtlen, int descramble);

void linuxdvb_ca_init(void);
void linuxdvb_ca_done(void);

#endif

#if ENABLE_DDCI

linuxdvb_ddci_t *
linuxdvb_ddci_create ( linuxdvb_transport_t *lcat, const char *ci_path);
void
linuxdvb_ddci_destroy ( linuxdvb_ddci_t *lddci );
int
linuxdvb_ddci_open ( linuxdvb_ddci_t *lddci );
void
linuxdvb_ddci_close ( linuxdvb_ddci_t *lddci );
void
linuxdvb_ddci_put ( linuxdvb_ddci_t *lddci, service_t *t,
                    const uint8_t *tsb, int len );
void
linuxdvb_ddci_assign ( linuxdvb_ddci_t *lddci, service_t *t );
void
linuxdvb_ddci_unassign ( linuxdvb_ddci_t *lddci, service_t *t );
/* return 0, if ddci can be assigned to the given service */
int
linuxdvb_ddci_do_not_assign ( linuxdvb_ddci_t *lddci, service_t *t, int multi );
#endif

/*
 * Diseqc gear
 */
linuxdvb_diseqc_t *linuxdvb_diseqc_create0
  ( linuxdvb_diseqc_t *ld, const char *uuid, const idclass_t *idc,
    htsmsg_t *conf, const char *type, linuxdvb_satconf_ele_t *parent );

void linuxdvb_diseqc_destroy ( linuxdvb_diseqc_t *ld );

#define linuxdvb_diseqc_create(_d, _u, _c, _t, _p)\
  linuxdvb_diseqc_create0(tvh_calloc(1, sizeof(struct _d)),\
                                 _u, &_d##_class, _c, _t, _p)
  
linuxdvb_lnb_t    *linuxdvb_lnb_create0
  ( const char *name, htsmsg_t *conf, linuxdvb_satconf_ele_t *ls );
linuxdvb_diseqc_t *linuxdvb_switch_create0
  ( const char *name, htsmsg_t *conf, linuxdvb_satconf_ele_t *ls, int c, int u );
linuxdvb_diseqc_t *linuxdvb_rotor_create0
  ( const char *name, htsmsg_t *conf, linuxdvb_satconf_ele_t *ls );

#define UNICABLE_I_NAME       "Unicable I (EN50494)"
#define UNICABLE_II_NAME      "Unicable II (EN50607)"

linuxdvb_diseqc_t *linuxdvb_en50494_create0
  ( const char *name, htsmsg_t *conf, linuxdvb_satconf_ele_t *ls, int port );

void linuxdvb_lnb_destroy     ( linuxdvb_lnb_t *lnb );
/* a polarizer command still to answer is not waited for any more */
void linuxdvb_lnb_polarizer_cancel ( linuxdvb_lnb_t *lnb );
void linuxdvb_switch_destroy  ( linuxdvb_diseqc_t *ld );
void linuxdvb_rotor_destroy   ( linuxdvb_diseqc_t *ld );
int linuxdvb_rotor_positioned ( linuxdvb_diseqc_t *ld, linuxdvb_satconf_t *lsp );
/* ... it should be there by now, but the external command has not confirmed it */
int linuxdvb_rotor_unconfirmed ( linuxdvb_diseqc_t *ld, linuxdvb_satconf_t *lsp );
/* the external rotor command of the satconf started for the position of
 * this rotor has not answered yet */
int linuxdvb_rotor_extcmd_pending ( linuxdvb_diseqc_t *ld, linuxdvb_satconf_t *lsp );
int linuxdvb_rotor_ext_where ( const char *cmd );
int linuxdvb_rotor_ext_slot ( linuxdvb_diseqc_t *ld );
void linuxdvb_rotor_ext_seen ( linuxdvb_satconf_t *ls, int slot );
/* ... it is no longer waited for, and it is not known where the dish stops
 * (unless the command only had to confirm that the dish is where it should
 * be) */
void linuxdvb_rotor_extcmd_cancel ( linuxdvb_satconf_t *lsp );
void linuxdvb_en50494_destroy ( linuxdvb_diseqc_t *ld );

htsmsg_t *linuxdvb_lnb_list     ( void *o, const char *lang );
htsmsg_t *linuxdvb_switch_list  ( void *o, const char *lang );
htsmsg_t *linuxdvb_rotor_list   ( void *o, const char *lang );
htsmsg_t *linuxdvb_en50494_list ( void *o, const char *lang );

htsmsg_t *linuxdvb_en50494_id_list    ( void *o, const char *lang );
htsmsg_t *linuxdvb_en50607_id_list    ( void *o, const char *lang );
htsmsg_t *linuxdvb_en50494_pin_list   ( void *o, const char *lang );
htsmsg_t *linuxdvb_en50494_group_list ( void *o, const char *lang );

static inline int linuxdvb_unicable_is_en50607( const char *str )
  { return str && strcmp(str, UNICABLE_II_NAME) == 0; }
static inline int linuxdvb_unicable_is_en50494( const char *str )
  { return !linuxdvb_unicable_is_en50607(str); }

void linuxdvb_en50494_init (void);
void linuxdvb_en50494_done (void);
/* lfe is the master of a Unicable group a slave in use may live on */
int linuxdvb_unicable_master_needed ( linuxdvb_frontend_t *lfe );

int linuxdvb_diseqc_raw_send (int fd, int len, ...);
int
linuxdvb_diseqc_send
  (int fd, uint8_t framing, uint8_t addr, uint8_t cmd, int len, ...);
int linuxdvb_diseqc_set_volt ( linuxdvb_satconf_t *ls, int volt );
/* as linuxdvb_diseqc_set_volt(), a result of the driver (> 0) as it is */
int linuxdvb_diseqc_set_volt2 ( linuxdvb_satconf_t *ls, int volt );

/*
 * Satconf
 */
void linuxdvb_satconf_save ( linuxdvb_satconf_t *ls, htsmsg_t *m );

linuxdvb_satconf_ele_t *linuxdvb_satconf_ele_create0
  (const char *uuid, htsmsg_t *conf, linuxdvb_satconf_t *ls);

void linuxdvb_satconf_ele_destroy ( linuxdvb_satconf_ele_t *ls );

/* from now on it is not known where the dish of the satconf stands */
void linuxdvb_satconf_rotor_unknown ( linuxdvb_satconf_t *ls );

htsmsg_t *linuxdvb_satconf_type_list ( void *o, const char *lang );

linuxdvb_satconf_t *linuxdvb_satconf_create
  ( linuxdvb_frontend_t *lfe, htsmsg_t *conf );

void linuxdvb_satconf_destroy ( linuxdvb_satconf_t *ls, int delconf );

/* the (enabled) element a mux is tuned through by a way; MM_PATH_NONE: that
 * of the way of its tune (mm_path_tune), else the one chosen for it, where
 * the satconf has both ways */
linuxdvb_satconf_ele_t *linuxdvb_satconf_find_ele
  ( linuxdvb_satconf_t *ls, mpegts_mux_t *mux, int path );

/*
 * The way to a transponder (linuxdvb_path.c)
 */
#define LINUXDVB_PATH_NOLOCK  600   /* seconds a way counts as failed after a failed tune */
#define LINUXDVB_PATH_JUST    10    /* if both ways have failed, the one that failed last is avoided
                                     * for this many seconds: a client whose tune failed starts the
                                     * next one within that time */
/* seconds without a lock after which a tune that had one counts as failed.
 * A client leaves some 5 to 10 seconds after the data stopped */
#define LINUXDVB_LOST_LOCK    3
/* A tune that never had a lock counts as failed this many seconds before its
 * grace time is over. A client is given that time from the start of the mux,
 * but the search for the carrier begins only after the DiSEqC commands, which
 * may have to wait for the RF input. */
#define LINUXDVB_TUNE_LATE    3
/* the rotor is free for standing in: what uses its RF input or its tuner
 * at another mux weighs less (background work: keep, idle and scheduled
 * scans, EPG grabs, muxes kept warm) */
#define LINUXDVB_ROTOR_BUSY   SUBSCRIPTION_PRIO_SCAN_INIT

/* how good a way is for a mux, the lower the better */
enum {
  LINUXDVB_PATH_GOOD,       /* nothing against it (it may be untried) */
  LINUXDVB_PATH_BAD_DATA,   /* its data had errors (dvb_mux_path_bad_data) */
  LINUXDVB_PATH_NO_SIGNAL,  /* the last scan through it failed, or a tune did in
                             * the last minutes */
};
int linuxdvb_path_rank ( const mpegts_mux_t *mm, int path );
/* the way chosen for a mux both reach: the better one, and the fixed dish
 * where they are alike. If both have bad data, the C/N decides
 * (dvb_mux_path_cn_better). If neither has a signal, the one that failed a
 * moment ago goes last, and otherwise the one that is known to receive the
 * mux goes first */
int linuxdvb_path_default ( const mpegts_mux_t *mm );
int linuxdvb_path_of_ele ( const linuxdvb_satconf_ele_t *lse );
/* the way a subscription takes through a tuner: the one it asks for (-1:
 * the tuner has not that way), that of the mux tuned there already, its only
 * one, or - a satconf with an element of each way - the fixed dish for
 * background work and the way chosen for the mux for a client. A client
 * that cannot have the RF input for that way takes the one the input is set
 * up through, if that one receives the mux (linuxdvb_frontend_rf_input_path) */
int linuxdvb_path_intended ( mpegts_input_t *mi, mpegts_mux_t *mm, int flags, int weight );
/* whether a tuner may take the mux by that way (MI_IS_ENABLED_*), and
 * *fallback: it is the rotor standing in for a fixed dish that is as good -
 * only while it is free, and for a client only: background work (a scan, a
 * probe, an EPG grab) stays with the fixed dish, a scan through the rotor
 * asks for that way. Background work that asks for no way gets the fixed
 * dish only where that is known to receive the mux, else no tuner. A mux
 * tuned here through the way is joined; a client that takes the better way
 * instead (linuxdvb_path_join_ok) gets this tuner only if the tune ends
 * for it and no other tuner is free for that way. A subscription that asks
 * for the way the mux is not tuned through has no tuner (retry) until that
 * tune is let go, or ends for it: background work that weighs less */
int linuxdvb_path_check
  ( mpegts_input_t *mi, mpegts_mux_t *mm, int flags, int weight, int path, int *fallback );
/* whether a subscription joins the tune of mm through its way (mi_join_ok).
 * A client does not join while the other way is better and free, unless it
 * asks for the way of the tune or never moves a dish (0). One that asks
 * for the other way never joins (-1) */
int linuxdvb_path_join_ok ( mpegts_input_t *mi, mpegts_mux_t *mm, int flags, int weight );
/* the way in which this tuner would receive mm for a subscription, if both ways
 * reach the position of mm (mi_tune_path). *later is set if the other one is
 * preferred. A tuner of the preferred way goes first */
int linuxdvb_path_next
  ( mpegts_input_t *mi, mpegts_mux_t *mm, int flags, int weight, int *later );
/* a tune through the way ended before the demodulator could look for the
 * carrier: the rotor did not turn, a DiSEqC command failed or the RF input
 * stayed busy. The way counts as failed for a while, as after a tune without
 * a lock */
void linuxdvb_path_tune_failed ( mpegts_mux_instance_t *mmi, int path );
/* the data through the way of the tune of mm on lfe are bad just now: its
 * clients take the other way, where that one is better and free. The tune
 * ends in it (global_lock alone) */
void linuxdvb_path_move ( linuxdvb_frontend_t *lfe, mpegts_mux_t *mm, int path );

/* the MODCODs of a carrier (Neumo driver) are read so many seconds after
 * a tune, then every so many while it receives */
#define LINUXDVB_MODCOD_FIRST 3
#define LINUXDVB_MODCOD_EVERY 10
/* the C/N of a tune counts from so many seconds after the demodulator found
 * the carrier (its estimate settles) */
#define LINUXDVB_CN_SETTLE    1
/* ... a start of the mux this long without a carrier tells "no carrier" */
#define LINUXDVB_CN_NOCARRIER 8
/* the C/N the stid135 tells while its demodulator has no definite lock (a
 * placeholder, FE_STiD135_CarrierGetQuality: -10 dB): no estimate, 0.001 dB */
#define LINUXDVB_CN_NONE      (-10000)
int linuxdvb_satconf_get_path
  ( linuxdvb_satconf_t *ls, mpegts_mux_t *mm );
int linuxdvb_satconf_get_priority
  ( linuxdvb_satconf_t *ls, mpegts_mux_t *mm );

int linuxdvb_satconf_get_grace
  ( linuxdvb_satconf_t *ls, mpegts_mux_t *mm, int nomove );

int linuxdvb_satconf_dish_elsewhere
  ( linuxdvb_satconf_t *ls, mpegts_mux_t *mm, int path );

int linuxdvb_satconf_lnb_freq
  ( linuxdvb_satconf_t *ls, mpegts_mux_instance_t *mmi );

void linuxdvb_satconf_post_stop_mux( linuxdvb_satconf_t *ls );

/* the DiSEqC wait of a mux that stopped is over (the rotor arrived): what
 * the frontend kept open for it may be closed (Neumo) */
void linuxdvb_frontend_diseqc_done ( linuxdvb_frontend_t *lfe );

int linuxdvb_satconf_power_save( linuxdvb_satconf_t *ls );

int linuxdvb_satconf_start_mux
  ( linuxdvb_satconf_t *ls, mpegts_mux_instance_t *mmi, int skip_diseqc );

/* the LNB setting of ls (its mux running) fits mm, tuned through the way
 * path (MM_PATH_*: the way the tune of mm takes - MM_PATH_NONE: the way it
 * is tuned through or chosen for it; < 0: none, no fit) */
int linuxdvb_satconf_match_mux
  ( linuxdvb_satconf_t *ls, mpegts_mux_t *mm, int path );

int linuxdvb_satconf_start ( linuxdvb_satconf_t *ls, int delay, int vol );

void linuxdvb_satconf_reset ( linuxdvb_satconf_t *ls );

static inline int linuxdvb_satconf_fe_fd ( linuxdvb_satconf_t *ls )
  { return ((linuxdvb_frontend_t *)(ls->ls_drive ?: ls->ls_frontend))->lfe_fe_fd; }

/* the tuner a pending DiSEqC wait of the satconf was sent through, NULL
 * without a wait. Its device feeds the LNB - and a rotor on its way - until
 * the wait is over, also when the mux of the wait has stopped: it stays open
 * that long (linuxdvb_frontend_demod_close). The satconf's own tuner, or a
 * slave that set a free RF input up */
static inline linuxdvb_frontend_t *linuxdvb_satconf_wait_fe ( linuxdvb_satconf_t *ls )
  { return ls->ls_active_diseqc ? (linuxdvb_frontend_t *)(ls->ls_diseqc_fe ?: ls->ls_frontend) : NULL; }

/* a wait a stopped mux left ends because the device it was sent through
 * goes, or the path is set up through another tuner now */
void linuxdvb_satconf_wait_feed_lost ( linuxdvb_satconf_t *ls );
void linuxdvb_rotor_feed_lost ( linuxdvb_diseqc_t *ld, linuxdvb_satconf_t *lsp );
/* ... and the device of that tuner, kept open for the wait, closes when
 * its demod is idle */
void linuxdvb_frontend_wait_close ( linuxdvb_frontend_t *lfe );

/* the frequencies the tuner tunes (FE_GET_INFO, read once): 1 and *min,
 * *max; 0 not known */
int linuxdvb_frontend_range ( linuxdvb_frontend_t *lfe, uint32_t *min, uint32_t *max );

/*
 * FE_SET_PROPERTY and FE_GET_PROPERTY. The headers of the Neumo driver give
 * them numbers of their own; a kernel without its DVB core knows only the
 * standard ones, which these headers call DVB_API_FE_SET_PROPERTY and
 * DVB_API_FE_GET_PROPERTY (the properties have the same layout). So a build
 * with these headers takes the number by frontend - neumo: it answered
 * FE_GET_EXTENDED_INFO (lfe_neumo_detected).
 */
#if ENABLE_LINUXDVB_NEUMO
#define linuxdvb_fe_set_property(fd, neumo, p) \
  ioctl(fd, (neumo) ? FE_SET_PROPERTY : DVB_API_FE_SET_PROPERTY, p)
#define linuxdvb_fe_get_property(fd, neumo, p) \
  ioctl(fd, (neumo) ? FE_GET_PROPERTY : DVB_API_FE_GET_PROPERTY, p)
#else
#define linuxdvb_fe_set_property(fd, neumo, p) \
  ((void)(neumo), ioctl(fd, FE_SET_PROPERTY, p))
#define linuxdvb_fe_get_property(fd, neumo, p) \
  ((void)(neumo), ioctl(fd, FE_GET_PROPERTY, p))
#endif

/* a tuner on an RF input of a Neumo card (a virtual frontend): the RF input,
 * not one of its tuners, is the master - the tuner that finds it free sets it
 * up, the others follow (the driver: reservations of the input) */
static inline int linuxdvb_frontend_rf_port ( linuxdvb_frontend_t *lfe )
  { return lfe->lfe_rf_input >= 0 && lfe->lfe_neumo_supported; }

/* lfe2 is a tuner on the RF input of lfe: the same input of the same card */
static inline int linuxdvb_frontend_same_rf_input
  ( linuxdvb_frontend_t *lfe, linuxdvb_frontend_t *lfe2 )
  { return linuxdvb_frontend_rf_port(lfe2) && lfe2->lfe_rf_input == lfe->lfe_rf_input &&
           lfe2->lfe_card_id == lfe->lfe_card_id; }

/* reserve the RF input of the tuner without controlling it (Neumo driver):
 * 0 = ok, -1 = failed */
int linuxdvb_frontend_rf_input_slave ( linuxdvb_frontend_t *lfe );

/* reserve the RF input of the tuner (FE_SET_RF_INPUT, after DTV_CLEAR) in
 * a mode of the driver, with Unicable or not: the driver's answer */
int linuxdvb_frontend_rf_input_set ( linuxdvb_frontend_t *lfe, int mode, int unicable );

/* reserve it to set the input up: the driver's answer; *again when an idle
 * demod still holds the input - closed now, the own reservation given back,
 * to be tried again (retry: the caller may) */
int linuxdvb_frontend_rf_input_reserve
  ( linuxdvb_frontend_t *lfe, int unicable, int retry, int *again, int *closed );

/* close the idle demods still holding the RF input of the tuner (the driver
 * keeps a reservation until the device is closed); returns how many */
int linuxdvb_frontend_rf_input_release ( linuxdvb_frontend_t *lfe, int except_own );

/* the tuners of other demods that use the RF input of the tuner now */
int linuxdvb_frontend_rf_input_others ( linuxdvb_frontend_t *lfe );

/* a blindscan has the demod of the tuner, or its RF input alone */
int linuxdvb_frontend_blindscan_busy ( linuxdvb_frontend_t *lfe );

/* lfe and lfe2 are frontends of one demod (its devices are one) */
int linuxdvb_frontend_same_demod
  ( linuxdvb_frontend_t *lfe, linuxdvb_frontend_t *lfe2 );

/* lfe2 listens to the cable of lfe: a tuner on its RF input (a Neumo card
 * with several), or - tuners that have no RF input to choose - its master
 * or slave tuner, or a slave of its master */
int linuxdvb_frontend_shares_input
  ( linuxdvb_frontend_t *lfe, linuxdvb_frontend_t *lfe2 );

/* the seconds a blind tune of a blindscan has to lock on the tuner (the
 * setting of its master for a slave); global_lock */
#define LINUXDVB_BLIND_WAIT 6
#define LINUXDVB_SPECTRUM_WAIT 60
int linuxdvb_frontend_blind_wait ( linuxdvb_frontend_t *lfe );

/* the tuner gives its own reservation of the RF input back (its devices
 * close, the driver frees it when the frontend thread sleeps) / opens its
 * device again for the next try */
void linuxdvb_frontend_rf_input_drop ( linuxdvb_frontend_t *lfe );
int  linuxdvb_frontend_rf_input_reopen ( linuxdvb_frontend_t *lfe );

/* the satconf a tuner tunes with: a slave has that of its master */
linuxdvb_satconf_t *linuxdvb_frontend_rf_satconf ( linuxdvb_frontend_t *lfe );
/* the way the RF input of the tuner is set up through, if a subscription
 * of this weight cannot take the input (what uses it weighs as much or
 * more) but can join it for mm as it stands, with the same element, band
 * and polarisation. MM_PATH_NONE otherwise, and while the input is being
 * set up */
int linuxdvb_frontend_rf_input_path
  ( linuxdvb_frontend_t *lfe, mpegts_mux_t *mm, int flags, int weight );
/* the way the tuner receives a mux through (MM_PATH_*) */
int linuxdvb_frontend_get_path ( mpegts_input_t *mi, mpegts_mux_t *mm );
/* whether the tuner can take the mux at all now (MI_IS_ENABLED_*): it is on,
 * its device is there and gives what the mux needs, and neither a blindscan
 * has it nor a setup for something that weighs as much. What it or its RF
 * input are used for otherwise is not looked at */
int linuxdvb_frontend_usable
  ( linuxdvb_frontend_t *lfe, mpegts_mux_t *mm, int flags, int weight );
/* whether what lfe2 receives keeps mm off the tuner lfe (the same one, its
 * demodulator, its RF input) through a way: it weighs limit or more, and
 * the input as it is set up does not suit mm. The tune of mm itself, which
 * is about to end, does not count */
int linuxdvb_frontend_blocks
  ( linuxdvb_frontend_t *lfe2, linuxdvb_frontend_t *lfe, mpegts_mux_t *mm, int path, int limit );
/* an element of the satconf is switched off: what is tuned through it ends */
void linuxdvb_frontend_ele_gone ( linuxdvb_satconf_t *ls, linuxdvb_satconf_ele_t *lse );

/* a tuner of another demod with this satconf (own: the satconf of the tuner
 * that would join it) can be joined on its RF input for mm through the way
 * path (as linuxdvb_satconf_match_mux) */
int linuxdvb_satconf_rf_input_fits
  ( linuxdvb_satconf_t *ls, linuxdvb_satconf_t *own, mpegts_mux_t *mm, int path );
#if ENABLE_LINUXDVB_NEUMO
int linuxdvb_frontend_blindscan_open ( linuxdvb_frontend_t *lfe );
void linuxdvb_frontend_blindscan_close ( linuxdvb_frontend_t *lfe, int rf_input );
/* the second tuner of a live view of a blindscan: gives its demod back, and
 * what it locked to (its search has ended) */
void linuxdvb_frontend_live_close ( linuxdvb_frontend_t *lfe );
int linuxdvb_frontend_live_found
  ( linuxdvb_frontend_t *lfe, char *buf, size_t len, uint32_t *sr, uint32_t *ifreq );

/* where a blindscan stands in the RF path of its element, between two
 * calls of the functions below (it waits without global_lock in between);
 * zero for a new path */
typedef struct linuxdvb_blindscan_path {
  int rf_done;                 /* the RF input is reserved */
  int rf_tries;                /* ... was busy this often */
  int started;                 /* the first commands have been sent (for the
                                  rotor: a wait that a stopped mux left has been
                                  ended) */
  int idx;                     /* the DiSEqC device to go on with */
  int tries;                   /* ... called this often, its command has not answered */
} linuxdvb_blindscan_path_t;

/* For a blindscan, from its thread with global_lock (the frontend is
 * reserved for it). The rotor of its element is sent to its position
 * before the first slice: the ms to wait, *again when the function is to
 * be called again after them; _rotor_done when the dish is there */
int linuxdvb_satconf_blindscan_rotor
  ( linuxdvb_satconf_ele_t *lse, linuxdvb_frontend_t *lfe,
    linuxdvb_blindscan_path_t *st, int *again );
void linuxdvb_satconf_blindscan_rotor_done ( linuxdvb_satconf_ele_t *lse );
/* ... a live view leaves the dish where it stands (with global_lock): it
 * begins without the move, where the dish stands is not known from then on */
void linuxdvb_satconf_blindscan_stay ( linuxdvb_satconf_ele_t *lse, linuxdvb_frontend_t *lfe );
/* the RF path of a satconf element for a frequency and polarisation (RF
 * input, DiSEqC switch or Unicable command, voltage, tone) as a tune sets it
 * up, without tuning: 0 with the frequency to give the demodulator (kHz) in
 * *ifreq, -1, or the ms after which to call it again */
int linuxdvb_satconf_blindscan_path
  ( linuxdvb_satconf_ele_t *lse, linuxdvb_frontend_t *lfe,
    uint32_t freq, int vertical, uint32_t *ifreq, linuxdvb_blindscan_path_t *st );
/* the blindscan gives the tuner back */
void linuxdvb_satconf_blindscan_end ( linuxdvb_satconf_t *ls );
uint32_t linuxdvb_satconf_blindscan_if
  ( linuxdvb_satconf_ele_t *lse, uint32_t freq, int vertical, int *band );
int linuxdvb_satconf_blindscan_ele_dir
  ( linuxdvb_satconf_ele_t *lse, uint32_t f, int vertical );
int linuxdvb_satconf_blindscan_dir ( linuxdvb_satconf_t *ls, mpegts_mux_t *mm );
uint32_t linuxdvb_satconf_blindscan_ele_ref
  ( linuxdvb_satconf_ele_t *lse, uint32_t f, int vertical );
uint32_t linuxdvb_satconf_blindscan_ref ( linuxdvb_satconf_t *ls, mpegts_mux_t *mm );

/* LNB alignment. The first two functions read and set the correction of the
 * local oscillator that an LNB uses for a band (lnb_band(): 0 low, 1 high); all
 * frequencies are in kHz. The next two tell whether two switch settings select
 * the same input and whether two satconf elements use the same LNB. The last one
 * sets the correction at every element that uses the same LNB as lse and returns
 * the number of these elements; it is called with global_lock held. */
int  linuxdvb_lnb_lo ( const linuxdvb_lnb_t *l, int band, int *corr );
void linuxdvb_lnb_set_corr ( linuxdvb_lnb_t *l, int band, int corr );
int  linuxdvb_switch_same ( const linuxdvb_diseqc_t *a, const linuxdvb_diseqc_t *b );
int  linuxdvb_satconf_same_lnb
  ( const linuxdvb_satconf_ele_t *a, const linuxdvb_satconf_ele_t *b );
int  linuxdvb_satconf_set_lnb_corr ( linuxdvb_satconf_ele_t *lse, int band, int corr );

/* a frontend goes away: its blindscan ends first (global_lock) */
void linuxdvb_blindscan_frontend_gone ( linuxdvb_frontend_t *lfe );
#endif

#endif /* __TVH_LINUXDVB_PRIVATE_H__ */
