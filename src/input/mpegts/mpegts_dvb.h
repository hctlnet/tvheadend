/*
 *  Tvheadend - MPEGTS DVB support routines and defines
 *  Copyright (C) 2013 Adam Sutton
 *  Copyright (C) 2014 Jaroslav Kysela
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

#ifndef __TVH_MPEGTS_DVB_H__
#define __TVH_MPEGTS_DVB_H__

#include "dvb_path_meter.h"

typedef struct dvb_network
{
  mpegts_network_t;

  /*
   * Network type
   */
  dvb_fe_type_t ln_type;

  /*
   * A network of software defined radios: the bands a scan of the network
   * looks through for carriers
   */
  int           ln_sdr_fm;
  int           ln_sdr_dab;
  int           ln_sdr_am;

  /*
   * A PAT or SDT with transport stream ID 0 is a real one for every mux of
   * the network (as the option of a mux)
   */
  int ln_tsid_accept_zero;
} dvb_network_t;

/* the PID the Neumo driver puts the BBFrames of a transponder in */
#define DVB_BBFRAMES_PID 0x10e

/* the MODCODs a transponder keeps (lm_modcods), and for how long after
 * they were seen last */
#define DVB_MUX_MODCODS     24
#define DVB_MUX_MODCOD_DAYS 30

