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

#include "tvheadend.h"
#include "rds_uecp.h"

/* the codes of the elements read and made here */
#define MEC_PI         0x01
#define MEC_PS         0x02
#define MEC_TA_TP      0x03
#define MEC_DI         0x04     /* decoder information, dynamic PTY */
#define MEC_MS         0x05     /* music/speech */
#define MEC_PTY        0x07
#define MEC_RT         0x0a
#define MEC_RTC        0x0d     /* the clock of the encoder */
#define MEC_CT         0x19     /* clock time on or off */
#define MEC_DATA_SET   0x1c     /* the data set to use */
#define MEC_OWN        0x2d     /* of the manufacturer */
#define MEC_DAB_LABEL  0xaa

/* the CRC of a UECP frame: CCITT (x^16 + x^12 + x^5 + 1) from 0xFFFF,
 * inverted, over its address up to the end of its messages */
static uint16_t
uecp_crc(const uint8_t *d, int len)
{
  uint16_t crc = 0xffff;
  int i;

  while (len-- > 0) {
    crc ^= *d++ << 8;
    for (i = 0; i < 8; i++)
      crc = crc & 0x8000 ? (crc << 1) ^ 0x1021 : crc << 1;
  }
  return crc ^ 0xffff;
}

/* a UECP frame (0xFE ... 0xFF, stuffed) without its stuffing, from its
 * address to its CRC, into d (RDS_UECP_MAX): its length when it is whole -
 * as long as its message field length tells, with the right CRC -, else 0 */
static int
uecp_frame_ok(const uint8_t *f, int len, uint8_t *d)
{
  int i, n = 0;

  for (i = 1; i < len - 1; i++) {
    if (f[i] == 0xfd) {
      if (i + 1 >= len - 1 || f[i + 1] > 2)
        return 0;
      d[n++] = 0xfd + f[++i];
    } else {
      d[n++] = f[i];
    }
  }
  /* address (2 bytes), sequence counter, message field length, the
   * messages, CRC (2 bytes) */
  if (n < 6 || n != 4 + d[3] + 2)
    return 0;
  return uecp_crc(d, n - 2) == ((d[n - 2] << 8) | d[n - 1]) ? n : 0;
}

/* IEC 62106 annex E, the RDS G0 code table, as Unicode (0: no character -
 * the control codes, 0x7F, 0xFF; as libdvbdab has it) */
