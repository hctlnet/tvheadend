/*
 *  Tvheadend - TS file input system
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

#ifndef __TVH_MPEGTS_H__
#define __TVH_MPEGTS_H__

#ifndef __TVH_INPUT_H__
#error "Use header file input.h not input/mpegts.h"
#endif

#include "atomic.h"
#include "tprofile.h"
#include "sbuf.h"
#include "input.h"
#include "service.h"
#include "mpegts/dvb.h"
#include "subscriptions.h"

#define MPEGTS_ONID_NONE        0x10000
#define MPEGTS_TSID_NONE        0x10000
#define MPEGTS_FULLMUX_PID      0x2000
#define MPEGTS_TABLES_PID       0x2001
#define MPEGTS_PID_NONE         0xFFFF

/* Types */
typedef struct mpegts_apid          mpegts_apid_t;
typedef struct mpegts_apids         mpegts_apids_t;
typedef struct mpegts_table         mpegts_table_t;
typedef struct mpegts_network       mpegts_network_t;
typedef struct mpegts_mux           mpegts_mux_t;
typedef struct mpegts_service       mpegts_service_t;
typedef struct mpegts_mux_instance  mpegts_mux_instance_t;
typedef struct mpegts_mux_sub       mpegts_mux_sub_t;
typedef struct mpegts_input         mpegts_input_t;
typedef struct mpegts_table_feed    mpegts_table_feed_t;
typedef struct mpegts_network_link  mpegts_network_link_t;
typedef struct mpegts_packet        mpegts_packet_t;
typedef struct mpegts_pcr           mpegts_pcr_t;
typedef struct mpegts_buffer        mpegts_buffer_t;

/* Lists */
typedef LIST_HEAD (,mpegts_network)             mpegts_network_list_t;
typedef LIST_HEAD (,mpegts_input)               mpegts_input_list_t;
typedef TAILQ_HEAD(mpegts_mux_queue,mpegts_mux) mpegts_mux_queue_t;
typedef LIST_HEAD (,mpegts_mux)                 mpegts_mux_list_t;
typedef LIST_HEAD (,mpegts_network_link)        mpegts_network_link_list_t;
typedef TAILQ_HEAD(mpegts_table_feed_queue, mpegts_table_feed)
                                                mpegts_table_feed_queue_t;

/* Classes */
extern const idclass_t mpegts_network_class;
extern const idclass_t mpegts_mux_class;
extern const idclass_t mpegts_mux_instance_class;
extern const idclass_t mpegts_service_class;
extern const idclass_t mpegts_service_raw_class;
extern const idclass_t mpegts_input_class;

/* **************************************************************************
 * Setup / Tear down
 * *************************************************************************/

void mpegts_init ( int linuxdvb_mask, int nosatip, str_list_t *satip_client,
                   str_list_t *tsfiles, int tstuners );
void mpegts_done ( void );

/* **************************************************************************
 * PIDs
 * *************************************************************************/

struct mpegts_apid {
  uint16_t pid;
  uint16_t weight;
};

struct mpegts_apids {
  mpegts_apid_t *pids;
  int alloc;
  int count;
  int all;
  int sorted;
};

int mpegts_pid_init ( mpegts_apids_t *pids );
void mpegts_pid_done ( mpegts_apids_t *pids );
mpegts_apids_t *mpegts_pid_alloc ( void );
void mpegts_pid_destroy ( mpegts_apids_t **pids );
void mpegts_pid_reset ( mpegts_apids_t *pids );
int mpegts_pid_add ( mpegts_apids_t *pids, uint16_t pid, uint16_t weight );
int mpegts_pid_add_group ( mpegts_apids_t *pids, mpegts_apids_t *vals );
int mpegts_pid_del ( mpegts_apids_t *pids, uint16_t pid, uint16_t weight );
int mpegts_pid_del_group ( mpegts_apids_t *pids, mpegts_apids_t *vals );
int mpegts_pid_find_windex ( mpegts_apids_t *pids, uint16_t pid, uint16_t weight );
int mpegts_pid_find_rindex ( mpegts_apids_t *pids, uint16_t pid );
static inline int mpegts_pid_wexists ( mpegts_apids_t *pids, uint16_t pid, uint16_t weight )
  { return pids && (pids->all || mpegts_pid_find_windex(pids, pid, weight) >= 0); }
static inline int mpegts_pid_rexists ( mpegts_apids_t *pids, uint16_t pid )
  { return pids && (pids->all || mpegts_pid_find_rindex(pids, pid) >= 0); }
int mpegts_pid_copy ( mpegts_apids_t *dst, mpegts_apids_t *src );
int mpegts_pid_cmp ( mpegts_apids_t *a, mpegts_apids_t *b );
int mpegts_pid_compare ( mpegts_apids_t *dst, mpegts_apids_t *src,
                         mpegts_apids_t *add, mpegts_apids_t *del );
int mpegts_pid_compare_weight ( mpegts_apids_t *dst, mpegts_apids_t *src,
                                mpegts_apids_t *add, mpegts_apids_t *del );
int mpegts_pid_weighted ( mpegts_apids_t *dst, mpegts_apids_t *src, int limit, int mweight );
int mpegts_pid_dump ( mpegts_apids_t *pids, char *buf, int len, int wflag, int raw );

/* **************************************************************************
 * Data / SI processing
 * *************************************************************************/

struct mpegts_packet
{
  TAILQ_ENTRY(mpegts_packet)  mp_link;
  size_t                      mp_len;
  mpegts_mux_t               *mp_mux;
  uint8_t                     mp_cc_restart;
  uint8_t                     mp_gap;     /* data before these packets have been
                                           * lost, because this computer was too
                                           * slow */
  uint8_t                     mp_data[0];
};

struct mpegts_pcr {
  int64_t  pcr_first;
  int64_t  pcr_last;
  uint16_t pcr_pid;
};

#define MPEGTS_DATA_CC_RESTART		(1<<0)
#define MPEGTS_DATA_REMOVE_SCRAMBLED	(1<<1)
#define MPEGTS_DATA_NO_HOLD		(1<<2)  /* the caller holds a slow stream back itself */

typedef int (*mpegts_table_callback_t)
  ( mpegts_table_t*, const uint8_t *buf, int len, int tableid );

struct mpegts_table_mux_cb
{
  int tag;
  int (*cb) ( mpegts_table_t*, mpegts_mux_t *mm, uint16_t nbid,
              const uint8_t dtag, const uint8_t *dptr, int dlen );
};

typedef struct mpegts_pid_sub
{
  RB_ENTRY(mpegts_pid_sub) mps_link;
  LIST_ENTRY(mpegts_pid_sub) mps_raw_link;
  LIST_ENTRY(mpegts_pid_sub) mps_svcraw_link;
#define MPS_NONE         0x00
#define MPS_ALL          0x01
#define MPS_RAW          0x02
#define MPS_STREAM       0x04
#define MPS_SERVICE      0x08
#define MPS_TABLE        0x10
#define MPS_FTABLE       0x20
#define MPS_TABLES       0x40
#define MPS_NOPOSTDEMUX  0x80
  int   mps_type;
#if ENABLE_DVBBUFFER
  int   mps_backlog;   /* opened on a mux with a ring buffer: gets the ring
                          content first, no live data before (mi_output_lock) */
#endif
#define MPS_WEIGHT_PAT       1000
#define MPS_WEIGHT_CAT        999
#define MPS_WEIGHT_SDT        999
#define MPS_WEIGHT_NIT        999
#define MPS_WEIGHT_BAT        999
#define MPS_WEIGHT_VCT        999
#define MPS_WEIGHT_EIT        999
#define MPS_WEIGHT_ETT        999
#define MPS_WEIGHT_MGT        999
#define MPS_WEIGHT_PMT        998
#define MPS_WEIGHT_PCR        997
#define MPS_WEIGHT_CA         996
#define MPS_WEIGHT_VIDEO      900
#define MPS_WEIGHT_AUDIO      800
#define MPS_WEIGHT_SUBTITLE   700
#define MPS_WEIGHT_ESOTHER    500
#define MPS_WEIGHT_RAW        400
#define MPS_WEIGHT_NIT2       300
#define MPS_WEIGHT_SDT2       300
#define MPS_WEIGHT_ALLLIMIT   200 /* values under this limit does not switch */
                                  /* input to the unfiltered PIDs (all) mode */
#define MPS_WEIGHT_TDT        102
#define MPS_WEIGHT_STT        102
#define MPS_WEIGHT_PMT_SCAN   101
#define MPS_WEIGHT_HBBTV_SCAN 100
  int   mps_weight;
  void *mps_owner;
} mpegts_pid_sub_t;

typedef struct mpegts_pid
{
  int                      mp_pid;
  int                      mp_type; // mask for all subscribers
  int8_t                   mp_cc;       // the counter that comes next (-1: any)
  uint8_t                  mp_cc_twice; // the last packet was a repetition
  RB_HEAD(,mpegts_pid_sub) mp_subs; // subscribers to pid
  LIST_HEAD(,mpegts_pid_sub) mp_raw_subs;
  LIST_HEAD(,mpegts_pid_sub) mp_svc_subs;
  RB_ENTRY(mpegts_pid)     mp_link;
} mpegts_pid_t;

struct mpegts_table
{
  mpegts_psi_table_t;

  /**
   * Flags, must never be changed after creation.
   * We inspect it without holding global_lock
   */
  int mt_flags;

#define MT_CRC        0x0001
#define MT_FULL       0x0002
#define MT_QUICKREQ   0x0004
#define MT_FASTSWITCH 0x0008
#define MT_ONESHOT    0x0010
#define MT_RECORD     0x0020
#define MT_SKIPSUBS   0x0040
#define MT_SCANSUBS   0x0080
#define MT_FAST       0x0100
#define MT_SLOW       0x0200
#define MT_DEFER      0x0400

  /**
   * PID subscription weight
   */
  int mt_weight;

  /**
   * Cycle queue
   * Tables that did not get a fd or filter in hardware will end up here
   * waiting for any other table to be received so it can reuse that fd.
   * Only linked if fd == -1
   */
  TAILQ_ENTRY(mpegts_table) mt_pending_link;

  /**
   * File descriptor for filter
   */

  TAILQ_ENTRY(mpegts_table) mt_defer_link;
  mpegts_mux_t *mt_mux;

  void *mt_bat;
  mpegts_table_callback_t mt_callback;

