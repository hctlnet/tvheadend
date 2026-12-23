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

/* The last part of a chain that asks for the frames themselves, not for
 * what a stage makes of them: "frames", of one stream "frames stream=<n>" */
#define PCAP_FRAMES     "frames"
#define PCAP_FRAMES_ALL (-2)
/* A frame is written as the payload of a UDP datagram made up for it: so a
 * program that reads packets takes baseband frames. Between two addresses
 * kept for examples (192.0.2.0/24), to this port; the port it comes from is
 * this one plus the number of its stream */
#define PCAP_FRAME_PORT 52000
#define PCAP_FRAME_HEAD 28    /* the IPv4 and the UDP header */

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
  int                  pc_multicast;               /* of the datagrams those to many only */
  int                  pc_frames;                  /* the frames are asked for ... */
  int                  pc_stream;                  /* ... of this stream (PCAP_FRAMES_ALL: of all) */
  uint16_t             pc_ident;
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

/* a record: its time, and a packet of two parts (the first may be none) */
static void
pcap_record ( mpegts_pcap_t *pc, const uint8_t *head, size_t headlen,
              const uint8_t *data, size_t len )
{
  struct timeval tv;
  uint8_t h[16];

  gettimeofday(&tv, NULL);
  pcap_le32(h, tv.tv_sec);
  pcap_le32(h + 4, tv.tv_usec);
  pcap_le32(h + 8, headlen + len);
  pcap_le32(h + 12, headlen + len);
  sbuf_append(pc->pc_out, h, sizeof(h));
  if (headlen)
    sbuf_append(pc->pc_out, head, headlen);
  sbuf_append(pc->pc_out, data, len);
  pc->pc_count++;
}

/* a frame: the datagram made up for it */
static void
pcap_frame ( mpegts_pcap_t *pc, const decap_unit_t *u )
{
  static const uint8_t ip[20] = {
    0x45, 0, 0, 0,  0, 0, 0x40, 0,  64, 17, 0, 0,  192, 0, 2, 1,  192, 0, 2, 2
  };
  const size_t total = PCAP_FRAME_HEAD + u->len;
  const unsigned port = PCAP_FRAME_PORT + (u->stream > 0 ? u->stream & 0xff : 0);
  uint8_t h[PCAP_FRAME_HEAD];
  uint32_t sum = 0;
  int i;

  if (pc->pc_stream != PCAP_FRAMES_ALL && u->stream != pc->pc_stream)
    return;
  memcpy(h, ip, sizeof(ip));
  h[2] = total >> 8;
  h[3] = total;
  h[4] = pc->pc_ident >> 8;
  h[5] = pc->pc_ident;
  pc->pc_ident++;
  for (i = 0; i < 20; i += 2)
    sum += (h[i] << 8) | h[i + 1];
  sum = (sum & 0xffff) + (sum >> 16);
  sum = ~((sum & 0xffff) + (sum >> 16)) & 0xffff;
  h[10] = sum >> 8;
  h[11] = sum;
  h[20] = port >> 8;
  h[21] = port;
  h[22] = PCAP_FRAME_PORT >> 8;
  h[23] = PCAP_FRAME_PORT & 0xff;
  h[24] = (8 + u->len) >> 8;
  h[25] = 8 + u->len;
  h[26] = h[27] = 0;    /* (no checksum) */
  pcap_record(pc, h, sizeof(h), u->data, u->len);
}

/* a datagram to many: to a multicast group, or the broadcast address */
static int
pcap_to_many ( const uint8_t *d, size_t len )
{
  if (len >= 20 && (d[0] >> 4) == 4)
    return (d[16] & 0xf0) == 0xe0 || (d[16] & d[17] & d[18] & d[19]) == 0xff;
  return len >= 40 && (d[0] >> 4) == 6 && d[24] == 0xff;
}

/* a unit for the stage index of the chain; after the last one: a record */
static void
pcap_unit ( mpegts_pcap_t *pc, int index, const decap_unit_t *u )
{
  if (index < pc->pc_n) {
    pc->pc_stage[index]->feed(pc->pc_inst[index], u);
    return;
  }
  if (pc->pc_out == NULL || u->len == 0)
    return;
  if (!pc->pc_frames) {
    if (u->len <= PCAP_SNAPLEN && (!pc->pc_multicast || pcap_to_many(u->data, u->len)))
      pcap_record(pc, NULL, 0, u->data, u->len);
  } else if (u->len <= PCAP_SNAPLEN - PCAP_FRAME_HEAD) {
    pcap_frame(pc, u);
  }
}

/* what a stage gives: the input of the next one */
static void
pcap_out ( void *opaque, const decap_unit_t *u )
{
  const pcap_link_t *pl = opaque;

  pcap_unit(pl->pl_pcap, pl->pl_index + 1, u);
}

