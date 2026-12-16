/*
 *  tvheadend, the data stream elements of AAC frames
 *  Copyright (C) 2026 Tvheadend contributors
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

#ifndef AAC_DSE_H
#define AAC_DSE_H

#include <stdint.h>

/*
 * The bytes of the data stream elements (DSE) of an AAC raw_data_block
 * (ISO/IEC 14496-3, 4.4.2.1): the ancillary data of a broadcast - RDS via
 * UECP of a radio station. A DSE sits behind the channel elements, so the
 * block is read through by its syntax (the Huffman codes of its scale
 * factors and spectral data) - nothing is decoded.
 *
 * buf: the block from bit start to bit end; sfi: the sampling frequency
 * index of the AAC core (of HE-AAC: half the output rate). The bytes of all
 * its DSEs go to out (up to cap, the rest is cut). Returns how many, -1
 * where the block cannot be read through (a coupling channel element, a
 * predictor or gain control - not of AAC LC -, a broken block).
 */
int aac_dse_read ( const uint8_t *buf, int start, int end, int sfi,
                   uint8_t *out, int cap );

#endif /* AAC_DSE_H */