static const uint16_t rds_g0[256] = {
  0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
  0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
  0x0020, 0x0021, 0x0022, 0x0023, 0x00A4, 0x0025, 0x0026, 0x0027,
  0x0028, 0x0029, 0x002A, 0x002B, 0x002C, 0x002D, 0x002E, 0x002F,
  0x0030, 0x0031, 0x0032, 0x0033, 0x0034, 0x0035, 0x0036, 0x0037,
  0x0038, 0x0039, 0x003A, 0x003B, 0x003C, 0x003D, 0x003E, 0x003F,
  0x0040, 0x0041, 0x0042, 0x0043, 0x0044, 0x0045, 0x0046, 0x0047,
  0x0048, 0x0049, 0x004A, 0x004B, 0x004C, 0x004D, 0x004E, 0x004F,
  0x0050, 0x0051, 0x0052, 0x0053, 0x0054, 0x0055, 0x0056, 0x0057,
  0x0058, 0x0059, 0x005A, 0x005B, 0x005C, 0x005D, 0x2015, 0x005F,
  0x2016, 0x0061, 0x0062, 0x0063, 0x0064, 0x0065, 0x0066, 0x0067,
  0x0068, 0x0069, 0x006A, 0x006B, 0x006C, 0x006D, 0x006E, 0x006F,
  0x0070, 0x0071, 0x0072, 0x0073, 0x0074, 0x0075, 0x0076, 0x0077,
  0x0078, 0x0079, 0x007A, 0x007B, 0x007C, 0x007D, 0x00AF, 0,
  0x00E1, 0x00E0, 0x00E9, 0x00E8, 0x00ED, 0x00EC, 0x00F3, 0x00F2,
  0x00FA, 0x00F9, 0x00D1, 0x00C7, 0x015E, 0x00DF, 0x00A1, 0x0132,
  0x00E2, 0x00E4, 0x00EA, 0x00EB, 0x00EE, 0x00EF, 0x00F4, 0x00F6,
  0x00FB, 0x00FC, 0x00F1, 0x00E7, 0x015F, 0x01E7, 0x0131, 0x0133,
  0x00AA, 0x03B1, 0x00A9, 0x2030, 0x01E6, 0x011B, 0x0148, 0x0151,
  0x03C0, 0x20AC, 0x00A3, 0x0024, 0x2190, 0x2191, 0x2192, 0x2193,
  0x00BA, 0x00B9, 0x00B2, 0x00B3, 0x00B1, 0x0130, 0x0144, 0x0171,
  0x00B5, 0x00BF, 0x00F7, 0x00B0, 0x00BC, 0x00BD, 0x00BE, 0x00A7,
  0x00C1, 0x00C0, 0x00C9, 0x00C8, 0x00CD, 0x00CC, 0x00D3, 0x00D2,
  0x00DA, 0x00D9, 0x0158, 0x010C, 0x0160, 0x017D, 0x00D0, 0x013F,
  0x00C2, 0x00C4, 0x00CA, 0x00CB, 0x00CE, 0x00CF, 0x00D4, 0x00D6,
  0x00DB, 0x00DC, 0x0159, 0x010D, 0x0161, 0x017E, 0x0111, 0x0140,
  0x00C3, 0x00C5, 0x00C6, 0x0152, 0x0177, 0x00DD, 0x00D5, 0x00D8,
  0x00DE, 0x014A, 0x0154, 0x0106, 0x015A, 0x0179, 0x0166, 0x00F0,
  0x00E3, 0x00E5, 0x00E6, 0x0153, 0x0175, 0x00FD, 0x00F5, 0x00F8,
  0x00FE, 0x014B, 0x0155, 0x0107, 0x015B, 0x017A, 0x0167, 0,
};

/* ---- reading ---- */

rds_uecp_t *
rds_uecp_create ( void )
{
  rds_uecp_t *r = tvh_calloc(1, sizeof(*r));

  r->psn = -1;
  r->pty = -1;
  r->early_psn = -1;
  return r;
}

int
rds_uecp_byte ( rds_uecp_t *r, uint8_t b )
{
  uint8_t d[RDS_UECP_MAX];

  if (b == 0xfe) {
    r->buf[0] = b;
    r->len = 1;
    r->open = 1;
    return 0;
  }
  if (!r->open)
    return 0;
  if (r->len >= RDS_UECP_MAX) {
    r->open = 0;
    return 0;
  }
  r->buf[r->len++] = b;
  if (b != 0xff)
    return 0;
  r->open = 0;
  return uecp_frame_ok(r->buf, r->len, d) > 0;
}

/* the length of the element at m, n bytes up to the end of its field; 0 for
 * one not known here (its length is not told: nothing behind it is read) */
static int
uecp_element ( const uint8_t *m, int n )
{
  int l;

  switch (m[0]) {
  case MEC_PI:                                l = 3 + 2; break;
  case MEC_PS:                                l = 3 + 8; break;
  case MEC_TA_TP: case MEC_DI: case MEC_MS:
  case MEC_PTY:                               l = 3 + 1; break;
  case MEC_RT:                                l = n < 4 ? 0 : 4 + m[3]; break;
  case MEC_RTC:                               l = 1 + 8; break;
  case MEC_CT: case MEC_DATA_SET:             l = 1 + 1; break;
  case MEC_OWN: case MEC_DAB_LABEL:           l = n < 2 ? 0 : 2 + m[1]; break;
  default:                                    l = 0; break;
  }
  return l <= n ? l : 0;
}

/* a PS (8 characters) as UTF-8 without the spaces around it: whether there
 * is something left */