  uint8_t mt_subscribed;
  uint8_t mt_scansubs;    /* MT_SCANSUBS: subscribed while a scan runs */
  uint8_t mt_defer_cmd;
  int     mt_backlog;      /* opened on a mux with a ring buffer: the ring
                              content pass it waits for / got (mm_backlog_gen),
                              0 = none */

#define MT_DEFER_OPEN_PID  1
#define MT_DEFER_CLOSE_PID 2

  int mt_working;

  int mt_count;

  int mt_id;
 
  int mt_destroyed; // Refcounting
  int mt_arefcount;
  uint32_t mt_priv;

  struct mpegts_table_mux_cb *mt_mux_cb;

  mpegts_service_t *mt_service;

  tprofile_t mt_profile;
  
  void (*mt_destroy) (mpegts_table_t *mt); // Allow customisable destroy hook
                                           // useful for dynamic allocation of
                                           // the opaque field
};

/**
 * When in raw mode we need to enqueue raw TS packet
 * to a different thread because we need to hold
 * global_lock when doing delivery of the tables
 */

struct mpegts_table_feed {
  TAILQ_ENTRY(mpegts_table_feed) mtf_link;
  uint8_t mtf_cc_restart;
  int mtf_len;
  int mtf_backlog;    /* mpegts_input_table_dispatch(): the tables it goes to */
  mpegts_mux_t *mtf_mux;
  uint8_t mtf_tsb[0];
};

#define MPEGTS_MTF_ALLOC_CHUNK (21*188)

/* **************************************************************************
 * Logical network
 * *************************************************************************/

typedef enum {
  MN_DISCOVERY_DISABLE = 0,
  MN_DISCOVERY_NEW     = 1,
  MN_DISCOVERY_CHANGE  = 2
} mpegts_discovery_t;

/* what becomes of a service that neither the PAT nor the SDT of the transport
 * stream of its mux lists any more (mpegts_mux_scan_unlisted) */
enum {
  MN_UNLISTED_DELETE  = 0,
  MN_UNLISTED_DISABLE = 1,
};

/* what a tune read of the transport stream's own tables (mm_own_tables), and
 * which of them list a service (s_dvb_own_listed) */
#define MM_OWN_PAT      0x01    /* the PAT, whole */
#define MM_OWN_SDT      0x02    /* the SDT actual, whole */
#define MM_OWN_CHANGED  0x04    /* the stream told another TSID or ONID than it did the last time */
#define MM_OWN_SDT_TSID 0x08    /* an SDT actual with the TSID of the PAT came */

/* which of these tables listed a service at the last scan that read both
 * whole (s_dvb_listed): kept, and shown - a service in the SDT only has no
 * PMT (a channel that is not on air), one in the PAT only no name */
enum {
  MS_LISTED_UNKNOWN = 0,        /* no such scan yet */
  MS_LISTED_NONE    = 1,        /* in neither (it is there as disabled, by the option of its network) */
  MS_LISTED_PAT     = 2,
  MS_LISTED_SDT     = 3,
  MS_LISTED_BOTH    = 4,
};

/* Network/Input linkage */
struct mpegts_network_link
{
  int                             mnl_mark;
  mpegts_input_t                  *mnl_input;
  mpegts_network_t                *mnl_network;
  LIST_ENTRY(mpegts_network_link) mnl_mn_link;
  LIST_ENTRY(mpegts_network_link) mnl_mi_link;
};

/* Network */
struct mpegts_network
{
  idnode_t                   mn_id;
  LIST_ENTRY(mpegts_network) mn_global_link;

  /*
   * Identification
   */
  char                    *mn_network_name;
  char                    *mn_provider_network_name;
  int                      mn_wizard;
  uint8_t                  mn_wizard_free;

  /*
   * Inputs
   */
  mpegts_network_link_list_t   mn_inputs;

  /*
   * Multiplexes
   */
  mpegts_mux_list_t       mn_muxes;

  /*
   * Scanning
   */
  mpegts_mux_queue_t mn_scan_pend;    // Pending muxes
  mpegts_mux_queue_t mn_scan_ipend;   // Pending muxes (idle)
  mpegts_mux_queue_t mn_scan_active;  // Active muxes
  mtimer_t           mn_scan_timer;   // Timer for activity
  int64_t            mn_scan_idle_after; // mono: no idle scan starts before this (a pause after each scan)
  mtimer_t           mn_bouquet_timer;

  /*
   * Functions
   */
  void              (*mn_delete)       (mpegts_network_t*, int delconf);
  void              (*mn_display_name) (mpegts_network_t*, char *buf, size_t len);
  int               (*mn_bouquet_source) (mpegts_network_t*, char *buf, size_t len);
  int               (*mn_bouquet_comment) (mpegts_network_t*, char *buf, size_t len);
  htsmsg_t *        (*mn_config_save)  (mpegts_network_t*, char *filename, size_t fsize);
  mpegts_mux_t*     (*mn_create_mux)
    (mpegts_network_t*, void *origin, uint32_t onid, uint32_t tsid,
     void *conf, int force);
  mpegts_service_t* (*mn_create_service)
    (mpegts_mux_t*, uint16_t sid, uint16_t pmt_pid);
  const idclass_t*  (*mn_mux_class)   (mpegts_network_t*);
  mpegts_mux_t *    (*mn_mux_create2) (mpegts_network_t *mn, htsmsg_t *conf);
  void              (*mn_scan)        (mpegts_network_t*);

  /*
   * Configuration
   */
  int      mn_enabled;
  uint16_t mn_nid;
  uint16_t mn_satip_source;
  int      mn_autodiscovery;
  int      mn_unlisted;      /* MN_UNLISTED_...: a service its transport stream lists no more */
  int      mn_submux_find;   /* a scan looks for the sub-muxes of a mux */
  int      mn_pmt_find;      /* ... and for the program maps of the services a PAT leaves out */
  int      mn_scrambled_ts_find; /* ... and through a scrambled service for a TS piped in a stream of it */
  int      mn_skipinitscan;
  int      mn_bouquet;
  int      mn_epgauto_default;
  char    *mn_charset;
  int      mn_idlescan;
  int      mn_ignore_chnum;
  int      mn_sid_chnum;
  int      mn_localtime;
  int      mn_satpos;
};

typedef enum mpegts_mux_scan_state
{
  MM_SCAN_STATE_IDLE,     // Nothing
  MM_SCAN_STATE_PEND,     // Queue'd pending scan
  MM_SCAN_STATE_IPEND,    // Queue'd pending scan - idle queue
  MM_SCAN_STATE_ACTIVE,   // Scan is active
} mpegts_mux_scan_state_t;

typedef enum mpegts_mux_scan_result
{
  MM_SCAN_NONE,
  MM_SCAN_OK,
  MM_SCAN_FAIL,
  MM_SCAN_PARTIAL,
  MM_SCAN_IGNORE,
} mpegts_mux_scan_result_t;

#define MM_SCAN_CHECK_OK(mm) \
  ((mm)->mm_scan_result == MM_SCAN_OK || (mm)->mm_scan_result == MM_SCAN_PARTIAL)

/* The way a satellite mux is received: through a fixed dish, or through a
 * dish a rotor turns. A position that both reach has one network, in the
 * satconf element of each way; the fixed one goes first. NONE: an input
 * that tells no way (not a satellite, no satconf element for the mux). */
typedef enum mpegts_path
{
  MM_PATH_NONE,
  MM_PATH_FIXED,
  MM_PATH_ROTOR,
} mpegts_path_t;
#define MM_PATHS 3

enum mpegts_mux_enable
{
  MM_IGNORE  = -1,
  MM_DISABLE =  0,
  MM_ENABLE  =  1,
};

enum mpegts_mux_epg_flag
{
  MM_EPG_DISABLE,
  MM_EPG_ENABLE,
  MM_EPG_FORCE,
  MM_EPG_MANUAL = 100,
  MM_EPG_DETECTED
};

enum mpegts_mux_ac3_flag
{
  MM_AC3_STANDARD,
  MM_AC3_PMT_06,
  MM_AC3_PMT_N05,
};

/* Multiplex */
struct mpegts_mux
{
  idnode_t mm_id;
  int      mm_refcount;

  /*
   * Identification
   */
  
  LIST_ENTRY(mpegts_mux)  mm_network_link;
  mpegts_network_t       *mm_network;
  char                   *mm_nicename;
  char                   *mm_provider_network_name;
  uint32_t                mm_onid;
  uint32_t                mm_tsid;
  uint32_t                mm_sdt_onid;      /* the ONID its own SDT told the last time, MPEGTS_ONID_NONE: none
                                             * yet (mm_onid is also what a NIT says of the mux) */
  uint32_t                mm_svc_tsid;      /* the IDs in its own PAT and SDT when a scan last updated its services */
  uint32_t                mm_svc_onid;      /* (mpegts_mux_scan_own_stream), ..._NONE if that never happened */
  int                     mm_svc_sure;      /* confirmed by a scan (0: taken from the last tune before the start) */
  time_t                  mm_svc_other;     /* since when we may be receiving another stream (0: we are not) */
  int                     mm_tsid_checks;
  int                     mm_own_tables;    /* MM_OWN_...: what this tune read of the stream's own PAT and SDT */
  int                     mm_own_pat_ver;   /* the versions the services were listed by, -1 none yet */
  int                     mm_own_sdt_ver;
  /* an SDT actual under another TSID than the PAT has (dvb_sdt_other_tsid):
   * the one that is looked at, what its sections named so far beside the
   * services of the PAT (those are marked: s_dvb_sdt_cand), and the one
   * that is taken as the SDT of the stream; MPEGTS_TSID_NONE none */
  uint32_t                mm_sdt_cand_tsid;
  int                     mm_sdt_cand_out;  /* services it named that the PAT has not */
  uint32_t                mm_sdt_alias_tsid;
  int                     mm_tsid_accept_zero_value;
  tvhlog_limit_t          mm_tsid_loglimit;
  int64_t                 mm_start_monoclock;
  time_t                  mm_created;
  /* a mux tvheadend made for itself and shows nowhere: the window of the
   * spectrum a radio is tuned to for the carriers in it (set by its class) */
  int                     mm_hidden;

  int                     mm_update_pids_flag;
  mtimer_t                mm_update_pids_timer;

  /*
   * Services
   */
  
