/*
 *  Tvheadend - the MODCODs of DVB-S, DVB-S2 and DVB-S2X carriers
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

#ifndef __TVH_DVB_MODCOD_H__
#define __TVH_DVB_MODCOD_H__

#include <stdint.h>

/* a MODCOD (modulation and code rate) and the C/N a carrier needs with it */
typedef struct dvb_modcod {
  uint8_t     code;      /* the number of the Neumo driver (stid135, enum fe_sat_modcode) */
  const char *name;      /* "8PSK 3/4", "16APSK 26/45 short", "QPSK 3/4 (DVB-S)" */
  int16_t     need;      /* Es/N0 (0.01 dB) quasi error free, before a margin of our own: APSK
                          * through a non-linear (hard limited) amplifier, the others linear */
  int16_t     linear;    /* ... through a linear channel */
  uint8_t     derived;   /* the non-linear value is derived, the norm has none */
} dvb_modcod_t;

/* the MODCOD of a driver number, NULL: not one we know (a reserved one, VL-SNR, DSS) */
const dvb_modcod_t *dvb_modcod_find ( int code );

/* the driver number of a carrier of constant coding by its tuning (tvh's delivery system, modulation and FEC
 * enums); -1 when that is no MODCOD of the table (AUTO, unknown) */
int dvb_modcod_of_tuning ( int delsys, int modulation, int fec );

#endif /* __TVH_DVB_MODCOD_H__ */