static int
uecp_ps ( const uint8_t *ps, char *name )
{
  size_t o = 0, last = 0;
  uint16_t cp;
  int i;

  for (i = 0; i < 8; i++) {
    if ((cp = rds_g0[ps[i]]) == 0)
      continue;
    if (cp == ' ' && o == 0)
      continue;
    if (cp < 0x80) {
      name[o++] = cp;
    } else if (cp < 0x800) {
      name[o++] = 0xC0 | (cp >> 6);
      name[o++] = 0x80 | (cp & 0x3F);
    } else {
      name[o++] = 0xE0 | (cp >> 12);
      name[o++] = 0x80 | ((cp >> 6) & 0x3F);
      name[o++] = 0x80 | (cp & 0x3F);
    }
    if (cp != ' ')
      last = o;
  }
  name[last] = '\0';
  return last > 0;
}

static int
uecp_pty ( rds_uecp_t *r, int pty )
{
  if (pty == r->pty)
    return 0;
  r->pty = pty;
  return RDS_UECP_PTY;
}

int
rds_uecp_read ( rds_uecp_t *r )
{
  uint8_t d[RDS_UECP_MAX];
  const uint8_t *m, *end;
  int l, n, told = 0;

  if ((n = uecp_frame_ok(r->buf, r->len, d)) == 0)
    return 0;
  end = d + n - 2;
  for (m = d + 4; m < end && (l = uecp_element(m, end - m)) > 0; m += l) {
    /* (the code, the data set, the PSN, the data) */
    switch (m[0]) {
    case MEC_RT:
    case MEC_DI:
    case MEC_MS:
      if (r->psn < 0 && m[2] != 0) {
        r->psn = m[2];
        if (r->early_psn == r->psn)
          told |= uecp_pty(r, r->early_pty);
      }
      break;
    case MEC_PS:
      if (r->name[0] == '\0' && (m[2] == 0 || m[2] == r->psn) &&
          uecp_ps(m + 3, r->name))
        told |= RDS_UECP_NAME;
      break;
    case MEC_PTY:
      if (m[2] == 0 || m[2] == r->psn) {
        told |= uecp_pty(r, m[3] & 0x1f);
      } else if (r->psn < 0) {
        r->early_psn = m[2];
        r->early_pty = m[3] & 0x1f;
      }
      break;
    }
  }
  return told;
}

/* ---- making ---- */

/* the code of the RDS character set (IEC 62106 annex E) of a character; the
 * lowest code of one the set has twice, a character close to it of one it
 * has not (as libdvbdab does), '?' else; 0 = none, the character goes */
static const char *
rds_code(uint32_t cp, char *one)
{
  static const struct { uint32_t cp; const char *s; } closest[] = {
    { 0x03B2, "\x8D" },               /* beta: the code of sharp s */
    { 0x2018, "'" }, { 0x2019, "'" }, { 0x201A, "'" }, { 0x2032, "'" },
    { 0x201C, "\"" }, { 0x201D, "\"" }, { 0x201E, "\"" },
    { 0x00AB, "\"" }, { 0x00BB, "\"" },
    { 0x2010, "-" }, { 0x2011, "-" }, { 0x2012, "-" }, { 0x2013, "-" },
    { 0x2014, "-" }, { 0x2026, "..." }, { 0x00A0, " " }, { 0x2022, "*" },
  };
  int c;
  size_t i;

  for (c = 0x20; c <= 0xfe; c++)
    if (rds_g0[c] == cp) {
      one[0] = (char)c;
      one[1] = 0;
      return one;
    }
  for (i = 0; i < ARRAY_SIZE(closest); i++)
    if (closest[i].cp == cp)
      return closest[i].s;
  return "?";
}

/* the next character of a valid UTF-8 text (its end checked before) */
static uint32_t
utf8_next(const uint8_t *s, int *i)
{
  uint32_t cp = s[(*i)++];
  int more = cp >= 0xf0 ? 3 : cp >= 0xe0 ? 2 : cp >= 0xc0 ? 1 : 0;

  cp &= more == 3 ? 0x07 : more == 2 ? 0x0f : more == 1 ? 0x1f : 0x7f;
  while (more-- > 0)
    cp = cp << 6 | (s[(*i)++] & 0x3f);
  return cp;
}

