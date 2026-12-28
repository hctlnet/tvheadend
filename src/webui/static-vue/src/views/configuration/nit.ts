/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 L-S-D
 *
 * The NIT of a mux as the live view of its PIDs shows it: its sections (in
 * hex, as tvheadend got them on PID 0x10, the CRC checked) read after
 * EN 300 468 - for each network its name and descriptors, for each
 * transport stream its tuning (the delivery system descriptors), its
 * services and the rest of its descriptors.
 */

/* a descriptor as a line: its name and what it says */
export interface NitDesc {
  tag: number
  name: string
  text: string
}

export interface NitService {
  sid: number
  type: number
}

export interface NitTs {
  tsid: number
  onid: number
  /* the tuning the delivery system descriptors tell, '' none */
  delivery: string
  /* the orbital position of its satellite delivery system descriptor
   * ("19.2°E"), '' none */
  orbit: string
  services: NitService[]
  descs: NitDesc[]
}

export interface NitNetwork {
  /* the NIT of the network of the mux (table 0x40), not of another one */
  actual: boolean
  nid: number
  version: number
  /* the sections there are of it, and how many it has */
  sections: number
  last: number
  name: string
  descs: NitDesc[]
  ts: NitTs[]
  /* the orbital positions of its transport streams, the most first */
  orbits: string[]
}

export function hexBytes(h: string): Uint8Array {
  const n = Math.floor(h.length / 2)
  const b = new Uint8Array(n)
  for (let i = 0; i < n; i++) b[i] = parseInt(h.slice(2 * i, 2 * i + 2), 16) || 0
  return b
}

function hx(v: number, digits: number): string {
  return `0x${v.toString(16).toUpperCase().padStart(digits, '0')}`
}

function u16(b: Uint8Array, o: number): number {
  return (b[o] << 8) | b[o + 1]
}

function u32(b: Uint8Array, o: number): number {
  return ((b[o] << 24) >>> 0) + (b[o + 1] << 16) + (b[o + 2] << 8) + b[o + 3]
}

/* digits of binary coded decimal from byte o on, the high nibble first */
function bcd(b: Uint8Array, o: number, digits: number): number {
  let v = 0
  for (let i = 0; i < digits; i++) {
    const byte = b[o + (i >> 1)]
    v = v * 10 + (i & 1 ? byte & 15 : byte >> 4)
  }
  return v
}

/* a number without the zeros a fixed number of decimals leaves */
function num(v: number, decimals: number): string {
  return String(Number(v.toFixed(decimals)))
}

/*
 * Text (EN 300 468 annex A): the first byte may name the character table;
 * none is ISO/IEC 6937. Control codes 0x80-0x9F (U+E080-U+E09F in the
 * tables of two bytes and UTF-8) are dropped, CR/LF (0x8A) is a space
 */
const ISO_8859_BY_BYTE: Record<number, number> = {
  1: 5,
  2: 6,
  3: 7,
  4: 8,
  5: 9,
  6: 10,
  7: 11,
  9: 13,
  10: 14,
  11: 15,
}

/* ISO/IEC 6937 from 0xA0 (as tvheadend maps it: dvb_charset_tables.h); 0
 * none */
const ISO6937_SINGLE = [
  0x00a0, 0x00a1, 0x00a2, 0x00a3, 0x0000, 0x00a5, 0x0000, 0x00a7, 0x00a4, 0x2018, 0x201c, 0x00ab,
  0x2190, 0x2191, 0x2192, 0x2193, 0x00b0, 0x00b1, 0x00b2, 0x00b3, 0x00d7, 0x00b5, 0x00b6, 0x00b7,
  0x00f7, 0x2019, 0x201d, 0x00bb, 0x00bc, 0x00bd, 0x00be, 0x00bf, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
  0, 0, 0, 0, 0x2014, 0x00b9, 0x00ae, 0x00a9, 0x2122, 0x266a, 0x00ac, 0x00a6, 0, 0, 0, 0, 0x215b,
  0x215c, 0x215d, 0x215e, 0x2126, 0x00c6, 0x00d0, 0x00aa, 0x0126, 0x0000, 0x0132, 0x013f, 0x0141,
  0x00d8, 0x0152, 0x00ba, 0x00de, 0x0166, 0x014a, 0x0149, 0x0138, 0x00e6, 0x0111, 0x00f0, 0x0127,
  0x0131, 0x0133, 0x0140, 0x0142, 0x00f8, 0x0153, 0x00df, 0x00fe, 0x0167, 0x014b, 0x00ad,
]

