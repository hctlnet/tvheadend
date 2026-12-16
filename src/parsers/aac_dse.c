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

#include <pthread.h>
#include <string.h>
#include "aac_dse.h"
#include "aac_dse_tables.h"

/* the syntax elements of a raw_data_block */
#define ID_SCE 0
#define ID_CPE 1
#define ID_CCE 2
#define ID_LFE 3
#define ID_DSE 4
#define ID_PCE 5
#define ID_FIL 6
#define ID_END 7

#define EIGHT_SHORT_SEQUENCE 2
/* the codebooks of a section beyond the spectral ones: no spectral data */
#define ZERO_HCB       0
#define NOISE_HCB      13
#define INTENSITY_HCB2 14
#define INTENSITY_HCB  15

/* ---- bits, MSB first, up to an end; reading past it marks the reader */

typedef struct adb {
  const uint8_t *b;
  int p;            /* the next bit */
  int end;          /* the bit after the last */
  int over;         /* read past the end */
} adb_t;

static inline unsigned
adb_get ( adb_t *r, int n )
{
  unsigned v = 0;

  if (n > r->end - r->p) {
    r->over = 1;
    r->p = r->end;
    return 0;
  }
  while (n-- > 0) {
    v = (v << 1) | ((r->b[r->p >> 3] >> (7 - (r->p & 7))) & 1);
    r->p++;
  }
  return v;
}

/* ---- the Huffman codebooks as trees: a node's child is another node
 * (> 0), a symbol (-1 - its index) or none (0: the root is no child) */

#define HTREE_MAX (2 * 289)

typedef struct htree {
  int16_t node[HTREE_MAX][2];
} htree_t;

static htree_t aacdse_scf_tree;           /* the scale factors */
static htree_t aacdse_spec_tree[11];      /* the spectral data, codebooks 1-11 */
static pthread_once_t aacdse_once = PTHREAD_ONCE_INIT;

static void
htree_build ( htree_t *t, int n, const void *codes, int code32, const uint8_t *bits )
{
  int nodes = 1, s, l, cur, bit;
  uint32_t c;

  memset(t, 0, sizeof(*t));
  for (s = 0; s < n; s++) {
    c = code32 ? ((const uint32_t *)codes)[s] : ((const uint16_t *)codes)[s];
    cur = 0;
    for (l = bits[s] - 1; l >= 0; l--) {
      bit = (c >> l) & 1;
      if (l == 0) {
        t->node[cur][bit] = -1 - s;
      } else {
        if (t->node[cur][bit] <= 0) {
          if (nodes >= HTREE_MAX)
            return;
          t->node[cur][bit] = nodes++;
        }
        cur = t->node[cur][bit];
      }
    }
  }
}

static void
aacdse_init ( void )
{
  static const int n[11] = { 81, 81, 81, 81, 81, 81, 64, 64, 169, 169, 289 };
  static const void *codes[11] = {
    codes1, codes2, codes3, codes4, codes5, codes6, codes7, codes8, codes9, codes10, codes11
  };
  static const uint8_t *bits[11] = {
    bits1, bits2, bits3, bits4, bits5, bits6, bits7, bits8, bits9, bits10, bits11
  };
  int i;

  htree_build(&aacdse_scf_tree, 121, aacdse_aac_scalefactor_code, 1, aacdse_aac_scalefactor_bits);
  for (i = 0; i < 11; i++)
    htree_build(&aacdse_spec_tree[i], n[i], codes[i], 0, bits[i]);
}

/* the symbol of the next code, -1 none */
static int
htree_get ( adb_t *r, const htree_t *t )
{
  int n = 0;

  do {
    if (r->p >= r->end) {
      r->over = 1;
      return -1;
    }
    n = t->node[n][adb_get(r, 1)];
    if (n == 0)
      return -1;
  } while (n > 0);
  return -1 - n;
}

/* ---- an individual channel stream */

typedef struct ics {
  int window_sequence;
  int max_sfb;
  int num_windows;
  int num_groups;
  int group_len[8];
  uint8_t cb[8][64];        /* the codebook of each band of each group */
} ics_t;

static int
ics_info ( adb_t *r, ics_t *ics, int sfi )
{
  int grouping, i;

  adb_get(r, 1);                          /* ics_reserved_bit */
  ics->window_sequence = adb_get(r, 2);
  adb_get(r, 1);                          /* window_shape */
  if (ics->window_sequence == EIGHT_SHORT_SEQUENCE) {
    ics->max_sfb = adb_get(r, 4);
    grouping = adb_get(r, 7);
    ics->num_windows = 8;
    ics->num_groups = 1;
    ics->group_len[0] = 1;
    for (i = 0; i < 7; i++) {
      if (grouping & (1 << (6 - i)))
        ics->group_len[ics->num_groups - 1]++;
      else
        ics->group_len[ics->num_groups++] = 1;
    }
    if (ics->max_sfb > aacdse_aac_num_swb_128[sfi])
      return -1;
  } else {
    ics->max_sfb = adb_get(r, 6);
    /* (a predictor: AAC Main or LTP, not LC) */
    if (adb_get(r, 1))
      return -1;
    ics->num_windows = 1;
    ics->num_groups = 1;
    ics->group_len[0] = 1;
    if (ics->max_sfb > aacdse_aac_num_swb_1024[sfi])
      return -1;
  }
  return r->over ? -1 : 0;
}

