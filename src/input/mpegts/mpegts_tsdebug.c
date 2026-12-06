/*
 *  Tvheadend - MPEGTS debug output
 *  Copyright (C) 2015,2016,2017,2018 Jaroslav Kysela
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


#include "input.h"

void
tsdebug_encode_keys
  ( uint8_t *dst, uint16_t sid, uint16_t pid,
    uint8_t keytype, uint8_t keylen, uint8_t *even, uint8_t *odd )
{
  uint32_t pos = 0, crc;

  memset(dst, 0xff, 188);
  dst[pos++] = 0x47; /* sync byte */
  dst[pos++] = 0x1f; /* PID MSB */
  dst[pos++] = 0xff; /* PID LSB */
  dst[pos++] = 0x00; /* CC */
  memcpy(dst + pos, "TVHeadendDescramblerKeys", 24);
  pos += 24;
  dst[pos++] = keytype;
  dst[pos++] = keylen;
  dst[pos++] = (sid >> 8) & 0xff;
  dst[pos++] = sid & 0xff;
  dst[pos++] = (pid >> 8) & 0xff;
  dst[pos++] = pid & 0xff;
  memcpy(dst + pos, even, keylen);
  memcpy(dst + pos + keylen, odd, keylen);
  pos += 2 * keylen;
  crc = tvh_crc32(dst, pos, 0x859aa5ba);
  dst[pos++] = (crc >> 24) & 0xff;
  dst[pos++] = (crc >> 16) & 0xff;
  dst[pos++] = (crc >> 8) & 0xff;
  dst[pos++] = crc & 0xff;
}

void
tsdebug_check_tspkt( mpegts_mux_t *mm, const uint8_t *pkt, int len )
{
  void tsdebugcw_new_keys(service_t *t, int type, uint16_t pid, const uint8_t *odd, const uint8_t *even);
  uint32_t pos, type, keylen, sid, crc;
  uint16_t pid;
  service_t *t;

  /* (the input thread, with the output lock of the input: the services
   * that run on the mux are those of mm_transports) */
  for ( ; len > 0; pkt += 188, len -= 188) {
    if (memcmp(pkt + 4, "TVHeadendDescramblerKeys", 24))
      continue;
    /* type, key length, SID, PID, the even key, the odd key, the CRC of
     * all before it */
    pos = 4 + 24;
    type = pkt[pos + 0];
    keylen = pkt[pos + 1];
    sid = (pkt[pos + 2] << 8) | pkt[pos + 3];
    pid = (pkt[pos + 4] << 8) | pkt[pos + 5];
    pos += 6 + 2 * keylen;
    if (pos > 184)
      continue;
    crc = (pkt[pos + 0] << 24) | (pkt[pos + 1] << 16) |
          (pkt[pos + 2] << 8) | pkt[pos + 3];
    if (crc != tvh_crc32(pkt, pos, 0x859aa5ba))
      continue;
    LIST_FOREACH(t, &mm->mm_transports, s_active_link)
      if (service_id16(t) == sid) break;
    if (!t)
      continue;
    pos = 4 + 24 + 6;
    tvhdebug(LS_DESCRAMBLER, "Keys from MPEG-TS source (PID 0x1FFF)!");
    tsdebugcw_new_keys(t, type, pid, pkt + pos + keylen, pkt + pos);
  }
}