/* the accents 0xC1-0xCF of ISO/IEC 6937: as combining marks before a
 * letter, alone before a space */
const ISO6937_ACCENT: Record<number, [string, string]> = {
  0xc1: ['\u0300', '`'],
  0xc2: ['\u0301', '\u00b4'],
  0xc3: ['\u0302', '^'],
  0xc4: ['\u0303', '~'],
  0xc5: ['\u0304', '\u00af'],
  0xc6: ['\u0306', '\u02d8'],
  0xc7: ['\u0307', '\u02d9'],
  0xc8: ['\u0308', '\u00a8'],
  0xca: ['\u030a', '\u02da'],
  0xcb: ['\u0327', '\u00b8'],
  0xcd: ['\u030b', '\u02dd'],
  0xce: ['\u0328', '\u02db'],
  0xcf: ['\u030c', '\u02c7'],
}

function iso6937(b: Uint8Array): string {
  let s = ''
  for (let i = 0; i < b.length; i++) {
    const c = b[i]
    if (c < 0x80) s += String.fromCharCode(c)
    else if (c < 0xa0) {
      if (c === 0x8a) s += ' '
    } else if (c >= 0xc0 && c <= 0xcf) {
      const a = ISO6937_ACCENT[c]
      const n = b[++i]
      if (a && n === 0x20) s += a[1]
      else if (a && n !== undefined && ((n >= 0x41 && n <= 0x5a) || (n >= 0x61 && n <= 0x7a)))
        s += String.fromCharCode(n) + a[0]
    } else {
      const u = ISO6937_SINGLE[c - 0xa0]
      if (u) s += String.fromCharCode(u)
    }
  }
  return s.normalize('NFC')
}

function decode(label: string, b: Uint8Array): string | null {
  try {
    return new TextDecoder(label).decode(b)
  } catch {
    return null
  }
}

/*
 * Text from a broadcast without its control characters. The page shows it
 * as it comes and puts it into the titles of play links, where a line
 * break would add a line to a playlist; the characters that override the
 * writing direction can make a name read as another one. A tab, a line
 * break and a line or paragraph separator read as a space.
 */
export function plainText(s: string): string {
  let out = ''
  for (const ch of s) {
    const c = ch.codePointAt(0) ?? 0
    if (c === 0x09 || c === 0x0a || c === 0x0d || c === 0x2028 || c === 0x2029) out += ' '
    else if (c < 0x20 || (c >= 0x7f && c <= 0x9f)) continue
    else if ((c >= 0x202a && c <= 0x202e) || (c >= 0x2066 && c <= 0x2069)) continue
    else out += ch
  }
  return out.trim()
}

/* bytes that are plain characters each (a language code, a URI), as text */
export function latinText(b: Uint8Array): string {
  return plainText(String.fromCharCode(...b))
}

