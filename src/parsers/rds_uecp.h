/*
 *  tvheadend, RDS in UECP frames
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

#ifndef RDS_UECP_H
#define RDS_UECP_H

#include <stdint.h>

/*
 * RDS in the frames of the Universal Encoder Communication Protocol (UECP,
 * IEC 62106-10): 0xFE, the address (2 bytes), a sequence counter, the length
 * of the message field, that field, a CRC (2 bytes), 0xFF; the bytes 0xFD to
 * 0xFF in between stuffed as 0xFD 0x00 to 0x02. The message field is one
 * element or several: their code, data and - where they concern one
 * programme - the numbers of its data set and its programme service (PSN).
 */
#define RDS_UECP_MAX      600   /* a frame: up to 263 bytes, twice that stuffed */
#define RDS_UECP_TEXT_MAX 1100  /* the two frames of rds_uecp_text */

/* what rds_uecp_read found */
#define RDS_UECP_NAME  1        /* the first PS: name */
#define RDS_UECP_PTY   2        /* another programme type: pty */

typedef struct rds_uecp {
  /* the frame being collected, after rds_uecp_byte said so the whole one */
  uint8_t buf[RDS_UECP_MAX];
  int     len;                  /* its bytes */
  int     open;                 /* a frame has begun */
  /* what the frames told about the programme */
  int     psn;                  /* its number, -1 not known yet (rds_uecp_read) */
  char    name[8 * 3 + 1];      /* its first PS, "" none yet */
  int     pty;                  /* its programme type, -1 none yet */
  int     early_psn;            /* the last programme type before psn was */
  int     early_pty;            /* known (it comes once a minute), and whose */
  /* rds_uecp_text */
  int     ab;                   /* the A/B flag, turned for a new text */
  char    text[256];            /* the last text */
} rds_uecp_t;

rds_uecp_t *rds_uecp_create ( void );  /* (free() it) */

/* the next byte of a stream of frames: 1 when a whole one with the right
 * CRC ends with it, which is in buf then (its bytes as they came) */
int rds_uecp_byte ( rds_uecp_t *r, uint8_t b );

/* The elements of the frame in buf: what is new in name and pty
 * (RDS_UECP_NAME, RDS_UECP_PTY).
 *
 * Only of the programme the RDS belongs to. A frame can tell the PS and the
 * programme type of other programmes too (EON: those of the other chains of
 * a broadcaster), as the same elements with another PSN. PSN 0 is the
 * programme itself; an encoder that has a number for it (SRG on 13E: 5 to
 * 57) uses that in all of them, also in those EON has not: RadioText,
 * music/speech, the decoder information. These tell the number */
int rds_uecp_read ( rds_uecp_t *r );

/* Frames of a text (len bytes of UTF-8 without control characters, 255 at
 * most) into out (RDS_UECP_TEXT_MAX): RadioText, and the whole text as a DAB
 * dynamic label. Their length, 0 when it is no such text */
int rds_uecp_text ( rds_uecp_t *r, const uint8_t *text, int len, uint8_t *out );

#endif /* RDS_UECP_H */