/* a frame, a piece of samples of the mux: the input of the first stage */
static void
pcap_source_out ( void *opaque, const decap_unit_t *u )
{
  pcap_unit(opaque, 0, u);
}

/* A chain whose last part asks for the frames: that part is cut off (what
 * is left may be empty - the frames of the mux itself). 1 and the stream it
 * names, 0 a chain of stages only, -1 not "frames" or "frames stream=<n>" */
static int
pcap_frames_cut ( char *text, int *stream )
{
  const size_t l = strlen(PCAP_FRAMES);
  char *last = strrchr(text, '/'), *p = last ? last + 1 : text, *e;
  long v;

  while (*p == ' ')
    p++;
  if (strncmp(p, PCAP_FRAMES, l) || (p[l] && p[l] != ' '))
    return 0;
  for (p += l; *p == ' '; p++)
    ;
  *stream = PCAP_FRAMES_ALL;
  if (*p) {
    if (strncmp(p, "stream=", 7))
      return -1;
    v = strtol(p + 7, &e, 10);
    while (*e == ' ')
      e++;
    if (e == p + 7 || *e || v < 0 || v > 255)
      return -1;
    *stream = v;
  }
  for (p = last ? last : text; p > text && p[-1] == ' '; p--)
    ;
  *p = '\0';
  return 1;
}

mpegts_pcap_t *
mpegts_pcap_open
  ( mpegts_mux_t *mm, const char *chain, mpegts_apids_t *pids, char *err, size_t errlen )
{
  const decap_kind_t kind = mpegts_decap_mux_kind(mm);
  const char *address[PCAP_CHAIN_MAX];
  uint16_t need[64];
  mpegts_pcap_t *pc = calloc(1, sizeof(*pc));
  char *text = strdup(chain ?: ""), *copy = NULL;
  int i, n = 0, ok;

  if (pc == NULL || text == NULL) {
    snprintf(err, errlen, "no memory");
    goto fail;
  }
  pc->pc_frames = pcap_frames_cut(text, &pc->pc_stream);
  if (pc->pc_frames < 0) {
    snprintf(err, errlen, "\"%s\" takes \"stream=<n>\" or nothing", PCAP_FRAMES);
    goto fail;
  }
  if (pc->pc_frames && !*text) {
    /* the frames of the mux itself: no stage */
    if (kind != DECAP_GS) {
      snprintf(err, errlen, "the mux gives %s, no frames", mpegts_decap_kind_name(kind));
      goto fail;
    }
  } else {
    n = mpegts_submux_chain_stages(mm, text, pc->pc_frames ? DECAP_GS : DECAP_IP, pc->pc_stage,
                                   address, PCAP_CHAIN_MAX, &copy, err, errlen);
    if (n <= 0)
      goto fail;
  }
  for (i = 0; i < n; i++) {
    pc->pc_link[i].pl_pcap = pc;
    pc->pc_link[i].pl_index = i;
    pc->pc_inst[i] = pc->pc_stage[i]->open(&mpegts_decap_host, address[i], pcap_out,
                                           &pc->pc_link[i]);
    if (pc->pc_inst[i] == NULL) {
      snprintf(err, errlen, "the stage %s does not open \"%s\"", pc->pc_stage[i]->name,
               address[i]);
      goto fail;
    }
    pc->pc_n = i + 1;
  }
  /* (BBFrames and samples come in the packets of a PID) */
  ok = 1;
  if (kind == DECAP_GS)
    ok = (pc->pc_gs = decap_gs_source_create(pcap_source_out, pc)) != NULL;
  if (kind == DECAP_IQ)
    ok = (pc->pc_iq = decap_iq_source_create(pcap_source_out, pc)) != NULL;
  if (!ok) {
    snprintf(err, errlen, "no memory");
    goto fail;
  }
  /* of a TS the PIDs its first stage names, where it names them; else what
   * carries the frames or the samples, or all of the TS */
  i = 0;
  if (kind == DECAP_TS && n > 0 && DECAP_STAGE_HAS(pc->pc_stage[0], in_pids))
    i = pc->pc_stage[0]->in_pids(address[0], need, ARRAY_SIZE(need));
  if (i <= 0)
    mpegts_decap_kind_pids(kind, pids);
  while (i-- > 0)
    mpegts_pid_add(pids, need[i], MPS_WEIGHT_RAW);
  free(copy);
  free(text);
  return pc;

fail:
  free(copy);
  free(text);
  mpegts_pcap_close(pc);
  return NULL;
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

int
mpegts_pcap_only_multicast ( mpegts_pcap_t *pc )
{
  if (pc->pc_frames)
    return -1;
  pc->pc_multicast = 1;
  return 0;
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