export function dvbText(b: Uint8Array): string {
  if (!b.length) return ''
  const c = b[0]
  let label = ''
  let start = 0
  let wide = false
  if (c < 0x20 && ISO_8859_BY_BYTE[c]) {
    label = `iso-8859-${ISO_8859_BY_BYTE[c]}`
    start = 1
  } else if (c === 0x10) {
    if (b.length < 3) return ''
    label = `iso-8859-${u16(b, 1)}`
    start = 3
  } else if (c === 0x11 || c === 0x12 || c === 0x13 || c === 0x14 || c === 0x15) {
    label = { 0x11: 'utf-16be', 0x12: 'euc-kr', 0x13: 'gb18030', 0x14: 'big5', 0x15: 'utf-8' }[c]!
    start = 1
    wide = true
  } else if (c === 0x1f) {
    /* (an encoding by encoding_type_id: compressed text) */
    return `[${b.length - 1} bytes of encoding ${b.length > 1 ? hx(b[1], 2) : '?'}]`
  } else if (c < 0x20) start = 1
  let body = b.subarray(start)
  let s: string | null
  if (!wide) {
    if (!label) return plainText(iso6937(body))
    body = body.filter((x) => x < 0x80 || x > 0x9f || x === 0x8a).map((x) => (x === 0x8a ? 0x20 : x))
    s = decode(label, body)
    if (s === null) return plainText(iso6937(body))
  } else {
    s = decode(label, body)
    if (s === null) return `[${body.length} bytes of ${label}]`
    s = s.replace(/[\ue080-\ue089\ue08b-\ue09f]/g, '').replace(/\ue08a/g, ' ')
  }
  return plainText(s)
}

/* the names of the descriptors (EN 300 468 table 12) */
const DESC_NAMES: Record<number, string> = {
  0x40: 'network name',
  0x41: 'service list',
  0x42: 'stuffing',
  0x43: 'satellite delivery system',
  0x44: 'cable delivery system',
  0x45: 'VBI data',
  0x46: 'VBI teletext',
  0x47: 'bouquet name',
  0x48: 'service',
  0x49: 'country availability',
  0x4a: 'linkage',
  0x4b: 'NVOD reference',
  0x4c: 'time shifted service',
  0x4d: 'short event',
  0x4e: 'extended event',
  0x4f: 'time shifted event',
  0x50: 'component',
  0x51: 'mosaic',
  0x52: 'stream identifier',
  0x53: 'CA identifier',
  0x54: 'content',
  0x55: 'parental rating',
  0x56: 'teletext',
  0x57: 'telephone',
  0x58: 'local time offset',
  0x59: 'subtitling',
  0x5a: 'terrestrial delivery system',
  0x5b: 'multilingual network name',
  0x5c: 'multilingual bouquet name',
  0x5d: 'multilingual service name',
  0x5e: 'multilingual component',
  0x5f: 'private data specifier',
  0x60: 'service move',
  0x61: 'short smoothing buffer',
  0x62: 'frequency list',
  0x63: 'partial transport stream',
  0x64: 'data broadcast',
  0x65: 'scrambling',
  0x66: 'data broadcast id',
  0x67: 'transport stream',
  0x68: 'DSNG',
  0x69: 'PDC',
  0x6a: 'AC-3',
  0x6b: 'ancillary data',
  0x6c: 'cell list',
  0x6d: 'cell frequency link',
  0x6e: 'announcement support',
  0x6f: 'application signalling',
  0x70: 'adaptation field data',
  0x71: 'service identifier',
  0x72: 'service availability',
  0x73: 'default authority',
  0x74: 'related content',
  0x75: 'TVA id',
  0x76: 'content identifier',
  0x77: 'time slice FEC identifier',
  0x78: 'ECM repetition rate',
  0x79: 'S2 satellite delivery system',
  0x7a: 'enhanced AC-3',
  0x7b: 'DTS',
  0x7c: 'AAC',
  0x7d: 'XAIT location',
  0x7e: 'FTA content management',
  0x7f: 'extension',
}

/* the descriptors of descriptor tag 0x7F by their tag_extension */
const EXT_NAMES: Record<number, string> = {
  0x00: 'image icon',
  0x01: 'CPCM delivery signalling',
  0x02: 'CP',
  0x03: 'CP identifier',
  0x04: 'T2 delivery system',
  0x05: 'SH delivery system',
  0x06: 'supplementary audio',
  0x07: 'network change notify',
  0x08: 'message',
  0x09: 'target region',
  0x0a: 'target region name',
  0x0b: 'service relocated',
  0x0c: 'XAIT PID',
  0x0d: 'C2 delivery system',
  0x0e: 'DTS-HD audio stream',
  0x0f: 'DTS Neural',
  0x10: 'video depth range',
  0x11: 'T2MI',
  0x13: 'URI linkage',
  0x14: 'CI ancillary data',
  0x15: 'AC-4',
  0x16: 'C2 bundle delivery system',
  0x17: 'S2X satellite delivery system',
  0x18: 'protection message',
  0x19: 'audio preselection',
  0x20: 'TTML subtitling',
  0x21: 'DTS-UHD',
  0x22: 'service prominence',
}

