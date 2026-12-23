// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Tvheadend contributors

/*
 * The tables of a mux as the live view of its PIDs gets them: the server
 * hands their sections on as they came (hex, with their CRC or without),
 * those that came or changed since the last answer. Here: which sections
 * the page has, and what the PAT, the SDT, the EIT of now and next and the
 * TDT/TOT tell. (The NIT and the BAT: nit.ts; the CAT: muxPids.ts.)
 */
import { dvbText, hexBytes, latinText, serviceKind } from './nit'

/* the sections the page has, by table, sub-table and number */
export type Sections = Map<string, string>

/* the tables of short sections: one of each, the last */
const SHORT_TABLES = new Set([0x70, 0x73])

function byte(h: string, i: number): number {
  return parseInt(h.slice(2 * i, 2 * i + 2), 16) || 0
}

function word(h: string, i: number): number {
  return (byte(h, i) << 8) | byte(h, i + 1)
}

function u16(b: Uint8Array, o: number): number {
  return (b[o] << 8) | b[o + 1]
}

/* a section by its sub-table (the table, its extension, and what else
 * tells it apart: the original network of an SDT, the transport stream
 * and original network of an EIT) and its number - as the server keeps
 * them */
function place(h: string): { sub: string; key: string; version: number } | null {
  if (h.length < 6) return null
  const table = byte(h, 0)
  if (SHORT_TABLES.has(table)) return { sub: String(table), key: String(table), version: -1 }
  if (h.length < 16) return null
  let more = ''
  if (table === 0x42 || table === 0x46) more = `.${word(h, 8)}`
  else if (table === 0x4e) more = `.${word(h, 8)}.${word(h, 10)}`
  const sub = `${table}.${word(h, 3)}${more}`
  return { sub, key: `${sub}:${byte(h, 6)}`, version: (byte(h, 5) >> 1) & 31 }
}

/* the sections with those that came: one of another version of its
 * sub-table drops the sections of the version before (the server did the
 * same) */
export function addSections(have: Sections, came: string[]): Sections {
  if (!came.length) return have
  const out = new Map(have)
  for (const h of came) {
    const p = place(h)
    if (!p) continue
    if (p.version >= 0) {
      const head = `${p.sub}:`
      for (const [key, old] of out)
        if (key.startsWith(head) && ((byte(old, 5) >> 1) & 31) !== p.version) out.delete(key)
    }
    out.set(p.key, h)
  }
  return out
}

/* the sections of these tables */
export function sectionsOf(have: Sections, ...tables: number[]): string[] {
  const out: string[] = []
  for (const h of have.values()) if (tables.includes(byte(h, 0))) out.push(h)
  return out
}

/* where the data of a section ends: before its CRC, where it came with
 * one */
function dataEnd(b: Uint8Array): number {
  const full = 3 + (((b[1] & 15) << 8) | b[2])
  return b.length >= full ? full - 4 : b.length
}

/* a programme of the PAT: its number (0: the network PID) and the PID of
 * its PMT */
export interface PatProgram {
  program: number
  pid: number
}

export function patPrograms(sections: string[]): PatProgram[] {
  const out = new Map<number, number>()
  const secs = sections
    .map(hexBytes)
    .filter((b) => b.length >= 8 && b[0] === 0x00)
    .sort((a, b) => a[6] - b[6])
  for (const b of secs) {
    const end = dataEnd(b)
    for (let o = 8; o + 4 <= end; o += 4) out.set(u16(b, o), ((b[o + 2] & 0x1f) << 8) | b[o + 3])
  }
  return [...out].map(([program, pid]) => ({ program, pid })).sort((a, b) => a.program - b.program)
}

/* the transport stream id the PAT tells, undefined no PAT yet */
export function patTsid(sections: string[]): number | undefined {
  const b = sections.map(hexBytes).find((x) => x.length >= 8 && x[0] === 0x00)
  return b ? u16(b, 3) : undefined
}

/* a service as an SDT tells it */
export interface SdtService {
  /* of the transport stream of the mux (table 0x42), not of another one */
  actual: boolean
  tsid: number
  onid: number
  sid: number
  name: string
  provider: string
  type: number
  /* its type as a kind: "TV", "radio", "0x80" */
  kind: string
  /* running status (EN 300 468 table 6) */
  running: number
  /* free_CA_mode: a stream of it is scrambled */
  scrambled: boolean
  /* this mux carries its EIT: the schedule, now and next */
  eitSchedule: boolean
  eitNowNext: boolean
}