typedef struct dvb_mux
{
  mpegts_mux_t;

  /*
   * Tuning information
   */
  dvb_mux_conf_t lm_tuning;

  /*
   * The tuner delivers the BBFrames of the transponder in place of a
   * transport stream (DVB-S2, a driver that puts them out): in the packets
   * of DVB_BBFRAMES_PID, all its streams. Its sub-muxes are unpacked from
   * them
   */
  int            lm_frames;

  /*
   * MATYPE-1 of the stream the tuner locked at this tune (DVB-S2, EN 302
   * 307-1 5.1.6: single or multiple input streams, TS or not); -1 not known.
   * A scan decides by it whether the transponder is tuned for its BBFrames
   */
  int            lm_matype;

  /*
   * A scan tuned the transponder for its BBFrames on that MATYPE and its
   * frames were not looked at yet (lm_frames_trial: 0x100 | that MATYPE):
   * the tuner reads the MATYPE once, as it locks, and may read what is not
   * there yet. The frames confirm it - then it is kept and saved - or take
   * it back.
   * lm_frames_refuted: they took it back; the scan that follows does not
   * go by the MATYPE of the tuner
   */
  int            lm_frames_trial;
  int            lm_frames_refuted;

  /*
   * A transponder of input streams made at the load, when its network had
   * no tuners yet to tell whether one gives BBFrames: decided when they are
   * there (dvb_network_isi_tuners_known(), not saved)
   */
  int            lm_frames_undecided;

  /*
   * A mux of an SDR network is a carrier - an FM or AM station at its
   * frequency, a DAB block - or, this set, a window of the spectrum: what a
   * radio is tuned to and delivers the samples of. The carriers in a window
   * are its sub-muxes; the windows are made as they are needed and shown
   * nowhere (mm_hidden)
   */
  int            lm_sdr_window;

  /*
   * A tune asked for from a blindscan (linuxdvb_blindscan_tune(), not
   * saved): its next scan tunes blind within lm_blindscan_range (kHz) and
   * takes frequency and parameters from the demodulator.
   * DVB_MUX_BLINDSCAN_NEW: the blindscan created it, a failed scan deletes
   * it again
   * DVB_MUX_BLINDSCAN_LOCKED: the demodulator locked a carrier for it (a
   * failed scan then had no data, else no lock)
   * lm_blindscan_wait: its scan has ended (with this result), the probe of
   * the stages still looks at it - the blindscan hears the whole when that
   * has ended too
   * lm_blindscan_freq0: the frequency it had before the tune moved it to
   * the carrier asked for (0: not moved) - it gets it back when the search
   * there fails
   */
  int      lm_blindscan_tune;
  uint32_t lm_blindscan_range;
  int      lm_blindscan_wait;
  uint32_t lm_blindscan_freq0;

  /*
   * DVB-S: the present tuning parameters locked at lm_tuning_ok
   * (lm_tuning_ok_key: dvb_mux_tuning_key() of them then; lm_tuning_ok_src:
   * DVB_MUX_TUNING_LOCKED, or DVB_MUX_TUNING_READ when they were read from
   * the demodulator); tunes with them failed from lm_tuning_failed_first
   * to lm_tuning_failed. The NIT does not change trusted parameters
   * (dvb_mux_tuning_trusted). lm_tuning_ok_saved: the lm_tuning_ok of
   * the configuration saved last (not saved itself)
   */
  time_t   lm_tuning_ok;
  uint32_t lm_tuning_ok_key;
  int      lm_tuning_ok_src;
  time_t   lm_tuning_failed_first;
  time_t   lm_tuning_failed;
  time_t   lm_tuning_ok_saved;

  /*
   * DVB-S: if the mux is a reference carrier for the LNB alignment
   * (linuxdvb_lnb_align_start()), the frequency at which it is transmitted
   * (kHz), which can differ from the one in the tuning data above. 0 if the
   * mux is not a reference carrier.
   */
  uint32_t lm_lnb_ref;

  /*
   * DVB-S: the orbital position that the NIT actual gives for this mux.
   * lm_nit_pos_read is set once a position has been read, lm_nit_pos_now
   * only if that was during the last tune. After a scan, the timer checks
   * whether the mux is a transponder of a neighbouring satellite
   * (dvb_network_twin_*). This is done outside the table callbacks, because
   * it may set the mux to ignored.
   */
  int       lm_nit_pos_read;
  int       lm_nit_pos_now;
  int       lm_nit_pos;
  mtimer_t  lm_twin_timer;

  /*
   * DVB-S2/S: the MODCODs seen on the transponder (dvb_modcod.c), each
   * with its share of the frames (per mille) at the tune that saw it last
   * - 0 once a later tune did not see it - and the time; from the list of
   * the tuner (an ACM/VCM or multistream carrier, list 1), else the MODCOD
   * a carrier of constant coding locked to. Kept DVB_MUX_MODCOD_DAYS days
   * after they were last seen; the worst of them tells the C/N the
   * transponder needs (dvb_mux_cn_need). A sub-mux's go to its transponder
   */
  struct dvb_mux_modcod {
    uint8_t  code;
    uint8_t  list;
    uint16_t frac;
    time_t   seen;
  }         lm_modcods[DVB_MUX_MODCODS];
  int       lm_nmodcods;
  time_t    lm_modcods_saved;   /* (when they were last written) */

  /*
   * DVB-S: the C/N (Es/N0, 0.01 dB) the tuner measured on the transponder
   * through each way (MM_PATH_FIXED, MM_PATH_ROTOR), of any tune: the mean
   * of the last seconds of the last tune through it (half a minute at
   * most), and whether its FEC was locked then (the
   * demodulator tells the C/N once it found the carrier, a way too weak
   * for the MODCOD too), and the best mean of a tune in the last
   * DVB_MUX_MODCOD_DAYS days; with the times. A sub-mux's go to its
   * transponder
   */
  struct dvb_mux_cn {
    int16_t  last;
    uint8_t  last_fec;    /* DVB_MUX_CN_*: the FEC locked, did not, no carrier */
    time_t   last_t;      /* 0: none */
    int16_t  best;
    time_t   best_t;
    int16_t  saved;       /* the C/N that was written last, with its last_fec */
    uint8_t  saved_fec;
  }         lm_cn[MM_PATHS];
  time_t    lm_cn_saved;

  /*
   * DVB-S: the data through each way: of the last tune through it, which
   * of its windows of DVB_MUX_Q_WINDOW seconds had errors (bit 0 the
   * newest; of the last DVB_MUX_Q_WINDOWS) and how many it measured (up to
   * that many), with the time; the verdict on the way (DVB_MUX_Q_*) and
   * since when - bad data keep clients off it until a tune through it is
   * good again (with about as much data as had the errors), or for
   * DVB_MUX_Q_BAD_AGE after the last one (longer while both ways are bad). A
   * sub-mux's go to its transponder
   */
  struct dvb_mux_q {
    uint8_t  bits;
    uint8_t  n;
    uint8_t  verdict;
    uint32_t data;        /* packets per window when it was made bad */
    time_t   t;           /* 0: none */
    time_t   verdict_t;
  }         lm_q[MM_PATHS];
  time_t    lm_q_saved;

  /*
   * DVB-S: the carrier the values of the ways (lm_cn, lm_q, lm_modcods and
   * mm_path) were measured on (freq 0: not known yet) - those of another
   * one say nothing of it (dvb_mux_ways_check). Not saved: what is loaded
   * belongs to the tuning it is loaded with
   */
  struct dvb_mux_carrier {
    uint32_t freq;
    uint32_t sr;
    int      pol;
    int      pos;
  }         lm_way_carrier;

  /*
   * Frequencies for Mapping
   */
  uint32_t mm_dvb_satip_dvbt_freq;
  uint32_t mm_dvb_satip_dvbc_freq;
  uint32_t mm_dvb_satip_dvbs_freq;
} dvb_mux_t;