/* linkage types (EN 300 468 table 58) */
const LINKAGE_NAMES: Record<number, string> = {
  0x01: 'information service',
  0x02: 'EPG service',
  0x03: 'CA replacement service',
  0x04: 'TS with the complete network/bouquet SI',
  0x05: 'service replacement',
  0x06: 'data broadcast service',
  0x07: 'RCS map',
  0x08: 'mobile hand-over',
  0x09: 'system software update service',
  0x0a: 'TS with the SSU BAT or NIT',
  0x0b: 'IP/MAC notification service',
  0x0c: 'TS with the INT BAT or NIT',
  0x0d: 'event linkage',
  0x20: 'downloadable font info',
}

/* the types of a URI linkage (EN 300 468, uri_linkage_type) */
const URI_LINKAGE_NAMES: Record<number, string> = {
  0x00: 'online SDT',
  0x01: 'DVB-IPTV SD&S',
  0x02: 'material resolution server',
  0x03: 'DVB-I',
}

/* the end points of DVB-I (TS 103 770, DVB-I_info: what its URI is) */
const DVBI_END_POINT_NAMES: Record<number, string> = {
  0x01: 'service list',
  0x02: 'service list registry query',
  0x03: 'service list with its name and provider',
}

/* a URI linkage: its type and the URI; for an online SDT or SD&S the
 * least time between two fetches (in 2 s), for DVB-I what the URI is (and
 * for 0x03 the name of the list and of its provider); then what is left,
 * in hex */
function uriLinkage(d: Uint8Array): string {
  if (d.length < 2) return hexText(d)
  const type = d[0]
  const what = URI_LINKAGE_NAMES[type] ?? (type >= 0x80 ? 'user defined' : 'reserved')
  const uri = latinText(d.subarray(2, 2 + d[1]))
  let o = 2 + d[1]
  const parts = [`${what} (${hx(type, 2)}): ${uri}`]
  if ((type === 0x00 || type === 0x01) && o + 2 <= d.length) {
    parts.push(`polled at most every ${2 * u16(d, o)} s`)
    o += 2
  } else if (type === 0x03 && o < d.length) {
    const ep = d[o++]
    parts.push(`end point: ${DVBI_END_POINT_NAMES[ep] ?? 'reserved'} (${hx(ep, 2)})`)
    if (ep === 0x03) {
      for (const label of ['list', 'provider']) {
        if (o >= d.length) break
        const n = d[o]
        parts.push(`${label} ${dvbText(d.subarray(o + 1, o + 1 + n))}`)
        o += 1 + n
      }
    }
  }
  const rest = d.subarray(Math.min(o, d.length))
  if (rest.length) parts.push(`+ ${hexText(rest, 16)}`)
  return parts.join(' · ')
}

/* the private data specifiers whose descriptors are read here */
const PDS_EACEM = 0x28
const PDS_NORDIG = 0x29
const PDS_NAMES: Record<number, string> = { [PDS_EACEM]: 'EACEM', [PDS_NORDIG]: 'NorDig' }

/* service types (EN 300 468 table 87) as kinds */
const SERVICE_KINDS: Record<number, string> = {
  0x01: 'TV',
  0x11: 'TV',
  0x16: 'TV',
  0x19: 'TV',
  0x1c: 'TV',
  0x1f: 'TV',
  0x20: 'TV',
  0x02: 'radio',
  0x07: 'radio',
  0x0a: 'radio',
  0x03: 'teletext',
  0x0c: 'data',
  0x0e: 'RCS map',
  0x0f: 'RCS FLS',
  0x10: 'MHP',
}

export function serviceKind(type: number): string {
  return SERVICE_KINDS[type] ?? hx(type, 2)
}