static int
section_data ( adb_t *r, ics_t *ics )
{
  int bits = ics->window_sequence == EIGHT_SHORT_SEQUENCE ? 3 : 5;
  int esc = (1 << bits) - 1;
  int g, k, cb, len, inc, i;

  for (g = 0; g < ics->num_groups; g++) {
    k = 0;
    while (k < ics->max_sfb) {
      cb = adb_get(r, 4);
      if (cb == 12)
        return -1;
      len = 0;
      do {
        inc = adb_get(r, bits);
        len += inc;
      } while (inc == esc && !r->over);
      if (r->over || k + len > ics->max_sfb)
        return -1;
      for (i = 0; i < len; i++)
        ics->cb[g][k++] = cb;
    }
  }
  return 0;
}

static int
scale_factor_data ( adb_t *r, const ics_t *ics )
{
  int g, sfb, cb, noise_first = 1;

  for (g = 0; g < ics->num_groups; g++)
    for (sfb = 0; sfb < ics->max_sfb; sfb++) {
      cb = ics->cb[g][sfb];
      if (cb == ZERO_HCB)
        continue;
      if (cb == NOISE_HCB && noise_first) {
        noise_first = 0;
        adb_get(r, 9);
        continue;
      }
      if (htree_get(r, &aacdse_scf_tree) < 0)
        return -1;
    }
  return r->over ? -1 : 0;
}

static int
pulse_tns_gain ( adb_t *r, const ics_t *ics )
{
  int short_win = ics->window_sequence == EIGHT_SHORT_SEQUENCE;
  int n, i, w, f, filt, res, order, compress;

  if (adb_get(r, 1)) {                    /* pulse_data_present */
    if (short_win)
      return -1;
    n = adb_get(r, 2);
    adb_get(r, 6);
    for (i = 0; i <= n; i++)
      adb_get(r, 5 + 4);
  }
  if (adb_get(r, 1)) {                    /* tns_data_present */
    for (w = 0; w < ics->num_windows; w++) {
      filt = adb_get(r, short_win ? 1 : 2);
      if (filt == 0)
        continue;
      res = adb_get(r, 1);
      for (f = 0; f < filt; f++) {
        adb_get(r, short_win ? 4 : 6);    /* length */
        order = adb_get(r, short_win ? 3 : 5);
        if (order) {
          adb_get(r, 1);                  /* direction */
          compress = adb_get(r, 1);
          for (i = 0; i < order; i++)
            adb_get(r, 3 + res - compress);
        }
      }
    }
  }
  /* (gain control: AAC SSR) */
  if (adb_get(r, 1))
    return -1;
  return r->over ? -1 : 0;
}

static int
spectral_data ( adb_t *r, const ics_t *ics, int sfi )
{
  /* of each codebook: values in a code (4 or 2), their range (mod), their
   * offset (signed ones: no sign bits follow), whether they are unsigned */
  static const uint8_t dim[11]  = { 4, 4, 4, 4, 2, 2, 2, 2, 2, 2, 2 };
  static const uint8_t mod[11]  = { 3, 3, 3, 3, 9, 9, 8, 8, 13, 13, 17 };
  static const uint8_t usgn[11] = { 0, 0, 1, 1, 0, 0, 1, 1, 1, 1, 1 };
  const uint16_t *swb = ics->window_sequence == EIGHT_SHORT_SEQUENCE ?
                        aacdse_swb_offset_128[sfi] : aacdse_swb_offset_1024[sfi];
  int g, sfb, cb, width, k, idx, v[4], j, n;

  for (g = 0; g < ics->num_groups; g++)
    for (sfb = 0; sfb < ics->max_sfb; sfb++) {
      cb = ics->cb[g][sfb];
      if (cb == ZERO_HCB || cb >= NOISE_HCB)
        continue;
      width = (swb[sfb + 1] - swb[sfb]) * ics->group_len[g];
      for (k = 0; k < width; k += dim[cb - 1]) {
        if ((idx = htree_get(r, &aacdse_spec_tree[cb - 1])) < 0)
          return -1;
        for (j = dim[cb - 1] - 1; j >= 0; j--) {
          v[j] = idx % mod[cb - 1];
          idx /= mod[cb - 1];
        }
        if (usgn[cb - 1]) {
          for (j = 0; j < dim[cb - 1]; j++)
            if (v[j])
              adb_get(r, 1);
          /* the escapes of codebook 11: a prefix of ones, its length + 4
           * bits of value */
          if (cb == 11)
            for (j = 0; j < 2; j++)
              if (v[j] == 16) {
                n = 0;
                while (adb_get(r, 1)) {
                  if (++n > 8)
                    return -1;
                }
                adb_get(r, n + 4);
              }
        }
        if (r->over)
          return -1;
      }
    }
  return 0;
}