  LIST_HEAD(,mpegts_service) mm_services;

  /*
   * Scanning
   */

  time_t                   mm_scan_first;   ///< Time for the first successful scan
  time_t                   mm_scan_last_seen; ///< Time for the last successful scan
  time_t                   mm_scan_tried;   ///< Time a scan last ran to its end, with whatever result

  /* How the mux was received while its last scan ran: what its receiver - a
   * tuner, or a stage that demodulates - told of it then, the means over
   * the scan. Kept to tell a weak carrier from a wrong one later. Nothing
   * for a mux no receiver tells of itself (a sub-mux that is only unpacked) */
  int                      mm_scan_lock;          ///< MM_SCAN_LOCK_*
  int                      mm_scan_signal;        ///< Mean signal strength, by its scale
  int                      mm_scan_signal_scale;  ///< signal_status_scale_t
  int                      mm_scan_snr;           ///< Mean SNR while locked, by its scale
  int                      mm_scan_snr_scale;     ///< signal_status_scale_t
  /* ... and the samples of the scan that runs, for these means */
  struct {
    int     told;       ///< a receiver told of the mux at all
    int     looked;     ///< for an unpacked sub-mux: the tuner received its
                        ///< transponder, or found no signal there
    int     locked;     ///< ... and had a lock, in a sample at least
    int64_t signal_sum;
    int     signal_n;
    int     signal_scale;
    int64_t snr_sum;
    int     snr_n;
    int     snr_scale;
    int     path;       ///< the way the scan receives it (MM_PATH_*)
  } mm_scan_rx;

  /* How the mux was received through each way the last scan through that
   * way (MM_PATH_FIXED, MM_PATH_ROTOR): its result, its SNR (as
   * mm_scan_snr), when */
  struct {
    mpegts_mux_scan_result_t result;
    int                      snr;
    int                      snr_scale;
    time_t                   tried;
  } mm_path[MM_PATHS];
  /* mono: when a tune through each way last failed: it did not lock within
   * its grace time, it had lost its lock when it was stopped, or it never got
   * as far as the demodulator (the rotor did not turn, the RF input stayed
   * busy). 0 if none has failed since the last lock; not saved */
  int64_t                  mm_path_nolock[MM_PATHS];
  /* whether the last tune through each way had a lock (not saved) */
  uint8_t                  mm_path_locked[MM_PATHS];
  /* the way the running tune takes (MM_PATH_*, NONE while none runs): one
   * satconf with an element of each way for the network (a DiSEqC switch
   * with the fixed dish on one port and the rotor on another) tunes
   * through the element of that way */
  int                      mm_path_tune;

  mpegts_mux_scan_result_t mm_scan_result;  ///< Result of last scan
  int                      mm_scan_weight;  ///< Scan priority
  int64_t                  mm_scan_queued;  ///< mono: when it entered a scan queue
  int64_t                  mm_scan_after;   ///< mono: it waits in the queue at least until then, as its scan was interrupted (0: it does not)
  int64_t                  mm_scan_ended;   ///< mono: when a scan of it ran to its end last
  int                      mm_scan_flags;   ///< Subscription flags
  int                      mm_scan_paths;   ///< the ways a user scan still goes through (1 << MM_PATH_*), 0 any
  int                      mm_scan_init;    ///< Flag to timeout handler
  mtimer_t                 mm_scan_timeout; ///< Timer to handle timeout
  TAILQ_ENTRY(mpegts_mux)  mm_scan_link;    ///< Link to Queue
  mpegts_mux_scan_state_t  mm_scan_state;   ///< Scanning state

  void                    *mm_dmc_origin;
  int64_t                  mm_dmc_origin_expire;

  char                    *mm_fastscan_muxes;

  /*
   * Physical instances
   */

  LIST_HEAD(, mpegts_mux_instance) mm_instances;
  mpegts_mux_instance_t      *mm_active;
  LIST_HEAD(,service)         mm_transports;

  /*
   * Raw subscriptions
   */

  LIST_HEAD(, th_subscription) mm_raw_subs;

  /*
   * Data processing
   */

  uint64_t                    mm_input_pos;
#if ENABLE_DVBBUFFER
  /* Instant zapping: ring buffer of this mux, set/cleared
   * under mi_output_lock; prebuffer = keep this mux warm (persisted) */
  struct dvbbuffer_mux       *mm_dvbbuffer;
  int                         mm_prebuffer;
  int                         mm_backlog_pending; /* PID subscriptions wait
                                                     for the ring content */
  int                         mm_backlog_gen;     /* number of that pass */
  int                         mm_backlog_off;     /* > 0: new subscriptions
                                                     join live (global_lock;
                                                     not for a deferred table,
                                                     the input thread opens it
                                                     without that lock) */
  uint16_t                    mm_backlog_ecm[16]; /* fast table PIDs (CA
                                                     client filters) given the
                                                     ring content since the
                                                     last service start */
  int                         mm_backlog_necm;
  char                       *mm_ecm_prefetch;    /* ECM PIDs kept in the
                                                     CA cache (persisted) */
#endif
  RB_HEAD(, mpegts_pid)       mm_pids;
  LIST_HEAD(, mpegts_pid_sub) mm_all_subs;
  int                         mm_last_pid;
  mpegts_pid_t               *mm_last_mp;

  int                         mm_num_tables;
  LIST_HEAD(, mpegts_table)   mm_tables;
  TAILQ_HEAD(, mpegts_table)  mm_defer_tables;
  tvh_mutex_t                 mm_tables_lock;
  TAILQ_HEAD(, mpegts_table)  mm_table_queue;

  LIST_HEAD(, caid)           mm_descrambler_caids;
  TAILQ_HEAD(, descrambler_table) mm_descrambler_tables;
  TAILQ_HEAD(, descrambler_emm) mm_descrambler_emms;
  tvh_mutex_t                 mm_descrambler_lock;
  int                         mm_descrambler_flush;

  /*
   * Functions
   */

  void (*mm_delete)           (mpegts_mux_t *mm, int delconf);
  void (*mm_free)             (mpegts_mux_t *mm);
  htsmsg_t *(*mm_config_save) (mpegts_mux_t *mm, char *filename, size_t fsize);
  void (*mm_display_name)     (mpegts_mux_t*, char *buf, size_t len);
  int  (*mm_is_enabled)       (mpegts_mux_t *mm);
  void (*mm_stop)             (mpegts_mux_t *mm, int force, int reason);
  void (*mm_open_table)       (mpegts_mux_t*,mpegts_table_t*,int subscribe);
  void (*mm_unsubscribe_table)(mpegts_mux_t*,mpegts_table_t*);
  void (*mm_close_table)      (mpegts_mux_t*,mpegts_table_t*);
  void (*mm_create_instances) (mpegts_mux_t*);
  int  (*mm_is_epg)           (mpegts_mux_t*);

  /*
   * Configuration
   */
  char    *mm_crid_authority;
  int      mm_enabled;
  int      mm_epg;
  char    *mm_epg_module_id;

  /*
   * A sub-mux: a transport stream inside another mux. It is not tuned, it is
   * unpacked from the stream of its parent by a chain of stages
   * (mpegts_submux.c)
   */
  char    *mm_sub_parent;   /* the uuid of the mux it is in */
  uint16_t mm_sub_service;  /* the service of that mux its PIDs are streams
                             * of (descrambled with it), 0: taken as they are */
  char    *mm_sub_chain;    /* "stage [address] / stage [address] ...": from
                             * the stream of the parent to this TS */
  char    *mm_sub_label;    /* what the probe that found it calls it */
  uint8_t  mm_sub_key_left; /* its chain held a key ("biss=") as it was
                             * loaded: left out of it, the sub-mux is
                             * switched off */
  uint8_t  mm_in_load;      /* its configuration is being loaded
                             * (mpegts_mux_create0), not edited */
  char    *mm_sub_given;    /* the name its parent gives it beside the stream
                             * (an announcement a stage read), NULL none: it
                             * is called so, and the stage that makes it is
                             * told (it names the service of the TS) */
  /* what the stages find in it (mpegts_probe.c): a probe running, what the
   * last one found (for the API), one about to start with a scan */
  struct mpegts_probe *mm_probe;
  htsmsg_t           *mm_probe_finds;
  int                 mm_probe_pass_from; /* where the second look of the next probe
                                           * begins, when there are more streams than
                                           * it takes (they take turns) */
  int                 mm_probe_scan_pending;
  int                 mm_probe_scan_fail; /* its scan failed while the probe looked */
  int                 mm_scan_resume;     /* its scan goes on: it is tuned anew and
                                           * queued again (probe_retune_arm) */
  int                 mm_probe_fresh;     /* mm_probe_finds are of a probe of the scan now */
  int                 mm_deleting;        /* in mpegts_mux_delete() (its sub-muxes go with it) */
  int                 mm_scan_start_flags; /* mm_scan_flags of the scan as it became active */
  mtimer_t            mm_probe_scan_timer;
  /* the end of the short hold of the mux after its probe: until the
   * sub-muxes it found subscribe to it (probe_end) */
  mtimer_t            mm_submux_hold_timer;
  /*
   * The statistics of the PIDs while a scan of a blindscan tune runs: the
   * input thread feeds them under mi_output_lock (mpegts_pidstats.h)
   */
  struct mpegts_pidstats *mm_pidstats;
  /* ... and those of a live view of the page (mpegts_pidlive.c), the same way */
  struct mpegts_pidstats *mm_pidstats_live;
  char    *mm_charset;
  int      mm_pmt_ac3;
  int      mm_eit_tsid_nocheck;
  uint16_t mm_sid_filter;
};

#define PREFCAPID_OFF      0
#define PREFCAPID_ON       1
#define PREFCAPID_FORCE    2

#define SVC_PROCESS_SUBTITLE_NONE     0
#define SVC_PROCESS_SUBTITLE_DESC     1
#define SVC_PROCESS_SUBTITLE_APPEND   2
#define SVC_PROCESS_SUBTITLE_PREPEND  3

/* Service */
#define MPEGTS_SERVICE_CARRIED 32
#define MPEGTS_SERVICE_ANNOUNCED 4
#define MPEGTS_SERVICE_OTHER_PIDS 16

struct mpegts_service
{
  service_t; // Parent

