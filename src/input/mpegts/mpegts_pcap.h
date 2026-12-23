/*
 *  Tvheadend - MPEG-TS: the IP datagrams inside a mux as a capture file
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

#ifndef __TVH_MPEGTS_PCAP_H__
#define __TVH_MPEGTS_PCAP_H__

#include "sbuf.h"

/*
 * What a mux carries as IP - the datagrams of an MPE PID, of a GSE stream -
 * is unpacked by the stages of sub-muxes on the way to a transport stream.
 * Here a chain of them ends with the datagrams ("mpe pid=102"; "t2mi
 * pid=4096 / gse stream=0"), and they are written as a capture file (pcap,
 * the packets as raw IP) - for a program that reads packets, where
 * tvheadend makes nothing of what they carry.
 *
 * Where no stage makes datagrams of a stream - GSE of types it does not
 * know, frames of a format of their own - the baseband frames themselves are
 * asked for: a chain that ends with "frames" (of a mux that gives frames
 * "frames" alone; of one input stream "frames stream=<n>"; "t2mi pid=4096 /
 * frames"). Each frame, its header first, is the payload of a UDP datagram
 * made up for it, from 192.0.2.1 to 192.0.2.2 port 52000; the port it comes
 * from is 52000 plus the number of its stream.
 */

typedef struct mpegts_pcap mpegts_pcap_t;

#define MPEGTS_PCAP_MIME "application/vnd.tcpdump.pcap"

/* The stages of the chain, opened on what mm gives (global lock); pids: the
 * PIDs of the mux they need (added). NULL: none, err says why */
mpegts_pcap_t *mpegts_pcap_open
  ( mpegts_mux_t *mm, const char *chain, mpegts_apids_t *pids, char *err, size_t errlen );

/* Of the datagrams only those to many are written from now on - to a
 * multicast group, to the broadcast address: what is sent to all who
 * receive the carrier, not the traffic of single hosts behind it. -1: the
 * capture is one of frames */
int mpegts_pcap_only_multicast ( mpegts_pcap_t *pc );

/* the head of a capture file */
void mpegts_pcap_head ( sbuf_t *out );

/* packets of the mux (len: a multiple of 188): the datagrams that are whole
 * with them are added to out, a record each, with the time of now */
void mpegts_pcap_packets ( mpegts_pcap_t *pc, const uint8_t *tsb, size_t len, sbuf_t *out );

/* how many datagrams, or frames, it gave */
uint64_t mpegts_pcap_count ( const mpegts_pcap_t *pc );

void mpegts_pcap_close ( mpegts_pcap_t *pc );

#endif /* __TVH_MPEGTS_PCAP_H__ */
