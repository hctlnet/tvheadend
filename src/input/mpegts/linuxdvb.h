/*
 *  Tvheadend - Linux DVB input system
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

#ifndef __TVH_LINUX_DVB_H__
#define __TVH_LINUX_DVB_H__

void linuxdvb_init ( int mask );

void linuxdvb_done ( void );

idnode_set_t *linuxdvb_root ( void );

struct mpegts_network;
void linuxdvb_satconf_network_delete ( struct mpegts_network *mn, int delconf );

/* the ways a network is received through (the enabled satconf elements of
 * enabled tuners that have it): 1 << MM_PATH_FIXED, 1 << MM_PATH_ROTOR, or
 * both */
int linuxdvb_path_of_network ( struct mpegts_network *mn );

/* the way a scan of a mux that asks for none takes at a position both
 * reach, when its turn comes: the rotor while the dish stands there (as far
 * as ng knows), else the fixed dish (MM_PATH_*); MM_PATH_NONE for a network
 * with one way */
int linuxdvb_path_scan ( struct mpegts_mux *mm );
/* The way in which the mux will be received when a subscription starts it,
 * whichever tuner is used. This is the way of the running tune, unless that
 * tune ends for the subscription. Otherwise it is the one the subscription asks
 * for, or else the one chosen for the mux. MM_PATH_NONE for a network with only
 * one way */
int linuxdvb_path_of_start ( struct mpegts_mux *mm, int flags, int weight );
/* whether the mux can be received in both ways, and neither has a signal at
 * present: the last scan or a recent tune through each of them has failed */
int linuxdvb_path_none_receives ( const struct mpegts_mux *mm );
/* before such a scan: where the dish stands now is asked of the external
 * rotor command ("where"; nothing to ask without one). The global lock is
 * let go meanwhile: the network by its uuid, the caller finds it again */
void linuxdvb_path_scan_ask ( const char *net_uuid );

#if ENABLE_LINUXDVB_NEUMO
/* blindscan of a DVB-S network (global_lock): the spectrum of the
 * polarisations ("H", "V", "HV") from start to end (kHz, 0 = 10700000 and
 * 12750000) on a free Neumo tuner; the carriers in it. lock_snr >= 0: then
 * a tune (linuxdvb_blindscan_tune) at each carrier at least this far above
 * the noise (0.01 dB) where the network has no transponder. path: through
 * the element of that way only (MM_PATH_FIXED, MM_PATH_ROTOR; MM_PATH_NONE
 * any) - the tunes of carriers then too. Errors: EBUSY (*err says why),
 * EIO */
int linuxdvb_blindscan_start
  ( struct mpegts_network *mn, const char *pols, uint32_t start, uint32_t end,
    int lock_snr, int path, const char **err );
/* run: only that live view (linuxdvb_live_run_t), 0 whatever runs */
void linuxdvb_blindscan_stop ( struct mpegts_network *mn, uint32_t run );
/* the live view of a DVB-S network (global_lock), to point a dish by hand:
 * the spectrum of one window (freq, span: kHz; pol "H" or "V") again and
 * again on a free Neumo tuner, each sweep a message "blindscan_live"; the
 * dish stays where it stands, where it is is not known afterwards. Asked
 * again while it runs: the window may change, and it goes on - it ends when
 * not asked for 15 s (linuxdvb_blindscan_stop ends it at once). _lock: a
 * second tuner of the RF input (through Unicable: one with a user band of its
 * own) locks to the carrier at freq (symbol rate sr) and tells C/N and level
 * with each sweep; freq 0 no more. 0, or an error (*err says why);
 * EINPROGRESS: the one before was stopped and has not ended yet - ask again
 * shortly */
typedef struct linuxdvb_live_run {
  uint32_t id;      /* of this live view ("run" of its messages) */
  int      path;    /* the way its tuner has: MM_PATH_FIXED, MM_PATH_ROTOR */
  uint32_t span_max; /* kHz of the widest window it can fill: a user band of Unicable is narrow */
} linuxdvb_live_run_t;
int linuxdvb_blindscan_live
  ( struct mpegts_network *mn, uint32_t freq, uint32_t span, const char *pol, int path,
    linuxdvb_live_run_t *run, const char **err );
int linuxdvb_blindscan_live_lock
  ( struct mpegts_network *mn, uint32_t freq, uint32_t sr, const char **err );
/* the network is deleted: its blindscan ends, its result goes */
void linuxdvb_blindscan_network_gone ( struct mpegts_network *mn );
/* a blind tune at freq (kHz) with the polarisation ("H", "V") and symbol
 * rate, within range (kHz, the full width; 0: from the symbol rate), of the
 * transponder mux names (its uuid) - the carrier is where freq says, which
 * need not be where the mux has it; 0 and NULL: as the mux has them. With
 * mux NULL the transponder at freq is taken, of several the nearest, else a
 * new one is made. An outdated transponder is tuned where the carrier is,
 * any other at its own frequency. Scanned; a new one is deleted when
 * nothing was found. path: its scan through that way only (MM_PATH_NONE
 * any). The mux in muxuuid (UUID_HEX_SIZE) */
int linuxdvb_blindscan_tune
  ( struct mpegts_network *mn, const char *mux, uint32_t freq, const char *pol,
    uint32_t sr, uint32_t range, int path, const char **err, char *muxuuid );
/* state and the last result, spectra reduced to points points (0 = all) */
htsmsg_t *linuxdvb_blindscan_result ( struct mpegts_network *mn, int points );
void linuxdvb_blindscan_done ( void );

/*
 * LNB alignment. Both functions are called with global_lock held.
 *
 * linuxdvb_lnb_align_start() has a tuner measure how far off their true
 * frequencies the reference carriers of a DVB-S network are received, and sets
 * the correction of the LNB's local oscillators accordingly at every satconf
 * element that uses this LNB. A dish with a rotor is moved to the satellite
 * first.
 *
 * lnb is the uuid of a satconf element that uses the LNB. If it is NULL, an LNB
 * is chosen, preferably that of a fixed dish. refs are the reference carriers
 * of the low and the high band, each a mux of the network and the frequency at
 * which it is transmitted. If the mux is NULL, the correction and the stored
 * reference carrier of that band stay as they are. The carriers that are found
 * are stored as the reference carriers of the network (lm_lnb_ref).
 *
 * The function returns 0, or an error code with the reason in *err. The message
 * "lnb_align" announces every step, and linuxdvb_blindscan_stop() cancels the
 * alignment.
 *
 * linuxdvb_lnb_align_status() returns the LNBs of the network, its transponders
 * with the band in which each of them is received, and the current or last
 * alignment.
 */
typedef struct linuxdvb_lnb_ref {
  const char *mux;
  uint32_t    freq;   /* kHz */
} linuxdvb_lnb_ref_t;
int linuxdvb_lnb_align_start
  ( struct mpegts_network *mn, const char *lnb, const linuxdvb_lnb_ref_t refs[2],
    const char **err );
htsmsg_t *linuxdvb_lnb_align_status ( struct mpegts_network *mn, const char *lnb );
#endif

#endif /* __TVH_LINUX_DVB_H__ */

/******************************************************************************
 * Editor Configuration
 *
 * vim:sts=2:ts=2:sw=2:et
 *****************************************************************************/