  /*
   * PIDs of its PMT that sub-muxes are unpacked from (mpegts_submux.c): from
   * the next PMT on they are streams of the service whatever is in them
   * (SCT_PRIVATE) - carried and descrambled with it, not decoded. With
   * s_stream_mutex
   */
  uint16_t s_carried_pids[MPEGTS_SERVICE_CARRIED];
  uint8_t  s_carried_refs[MPEGTS_SERVICE_CARRIED]; /* the sub-muxes and probes that need it */
  int      s_carried_count;

  /*
   * Streams of its PMT that tvheadend makes nothing of and a stage tells as
   * its own (decap_stage_t pmt_stream): what a probe of the mux did not find
   * in the PIDs as they are - the service is scrambled - it looks for through
   * the service (mpegts_probe.c). Filled anew by each PMT, with
   * s_stream_mutex
   */
  struct {
    uint16_t    pid;
    const void *stage;        /* decap_stage_t */
    char        address[48];  /* of the stream in the TS, as the stage opens it */
    uint8_t     guess;        /* no stage told it: a stream of a scrambled
                               * service that may be a TS (it gives way to
                               * one a stage tells) */
  } s_announced[MPEGTS_SERVICE_ANNOUNCED];
  int      s_announced_count;

  /*
   * The PIDs of the streams of its PMT that tvheadend makes nothing of
   * (T2-MI, a DAB ensemble, IP in MPE, any data): what a probe finds in such
   * a PID of the mux is a stream of this service - its sub-mux is carried in
   * it. Filled anew by each PMT, with s_stream_mutex
   */
  uint16_t s_other_pids[MPEGTS_SERVICE_OTHER_PIDS];
  int      s_other_pids_count;

  /*
   * The streams of its PMT as the PMT lists them, in their order: "pid:type"
   * each (decimal; the type is the stream_type of the PMT), a comma between.
   * What a service really carries shows here, whatever its SDT calls it and
   * whatever tvheadend makes of a stream. Set by each PMT, with
   * s_stream_mutex; saved with the service
   */
  char    *s_pmt_streams;
  /*
   * The PIDs of its private sections (stream type 0x05) whose PMT entry
   * does not say they signal HbbTV applications, where an AIT of HbbTV
   * applications came all the same ("pid,pid", decimal): tvheadend takes
   * them for HbbTV streams as those it says it of (dvb_ait_probe_callback()).
   * Kept to the PIDs the PMT lists; with s_stream_mutex; saved with the
   * service
   */
  char    *s_ait_pids;
  int      s_rds_pty;      /* the programme type its RDS told last (PTY 1-31), 0 none */

  int (*s_update_pids)(mpegts_service_t *t, struct mpegts_apids *pids);
  int (*s_link)(mpegts_service_t *master, mpegts_service_t *slave);
  int (*s_unlink)(mpegts_service_t *master, mpegts_service_t *slave);

  int      s_dvb_subscription_flags;
  int      s_dvb_subscription_weight;
#if ENABLE_DVBBUFFER
  int      s_dvbbuffer_used;    /* counted as mux use for the LRU (global_lock) */
  tvh_uuid_t s_dvbbuffer_used_mux; /* ... for this mux (of a sub-mux: its
                                      transponder, when it was started) */
#endif

  mpegts_apids_t             *s_pids;
  idnode_set_t                s_masters;
  idnode_set_t                s_slaves;
  mpegts_apids_t             *s_slaves_pids;

  /*
   * Fields defined by DVB standard EN 300 468
   */

  uint32_t s_dvb_channel_num;
  uint16_t s_dvb_channel_minor;
  uint8_t  s_dvb_channel_dtag;
  char    *s_dvb_svcname;
  char     s_sub_name[64];  /* the name a service of a sub-mux has without an SDT name
                             * (mpegts_service_channel_name), not saved */
  int      s_dvb_name_unsaved; /* its sub-mux named it anew while it ran: saved when it stops */
  char    *s_dvb_provider;
  char    *s_dvb_cridauth;
  uint16_t s_dvb_servicetype;
  int      s_dvb_eit_processing;            //EIT processing policy (EIT_PROCESSING_* in epggrab.h); Default defers to the global setting
  int      s_dvb_subtitle_processing;       //Various options for replacing/augmenting the desc from the sub-title
  int      s_dvb_ignore_matching_subtitle;  //Ignore the sub-title if same as title
  char    *s_dvb_charset;
  uint16_t s_dvb_prefcapid;
  int      s_dvb_prefcapid_lock;
  time_t   s_dvb_created;
  time_t   s_dvb_last_seen;
  time_t   s_dvb_check_seen;
  uint8_t  s_dvb_own_listed;                // MM_OWN_PAT, MM_OWN_SDT: the tables of this tune that list it
  uint8_t  s_dvb_sdt_cand;                  // named by the SDT actual of another TSID that is looked at (dvb_sdt_other_tsid)
  int      s_dvb_listed;                    // MS_LISTED_...: what the last scan with both tables whole found
  char    *s_stream_logo;                   // the file of the station logo its stream sent (mpegts_logo.c)

  /*
   * EIT/EPG control
   */

  int      s_dvb_eit_enable;
  /* Runtime flag: this service's own actual-TS schedule EIT
   * (table_id 0x50-0x5f) has been received this session. Used by
   * the EIT_PROCESSING_ADAPTIVE policy to start dropping other-TS
   * once detailed actual-TS data is available. Not persisted. */
  int      s_dvb_eit_actual_seen;
  uint64_t s_dvb_opentv_chnum;
  uint16_t s_dvb_opentv_id;
  uint16_t s_atsc_source_id;

  /*
   * Link to carrying multiplex and active adapter
   */

  LIST_ENTRY(mpegts_service) s_dvb_mux_link;
  mpegts_mux_t               *s_dvb_mux;
  mpegts_input_t             *s_dvb_active_input;

  /*
   * Streaming elements
   *
   * see service.h for locking rules
   */

  /**
   * When a subscription request SMT_MPEGTS, chunk them together
   * in order to reduce load.
   */
  sbuf_t s_tsbuf;
  int64_t s_tsbuf_last;

  /**
   * PCR drift compensation. This should really be per-packet.
   */
  int64_t  s_pcr_drift;

  /**
   * PMT/CAT monitoring
   */

  uint8_t s_cat_opened;
  mpegts_table_t *s_pmt_mon; ///< Table entry for monitoring PMT
  mpegts_table_t *s_cat_mon; ///< Table entry for monitoring CAT

};

/* **************************************************************************
 * Physical Network
 * *************************************************************************/

/* Physical mux instance */
struct mpegts_mux_instance
{
  tvh_input_instance_t;

  LIST_ENTRY(mpegts_mux_instance) mmi_mux_link;
  LIST_ENTRY(mpegts_mux_instance) mmi_active_link;

  streaming_pad_t mmi_streaming_pad;
  
  mpegts_mux_t   *mmi_mux;
  mpegts_input_t *mmi_input;

  int             mmi_start_weight;
  int             mmi_start_flags;   /* the flags of the subscription it was started for */
  int             mmi_tune_failed;
  int             mmi_dead;          /* this tune has failed after its start and is not
                                      * tried any further (mpegts_mux_tune_failed) */

  void           *mmi_submux;   /* running on the sub-mux input */

  volatile int    mmi_es_packets; /* packets of streams (no tables) that were
                                   * checked for continuity; it wraps */
  volatile int    mmi_rx_errors;  /* what the reception has damaged: transport
                                   * errors and jumps of the continuity
                                   * counter in the same streams, and what
                                   * the stages of a sub-mux miss. It wraps,
                                   * too */
  volatile int    mmi_rx_dropped; /* set when data have been lost on this
                                   * computer; the jumps of the counters that
                                   * follow are no fault of the reception */
  int             mmi_gap;        /* data have been lost, so the next packets to
                                   * be queued are marked (mp_gap;
                                   * mi_input_lock) */
  /* its counters as the quality of the data was measured last (global_lock,
   * 0: not at this start) */
  int             mmi_q_seen;
  uint32_t        mmi_q_errors;
  uint32_t        mmi_q_packets;
};

struct mpegts_mux_sub
{
  RB_ENTRY(mpegts_mux_sub)  mms_link;
  void                     *mms_src;
  int                       mms_weight;
};

enum mpegts_input_is_enabled {
  MI_IS_ENABLED_RETRY = -1,
  MI_IS_ENABLED_NEVER = 0,
  MI_IS_ENABLED_OK = 1,
};

/* how far a tune has got */
enum mpegts_input_tune_state {
  MI_TUNE_RUNS = 0,   /* it has a signal, or still has time to find one */
  MI_TUNE_WAITS,      /* it has not begun yet: the input is being set up, its dish may be moving */
  MI_TUNE_DEAD,       /* it has no signal, although it has had enough time to find one */
};

/* Input source */
struct mpegts_input
{
  tvh_input_t;

  int mi_enabled;

  int mi_instance;

  char *mi_name;

  int mi_priority;
  int mi_streaming_priority;

  int mi_ota_epg;

  int mi_initscan;
  int mi_idlescan;
  uint32_t mi_free_weight;

  /* it tunes a DVB-S2 transponder for its BBFrames (dvb_mux_t lm_frames) */
  int mi_frames;
  /* it picks an input stream of a multistream transponder itself: it tunes
   * the sub-muxes of input streams ("bbf-ts stream=<n>") directly (every
   * DVB-S tuner, linuxdvb and SAT>IP, as a mux with a stream id was before) */
  int mi_isi;

  char *mi_linked;

  LIST_ENTRY(mpegts_input) mi_global_link;

  mpegts_network_link_list_t mi_networks;

  LIST_HEAD(,tvh_input_instance) mi_mux_instances;


  /*
   * Status
   */
  mtimer_t mi_status_timer;

  /*
   * Input processing
   */

  int mi_running;            /* threads running */
  int64_t mi_last_dispatch;

  /* Data input */
  // Note: this section is protected by mi_input_lock
  pthread_t                       mi_input_tid;
  mtimer_t                        mi_input_thread_start;
  tvh_mutex_t                     mi_input_lock;
  tvh_cond_t                      mi_input_cond;
  TAILQ_HEAD(,mpegts_packet)      mi_input_queue;
  uint64_t                        mi_input_queue_size;
  tvhlog_limit_t                  mi_input_queue_loglimit;
  qprofile_t                      mi_qprofile;
  int                             mi_remove_scrambled_bits;