#define DVB_MUX_BLINDSCAN_TUNE 1
#define DVB_MUX_BLINDSCAN_NEW  2
#define DVB_MUX_BLINDSCAN_LOCKED 4

/* a tune a blindscan asked for waits or runs on the mux: it is tuned blind,
 * with all its PIDs, and its end is told */
static inline int dvb_mux_blind_tune ( const dvb_mux_t *lm )
  { return (lm->lm_blindscan_tune & DVB_MUX_BLINDSCAN_TUNE) != 0; }

/* a blind tune moved the mux to another frequency (lm_blindscan_freq0) and
 * has not locked there. The mux returns to its old frequency when nothing
 * is found, so what this tune tells says nothing about the carrier the mux
 * had: none of it is kept for the ways of the mux or counts against its
 * tuning */
static inline int dvb_mux_blind_moved ( const dvb_mux_t *lm )
  { return dvb_mux_blind_tune(lm) && lm->lm_blindscan_freq0 != 0 &&
           !(lm->lm_blindscan_tune & DVB_MUX_BLINDSCAN_LOCKED); }

/* a new mux its blind tune let go (nothing found, or the carrier is
 * another mux): to be deleted, and not tuned blind any more until then */
static inline int dvb_mux_blind_gone ( const dvb_mux_t *lm )
  { return (lm->lm_blindscan_tune & (DVB_MUX_BLINDSCAN_TUNE | DVB_MUX_BLINDSCAN_NEW)) ==
           DVB_MUX_BLINDSCAN_NEW; }

#define DVB_MUX_TUNING_LOCKED 1 ///< a tune with them locked
#define DVB_MUX_TUNING_READ   2 ///< read from the demodulator at a lock

/* the scan of a blindscan tune ended (mpegts_network_scan.c). content: the
 * statistics of its PIDs (taken). probing: the probe of the stages still
 * looks, this is not the last word - unless the mux goes (1: it does) */
int dvb_mux_blindscan_done ( dvb_mux_t *lm, int result, htsmsg_t *content, int probing );

/* MODCODs the tuner saw on mm (a sub-mux: on its transponder) since the
 * tune: their driver numbers and shares of the frames (per mille) - list:
 * the tuner's list of an ACM/VCM carrier, else the one MODCOD of a
 * carrier of constant coding; merged into those the transponder keeps.
 * And the C/N it needs: that of its worst MODCOD (0.01 dB, Es/N0 before a
 * margin of our own); none seen yet (it never locked): that of the MODCOD of
 * its tuning, *from_tuning set (NULL: not told); INT_MIN when neither */
void       dvb_mux_modcods_seen
  ( mpegts_mux_t *mm, const uint8_t *codes, const uint16_t *fracs, int n, int list );
int        dvb_mux_cn_need ( const dvb_mux_t *lm, int *from_tuning );
#define DVB_MUX_CN_NOFEC    0   ///< a C/N, the FEC did not lock
#define DVB_MUX_CN_FEC      1   ///< ... it locked
#define DVB_MUX_CN_NOCARRIER 2  ///< the tune found no carrier: no C/N
#define DVB_MUX_CN_NOLOCK   3   ///< a carrier, the demodulator did not lock on it: no C/N
/* what is known of the ways goes when mm is tuned to another carrier than
 * it was measured on (another position, polarisation, frequency or symbol
 * rate, more than the steps a lock corrects them by); at every change of mm
 * and before something new is kept */
void       dvb_mux_ways_check ( mpegts_mux_t *mm );
/* the C/N (0.01 dB) the tuner measured on mm (a sub-mux: on its
 * transponder) through a way at a tune: the mean of its last samples
 * (n of them), fec: DVB_MUX_CN_*; DVB_MUX_CN_NOCARRIER / _NOLOCK with n 0:
 * a tune long enough found no carrier, or one the demodulator never locked
 * on (the driver tells no C/N then - its search failed, also when the FEC
 * alone did not lock) */