/* the services of the SDTs: those of the mux first, then by original
 * network, transport stream and service */
export function parseSdt(sections: string[]): SdtService[] {
  const out: SdtService[] = []
  for (const b of sections.map(hexBytes)) {
    if (b.length < 11 || (b[0] !== 0x42 && b[0] !== 0x46)) continue
    const end = dataEnd(b)
    for (let o = 11; o + 5 <= end; ) {
      const dl = ((b[o + 3] & 15) << 8) | b[o + 4]
      const dEnd = Math.min(o + 5 + dl, end)
      const svc: SdtService = {
        actual: b[0] === 0x42,
        tsid: u16(b, 3),
        onid: u16(b, 8),
        sid: u16(b, o),
        name: '',
        provider: '',
        type: -1,
        kind: '',
        running: b[o + 3] >> 5,
        scrambled: (b[o + 3] & 0x10) !== 0,
        eitSchedule: (b[o + 2] & 2) !== 0,
        eitNowNext: (b[o + 2] & 1) !== 0,
      }
      for (let d = o + 5; d + 2 <= dEnd; d += 2 + b[d + 1]) {
        const body = b.subarray(d + 2, Math.min(d + 2 + b[d + 1], dEnd))
        /* service descriptor */
        if (b[d] !== 0x48 || body.length < 3) continue
        const pl = body[1]
        svc.type = body[0]
        svc.kind = serviceKind(body[0])
        svc.provider = dvbText(body.subarray(2, 2 + pl))
        svc.name = dvbText(body.subarray(3 + pl, 3 + pl + (body[2 + pl] ?? 0)))
      }
      out.push(svc)
      o += 5 + dl
    }
  }
  return out.sort(
    (a, b) => Number(b.actual) - Number(a.actual) || a.onid - b.onid || a.tsid - b.tsid || a.sid - b.sid
  )
}

/* the ids an SDT of the mux (table 0x42) tells of the transport stream it
 * comes in */
export interface SdtIds {
  tsid: number
  onid: number
}

/* What the SDTs of the mux tell of its transport stream: its id and its
 * original network, once for each pair. A stream has one; one that was put
 * together anew may bring the SDT of the stream it was made of, under the
 * ids of that one. */
export function sdtActualIds(sections: string[]): SdtIds[] {
  const out: SdtIds[] = []
  for (const b of sections.map(hexBytes)) {
    if (b.length < 11 || b[0] !== 0x42) continue
    const ids = { tsid: u16(b, 3), onid: u16(b, 8) }
    if (!out.some((x) => x.tsid === ids.tsid && x.onid === ids.onid)) out.push(ids)
  }
  return out.sort((a, b) => a.tsid - b.tsid || a.onid - b.onid)
}

const RUNNING = ['', 'not running', 'starts soon', 'pausing', 'running', 'off-air']

/* a running status as a word ('' undefined) */
export function runningText(status: number): string {
  return RUNNING[status] ?? ''
}

function bcd(v: number): number {
  return (v >> 4) * 10 + (v & 15)
}

/* a time of 5 bytes (MJD, then hours, minutes and seconds in BCD) as ms
 * since 1970, UTC; null: undefined (all bits set) */
function dvbTime(b: Uint8Array, o: number): number | null {
  if (o + 5 > b.length) return null
  if (b.subarray(o, o + 5).every((v) => v === 0xff)) return null
  return ((u16(b, o) - 40587) * 86400 + bcd(b[o + 2]) * 3600 + bcd(b[o + 3]) * 60 + bcd(b[o + 4])) * 1000
}

/* an event of an EIT: its start (ms since 1970, UTC; null undefined) and
 * length (s), and its short event descriptor */
export interface EitEvent {
  id: number
  start: number | null
  duration: number
  running: number
  title: string
  text: string
  lang: string
}

/* what runs on a service now and next (EIT present/following) */
export interface EitService {
  tsid: number
  onid: number
  sid: number
  now?: EitEvent
  next?: EitEvent
}