const FEC_INNER = ['', '1/2', '2/3', '3/4', '5/6', '7/8', '8/9', '3/5', '4/5', '9/10']

function hexText(b: Uint8Array, max = 24): string {
  const h = [...b.subarray(0, max)].map((x) => x.toString(16).padStart(2, '0')).join('')
  return b.length > max ? `${h}…` : h
}

/* the orbital position of a satellite delivery system descriptor */
function orbitText(d: Uint8Array): string {
  return d.length < 11 ? '' : `${num(bcd(d, 4, 4) / 10, 1)}°${d[6] & 0x80 ? 'E' : 'W'}`
}

/* a satellite delivery system descriptor (with the orbital position, or
 * without where it has its own place) */
function satellite(d: Uint8Array, orbit = true): string {
  if (d.length < 11) return hexText(d)
  const mhz = bcd(d, 0, 8) / 100
  const flags = d[6]
  const s2 = (flags >> 2) & 1
  const parts = [
    `${num(mhz, 3)} MHz ${'HVLR'[(flags >> 5) & 3]}`,
    ...(orbit ? [orbitText(d)] : []),
    `DVB-S${s2 ? '2' : ''} ${['auto', 'QPSK', '8PSK', '16QAM'][flags & 3]}`,
    `${num(bcd(d, 7, 7) / 10, 1)} kS/s`,
  ]
  const fec = FEC_INNER[d[10] & 15]
  if (fec) parts.push(`FEC ${fec}`)
  if (s2) parts.push(`roll-off ${['0.35', '0.25', '0.20', '?'][(flags >> 3) & 3]}`)
  return parts.join(' · ')
}

function cable(d: Uint8Array): string {
  if (d.length < 11) return hexText(d)
  const mod = ['', '16-QAM', '32-QAM', '64-QAM', '128-QAM', '256-QAM'][d[6]] ?? hx(d[6], 2)
  const parts = [`${num(bcd(d, 0, 8) / 10000, 4)} MHz`, `DVB-C ${mod}`.trim(), `${num(bcd(d, 7, 7) / 10, 1)} kS/s`]
  const fec = FEC_INNER[d[10] & 15]
  if (fec) parts.push(`FEC ${fec}`)
  return parts.join(' · ')
}

function terrestrial(d: Uint8Array): string {
  if (d.length < 7) return hexText(d)
  const cr = ['1/2', '2/3', '3/4', '5/6', '7/8']
  return [
    `${num(u32(d, 0) / 1e5, 3)} MHz`,
    `${['8', '7', '6', '5'][d[4] >> 5] ?? '?'} MHz wide`,
    `DVB-T ${['QPSK', '16-QAM', '64-QAM', '?'][d[5] >> 6]}`,
    `code rate ${cr[d[5] & 7] ?? '?'}`,
    `guard ${['1/32', '1/16', '1/8', '1/4'][(d[6] >> 3) & 3]}`,
    ['2k', '8k', '4k', '?'][(d[6] >> 1) & 3],
  ].join(' · ')
}

/* the S2 satellite delivery system descriptor: the input stream and the
 * scrambling sequence that go with the satellite one */
function s2(d: Uint8Array): string {
  if (d.length < 1) return ''
  const parts: string[] = []
  let o = 1
  if (d[0] & 0x80 && d.length >= o + 3) {
    parts.push(`PLS gold ${((d[o] & 3) << 16) | u16(d, o + 1)}`)
    o += 3
  }
  if (d[0] & 0x40 && d.length > o) parts.push(`ISI ${d[o]}`)
  return parts.join(' · ')
}

function frequencies(d: Uint8Array): string {
  if (d.length < 1) return ''
  const coding = d[0] & 3
  const f: string[] = []
  for (let o = 1; o + 4 <= d.length; o += 4) {
    if (coding === 1) f.push(num(bcd(d, o, 8) / 100, 3))
    else if (coding === 2) f.push(num(bcd(d, o, 8) / 10000, 4))
    else if (coding === 3) f.push(num(u32(d, o) / 1e5, 3))
    else f.push(hexText(d.subarray(o, o + 4)))
  }
  return `${f.join(', ')} MHz`
}

