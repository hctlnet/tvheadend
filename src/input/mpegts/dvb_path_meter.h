/*
 *  Tvheadend - the quality of the data through a way to a transponder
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

#ifndef __TVH_DVB_PATH_METER_H__
#define __TVH_DVB_PATH_METER_H__

#include <stdint.h>

/*
 * The data of a tune in windows of so many seconds, from a moment after the
 * lock (what the start brings - the first packets of a PID, a stage finding
 * its sync - is no fault of the way); a verdict on the way needs so many of them, it looks at the last so
 * many. A loss of the lock makes the window it falls in one with errors,
 * if a stream is in use. No state of tvheadend in here: what goes in are
 * the time (seconds), the lock, and by how much the errors and the packets
 * grew
 */
#define DVB_MUX_Q_SETTLE    3
#define DVB_MUX_Q_WINDOW    10
#define DVB_MUX_Q_MIN       3
#define DVB_MUX_Q_WINDOWS   6

/* the verdict on a way */
#define DVB_MUX_Q_UNKNOWN   0   ///< none
#define DVB_MUX_Q_GOOD      1   ///< its data were good
#define DVB_MUX_Q_BAD       2   ///< ... bad: clients take the other way

/* a window without an error says something with at least so many packets of
 * streams (a radio service of 64 kbit/s has more), one with errors with any
 * packet of a stream; tables alone say nothing */
#define DVB_MUX_Q_PACKETS   400

typedef struct dvb_path_meter {
  int64_t  from;      /* windows may begin then (0: no lock) */
  int64_t  next;      /* the window ends (0: none runs) */
  uint32_t errors;    /* of the window so far */
  uint32_t packets;
  uint8_t  bits;      /* the windows that count: bit 0 the newest, 1 it had errors */
  uint8_t  n;         /* how many, up to DVB_MUX_Q_WINDOWS */
  uint8_t  prev;      /* the window that ended where this one began was counted */
  uint8_t  lost;      /* the last window ended with a loss of the lock: the
                       * next one begins with the lock, without settling */
  int64_t  loss;      /* when the lock was last lost in a way that made a
                       * window bad (0: never) */
  uint32_t data[DVB_MUX_Q_WINDOWS];   /* their packets, the newest first */
} dvb_path_meter_t;

/* the windows of bits that had errors, of the last n */
int dvb_path_meter_bad ( int bits, int n );

/* 1: a window ended that counts (one of a stream with errors or with a loss
 * of the lock, or one with enough packets) */
int dvb_path_meter_feed
  ( dvb_path_meter_t *m, int64_t now, int locked, uint32_t errors, uint32_t packets );

/* Data have been lost on the way from the driver to here, so the current window
 * says nothing about the reception. It does not count, and the next one begins
 * after a while, as after the first lock */
void dvb_path_meter_drop ( dvb_path_meter_t *m, int64_t now );

/* the mean of the packets of the windows that count */
uint32_t dvb_path_meter_data ( const dvb_path_meter_t *m );

/* the verdict after a window: bad with errors in need (the setting, 0: never)
 * of the last windows; good with fewer in all of them, or none in at least
 * DVB_MUX_Q_MIN; else the one before. bad_data: the packets per window the
 * bad one was made with - only windows with at least half of it lift it */
int dvb_path_meter_verdict
  ( const dvb_path_meter_t *m, int need, int verdict, uint32_t bad_data );

#endif /* __TVH_DVB_PATH_METER_H__ */
