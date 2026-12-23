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

#include "tvheadend.h"
#include "input.h"
#include "input/mpegts/mpegts_decap.h"
#include "input/mpegts/mpegts_pcap.h"

#include <sys/time.h>

#define PCAP_CHAIN_MAX  8
/* the packets of the file are raw IP: they begin with the IPv4 or IPv6
 * header (LINKTYPE_RAW) - what the stages give */
#define PCAP_LINKTYPE   101
/* the longest packet a record holds: an IP datagram has no more */
#define PCAP_SNAPLEN    65535

typedef struct pcap_link {
  mpegts_pcap_t       *pl_pcap;
  int                  pl_index;
} pcap_link_t;

struct mpegts_pcap {
  int                  pc_n;                       /* its stages ... */
  const decap_stage_t *pc_stage[PCAP_CHAIN_MAX];
  void                *pc_inst[PCAP_CHAIN_MAX];    /* ... opened */
  pcap_link_t          pc_link[PCAP_CHAIN_MAX];
  decap_gs_source_t   *pc_gs;                      /* the mux gives BBFrames ... */
  decap_iq_source_t   *pc_iq;                      /* ... samples: in the packets of a PID */
  sbuf_t              *pc_out;                     /* where the records go (mpegts_pcap_packets()) */
  uint64_t             pc_count;
};

static void
pcap_le32 ( uint8_t *p, uint32_t v )
{
  p[0] = v;
  p[1] = v >> 8;
  p[2] = v >> 16;
  p[3] = v >> 24;
}

void
mpegts_pcap_head ( sbuf_t *out )
{
  uint8_t h[24];

  /* (the magic number tells the byte order: the least significant first
   * here, whatever the machine - and times in microseconds) */
  pcap_le32(h, 0xa1b2c3d4);
  h[4] = 2;    /* version 2.4 */
  h[5] = 0;
  h[6] = 4;
  h[7] = 0;
  pcap_le32(h + 8, 0);    /* the times are UTC */
  pcap_le32(h + 12, 0);
  pcap_le32(h + 16, PCAP_SNAPLEN);
  pcap_le32(h + 20, PCAP_LINKTYPE);
  sbuf_append(out, h, sizeof(h));
}

/* what a stage gives: the input of the next one, of the last one a record */
static void
pcap_out ( void *opaque, const decap_unit_t *u )
{
  const pcap_link_t *pl = opaque;
  mpegts_pcap_t *pc = pl->pl_pcap;
  const int next = pl->pl_index + 1;
  struct timeval tv;
  uint8_t h[16];

  if (next < pc->pc_n) {
    pc->pc_stage[next]->feed(pc->pc_inst[next], u);
    return;
  }
  if (pc->pc_out == NULL || u->len == 0 || u->len > PCAP_SNAPLEN)
    return;
  gettimeofday(&tv, NULL);
  pcap_le32(h, tv.tv_sec);
  pcap_le32(h + 4, tv.tv_usec);
  pcap_le32(h + 8, u->len);
  pcap_le32(h + 12, u->len);
  sbuf_append(pc->pc_out, h, sizeof(h));
  sbuf_append(pc->pc_out, u->data, u->len);
  pc->pc_count++;
}

/* a frame, a piece of samples of the mux: the input of the first stage */
static void
pcap_source_out ( void *opaque, const decap_unit_t *u )
{
  mpegts_pcap_t *pc = opaque;

  pc->pc_stage[0]->feed(pc->pc_inst[0], u);
}

mpegts_pcap_t *
mpegts_pcap_open
  ( mpegts_mux_t *mm, const char *chain, mpegts_apids_t *pids, char *err, size_t errlen )
{
  const decap_kind_t kind = mpegts_decap_mux_kind(mm);
  const char *address[PCAP_CHAIN_MAX];
  uint16_t need[64];
  mpegts_pcap_t *pc;
  char *copy = NULL;
  int i, n, ok;

  if ((pc = calloc(1, sizeof(*pc))) == NULL) {
    snprintf(err, errlen, "no memory");
    return NULL;
  }
  n = mpegts_submux_chain_stages(mm, chain, DECAP_IP, pc->pc_stage, address, PCAP_CHAIN_MAX,
                                 &copy, err, errlen);
  if (n <= 0) {
    free(pc);
    return NULL;
  }
  for (i = 0; i < n; i++) {
    pc->pc_link[i].pl_pcap = pc;
    pc->pc_link[i].pl_index = i;
    pc->pc_inst[i] = pc->pc_stage[i]->open(&mpegts_decap_host, address[i], pcap_out,
                                           &pc->pc_link[i]);
    if (pc->pc_inst[i] == NULL) {
      snprintf(err, errlen, "the stage %s does not open \"%s\"", pc->pc_stage[i]->name,
               address[i]);
      break;
    }
    pc->pc_n = i + 1;
  }
  ok = i == n;
  /* (BBFrames and samples come in the packets of a PID) */
  if (ok && kind == DECAP_GS)
    ok = (pc->pc_gs = decap_gs_source_create(pcap_source_out, pc)) != NULL;
  if (ok && kind == DECAP_IQ)
    ok = (pc->pc_iq = decap_iq_source_create(pcap_source_out, pc)) != NULL;
  if (i == n && !ok)
    snprintf(err, errlen, "no memory");
  if (ok) {
    /* of a TS the PIDs its first stage names, where it names them; else
     * what carries the frames or the samples, or all of the TS */
    i = 0;
    if (kind == DECAP_TS && DECAP_STAGE_HAS(pc->pc_stage[0], in_pids))
      i = pc->pc_stage[0]->in_pids(address[0], need, ARRAY_SIZE(need));
    if (i <= 0)
      mpegts_decap_kind_pids(kind, pids);
    while (i-- > 0)
      mpegts_pid_add(pids, need[i], MPS_WEIGHT_RAW);
  }
  free(copy);
  if (!ok) {
    mpegts_pcap_close(pc);
    return NULL;
  }
  return pc;
}

void
mpegts_pcap_packets ( mpegts_pcap_t *pc, const uint8_t *tsb, size_t len, sbuf_t *out )
{
  decap_unit_t u = { .stream = 0, .flags = 0 };

  len -= len % 188;
  if (len == 0)
    return;
  pc->pc_out = out;
  if (pc->pc_gs || pc->pc_iq) {
    mpegts_decap_source_packets(pc->pc_gs, pc->pc_iq, tsb, len);
  } else {
    u.data = tsb;
    u.len = len;
    pc->pc_stage[0]->feed(pc->pc_inst[0], &u);
  }
  pc->pc_out = NULL;
}

uint64_t
mpegts_pcap_count ( const mpegts_pcap_t *pc )
{
  return pc->pc_count;
}

void
mpegts_pcap_close ( mpegts_pcap_t *pc )
{
  int i;

  if (pc == NULL)
    return;
  /* (what the source and the stages still hold is dropped: nothing is
   * written now) */
  pc->pc_out = NULL;
  if (pc->pc_gs)
    decap_gs_source_destroy(pc->pc_gs);
  if (pc->pc_iq)
    decap_iq_source_destroy(pc->pc_iq);
  for (i = pc->pc_n - 1; i >= 0; i--)
    pc->pc_stage[i]->close(pc->pc_inst[i]);
  free(pc);
}