/* logical channel numbers (descriptor 0x83 of EACEM, of NorDig version 1:
 * SID, visible flag, the number in 10 or 14 bits) */
function channelNumbers(d: Uint8Array, bits: number): string {
  const l: string[] = []
  for (let o = 0; o + 4 <= d.length; o += 4) {
    const lcn = u16(d, o + 2) & ((1 << bits) - 1)
    l.push(`${u16(d, o)} → ${lcn}${d[o + 2] & 0x80 ? '' : ' (hidden)'}`)
  }
  return l.length > 16 ? `${l.slice(0, 16).join(', ')} … (${l.length})` : l.join(', ')
}

interface LoopOut {
  descs: NitDesc[]
  name?: string
  delivery?: string[]
  orbit?: string
  services?: NitService[]
}

/* a loop of descriptors (o to end): what the network or transport stream
 * gets of it */
function readLoop(b: Uint8Array, o: number, end: number, out: LoopOut) {
  let pds = 0
  while (o + 2 <= end) {
    const tag = b[o]
    const len = b[o + 1]
    const d = b.subarray(o + 2, Math.min(o + 2 + len, end))
    o += 2 + len
    let name = DESC_NAMES[tag] ?? (tag >= 0x80 ? `private ${hx(tag, 2)}` : `descriptor ${hx(tag, 2)}`)
    let text: string
    switch (tag) {
      /* the name of a network, or of a bouquet */
      case 0x40:
      case 0x47:
        out.name = dvbText(d)
        continue
      case 0x41:
        for (let i = 0; i + 3 <= d.length; i += 3) out.services?.push({ sid: u16(d, i), type: d[i + 2] })
        if (out.services) continue
        text = `${Math.floor(d.length / 3)} services`
        break
      case 0x43:
      case 0x44:
      case 0x5a:
        if (out.delivery) {
          out.delivery.unshift(tag === 0x43 ? satellite(d, false) : tag === 0x44 ? cable(d) : terrestrial(d))
          if (tag === 0x43) out.orbit = orbitText(d)
          continue
        }
        text = tag === 0x43 ? satellite(d) : tag === 0x44 ? cable(d) : terrestrial(d)
        break
      case 0x79:
        text = s2(d)
        if (out.delivery) {
          if (text) out.delivery.push(text)
          continue
        }
        break
      case 0x4a: {
        if (d.length < 7) {
          text = hexText(d)
          break
        }
        const type = d[6]
        const what =
          LINKAGE_NAMES[type] ??
          (type >= 0x0e && type <= 0x1f ? 'extended event linkage' : type >= 0x80 ? 'user defined' : 'reserved')
        text = `${what} (${hx(type, 2)}): TS ${u16(d, 0)}, ONID ${hx(u16(d, 2), 4)}, SID ${u16(d, 4)}`
        if (d.length > 7) text += ` + ${hexText(d.subarray(7), 16)}`
        break
      }
      case 0x5b: {
        const names: string[] = []
        for (let i = 0; i + 4 <= d.length; ) {
          const l = d[i + 3]
          names.push(`${latinText(d.subarray(i, i + 3))}: ${dvbText(d.subarray(i + 4, i + 4 + l))}`)
          i += 4 + l
        }
        text = names.join(', ')
        break
      }
      case 0x5f:
        pds = d.length >= 4 ? u32(d, 0) : 0
        text = hx(pds, 8) + (PDS_NAMES[pds] ? ` (${PDS_NAMES[pds]})` : '')
        break
      case 0x62:
        text = frequencies(d)
        break
      case 0x73:
        text = latinText(d)
        break
      case 0x7f:
        if (d.length < 1) {
          text = ''
          break
        }
        name = EXT_NAMES[d[0]] ?? `extension ${hx(d[0], 2)}`
        if (d[0] === 0x04 && d.length >= 4) text = `PLP ${d[1]} · T2 system ${hx(u16(d, 2), 4)}`
        else if (d[0] === 0x13) text = uriLinkage(d.subarray(1))
        else text = `${d.length - 1} bytes${d.length > 1 ? `: ${hexText(d.subarray(1))}` : ''}`
        break
      default:
        if (tag === 0x83 && (pds === PDS_EACEM || pds === PDS_NORDIG)) {
          name = `logical channel numbers (${PDS_NAMES[pds]})`
          text = channelNumbers(d, pds === PDS_EACEM ? 10 : 14)
        } else {
          if (tag >= 0x80 && pds) name += ` (PDS ${hx(pds, 8)})`
          text = `${d.length} bytes${d.length ? `: ${hexText(d)}` : ''}`
        }
    }
    out.descs.push({ tag, name, text })
  }
}