void       dvb_mux_cn_seen ( mpegts_mux_t *mm, int path, int cn, int fec, int n );
/* a verdict "bad" counts for this many seconds after the last window ... */
#define DVB_MUX_Q_BAD_AGE   (24 * 3600)
/* ... and for this many while the data through the other way are bad as well */
#define DVB_MUX_Q_BOTH_AGE  (30 * 24 * 3600)
/* the windows of a tune of mm (a sub-mux: of its transponder) through a
 * way so far; 1: they made the verdict on the way bad just now */
int        dvb_mux_quality_seen ( mpegts_mux_t *mm, int path, const dvb_path_meter_t *m );
/* the way has bad data for mm (a sub-mux: for its transponder) */
int        dvb_mux_path_bad_data ( const mpegts_mux_t *mm, int path );
/* of two ways with bad data the C/N speaks for this one: at the last tune
 * through each it was DVB_MUX_CN_BETTER (0.01 dB) higher, and that of the
 * other one is short of what the MODCODs of mm need (or that is not known) */
#define DVB_MUX_CN_BETTER   100
int        dvb_mux_path_cn_better ( const mpegts_mux_t *mm, int path, int other );
/* the last tune of mm (a sub-mux: of its transponder) through the way that
 * was measured had its FEC locked */
int        dvb_mux_path_locked ( const mpegts_mux_t *mm, int path );

uint32_t   dvb_mux_tuning_key ( const dvb_mux_conf_t *dmc );
void       dvb_mux_tuning_confirmed ( dvb_mux_t *lm, int src );
void       dvb_mux_tuning_failed ( dvb_mux_t *lm );
int        dvb_mux_tuning_trusted ( const dvb_mux_t *lm );

/*
 * Network
 */

extern const idclass_t dvb_network_class;
extern const idclass_t dvb_network_dvbt_class;
extern const idclass_t dvb_network_dvbc_class;
extern const idclass_t dvb_network_dvbs_class;
extern const idclass_t dvb_network_atsc_t_class;
extern const idclass_t dvb_network_atsc_c_class;
extern const idclass_t dvb_network_cablecard_class;
extern const idclass_t dvb_network_isdb_t_class;
extern const idclass_t dvb_network_isdb_c_class;
extern const idclass_t dvb_network_isdb_s_class;
extern const idclass_t dvb_network_dtmb_class;
extern const idclass_t dvb_network_dab_class;
extern const idclass_t dvb_network_sdr_class;

void dvb_network_init ( void );
void dvb_network_done ( void );

static inline dvb_network_t *dvb_network_find_by_uuid(const char *uuid)
  { return idnode_find(uuid, &dvb_network_class, NULL); }

const idclass_t *dvb_network_class_by_fe_type(dvb_fe_type_t type);
dvb_fe_type_t dvb_fe_type_by_network_class(const idclass_t *idc);

idnode_set_t *dvb_network_list_by_fe_type(dvb_fe_type_t type);

dvb_network_t *dvb_network_create0
  ( const char *uuid, const idclass_t *idc, htsmsg_t *conf );

dvb_mux_t *dvb_network_find_mux
  ( dvb_network_t *ln, dvb_mux_conf_t *dmc, uint32_t onid, uint32_t tsid, int check, int approx_match );
dvb_mux_t *dvb_network_find_mux_existing ( dvb_network_t *ln, dvb_mux_conf_t *dmc );
/* a mux of the network whose carrier overlaps the one at dmc (DVB-S), of
 * any state; NULL: none */
dvb_mux_t *dvb_network_carrier_at ( dvb_network_t *ln, const dvb_mux_conf_t *dmc );

const idclass_t *dvb_network_mux_class(mpegts_network_t *mn);

/* the TS of an input stream of a multistream transponder, from its NIT: the
 * transponder (no ids, no TS of its own) and the input stream as its sub-mux
 * ("bbf-ts stream=<n>", the ids of the TS); ts 0: a stream of another kind,
 * only the transponder. Returns the sub-mux; the transponder in *transponder
 * (when not NULL) */
mpegts_mux_t *dvb_network_create_isi_mux
  ( mpegts_network_t *mn, void *origin, uint32_t onid, uint32_t tsid,
    dvb_mux_conf_t *dmc, int force, int ts, mpegts_mux_t **transponder );
/* mm is a transponder of input streams, it has no TS of its own (tuned for
 * its BBFrames, or an input stream of it is a sub-mux) */
int dvb_network_isi_is_transponder ( mpegts_mux_t *mm );
/* the tuners are there: the transponders made at the load are tuned for
 * their BBFrames where a tuner of their network gives them */