  /* Data processing/output */
  // Note: this lock (mi_output_lock) protects all the remaining
  //       data fields (excluding the callback functions)
  tvh_mutex_t                     mi_output_lock;

  /* Active sources */
  LIST_HEAD(,mpegts_mux_instance) mi_mux_active;

  /* Table processing */
  pthread_t                       mi_table_tid;
  tvh_cond_t                      mi_table_cond;
  mpegts_table_feed_queue_t       mi_table_queue;
  uint64_t                        mi_table_queue_size;
  tvhlog_limit_t                  mi_table_queue_loglimit;

  /* DBus */
#if ENABLE_DBUS_1
  int64_t                         mi_dbus_subs;
#endif

  /*
   * Functions
   */
  int  (*mi_is_enabled)     (mpegts_input_t*, mpegts_mux_t *mm, int flags, int weight);
  void (*mi_enabled_updated)(mpegts_input_t*);
  void (*mi_display_name)   (mpegts_input_t*, char *buf, size_t len);
  int  (*mi_get_weight)     (mpegts_input_t*, mpegts_mux_t *mm, int flags, int weight);
  int  (*mi_get_priority)   (mpegts_input_t*, mpegts_mux_t *mm, int flags);
  /* optional: the way the input receives the mux (MM_PATH_*) */
  int  (*mi_get_path)       (mpegts_input_t*, mpegts_mux_t *mm);
  /* optional: the way the input would use to start the mux for such a
   * subscription, if the mux can be received in several ways, else
   * MM_PATH_NONE. *later is set if another way is preferred for the mux */
  int  (*mi_tune_path)      (mpegts_input_t*, mpegts_mux_t *mm, int flags, int weight,
                             int *later);
  /* optional: whether a subscription of the weight joins the tune of the
   * mux the input runs. 0: it would rather take the instance chosen for
   * it - the way of that tune failed for it; < 0: it must not join - it
   * asks for another way than that of the tune (mpegts_mux_instance_start) */
  int  (*mi_join_ok)        (mpegts_input_t*, mpegts_mux_t *mm, int flags, int weight);
  /* optional: how far the input has got with the tune of the mux (MI_TUNE_*) */
  int  (*mi_tune_state)     (mpegts_input_t*, mpegts_mux_t *mm);
  int  (*mi_get_grace)      (mpegts_input_t*, mpegts_mux_t *mm);
  /* optional: the seconds a scan still needs for its tables once the
   * input has a lock (no time to search for the carrier any more) */
  int  (*mi_get_grace_locked) (mpegts_input_t*, mpegts_mux_t *mm);
  int  (*mi_warm_mux)       (mpegts_input_t*,mpegts_mux_instance_t*);
  int  (*mi_start_mux)      (mpegts_input_t*,mpegts_mux_instance_t*, int weight);
  void (*mi_stop_mux)       (mpegts_input_t*,mpegts_mux_instance_t*);
  void (*mi_open_service)   (mpegts_input_t*,mpegts_service_t*, int flags, int first, int weight);
  void (*mi_close_service)  (mpegts_input_t*,mpegts_service_t*);
  void (*mi_update_pids)    (mpegts_input_t*,mpegts_mux_t*);
  void (*mi_create_mux_instance) (mpegts_input_t*,mpegts_mux_t*);
  void (*mi_started_mux)    (mpegts_input_t*,mpegts_mux_instance_t*);
  void (*mi_stopping_mux)   (mpegts_input_t*,mpegts_mux_instance_t*);
  void (*mi_stopped_mux)    (mpegts_input_t*,mpegts_mux_instance_t*);
  int  (*mi_has_subscription) (mpegts_input_t*, mpegts_mux_t *mm);
  void (*mi_error)          (mpegts_input_t*, mpegts_mux_t *, int tss_flags);
  void (*mi_empty_status)   (mpegts_input_t*, tvh_input_stream_t *);
  idnode_set_t *(*mi_network_list) (mpegts_input_t*);
};

/* ****************************************************************************
 * Lists
 * ***************************************************************************/

extern mpegts_network_list_t mpegts_network_all;

/* the mux is ignored from now on (as when set so in its configuration) */
void mpegts_mux_ignore ( mpegts_mux_t *mm );

typedef struct mpegts_network_builder {
  LIST_ENTRY(mpegts_network_builder) link;
  const idclass_t     *idc;
  mpegts_network_t * (*build) ( const idclass_t *idc, htsmsg_t *conf );
} mpegts_network_builder_t;


typedef LIST_HEAD(,mpegts_network_builder) mpegts_network_builder_list_t;

extern mpegts_network_builder_list_t mpegts_network_builders;

extern mpegts_input_list_t mpegts_input_all;

/* ****************************************************************************
 * Functions
 * ***************************************************************************/

mpegts_input_t *mpegts_input_create0
  ( mpegts_input_t *mi, const idclass_t *idc, const char *uuid, htsmsg_t *c );