/* the networks of the sections (NIT actual first, then by network id); a
 * section with its CRC or without it (as tvheadend hands it on). tables:
 * those of a NIT, or 0x4A - the bouquets of a BAT, which is built as a
 * NIT is (a bouquet for a network, its id for the network id) */
export function parseNit(sections: string[], tables: number[] = [0x40, 0x41]): NitNetwork[] {
  const nets = new Map<string, NitNetwork>()
  const secs = sections
    .map(hexBytes)
    .filter((b) => b.length >= 16 && tables.includes(b[0]))
    .sort((a, b) => a[0] - b[0] || u16(a, 3) - u16(b, 3) || a[6] - b[6])
  for (const b of secs) {
    const full = 3 + (((b[1] & 15) << 8) | b[2])
    const end = b.length >= full ? full - 4 : b.length
    const nid = u16(b, 3)
    const key = `${b[0]}.${nid}`
    let net = nets.get(key)
    if (!net) {
      net = {
        actual: b[0] === 0x40,
        nid,
        version: (b[5] >> 1) & 31,
        sections: 0,
        last: b[7],
        name: '',
        descs: [],
        ts: [],
        orbits: [],
      }
      nets.set(key, net)
    }
    net.sections++
    let o = 8
    if (o + 2 > end) continue
    const ndl = u16(b, o) & 0xfff
    o += 2
    const head: LoopOut = { descs: net.descs }
    readLoop(b, o, Math.min(o + ndl, end), head)
    if (head.name !== undefined) net.name = head.name
    o += ndl
    if (o + 2 > end) continue
    const tsEnd = Math.min(o + 2 + (u16(b, o) & 0xfff), end)
    o += 2
    while (o + 6 <= tsEnd) {
      const dl = u16(b, o + 4) & 0xfff
      const out: LoopOut = { descs: [], delivery: [], services: [] }
      readLoop(b, o + 6, Math.min(o + 6 + dl, tsEnd), out)
      net.ts.push({
        tsid: u16(b, o),
        onid: u16(b, o + 2),
        delivery: out.delivery!.join(' · '),
        orbit: out.orbit ?? '',
        services: out.services!,
        descs: out.descs,
      })
      o += 6 + dl
    }
  }
  for (const net of nets.values()) {
    const count = new Map<string, number>()
    for (const ts of net.ts) if (ts.orbit) count.set(ts.orbit, (count.get(ts.orbit) ?? 0) + 1)
    net.orbits = [...count.entries()].sort((a, b) => b[1] - a[1]).map(([o]) => o)
  }
  return [...nets.values()].sort((a, b) => Number(b.actual) - Number(a.actual) || a.nid - b.nid)
}

/* the services of a transport stream in short: how many of each kind */
export function serviceSummary(s: NitService[]): string {
  if (!s.length) return ''
  const kinds = new Map<string, number>()
  for (const x of s) kinds.set(serviceKind(x.type), (kinds.get(serviceKind(x.type)) ?? 0) + 1)
  return `${s.length}: ${[...kinds].map(([k, n]) => `${k} ${n}`).join(', ')}`
}

/* ... and each of them */
export function serviceList(s: NitService[]): string {
  return s.map((x) => `${x.sid} (${serviceKind(x.type)})`).join(', ')
}

export function idText(v: number): string {
  return `${v} (${hx(v, 4)})`
}
