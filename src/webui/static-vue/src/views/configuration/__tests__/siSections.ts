// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Tvheadend contributors

/*
 * Sections of DVB tables for the tests, in hex as the live view of the PIDs
 * of a mux hands them on (without their CRC).
 */

export const hex = (...b: number[]) => b.map((v) => (v & 0xff).toString(16).padStart(2, '0')).join('')
const chars = (s: string) => [...s].map((c) => c.charCodeAt(0))
const w = (v: number) => [v >> 8, v & 0xff]

/* a long section: its table, extension, version, number and last number */
export function section(
  table: number,
  ext: number,
  version: number,
  number: number,
  last: number,
  body: number[]
): string {
  const len = 5 + body.length + 4
  return hex(table, 0xb0 | (len >> 8), len, ...w(ext), 0xc1 | (version << 1), number, last, ...body)
}

/* a PAT: [programme, PID] each */
export function pat(programs: [number, number][], version = 1): string {
  return section(0x00, 1101, version, 0, 0, programs.flatMap(([n, pid]) => [...w(n), 0xe0 | (pid >> 8), pid]))
}

export interface SdtEntry {
  sid: number
  name: string
  provider?: string
  type?: number
  running?: number
  scrambled?: boolean
  /* 1 now/next, 2 schedule */
  eit?: number
}

/* an SDT of a transport stream (table 0x42: the one of the mux) */
export function sdt(table: number, tsid: number, onid: number, services: SdtEntry[], version = 1, number = 0): string {
  const body = [...w(onid), 0xff]
  for (const s of services) {
    const p = chars(s.provider ?? '')
    const n = chars(s.name)
    const d = [0x48, 3 + p.length + n.length, s.type ?? 0x01, p.length, ...p, n.length, ...n]
    body.push(
      ...w(s.sid),
      0xfc | (s.eit ?? 0),
      ((s.running ?? 4) << 5) | (s.scrambled ? 0x10 : 0) | (d.length >> 8),
      d.length,
      ...d
    )
  }
  return section(table, tsid, version, number, number, body)
}

/* the day 2026-12-22 as an MJD */
export const MJD = Date.UTC(2026, 11, 22) / 86400000 + 40587

/* a time of that day: hours, minutes, seconds (two digits each, as BCD) */
export function time(h: number, m: number, s = 0): number[] {
  const bcd = (v: number) => ((Math.floor(v / 10) % 10) << 4) | (v % 10)
  return [...w(MJD), bcd(h), bcd(m), bcd(s)]
}

/* a section of the EIT of now (0) or next (1) of a service: its event
 * from h:m of that day, min minutes long */
export function eit(
  sid: number,
  tsid: number,
  onid: number,
  number: number,
  h: number,
  m: number,
  min: number,
  title: string,
  text = '',
  version = 1
): string {
  const n = chars(title)
  const x = chars(text)
  const d = [0x4d, 5 + n.length + x.length, ...chars('deu'), n.length, ...n, x.length, ...x]
  const dur = time(Math.floor(min / 60), min % 60).slice(2)
  const event = [...w(7), ...time(h, m), ...dur, (4 << 5) | (d.length >> 8), d.length, ...d]
  return section(0x4e, sid, version, number, 1, [...w(tsid), ...w(onid), 1, 0x4e, ...event])
}

/* a TDT of h:m:s of that day */
export function tdt(h: number, m: number, s: number): string {
  return hex(0x70, 0x70, 5, ...time(h, m, s))
}

/* a TOT of it, with the local time offset of a country (hours ahead) */
export function tot(h: number, m: number, s: number, country: string, ahead: number): string {
  const d = [0x58, 13, ...chars(country), 0x02, ahead, 0, ...time(3, 0), ahead + 1, 0]
  return hex(0x73, 0x70, 7 + d.length + 4, ...time(h, m, s), 0xf0 | (d.length >> 8), d.length, ...d)
}

/* a BAT: a bouquet with a transport stream and the services it lists */
export function bat(id: number, name: string, tsid: number, onid: number, sids: number[], version = 1): string {
  const n = chars(name)
  const head = [0x47, n.length, ...n]
  const list = [0x41, 3 * sids.length, ...sids.flatMap((sid) => [...w(sid), 0x01])]
  const ts = [...w(tsid), ...w(onid), 0xf0 | (list.length >> 8), list.length, ...list]
  return section(0x4a, id, version, 0, 0, [
    0xf0 | (head.length >> 8),
    head.length,
    ...head,
    0xf0 | (ts.length >> 8),
    ts.length,
    ...ts,
  ])
}

/* a stream of a programme map: its type, its PID and its descriptors
 * (bytes) */
export interface PmtEntry {
  type: number
  pid: number
  descs?: number[]
}

/* a programme map: its programme, its PCR PID, its own descriptors and
 * its streams */
export function pmt(sid: number, pcr: number, streams: PmtEntry[], descs: number[] = [], version = 1): string {
  const body = [0xe0 | (pcr >> 8), pcr, 0xf0 | (descs.length >> 8), descs.length, ...descs]
  for (const s of streams) {
    const d = s.descs ?? []
    body.push(s.type, 0xe0 | (s.pid >> 8), s.pid, 0xf0 | (d.length >> 8), d.length, ...d)
  }
  return section(0x02, sid, version, 0, 0, body)
}

/* descriptors for it: the language of a stream, a CA system with the PID
 * of its ECMs */
export const lang = (code: string) => [0x0a, 4, ...chars(code), 0]
export const ca = (caid: number, pid: number) => [0x09, 4, ...w(caid), 0xe0 | (pid >> 8), pid]