void dvb_network_isi_tuners_known ( void );
int dvb_network_get_orbital_pos(mpegts_network_t *mn);

/* transponders of a neighbouring satellite (a dish that receives it too):
 * the NIT entry of the mux itself (1: it gives another position than that
 * of the network - nothing of it goes into the mux), and the look after a
 * scan that ended well */
int dvb_network_twin_nit(mpegts_mux_t *mm, uint16_t onid, uint16_t tsid,
                         const uint8_t *ptr, int len);
void dvb_network_twin_scan_done(mpegts_mux_t *mm);

void dvb_network_scanfile_set ( dvb_network_t *ln, const char *id );

htsmsg_t * dvb_network_class_scanfile_list ( void *o, const char *lang );

/* a mux failed its scan: a notice when the NIT describes it otherwise too */
void dvb_network_scan_failed ( mpegts_mux_t *mm );

/*
 *
 */
extern const idclass_t dvb_mux_class;
extern const idclass_t dvb_mux_dvbt_class;
extern const idclass_t dvb_mux_dvbc_class;
extern const idclass_t dvb_mux_dvbs_class;
extern const idclass_t dvb_mux_atsc_t_class;
extern const idclass_t dvb_mux_atsc_c_class;
extern const idclass_t dvb_mux_cablecard_class;
extern const idclass_t dvb_mux_isdb_t_class;
extern const idclass_t dvb_mux_isdb_c_class;
extern const idclass_t dvb_mux_isdb_s_class;
extern const idclass_t dvb_mux_dtmb_class;
extern const idclass_t dvb_mux_dab_class;
extern const idclass_t dvb_mux_sdr_class;

dvb_mux_t *dvb_mux_create0
  (dvb_network_t *ln, uint32_t onid, uint32_t tsid,
   const dvb_mux_conf_t *dmc, const char *uuid, htsmsg_t *conf);

#define dvb_mux_create1(n, u, c)\
  dvb_mux_create0(n, MPEGTS_ONID_NONE, MPEGTS_TSID_NONE, NULL, u, c)

/* an input stream tuned directly: the tuning of its transponder now, with
 * its own stream id (nothing for other muxes) */
void dvb_mux_isi_follow ( mpegts_mux_t *mm );
int  dvb_mux_isi_own_tuning ( const dvb_mux_t *lm );

/* a mux a tuner tunes with the mux's own parameters: one at the top, or an
 * input stream a tuner selects itself (one taken out of the BBFrames of
 * its transponder has no tune of its own, nor has another sub-mux). Its
 * locks confirm its tuning and its failed tunes count against it */
static inline int dvb_mux_own_tune ( const mpegts_mux_t *mm )
  { return !mpegts_mux_is_submux(mm) || mpegts_submux_isi(mm) >= 0; }

/* what an input stream has from the tuning of its transponder: where the
 * carrier is and how the stream is found on it. FEC, modulation and the
 * delivery system are each stream's own (VCM, ACM) */
#define ISI_RETUNE_FREQ    0x01
#define ISI_RETUNE_RATE    0x02
#define ISI_RETUNE_PLS     0x04
#define ISI_RETUNE_PILOT   0x08
#define ISI_RETUNE_ROLLOFF 0x10
#define ISI_RETUNE_ALL     0x1f
void dvb_mux_isi_take ( dvb_mux_conf_t *s, const dvb_mux_conf_t *t, int what );

/*
 * SDR networks: the muxes are the carriers; the windows of the spectrum a
 * radio is tuned to for them are muxes too, hidden ones
 */
/* the middle of the window a carrier at freq (Hz) is received in: a carrier
 * is of one window, also where the probe of the window next to it sees it
 * at its edge */
uint32_t dvb_network_sdr_centre ( uint32_t freq );
/* ... and that window: found, or made (create) */
mpegts_mux_t *dvb_network_sdr_window ( dvb_network_t *ln, uint32_t freq, int create );
/* a carrier whose kind is not known yet - made by hand, a frequency alone,
 * no chain: nothing tunes it, the probe of its window says what is there.
 * That window, to be scanned in its place; NULL for any other mux */
mpegts_mux_t *dvb_mux_sdr_scan_through ( mpegts_mux_t *mm );
/* the frequency of what a chain receives in a window with its middle at
 * centre: where its first stage says ("khz=<n>" in its address), else the
 * middle */
uint32_t dvb_mux_sdr_chain_freq ( const char *chain, uint32_t centre );

#endif /* __TVH_MPEGTS_DVB_H__ */