#define mpegts_input_create(t, u, c)\
  (struct t*)mpegts_input_create0(tvh_calloc(1, sizeof(struct t)), &t##_class, u, c)

#define mpegts_input_create1(u, c)\
  mpegts_input_create0(tvh_calloc(1, sizeof(mpegts_input_t)),\
                       &mpegts_input_class, u, c)

void mpegts_input_stop_all ( mpegts_input_t *mi );

void mpegts_input_delete ( mpegts_input_t *mi, int delconf );

static inline mpegts_input_t *mpegts_input_find(const char *uuid)
  { return idnode_find(uuid, &mpegts_input_class, NULL); }

int mpegts_input_set_networks ( mpegts_input_t *mi, htsmsg_t *msg );

int mpegts_input_add_network  ( mpegts_input_t *mi, mpegts_network_t *mn );

void mpegts_input_open_service ( mpegts_input_t *mi, mpegts_service_t *s, int flags, int init, int weight );
void mpegts_input_close_service ( mpegts_input_t *mi, mpegts_service_t *s );

void mpegts_input_status_timer ( void *p );

int mpegts_input_grace ( mpegts_input_t * mi, mpegts_mux_t * mm );

int mpegts_input_is_enabled ( mpegts_input_t * mi, mpegts_mux_t *mm, int flags, int weight );

void mpegts_input_set_enabled ( mpegts_input_t *mi, int enabled );

void mpegts_input_empty_status ( mpegts_input_t *mi, tvh_input_stream_t *st );


/* TODO: exposing these class methods here is a bit of a hack */
const void *mpegts_input_class_network_get  ( void *o );
int         mpegts_input_class_network_set  ( void *o, const void *p );
htsmsg_t   *mpegts_input_class_network_enum ( void *o, const char *lang );
char       *mpegts_input_class_network_rend ( void *o, const char *lang );
const void *mpegts_input_class_active_get   ( void *o );

int mpegts_mps_weight(elementary_stream_t *st);

int mpegts_mps_cmp( mpegts_pid_sub_t *a, mpegts_pid_sub_t *b );

void mpegts_network_register_builder
  ( const idclass_t *idc,
    mpegts_network_t *(*build)(const idclass_t *idc, htsmsg_t *conf) );

void mpegts_network_unregister_builder
  ( const idclass_t *idc );

mpegts_network_builder_t *mpegts_network_builder_find ( const char *clazz );

mpegts_network_t *mpegts_network_build
  ( const char *clazz, htsmsg_t *conf );
                 
mpegts_network_t *mpegts_network_create0
  ( mpegts_network_t *mn, const idclass_t *idc, const char *uuid,
    const char *name, htsmsg_t *conf );

#define mpegts_network_create(t, u, n, c)\
  (struct t*)mpegts_network_create0(tvh_calloc(1, sizeof(struct t)), &t##_class, u, n, c)

extern const idclass_t mpegts_network_class;

static inline mpegts_network_t *mpegts_network_find(const char *uuid)
  { return idnode_find(uuid, &mpegts_network_class, NULL); }

mpegts_mux_t *mpegts_network_find_mux
  (mpegts_network_t *mn, uint32_t onid, uint32_t tsid, int check);

mpegts_service_t *mpegts_network_find_active_service
  (mpegts_network_t *mn, uint16_t sid, mpegts_mux_t **rmm);

void mpegts_network_class_delete ( const idclass_t *idc, int delconf );

void mpegts_network_delete ( mpegts_network_t *mn, int delconf );

int mpegts_network_set_nid          ( mpegts_network_t *mn, uint16_t nid );
int mpegts_network_set_network_name ( mpegts_network_t *mn, const char *name );
void mpegts_network_scan ( mpegts_network_t *mn );
/* a user scan of the muxes through the ways given (1 << MM_PATH_*: one, or
 * both - the fixed dish first), 0 any */
void mpegts_network_scan_paths ( mpegts_network_t *mn, int paths );
void mpegts_mux_scan_paths ( mpegts_mux_t *mm, int paths );
void mpegts_network_get_type_str( mpegts_network_t *mn, char *buf, size_t buflen );

void mpegts_network_bouquet_trigger0(mpegts_network_t *mn, int timeout);
static inline void mpegts_network_bouquet_trigger(mpegts_network_t *mn, int timeout)
{ if (mn->mn_bouquet) mpegts_network_bouquet_trigger0(mn, timeout); }

htsmsg_t * mpegts_network_wizard_get ( mpegts_input_t *mi, const idclass_t *idc,
                                       mpegts_network_t *mn, const char *lang );
void mpegts_network_wizard_create ( const char *clazz, htsmsg_t **nlist, const char *lang );

mpegts_mux_t *mpegts_mux_create0
  ( mpegts_mux_t *mm, const idclass_t *class, const char *uuid,
    mpegts_network_t *mn, uint32_t onid, uint32_t tsid,
    htsmsg_t *conf );

#define mpegts_mux_create(type, uuid, mn, onid, tsid, conf)\
  (struct type*)mpegts_mux_create0(tvh_calloc(1, sizeof(struct type)),\
                                   &type##_class, uuid,\
                                   mn, onid, tsid, conf)
#define mpegts_mux_create1(uuid, mn, onid, tsid, conf)\
  mpegts_mux_create0(tvh_calloc(1, sizeof(mpegts_mux_t)), &mpegts_mux_class, uuid,\
                     mn, onid, tsid, conf)

mpegts_mux_t *mpegts_mux_post_create(mpegts_mux_t *mm);

static inline mpegts_mux_t *mpegts_mux_find0(tvh_uuid_t *uuid)
  { return idnode_find0(uuid, &mpegts_mux_class, NULL); }

static inline mpegts_mux_t *mpegts_mux_find(const char *uuid)
  { return idnode_find(uuid, &mpegts_mux_class, NULL); }

#define mpegts_mux_delete_by_uuid(u, delconf)\
  { mpegts_mux_t *mm = mpegts_mux_find(u); if (mm) mm->mm_delete(mm, delconf); }

void mpegts_mux_delete ( mpegts_mux_t *mm, int delconf );

void mpegts_mux_free ( mpegts_mux_t *mm );

static inline void mpegts_mux_grab ( mpegts_mux_t *mm )
{
  int v = atomic_add(&mm->mm_refcount, 1);
  assert(v > 0);
}

static inline int mpegts_mux_release ( mpegts_mux_t *mm )
{
  int v = atomic_dec(&mm->mm_refcount, 1);
  assert(v > 0);
  if (v == 1) {
    mm->mm_free(mm);
    return 1;
  }
  return 0;
}

void mpegts_mux_save ( mpegts_mux_t *mm, htsmsg_t *c, int refs );

void mpegts_mux_tuning_error( const char *mux_uuid, mpegts_mux_instance_t *mmi_match );

/* the tune of the mux comes secs later than its grace time had it: the
 * services, whole-mux subscriptions and the scan on it wait that longer,
 * those of the sub-muxes that run out of it as well */
void mpegts_mux_grace_extend( mpegts_mux_t *mm, int secs );
/* the tuner of the mux changes before it has delivered anything: the
 * services and the whole-mux subscriptions on the mux wait as long for their
 * first packets as if they had started now */
void mpegts_mux_grace_renew( mpegts_mux_t *mm );

/* the tune of the mux failed after its start had returned (a DiSEqC device
 * that answers later, an RF input that stayed busy), as a failed start: a
 * scan of it fails; with only work of one try left on it (SUBSCRIPTION_ONESHOT:
 * an EPG grab, a keep) the mux stops (SM_CODE_TUNING_FAILED) - that work
 * takes no other tuner and held this one until its own timeout, an EPG grab
 * up to the OTA timeout. The other subscriptions are told by the input
 * (TSS_TUNING) and take another tuner; so are a probe and a sub-mux, whose
 * subscriptions are not of one try (mpegts_decap_subscribe) */
void mpegts_mux_tune_failed( mpegts_mux_t *mm );

mpegts_mux_instance_t *mpegts_mux_instance_create0
  ( mpegts_mux_instance_t *mmi, const idclass_t *class, const char *uuid,
    mpegts_input_t *mi, mpegts_mux_t *mm );

mpegts_service_t *mpegts_mux_find_service(mpegts_mux_t *ms, uint16_t sid);

#define mpegts_mux_instance_create(type, uuid, mi, mm)\
  (struct type*)mpegts_mux_instance_create0(tvh_calloc(1, sizeof(struct type)),\
                                            &type##_class, uuid,\
                                            mi, mm);

void mpegts_mux_instance_delete ( tvh_input_instance_t *tii );

int mpegts_mux_instance_start
  ( mpegts_mux_instance_t **mmiptr, service_t *t, int weight, int flags );

int mpegts_mux_instance_weight ( mpegts_mux_instance_t *mmi );
/* whether the tune of mm (for a sub-mux, that of its transponder) has failed,
 * or has no signal although it has had enough time to find one. Nobody gets any
 * data from it then, whoever holds it */
int mpegts_mux_tune_dead ( mpegts_mux_t *mm );
/* the same, but false for a tune that failed before the tuner could look for a
 * signal, because the rotor did not turn or the RF input stayed busy */
int mpegts_mux_tune_no_signal ( mpegts_mux_t *mm );
/* whether the tune of mm (for a sub-mux, that of its transponder) has not begun
 * yet, because the input is still being set up. Its dish may be moving */
int mpegts_mux_tune_waits ( mpegts_mux_t *mm );
/* whether the tune of mm (for a sub-mux, that of its transponder) ends for a
 * subscription of this weight that is better off with another one. It does if
 * only background work of a lower weight holds it, or if the subscription is
 * that of a client and the tune has no signal */
int mpegts_mux_tune_ends ( mpegts_mux_t *mm, int weight );

/* The tune of the mux ends, and so do the sub-muxes that run on it. Their
 * clients look for a tuner anew without being told that anything stopped,
 * background work stops. A sub-mux whose own subscription is looking for a
 * tuner at the moment does not run on this tune. It stays as it is and gets
 * the next one (global_lock) */
void mpegts_mux_restart ( mpegts_mux_t *mm );

int mpegts_mux_set_network_name ( mpegts_mux_t *mm, const char *name );
int mpegts_mux_set_tsid ( mpegts_mux_t *mm, uint32_t tsid, int force );
int mpegts_mux_set_onid ( mpegts_mux_t *mm, uint32_t onid );
int mpegts_mux_other_stream ( const mpegts_mux_t *mm );
int mpegts_mux_set_crid_authority ( mpegts_mux_t *mm, const char *defauth );
int mpegts_mux_set_epg_module ( mpegts_mux_t *mm, const char *modid );

void mpegts_mux_open_table ( mpegts_mux_t *mm, mpegts_table_t *mt, int subscribe );
void mpegts_mux_unsubscribe_table ( mpegts_mux_t *mm, mpegts_table_t *mt );
void mpegts_mux_subscribe_scan_tables ( mpegts_mux_t *mm );
void mpegts_mux_close_table ( mpegts_mux_t *mm, mpegts_table_t *mt );

void mpegts_mux_remove_subscriber(mpegts_mux_t *mm, th_subscription_t *s, int reason);
int  mpegts_mux_subscribe(mpegts_mux_t *mm, mpegts_input_t *mi,
                          const char *name, int weight, int flags);
void mpegts_mux_unsubscribe_by_name(mpegts_mux_t *mm, const char *name);
th_subscription_t *mpegts_mux_find_subscription_by_name(mpegts_mux_t *mm, const char *name);

void mpegts_mux_unsubscribe_linked(mpegts_input_t *mi, service_t *t);

void mpegts_mux_scan_done ( mpegts_mux_t *mm, const char *buf, int res );
/* the input of a scan has its first lock: the time left for the tables */
void mpegts_mux_scan_locked ( mpegts_mux_t *mm );
/* the scan looks at its tables now (as its time were up) */
void mpegts_mux_scan_check_now ( mpegts_mux_t *mm );

/* whether the receiver of a mux locked while its last scan ran */
#define MM_SCAN_LOCK_NONE  0   ///< not told: no scan yet, or nothing receives the mux itself
#define MM_SCAN_LOCK_NO    1
#define MM_SCAN_LOCK_YES   2

/* a receiver tells how it receives the mux now (the scales: signal_status_scale_t,
 * unknown for a value it has not); kept while a scan of the mux runs */
void mpegts_mux_scan_signal
  ( mpegts_mux_t *mm, int lock, int signal, int signal_scale, int snr, int snr_scale );
/* the scan is over: the means of what was told */
void mpegts_mux_scan_path_result ( mpegts_mux_t *mm, int result );
void mpegts_network_scan_next_way ( mpegts_mux_t *mm );
void mpegts_mux_scan_signal_done ( mpegts_mux_t *mm );

void mpegts_mux_bouquet_rescan ( const char *src, const char *extra );

void mpegts_mux_nice_name( mpegts_mux_t *mm, char *buf, size_t len );
void mpegts_mux_update_nice_name( mpegts_mux_t *mm );
void mpegts_mux_update_names ( mpegts_mux_t *mm );

int mpegts_mux_class_scan_state_set ( void *, const void * );

static inline int mpegts_mux_scan_state_set ( mpegts_mux_t *m, int state )
  { return mpegts_mux_class_scan_state_set ( m, &state ); }

mpegts_pid_t *mpegts_mux_find_pid_(mpegts_mux_t *mm, int pid, int create);

static inline mpegts_pid_t *
mpegts_mux_find_pid(mpegts_mux_t *mm, int pid, int create)
{
  if (mm->mm_last_pid != pid)
    return mpegts_mux_find_pid_(mm, pid, create);
  else
    return mm->mm_last_mp;
}

void mpegts_mux_update_pids ( mpegts_mux_t *mm );

void mpegts_input_create_mux_instance ( mpegts_input_t *mi, mpegts_mux_t *mm );

int mpegts_mux_compare ( mpegts_mux_t *a, mpegts_mux_t *b );

/* The caller has lost data of the mux, because it was too slow to take them
 * from the driver, for example. They are missing before the next ones that it
 * passes on. */
void mpegts_input_data_lost ( mpegts_mux_instance_t *mmi );

void mpegts_input_recv_packets
  (mpegts_mux_instance_t *mmi, sbuf_t *sb,
   int flags, mpegts_pcr_t *pcr);

void mpegts_input_postdemux
  ( mpegts_input_t *mi, mpegts_mux_t *mm, uint8_t *data, int len );

int mpegts_input_get_weight ( mpegts_input_t *mi, mpegts_mux_t *mm, int flags, int weight );
int mpegts_input_get_priority ( mpegts_input_t *mi, mpegts_mux_t *mm, int flags );
int mpegts_input_get_grace ( mpegts_input_t *mi, mpegts_mux_t *mm );
int mpegts_input_warm_mux ( mpegts_input_t *mi, mpegts_mux_instance_t *mmi );

void mpegts_input_save ( mpegts_input_t *mi, htsmsg_t *c );

void mpegts_input_flush_mux ( mpegts_input_t *mi, mpegts_mux_t *mm );

mpegts_pid_t * mpegts_input_open_pid
  ( mpegts_input_t *mi, mpegts_mux_t *mm, int pid, int type, int weight,
    void *owner, int reopen );

int mpegts_input_close_pid
  ( mpegts_input_t *mi, mpegts_mux_t *mm, int pid, int type, void *owner );

mpegts_pid_t * mpegts_input_update_pid_weight
  ( mpegts_input_t *mi, mpegts_mux_t *mm, int pid, int type, int weight,
    void *owner );

void mpegts_input_close_pids
  ( mpegts_input_t *mi, mpegts_mux_t *mm, void *owner, int all );

elementary_stream_t *mpegts_input_open_service_pid
  ( mpegts_input_t *mi, mpegts_mux_t *mm, service_t *s,
    streaming_component_type_t stype, int pid, int weight, int create );

void mpegts_input_open_pmt_monitor ( mpegts_mux_t *mm, mpegts_service_t *s );
void mpegts_input_open_cat_monitor ( mpegts_mux_t *mm, mpegts_service_t *s );

void tsdebug_encode_keys
  ( uint8_t *dst, uint16_t sid, uint16_t pid,
    uint8_t keytype, uint8_t keylen, uint8_t *even, uint8_t *odd );

void tsdebug_check_tspkt( mpegts_mux_t *mm, const uint8_t *pkt, int len );

void mpegts_table_dispatch(const uint8_t *sec, size_t r, void *mt);
static inline void mpegts_table_grab(mpegts_table_t *mt)
{
  int v = atomic_add(&mt->mt_arefcount, 1);
  assert(v > 0);
}
void mpegts_table_release_(mpegts_table_t *mt);
static inline int mpegts_table_release(mpegts_table_t *mt)
{
  int v = atomic_dec(&mt->mt_arefcount, 1);
  assert(v > 0);
  if (v == 1) {
    assert(mt->mt_destroyed == 1);
    mpegts_table_release_(mt);
    return 1;
  }
  return 0;
}
int mpegts_table_type(mpegts_table_t *mt);
mpegts_table_t *mpegts_table_add
  (mpegts_mux_t *mm, int tableid, int mask,
   mpegts_table_callback_t callback, void *opaque,
   const char *name, int subsys, int flags, int pid, int weight);
mpegts_table_t *mpegts_table_find
  (mpegts_mux_t *mm, const char *name, void *opaque);
void mpegts_table_flush_all(mpegts_mux_t *mm);
void mpegts_table_destroy(mpegts_table_t *mt);
static inline void mpegts_table_reset(mpegts_table_t *mt)
  { dvb_table_reset((mpegts_psi_table_t *)mt); }
void mpegts_table_consistency_check(mpegts_mux_t *mm);

void dvb_bat_destroy(struct mpegts_table *mt);

void dvb_cat_decode( const uint8_t *data, int len,
                     void (*add_emm)(void *aux, uint16_t caid, uint32_t prov, uint16_t pid),
                     void *aux );

int dvb_pat_callback
  (struct mpegts_table *mt, const uint8_t *ptr, int len, int tableid);
int dvb_cat_callback
  (struct mpegts_table *mt, const uint8_t *ptr, int len, int tableid);
int dvb_pmt_callback
  (struct mpegts_table *mt, const uint8_t *ptr, int len, int tabelid);
int dvb_nit_callback
  (struct mpegts_table *mt, const uint8_t *ptr, int len, int tableid);
int dvb_bat_callback
  (struct mpegts_table *mt, const uint8_t *ptr, int len, int tableid);
int dvb_fs_sdt_callback
  (struct mpegts_table *mt, const uint8_t *ptr, int len, int tableid);
int dvb_sdt_callback
  (struct mpegts_table *mt, const uint8_t *ptr, int len, int tableid);
int dvb_tdt_callback
  (struct mpegts_table *mt, const uint8_t *ptr, int len, int tableid);
int dvb_tot_callback
  (struct mpegts_table *mt, const uint8_t *ptr, int len, int tableid);
int atsc_vct_callback
  (struct mpegts_table *mt, const uint8_t *ptr, int len, int tableid);
int atsc_stt_callback
  (struct mpegts_table *mt, const uint8_t *ptr, int len, int tableid);

void psi_tables_install
  (mpegts_input_t *mi, mpegts_mux_t *mm, dvb_fe_delivery_system_t delsys);

/*
 * Sub-muxes (mpegts_submux.c)
 */
static inline int mpegts_mux_is_submux ( const mpegts_mux_t *mm )
{
  return mm->mm_sub_chain != NULL && mm->mm_sub_chain[0] != '\0';
}

/* what follows the name of the parent in the name of a sub-mux: its label,
 * else the address of the last stage of its chain, else the title of that
 * stage; "" for no sub-mux */
void mpegts_submux_label ( const mpegts_mux_t *mm, char *buf, size_t len );
void mpegts_submux_own_label ( const mpegts_mux_t *mm, char *buf, size_t len );
void mpegts_submux_level ( const mpegts_mux_t *mm, char *buf, size_t len );
/* a chain as the probe writes it, "stage address / stage address" - one
 * space after a name, " / " between stages: the sub-mux of a chain is found
 * by its text. Allocated; a text that is no chain as it is */
char *mpegts_submux_chain_canon ( const char *text );
/* two chains are the same stream: the same text, or the same but for the
 * address fields that are options of their stages (a sub-mux is found by
 * what its chain is of, with or without them) */
int mpegts_submux_chain_same ( const char *a, const char *b );
int mpegts_submux_carried_label ( const char *carrier, const char *label, const char *address,
                                  char *buf, size_t len );

void mpegts_submux_init ( void );
void mpegts_submux_done ( void );

/* what the stages find in a mux: its sub-muxes (mpegts_probe.c). start: 0
 * or why not; apply: make the sub-muxes of what is found. scan: a scan of
 * the mux has started, a probe looks alongside (where its network finds
 * sub-muxes). stop: the mux goes away */
int  mpegts_probe_start ( mpegts_mux_t *mm, int weight, int apply );
int  mpegts_probe_scan_result ( mpegts_mux_t *mm, int result );
int  mpegts_probe_scanning ( mpegts_mux_t *mm );
/* the MATYPE of a mux that is scanned was read (dvb_mux_t lm_matype) */
void mpegts_probe_matype ( mpegts_mux_t *mm );
void mpegts_probe_stop ( mpegts_mux_t *mm );
void mpegts_probe_scan ( mpegts_mux_t *mm );
/* the short hold of the mux after its probe (for the sub-muxes it found)
 * ends: the mux stops for good */
void mpegts_probe_hold_release ( mpegts_mux_t *mm );
void mpegts_submux_create_instance ( mpegts_mux_t *mm );

/*
 * The statistics of the PIDs of a scan (mpegts_network_scan.c): started
 * for the scan of a blindscan tune, the summary at its end (NULL without).
 * The result of such a tune goes back to the blindscan when the probe that
 * looked alongside the scan has ended too (blind_probed: found tells what
 * it made of the mux, -1 it was stopped before its end)
 */
htsmsg_t *mpegts_network_scan_pidstats_end ( mpegts_mux_t *mm, int summary );
htsmsg_t *mpegts_pidstats_msg ( struct mpegts_pidstats *ps, int n );

/*
 * What the PIDs of a mux carry, live (mpegts_pidlive.c): the page asks
 * every second, a measurement no page asks for ends
 */
htsmsg_t *mpegts_pidlive_poll ( const char *uuid, const char *page, int stop, int move,
                                int64_t view, int64_t gen, int inside, const char *open,
                                int64_t igen );
htsmsg_t *mpegts_pidlive_check ( const char *uuid );
void mpegts_pidlive_done ( void );
void mpegts_network_scan_blind_probed ( mpegts_mux_t *mm, int found );

/* of a sub-mux: the title of the stage that makes it ("" none); what the
 * last probe of its parent says it carries ("" none). Of a mux: what it gives
 * the stages of its sub-muxes ("TS", "GS", "IQ"). Whether a chain fits a mux
 * - known stages, each takes what the one before gives, a TS at the end (0;
 * -1 and why) */
void mpegts_submux_type ( const mpegts_mux_t *mm, char *buf, size_t len );
void mpegts_submux_info ( mpegts_mux_t *mm, char *buf, size_t len );
void mpegts_submux_content ( mpegts_mux_t *mm, char *buf, size_t len );
/* what the last probe of a mux found that makes no sub-mux of its own - an
 * input stream or a PID that carries IP, no TS: a line each, "chain\tlabel\t
 * info" */
void mpegts_submux_found_streams ( mpegts_mux_t *mm, char *buf, size_t len );
const char *mpegts_submux_stream_kind ( mpegts_mux_t *mm );
int  mpegts_submux_chain_check
  ( mpegts_mux_t *parent, const char *chain, char *err, size_t errlen );
/* whether an address of the chain holds a key ("biss=") - not taken: the
 * CA client gives the keys, the service of the parent descrambles */
int  mpegts_submux_chain_has_key ( const char *text );
char *mpegts_submux_chain_no_key ( const char *text );
/* whether the PMT of the service had the PID when it was read last (with
 * s_stream_mutex) */
int  mpegts_service_pmt_lists ( const mpegts_service_t *s, uint16_t pid );
int  mpegts_service_hbbtv ( const mpegts_service_t *ms );
int  mpegts_service_lists_pid ( const mpegts_service_t *ms, int pid, int type );
size_t mpegts_service_stream_note ( const char *p, const char **end, char *buf, size_t len,
                                   int *ssu, int *hbbtv );
int  mpegts_service_ait_pid ( const mpegts_service_t *ms, int pid );
int  mpegts_service_ait_pid_add ( mpegts_service_t *ms, int pid );
int  mpegts_service_ait_pids_keep ( mpegts_service_t *ms );
int  mpegts_service_hbbtv_only ( const mpegts_service_t *ms );
/* the name the RDS of a radio service sends (a PS, UTF-8): it names the
 * service when that has none - no SDT name, none set (from any thread:
 * the service is named in a tasklet) */
void mpegts_service_rds_name ( const char *service_uuid, const char *name );
void mpegts_service_rds_pty ( const char *service_uuid, int pty );
/* the service of the parent whose PMT lists the PIDs of the first stage of
 * the chain, 0: none (or more than one) */
uint16_t mpegts_submux_chain_service ( mpegts_mux_t *parent, const char *text );
uint16_t mpegts_submux_chain_new ( mpegts_mux_t *sub );

/* the sub-mux of a mux with this chain, NULL none; a new one (the tuning of
 * the parent, the chain, the label) */
mpegts_mux_t *mpegts_submux_find ( mpegts_mux_t *parent, const char *chain );
mpegts_mux_t *mpegts_submux_create
  ( mpegts_mux_t *parent, const char *chain, const char *label );

/* the mux mm_sub_parent names (that of a sub-mux, the window of a carrier
 * of a radio), NULL: none, or it is mm itself */
mpegts_mux_t *mpegts_submux_parent ( const mpegts_mux_t *mm );
/* the way a mux is tuned through now - a sub-mux: its transponder
 * (MM_PATH_FIXED, MM_PATH_ROTOR); MM_PATH_NONE: not tuned, or by an input
 * that tells no way. And the same as the flag of a subscription that keeps
 * to that way (SUBSCRIPTION_PATH_*, 0 for none): it joins the tune that
 * runs, and no dish is turned for it */
int mpegts_mux_path_tuned ( mpegts_mux_t *mm );
int mpegts_mux_path_tuned_flags ( mpegts_mux_t *mm );
/* the way down: the muxes that name parent so - the one after prev, the
 * first for NULL (a mux is no child of itself). Who wants only some of
 * them (with a chain, running, not being deleted) tests that itself; who
 * deletes one in the walk starts over */
mpegts_mux_t *mpegts_submux_child
  ( const mpegts_mux_t *parent, const mpegts_mux_t *prev );
#define MPEGTS_SUBMUX_FOREACH(sub, parent) \
  for ((sub) = mpegts_submux_child((parent), NULL); (sub) != NULL; \
       (sub) = mpegts_submux_child((parent), (sub)))

#if ENABLE_DECAP
/* the streams inside a mux for its live view (mpegts_pidlive_sub.c): what
 * the stages find in it, and the PIDs and tables of the transport streams
 * among that which the page has open */
typedef struct mpegts_pidlive_sub mpegts_pidlive_sub_t;
mpegts_pidlive_sub_t *mpegts_pidlive_sub_start
  ( mpegts_mux_t *mm, int weight, int flags, const char **err );
void mpegts_pidlive_sub_stop ( mpegts_pidlive_sub_t *ss );
void mpegts_pidlive_sub_flags ( mpegts_pidlive_sub_t *ss, int flags );
htsmsg_t *mpegts_pidlive_sub_msg
  ( mpegts_pidlive_sub_t *ss, mpegts_mux_t *mm, const char *open, int64_t gen );
/* station logos a stream sends (mpegts_logo.c): the logo of a service as
 * the icon of its channels (NULL: none, or not to be used); the file of a
 * service that is deleted with its configuration */
const char *mpegts_logo_service_icon ( mpegts_service_t *ms );
void mpegts_logo_service_delete ( mpegts_service_t *ms );
/* an input stream of a multistream transponder: a sub-mux of the transponder
 * with the chain "bbf-ts stream=<n>" - also tuned directly, by a tuner that
 * picks the stream itself. Its stream, -1 for another mux */
int  mpegts_submux_isi ( const mpegts_mux_t *mm );
/* the service of its parent a sub-mux is carried in, NULL: none, or it is
 * not there */
mpegts_service_t *mpegts_submux_carrier ( const mpegts_mux_t *mm );
/* a scan of a transponder no tuner of its network hears as BBFrames goes to
 * its input streams (its own TS would be one of them, picked by the
 * demodulator) where a tuner picks them itself: 1 when it did */
int  mpegts_submux_scan_streams ( mpegts_mux_t *mm, int weight, int flags, int delay );
void mpegts_submux_streams_result ( mpegts_mux_t *mm );
/* a tuner of its network can take the input stream mm: out of the BBFrames
 * of its transponder or directly (1 for other muxes) */
int  mpegts_submux_isi_reachable ( mpegts_mux_t *mm );
int  mpegts_submux_network_frames ( mpegts_network_t *mn );
int  mpegts_submux_scan_wait ( mpegts_mux_t *mm );
/* Called when the scan of a mux ends with a result. No receiver reports on an
 * unpacked sub-mux itself, so this notes the way its transponder is tuned
 * through, and whether the tuner received the transponder or found no signal
 * there (global_lock) */
void mpegts_submux_scan_ends ( mpegts_mux_t *mm );
/* the sub-muxes of parent that run on the sub-mux input stop (parent is
 * deleted or stops for good) */
void mpegts_submux_stop_children ( mpegts_mux_t *parent );
void mpegts_submux_delete_children ( mpegts_mux_t *parent );
/* whether the sub-mux mm runs on the present tune of its parent: not if it
 * is not running, if a tuner takes it directly, or if its subscription on
 * the parent is looking for a tuner */
int  mpegts_submux_on_parent ( const mpegts_mux_t *mm );
mpegts_mux_t *mpegts_submux_root ( mpegts_mux_t *mm );
/* mm or a sub-mux below it has services */
int  mpegts_submux_tree_has_services ( mpegts_mux_t *mm );
/* Is a service from the transport stream of mm mapped to a channel? This
 * includes the sub-muxes in that stream on all levels, but not those that are
 * extracted from the BBFrames of mm. */
int  mpegts_submux_ts_mapped ( mpegts_mux_t *mm );
#else
static inline int mpegts_submux_isi ( const mpegts_mux_t *mm ) { return -1; }
static inline mpegts_service_t *mpegts_submux_carrier ( const mpegts_mux_t *mm ) { return NULL; }
static inline void mpegts_submux_stop_children ( mpegts_mux_t *parent ) { }
static inline void mpegts_submux_delete_children ( mpegts_mux_t *parent ) { }
static inline int mpegts_submux_on_parent ( const mpegts_mux_t *mm ) { return 0; }
static inline mpegts_mux_t *mpegts_submux_root ( mpegts_mux_t *mm ) { return mm; }
static inline int mpegts_submux_tree_has_services ( mpegts_mux_t *mm )
  { return !LIST_EMPTY(&mm->mm_services); }
#endif

/* The property "Find sub-muxes" of a network class: on (dflt 1) where
 * sub-muxes come from (satellite and terrestrial carriers, SDR windows),
 * off for the others - in each class itself, a property of a base class
 * has one default for all */
#define MPEGTS_NETWORK_PROP_SUBMUX_FIND(dflt) \
    { \
      .type     = PT_BOOL, \
      .id       = "submux_find", \
      .name     = N_("Find sub-muxes"), \
      .desc     = N_("A scan of a mux looks for what is carried in it - " \
                     "the input streams of a multistream transponder, the " \
                     "TS or DAB ensemble in the datagrams of a PID, the " \
                     "stations of a window of a radio - and makes a " \
                     "sub-mux of each. It takes the tuner some seconds " \
                     "longer."), \
      .off      = offsetof(mpegts_network_t, mn_submux_find), \
      .opts     = PO_ADVANCED, \
      .def.i    = dflt \
    }

mpegts_service_t *mpegts_service_create0
  ( mpegts_service_t *ms, const idclass_t *class, const char *uuid,
    mpegts_mux_t *mm, uint16_t sid, uint16_t pmt_pid, htsmsg_t *conf );

#define mpegts_service_create(t, u, m, s, p, c)\
  (struct t*)mpegts_service_create0(tvh_calloc(1, sizeof(struct t)),\
                                    &t##_class, u, m, s, p, c)

#define mpegts_service_create1(u, m, s, p, c)\
  mpegts_service_create0(tvh_calloc(1, sizeof(mpegts_service_t)),\
                         &mpegts_service_class, u, m, s, p, c)

mpegts_service_t *mpegts_service_create_raw(mpegts_mux_t *mm);

mpegts_service_t *mpegts_service_find 
  ( mpegts_mux_t *mm, uint16_t sid, uint16_t pmt_pid, int create, int *save );

/* the service carries these PIDs of its PMT for a sub-mux (as many as it
 * has room for), and no more for it (uncarry); whether it carries one (with
 * s_stream_mutex). A running service starts anew for a PID it carries now
 * (global_lock) */
void mpegts_service_carry ( mpegts_service_t *s, const uint16_t *pids, int n );
void mpegts_service_uncarry ( mpegts_service_t *s, const uint16_t *pids, int n );
int mpegts_service_carries ( const mpegts_service_t *s, uint16_t pid );

service_t *
mpegts_service_find_e2
  ( uint32_t stype, uint32_t sid, uint32_t tsid, uint32_t onid, uint32_t hash);

mpegts_service_t *
mpegts_service_find_by_pid ( mpegts_mux_t *mm, int pid );

void mpegts_service_autoenable( mpegts_service_t *s, const char *where );

void mpegts_service_update_slave_pids
  ( mpegts_service_t *t, mpegts_service_t *master_filter, int del );

static inline mpegts_service_t *mpegts_service_find_by_uuid0(tvh_uuid_t *uuid)
  { return idnode_find0(uuid, &mpegts_service_class, NULL); }

static inline mpegts_service_t *mpegts_service_find_by_uuid(const char *uuid)
  { return idnode_find(uuid, &mpegts_service_class, NULL); }

void mpegts_service_unref ( service_t *s );

void mpegts_service_delete ( service_t *s, int delconf );

int64_t mpegts_service_channel_number ( service_t *s );

/*
 * MPEG-TS event handler
 */

typedef struct mpegts_listener
{
  LIST_ENTRY(mpegts_listener) ml_link;
  void *ml_opaque;
  void (*ml_mux_start)  (mpegts_mux_t *mm, void *p);
  void (*ml_mux_stop)   (mpegts_mux_t *mm, void *p, int reason);
  void (*ml_mux_create) (mpegts_mux_t *mm, void *p);
  void (*ml_mux_delete) (mpegts_mux_t *mm, void *p);
} mpegts_listener_t;

extern LIST_HEAD(mpegts_listeners, mpegts_listener) mpegts_listeners;

#define mpegts_add_listener(ml)\
  LIST_INSERT_HEAD(&mpegts_listeners, ml, ml_link)

#define mpegts_rem_listener(ml)\
  LIST_REMOVE(ml, ml_link)

#define mpegts_fire_event(t, op)\
{\
  mpegts_listener_t *ml;\
  LIST_FOREACH(ml, &mpegts_listeners, ml_link)\
    if (ml->op) ml->op(t, ml->ml_opaque);\
} (void)0

#define mpegts_fire_event1(t, op, arg1)\
{\
  mpegts_listener_t *ml;\
  LIST_FOREACH(ml, &mpegts_listeners, ml_link)\
    if (ml->op) ml->op(t, ml->ml_opaque, arg1);\
} (void)0

/*
 * misc
 */
void eit_nit_callback(mpegts_table_t *mt, uint16_t nbid, const char *name, uint32_t priv);
void eit_sdt_callback(mpegts_table_t *mt, uint32_t priv);

#endif /* __TVH_MPEGTS_H__ */

/******************************************************************************
 * Editor Configuration
 *
 * vim:sts=2:ts=2:sw=2:et
 *****************************************************************************/