/* whether len bytes are UTF-8 with no control character */
static int
utf8_text(const uint8_t *s, int len)
{
  int i = 0, more, k;

  while (i < len) {
    uint8_t b = s[i];
    if (b < 0x20 || b == 0x7f)
      return 0;
    more = b < 0x80 ? 0 : (b & 0xe0) == 0xc0 ? 1 : (b & 0xf0) == 0xe0 ? 2 :
           (b & 0xf8) == 0xf0 ? 3 : -1;
    if (more < 0 || i + more >= len)
      return 0;
    for (k = 1; k <= more; k++)
      if ((s[i + k] & 0xc0) != 0x80)
        return 0;
    i += 1 + more;
  }
  return 1;
}

/* one UECP frame around a message field into out (stuffed, with start, CRC
 * and stop): its length */
static int
uecp_put(uint8_t *out, const uint8_t *msg, int mlen)
{
  uint8_t body[4 + 255 + 2];
  uint16_t crc;
  int i, n = 0, o = 0;

  body[n++] = 0;                  /* address: all sites and encoders */
  body[n++] = 0;
  body[n++] = 0;                  /* sequence counter: not used */
  body[n++] = mlen;
  memcpy(body + n, msg, mlen);
  n += mlen;
  crc = uecp_crc(body, n);
  body[n++] = crc >> 8;
  body[n++] = crc;
  out[o++] = 0xfe;
  for (i = 0; i < n; i++) {
    if (body[i] >= 0xfd) {
      out[o++] = 0xfd;
      out[o++] = body[i] - 0xfd;
    } else
      out[o++] = body[i];
  }
  out[o++] = 0xff;
  return o;
}

int
rds_uecp_text ( rds_uecp_t *r, const uint8_t *s, int n, uint8_t *out )
{
  uint8_t msg[256];
  char rt[256], one[2];
  const char *c;
  int i, rl, cut, dl, o, fresh;

  while (n > 0 && s[n - 1] == ' ')
    n--;
  while (n > 0 && *s == ' ')
    s++, n--;
  if (n == 0 || n > 255 || !utf8_text(s, n))
    return 0;
  fresh = (int)strlen(r->text) != n || memcmp(r->text, s, n);
  if (fresh) {
    memcpy(r->text, s, n);
    r->text[n] = 0;
  }

  /* RadioText: 64 characters of the RDS set at most, cut at the last space
   * there when that is not before the middle */
  rl = 0;
  for (i = 0; i < n && rl < (int)sizeof(rt) - 4; ) {
    for (c = rds_code(utf8_next(s, &i), one); *c && rl < (int)sizeof(rt) - 1; c++)
      rt[rl++] = *c;
  }
  if (rl > 64) {
    for (cut = 64; cut >= 32 && rt[cut] != ' '; cut--);
    rl = cut >= 32 ? cut : 64;
  }
  while (rl > 0 && rt[rl - 1] == ' ')
    rl--;
  /* MEC 0x0A, data set, programme service, length, the configuration
   * (buffer 00: this text alone; bit 0: change the A/B flag, which makes
   * receivers start a new text, so it is not set when the same text is
   * repeated), the text */
  msg[0] = MEC_RT;
  msg[1] = msg[2] = 0;
  msg[3] = 1 + rl;
  msg[4] = fresh;
  memcpy(msg + 5, rt, rl);
  o = uecp_put(out, msg, 5 + rl);

  /* the whole text as the dynamic label of DAB (MEC 0xAA, length, the
   * character set UTF-8 in the high nibble, up to 128 bytes), which comes
   * before a RadioText where both are read */
  dl = n;
  if (dl > 128) {
    dl = 128;
    while (dl > 0 && (s[dl] & 0xc0) == 0x80)
      dl--;
  }
  msg[0] = MEC_DAB_LABEL;
  msg[1] = 1 + dl;
  msg[2] = 15 << 4;
  memcpy(msg + 3, s, dl);
  o += uecp_put(out + o, msg, 3 + dl);
  return o;
}