function eitEvent(b: Uint8Array, o: number, end: number): EitEvent | null {
  if (o + 12 > end) return null
  const dEnd = Math.min(o + 12 + (((b[o + 10] & 15) << 8) | b[o + 11]), end)
  const ev: EitEvent = {
    id: u16(b, o),
    start: dvbTime(b, o + 2),
    duration: bcd(b[o + 7]) * 3600 + bcd(b[o + 8]) * 60 + bcd(b[o + 9]),
    running: b[o + 10] >> 5,
    title: '',
    text: '',
    lang: '',
  }
  for (let d = o + 12; d + 2 <= dEnd; d += 2 + b[d + 1]) {
    const body = b.subarray(d + 2, Math.min(d + 2 + b[d + 1], dEnd))
    /* short event descriptor: the first one */
    if (b[d] !== 0x4d || body.length < 5 || ev.title) continue
    const nl = body[3]
    ev.lang = latinText(body.subarray(0, 3))
    ev.title = dvbText(body.subarray(4, 4 + nl))
    ev.text = dvbText(body.subarray(5 + nl, 5 + nl + (body[4 + nl] ?? 0)))
  }
  return ev
}

/* the services of the EIT of now and next of the mux (table 0x4E:
 * section 0 what runs, section 1 what follows), by service */
export function parseEit(sections: string[]): EitService[] {
  const out = new Map<string, EitService>()
  for (const b of sections.map(hexBytes)) {
    if (b.length < 14 || b[0] !== 0x4e || b[6] > 1) continue
    const key = `${u16(b, 10)}.${u16(b, 8)}.${u16(b, 3)}`
    let svc = out.get(key)
    if (!svc) {
      svc = { tsid: u16(b, 8), onid: u16(b, 10), sid: u16(b, 3) }
      out.set(key, svc)
    }
    const ev = eitEvent(b, 14, dataEnd(b))
    if (!ev) continue
    if (b[6] === 0) svc.now = ev
    else svc.next = ev
  }
  return [...out.values()].sort((a, b) => a.onid - b.onid || a.tsid - b.tsid || a.sid - b.sid)
}

/* a local time offset of a TOT: minutes ahead of UTC (behind: negative),
 * and from when which other one holds */
export interface TimeOffset {
  country: string
  region: number
  minutes: number
  change: number | null
  next: number
}

/* the time a mux sends (TDT, TOT; ms since 1970, UTC) and the local time
 * offsets of its TOT */
export interface MuxTime {
  utc: number
  offsets: TimeOffset[]
}

export function muxTime(sections: string[]): MuxTime | null {
  let utc: number | null = null
  let offsets: TimeOffset[] = []
  for (const b of sections.map(hexBytes)) {
    if (b.length < 8 || (b[0] !== 0x70 && b[0] !== 0x73)) continue
    const time = dvbTime(b, 3)
    if (time !== null && (utc === null || time > utc)) utc = time
    if (b[0] !== 0x73 || b.length < 10) continue
    const end = Math.min(10 + (((b[8] & 15) << 8) | b[9]), dataEnd(b))
    offsets = []
    for (let d = 10; d + 2 <= end; d += 2 + b[d + 1]) {
      if (b[d] !== 0x58) continue
      const dEnd = Math.min(d + 2 + b[d + 1], end)
      for (let o = d + 2; o + 13 <= dEnd; o += 13) {
        const sign = b[o + 3] & 1 ? -1 : 1
        offsets.push({
          country: latinText(b.subarray(o, o + 3)),
          region: b[o + 3] >> 2,
          minutes: sign * (bcd(b[o + 4]) * 60 + bcd(b[o + 5])),
          change: dvbTime(b, o + 6),
          next: sign * (bcd(b[o + 11]) * 60 + bcd(b[o + 12])),
        })
      }
    }
  }
  return utc === null ? null : { utc, offsets }
}

const two = (v: number) => String(v).padStart(2, '0')

/* "2026-12-22 20:15:07" (UTC) */
export function utcText(ms: number): string {
  const d = new Date(ms)
  return (
    `${d.getUTCFullYear()}-${two(d.getUTCMonth() + 1)}-${two(d.getUTCDate())} ` +
    `${two(d.getUTCHours())}:${two(d.getUTCMinutes())}:${two(d.getUTCSeconds())}`
  )
}

/* "+01:00" */
export function offsetText(minutes: number): string {
  const m = Math.abs(minutes)
  return `${minutes < 0 ? '-' : '+'}${two(Math.floor(m / 60))}:${two(m % 60)}`
}

/* the local time offsets of a TOT in short: "AUT +01:00, DEU +01:00" (a
 * country of more than one region: each with its number) */
export function offsetsText(offsets: TimeOffset[]): string {
  return offsets
    .map((o) => `${o.country}${o.region ? ` ${o.region}` : ''} ${offsetText(o.minutes)}`)
    .join(', ')
}