static int
ics_read ( adb_t *r, ics_t *ics, int common, int sfi )
{
  adb_get(r, 8);                          /* global_gain */
  if (!common && ics_info(r, ics, sfi) < 0)
    return -1;
  if (section_data(r, ics) < 0 ||
      scale_factor_data(r, ics) < 0 ||
      pulse_tns_gain(r, ics) < 0 ||
      spectral_data(r, ics, sfi) < 0)
    return -1;
  return 0;
}

/* a program config element: its fields and its comment */
static int
pce_skip ( adb_t *r, int anchor )
{
  int nf, ns, nb, nl, na, nc, cb;

  adb_get(r, 4 + 2 + 4);
  nf = adb_get(r, 4); ns = adb_get(r, 4); nb = adb_get(r, 4);
  nl = adb_get(r, 2); na = adb_get(r, 3); nc = adb_get(r, 4);
  if (adb_get(r, 1)) adb_get(r, 4);
  if (adb_get(r, 1)) adb_get(r, 4);
  if (adb_get(r, 1)) adb_get(r, 3);
  /* (the elements it lists, then aligned to the start of the block) */
  r->p += 5 * nf + 5 * ns + 5 * nb + 4 * nl + 4 * na + 5 * nc;
  r->p += (8 - (r->p - anchor) % 8) % 8;
  cb = adb_get(r, 8);
  r->p += 8 * cb;
  if (r->p > r->end)
    r->over = 1;
  return r->over ? -1 : 0;
}

int
aac_dse_read ( const uint8_t *buf, int start, int end, int sfi,
               uint8_t *out, int cap )
{
  adb_t r = { .b = buf, .p = start, .end = end, .over = 0 };
  ics_t ics1, ics2;
  int id, n = 0, cnt, align, i, ms;

  if (sfi < 0 || sfi > 12 || start < 0 || end < start)
    return -1;
  pthread_once(&aacdse_once, aacdse_init);
  while (r.p + 3 <= r.end) {
    id = adb_get(&r, 3);
    switch (id) {
    case ID_SCE:
    case ID_LFE:
      adb_get(&r, 4);
      if (ics_read(&r, &ics1, 0, sfi) < 0)
        return -1;
      break;
    case ID_CPE:
      adb_get(&r, 4);
      if (adb_get(&r, 1)) {               /* common_window */
        if (ics_info(&r, &ics1, sfi) < 0)
          return -1;
        ms = adb_get(&r, 2);
        /* (ms_used: a bit for each band of each group) */
        if (ms == 1)
          r.p += ics1.num_groups * ics1.max_sfb;
        if (r.p > r.end)
          return -1;
        ics2 = ics1;
        if (ics_read(&r, &ics1, 1, sfi) < 0 || ics_read(&r, &ics2, 1, sfi) < 0)
          return -1;
      } else {
        if (ics_read(&r, &ics1, 0, sfi) < 0 || ics_read(&r, &ics2, 0, sfi) < 0)
          return -1;
      }
      break;
    case ID_DSE:
      adb_get(&r, 4);                     /* element_instance_tag */
      align = adb_get(&r, 1);
      cnt = adb_get(&r, 8);
      if (cnt == 255)
        cnt += adb_get(&r, 8);
      /* (aligned to the start of the block) */
      if (align)
        r.p += (8 - (r.p - start) % 8) % 8;
      for (i = 0; i < cnt; i++) {
        unsigned c = adb_get(&r, 8);
        if (r.over)
          return -1;
        if (n < cap)
          out[n] = c;
        n++;
      }
      break;
    case ID_PCE:
      if (pce_skip(&r, start) < 0)
        return -1;
      break;
    case ID_FIL:
      cnt = adb_get(&r, 4);
      if (cnt == 15)
        cnt += adb_get(&r, 8) - 1;
      r.p += 8 * cnt;
      if (r.p > r.end)
        return -1;
      break;
    case ID_END:
      return n < cap ? n : cap;
    default:                              /* ID_CCE */
      return -1;
    }
    if (r.over)
      return -1;
  }
  /* (no ID_END: a broken block - what it had up to there) */
  return n ? (n < cap ? n : cap) : -1;
}