/* a time of the day: "20:15" - by the clock of the browser, or UTC */
export function clockText(ms: number, utc = false): string {
  const d = new Date(ms)
  return utc ? `${two(d.getUTCHours())}:${two(d.getUTCMinutes())}` : `${two(d.getHours())}:${two(d.getMinutes())}`
}

/* an event in a line: "20:15–21:45 Tatort" ('' none) */
export function eventText(ev: EitEvent | undefined, utc = false): string {
  if (!ev) return ''
  const when =
    ev.start === null
      ? ''
      : `${clockText(ev.start, utc)}–${clockText(ev.start + ev.duration * 1000, utc)} `
  return `${when}${ev.title}`.trim()
}

/* A stream of a programme map: its PID, its stream type, and what it is as
 * the server names the streams of a service ("H264", "AAC-LATM deu"; '' a
 * stream it has no name for). */
export interface PmtStream {
  pid: number
  type: number
  what: string
}

/* a programme as its map tells it: its PCR PID (0x1FFF none), its
 * streams, and where the keys of which CA system come (ECM) */
export interface PmtProgram {
  sid: number
  pcr: number
  streams: PmtStream[]
  ecm: Array<{ pid: number; caid: number }>
}

/* the stream types that say what a stream is (ISO 13818-1 table 2-34;
 * 0x81: AC-3 as ATSC sends it) */
const STREAM_TYPES: Record<number, string> = {
  0x01: 'MPEG2VIDEO',
  0x02: 'MPEG2VIDEO',
  0x03: 'MPEG2AUDIO',
  0x04: 'MPEG2AUDIO',
  0x0f: 'AAC',
  0x11: 'AAC-LATM',
  0x1b: 'H264',
  0x24: 'HEVC',
  0x81: 'AC3',
}

/* ... and the descriptors that do for PES private data (0x06):
 * EN 300 468, 6.1 */
const PRIVATE_KINDS: Record<number, string> = {
  0x56: 'TELETEXT',
  0x59: 'DVBSUB',
  0x6a: 'AC3',
  0x7a: 'EAC3',
  0x7c: 'AAC',
}

/* the descriptors of a programme or a stream: its CA systems (into ecm),
 * and of a stream its language and what its private data is */
function pmtDescs(
  b: Uint8Array,
  from: number,
  to: number,
  ecm: PmtProgram['ecm']
): { lang: string; kind: string } {
  let lang = ''
  let kind = ''
  for (let d = from; d + 2 <= to && d + 2 + b[d + 1] <= to; d += 2 + b[d + 1]) {
    const len = b[d + 1]
    if (b[d] === 0x09 && len >= 4) {
      const e = { caid: u16(b, d + 2), pid: ((b[d + 4] & 0x1f) << 8) | b[d + 5] }
      if (!ecm.some((x) => x.pid === e.pid && x.caid === e.caid)) ecm.push(e)
    } else if (b[d] === 0x0a && len >= 3 && !lang) {
      lang = String.fromCharCode(b[d + 2], b[d + 3], b[d + 4]).replace(/[^a-zA-Z]/g, '')
    } else if (b[d] === 0x7f && len >= 1 && b[d + 2] === 0x15) {
      kind = 'AC-4'
    } else if (PRIVATE_KINDS[b[d]] && !kind) {
      kind = PRIVATE_KINDS[b[d]]
    }
  }
  return { lang, kind }
}

/* the programmes of the sections of programme maps (table 0x02), by
 * programme number */
export function parsePmt(sections: string[]): Map<number, PmtProgram> {
  const out = new Map<number, PmtProgram>()
  for (const b of sections.map(hexBytes)) {
    if (b.length < 12 || b[0] !== 0x02) continue
    const end = dataEnd(b)
    const p: PmtProgram = { sid: u16(b, 3), pcr: ((b[8] & 0x1f) << 8) | b[9], streams: [], ecm: [] }
    let o = 12 + (((b[10] & 15) << 8) | b[11])
    if (o > end) continue
    pmtDescs(b, 12, o, p.ecm)
    while (o + 5 <= end) {
      const type = b[o]
      const pid = ((b[o + 1] & 0x1f) << 8) | b[o + 2]
      const next = Math.min(o + 5 + (((b[o + 3] & 15) << 8) | b[o + 4]), end)
      const d = pmtDescs(b, o + 5, next, p.ecm)
      const kind = STREAM_TYPES[type] ?? (type === 0x06 ? d.kind : '')
      p.streams.push({ pid, type, what: kind && d.lang ? `${kind} ${d.lang}` : kind })
      o = next
    }
    out.set(p.sid, p)
  }
  return out
}
