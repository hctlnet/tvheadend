// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Tvheadend contributors

/*
 * Blindscan of a DVB-S network (Neumo driver): the result of
 * `mpegts/network/blindscan_result` and what the graph makes of it.
 * Frequencies in kHz, levels in 0.01 dB (as the server sends them).
 */

import { reactive } from 'vue'
import { cometClient } from '@/api/comet'
import { t, tn } from '@/composables/useI18n'
import {
  chainText,
  hexId,
  modulationName,
  parseFoundStreams,
  scanOk,
  scanQueued,
  scanResultText,
  SCAN_LOCK_YES,
  SCAN_RESULT_FAIL,
  SCAN_RESULT_IGNORE,
  type MuxRow,
} from './muxTree'

export type Pol = 'H' | 'V'

export interface BlindscanCarrier {
  freq: number
  /* width between the edges 3 dB down, kHz */
  bw: number
  /* symbols/s: the width (half the power of a root raised cosine carrier
   * is at its symbol rate apart) */
  sr: number
  /* 0.01 dB above the noise floor */
  snr: number
  peak: number
}

export interface BlindscanPol {
  freq: number[]
  level: number[]
  /* the 10th percentile of the levels */
  noise?: number
  /* the noise floor along the band: its levels at these frequencies */
  floor_freq?: number[]
  floor?: number[]
  /* seconds since 1970: when this polarisation was taken (a run replaces
   * only the polarisations it takes) */
  time?: number
  /* the satconf element and way it was taken through (a position a fixed
   * dish and the rotor both reach: a run of any way takes the rotor) */
  element?: string
  path?: 'fixed' | 'rotor'
  carriers?: BlindscanCarrier[]
}

export interface BlindscanResult {
  /* running, done, failed, cancelled; none without a blindscan since the start */
  state?: string
  slice?: number
  slices?: number
  /* the polarisations of the blindscan (running or the last one): HV, H, V */
  run_pols?: string
  /* the one being taken */
  pol?: string
  error?: string
  /* seconds since 1970 of the result kept */
  time?: number
  frontend?: string
  pols?: Partial<Record<Pol, BlindscanPol>>
}

export type PolSel = 'HV' | 'H' | 'V'

/* H, V or both, from a string of them (HV, VH, H, ...); null without one */
export function polSelOf(pols: string | undefined | null): PolSel | null {
  const h = !!pols?.includes('H')
  const v = !!pols?.includes('V')
  return h && v ? 'HV' : h ? 'H' : v ? 'V' : null
}

/* a transponder of the network, for the graph */
export interface GraphMux {
  uuid: string
  freq: number
  pol: Pol
  sr: number
  /* its last scan: 0 none, 1 OK, 2 failed, 3 OK in part, 4 ignored
   * (MM_SCAN_*), and whether its receiver had a lock then (2 yes) */
  scanResult: number
  scanLock: number
  /* 1 on, 0 off, -1 ignored */
  enabled: number
  name: string
}

/* The side of the LNB a polarisation is received on: circular L as H and
 * R as V - the same 18 V and 13 V (linuxdvb_lnb_standard_pol). null none */
export function polSide(pol: unknown): Pol | null {
  return pol === 'H' || pol === 'L' ? 'H' : pol === 'V' || pol === 'R' ? 'V' : null
}

/* the transponders of a network: no sub-muxes, satellite frequencies (kHz),
 * by the side of the LNB (circular L/R count as H/V) */
export function graphMuxes(rows: MuxRow[]): GraphMux[] {
  const out: GraphMux[] = []
  for (const r of rows) {
    if (r.parent || !r.frequency || !r.polarisation) continue
    const p = polSide(r.polarisation)
    if (!p) continue
    out.push({
      uuid: r.uuid,
      freq: Number(r.frequency),
      pol: p,
      sr: Number(r.symbolrate ?? 0),
      scanResult: Number(r.scan_result ?? 0),
      scanLock: Number(r.scan_lock ?? 0),
      enabled: Number(r.enabled ?? 1),
      name: String(r.name ?? ''),
    })
  }
  return out.sort((a, b) => a.freq - b.freq)
}

/* how the last scan of a transponder went, for its lane: OK (in part too,
 * as the server counts it), failed though its receiver locked (a carrier
 * whose data was not read: "LOCKED" in the tree), failed, ignored, none */
export type MuxScan = 'ok' | 'locked' | 'fail' | 'ignore' | 'none'

export function muxScan(m: GraphMux): MuxScan {
  if (scanOk({ scan_result: m.scanResult })) return 'ok'
  if (m.scanResult === SCAN_RESULT_FAIL) return m.scanLock === SCAN_LOCK_YES ? 'locked' : 'fail'
  return m.scanResult === SCAN_RESULT_IGNORE ? 'ignore' : 'none'
}

/* occupied width of a carrier of this symbol rate (rolloff 0.35), kHz */
export function muxWidth(sr: number): number {
  return (sr * 1.35) / 1000
}

/* the transponder a carrier is: same polarisation, each one's middle in
 * the band of the other - 1 MHz at least for an error of either frequency,
 * but below 1 MBd the symbol rate in kHz (narrow carriers stand closer
 * than 1 MHz). Two carriers of one satellite and polarisation do not
 * overlap; a narrow carrier in the band of a wide transponder (an outdated
 * one) is not it. This is the rule by which the server picks the mux of a
 * tune - lb_mux_at() with dvb_carrier_tolerance() (dvb.h), L and R by the
 * side of the LNB as here (dvb_polarisation_same_side()): a change of one
 * belongs into the other */
export function muxOfCarrier(c: BlindscanCarrier, pol: Pol, muxes: GraphMux[]): GraphMux | null {
  return muxesOfCarrier(c, pol, muxes)[0] ?? null
}

/* all the transponders a carrier is by that rule, the nearest one first:
 * a network may have one twice (as a NIT describes it too, or the same
 * carrier of a satellite close by, one of them ignored) */
export function muxesOfCarrier(c: BlindscanCarrier, pol: Pol, muxes: GraphMux[]): GraphMux[] {
  const out: { m: GraphMux; d: number }[] = []
  for (const m of muxes) {
    if (m.pol !== pol) continue
    const d = Math.abs(m.freq - c.freq)
    const sr = c.sr > 0 && (!m.sr || c.sr < m.sr) ? c.sr : m.sr
    const least = sr > 0 && sr < 1000000 ? sr / 1000 : 1000
    const tol = Math.max(least, muxWidth(sr) / 2)
    if (d <= tol) out.push({ m, d })
  }
  return out.sort((a, b) => a.d - b.d).map((x) => x.m)
}

/* what is at an x of a lane, the rectangle on top - the last one drawn -
 * first (some pixels beside a narrow one count) */
export function hitLane<R extends { lane: number; x: number; w: number }>(
  rects: R[],
  lane: number,
  px: number
): R[] {
  return rects.filter((r) => r.lane === lane && px >= r.x - 2 && px <= r.x + r.w + 2).reverse()
}

/* linear between the points (xp ascending), the values at the ends beyond */
export function interpolate(xp: number[], fp: number[], x: number): number {
  const n = xp.length
  if (x <= xp[0]) return fp[0]
  if (x >= xp[n - 1]) return fp[n - 1]
  let lo = 0
  let hi = n - 1
  while (hi - lo > 1) {
    const m = (lo + hi) >> 1
    if (xp[m] <= x) lo = m
    else hi = m
  }
  return fp[lo] + ((fp[hi] - fp[lo]) * (x - xp[lo])) / (xp[hi] - xp[lo])
}

/* the levels above the noise floor along the band (above the one noise
 * level of an older result): a Unicable LNB levels each user band on its
 * own, a cable dampens the upper frequencies more, the polarisations differ
 * - above the floor the levels compare along the band and between them */
export function aboveFloor(p: BlindscanPol): BlindscanPol {
  const ff = p.floor_freq
  const fl = p.floor
  if (ff && fl && ff.length > 0 && ff.length === fl.length)
    return { ...p, level: p.level.map((l, i) => l - interpolate(ff, fl, p.freq[i])) }
  const n = p.noise ?? 0
  return { ...p, level: p.level.map((l) => l - n) }
}

/* the curve within [lo, hi] reduced to at most `buckets` points: the highest
 * level of each (a narrow carrier stays visible) */
export function decimate(
  freq: number[],
  level: number[],
  lo: number,
  hi: number,
  buckets: number
): Array<[number, number]> {
  const out: Array<[number, number]> = []
  if (hi <= lo || buckets <= 0) return out
  const width = (hi - lo) / buckets
  let cur = -1
  let maxL = -Infinity
  let atF = 0
  for (let i = 0; i < freq.length; i++) {
    const f = freq[i]
    if (f < lo || f > hi) continue
    const b = Math.min(buckets - 1, Math.floor((f - lo) / width))
    if (b !== cur) {
      if (cur >= 0) out.push([atF, maxL])
      cur = b
      maxL = -Infinity
    }
    if (level[i] > maxL) {
      maxL = level[i]
      atF = f
    }
  }
  if (cur >= 0) out.push([atF, maxL])
  return out
}

/* the level at f: of the point nearest to it */
export function levelAt(freq: number[], level: number[], f: number): number | null {
  if (!freq.length || f < freq[0] || f > freq[freq.length - 1]) return null
  let lo = 0
  let hi = freq.length - 1
  while (hi - lo > 1) {
    const m = (lo + hi) >> 1
    if (freq[m] <= f) lo = m
    else hi = m
  }
  return f - freq[lo] <= freq[hi] - f ? level[lo] : level[hi]
}

/* ticks every 1, 2 or 5 times a power of ten, about `count` of them (the
 * step nearest to an even split), each with the places of the step: 11490.2,
 * not 11490.200000000001. Counted by their number of steps from 0, which
 * the numbers must hold exactly: none for a range finer than that (values
 * nobody means, typed in) */
export function ticks(lo: number, hi: number, count: number): number[] {
  if (!(hi > lo) || count <= 0 || !Number.isFinite(lo) || !Number.isFinite(hi)) return []
  const raw = (hi - lo) / count
  const p = Math.pow(10, Math.floor(Math.log10(raw)))
  const step = [1, 2, 5, 10]
    .map((m) => m * p)
    .reduce((a, b) => (Math.abs(b - raw) < Math.abs(a - raw) ? b : a))
  const places = Math.max(0, -Math.floor(Math.log10(step) + 1e-9))
  const first = Math.ceil(lo / step - 1e-9)
  const last = Math.floor(hi / step + 1e-9)
  if (!Number.isSafeInteger(first) || !Number.isSafeInteger(last) || last - first > count * 3)
    return []
  const out: number[] = []
  for (let k = first; k <= last; k++) out.push(Number((k * step).toFixed(places)))
  return out
}

/* the range of the levels within [lo, hi] (0.01 dB), with some room */
export function levelRange(pols: BlindscanPol[], lo: number, hi: number): [number, number] {
  let min = Infinity
  let max = -Infinity
  for (const p of pols) {
    for (let i = 0; i < p.freq.length; i++) {
      if (p.freq[i] < lo || p.freq[i] > hi) continue
      if (p.level[i] < min) min = p.level[i]
      if (p.level[i] > max) max = p.level[i]
    }
  }
  if (!isFinite(min)) return [-500, 2500]
  const pad = Math.max(100, (max - min) * 0.05)
  return [Math.floor((min - pad) / 100) * 100, Math.ceil((max + pad) / 100) * 100]
}

/* what the PIDs of a tune carried while its scan ran (the server's
 * statistics of the PIDs): the total, and the PIDs with the most packets */
export interface PidStat {
  pid: number
  packets: number
  scrambled?: number
  /* continuity errors */
  cc?: number
  /* a PES: its stream id, what its elementary stream starts with */
  stream_id?: number
  es?: string
  /* table ids of sections with a valid CRC, and of short form ones */
  tables?: number[]
  short?: number[]
  /* the BBFrames the demodulator passes (a transponder tuned for them) */
  bbframes?: {
    frames: number
    hem: number
    dfl_bits: number
    matype?: number
    isis?: number[]
    /* ... and the bits of the data fields of each of them, in that order */
    isi_bits?: number[]
    /* MATYPE-2 counts the frames (its number of values): no input streams */
    isi_counter?: number
  }
}
export interface TsContent {
  /* microseconds from the first packet to the last */
  us: number
  packets: number
  nulls: number
  tei: number
  pids: number
  list?: PidStat[]
}

/* a tune from the dialog, or of the blindscan for a new carrier */
export interface TuneState {
  /* kHz: asked for, and where the demodulator locked */
  reqFreq: number
  freq: number
  pol: Pol
  /* locked with data; locked, but no data; no lock; unknown: it got
   * nothing that says how it is - its scan was stopped by the user, or its
   * last word was missed and its mux is gone */
  state: 'scanning' | 'ok' | 'nodata' | 'fail' | 'unknown'
  text: string
  /* locked: the mux kept, or the one of the network it is */
  mux?: string
  content?: TsContent
  /* the scan has ended, the probes of the stages still look at the mux:
   * its sub-muxes and what its PIDs carried come when they have ended */
  probing?: boolean
}

/* the tunes by network and mux, for as long as the page is open (not saved:
 * what was tried already shows in the graph). They follow the messages of
 * the server from the first dialog on (trackTunes), with or without a
 * dialog: what a tune gets while the view is left is kept too */
export const tunesByNetwork = reactive<Record<string, Record<string, TuneState>>>({})

/* the tunes kept of a network: the last ones - a blindscan that locks the
 * new carriers tunes the same dead ones again, run by run, each time as a
 * new mux */
export const TUNES_MAX = 300

/* A tune of a network, the newest last (a mux tuned again moves there: the
 * list shows the newest first, triedAt takes the last one); beyond
 * TUNES_MAX the oldest that have ended go */
export function setTune(net: string, mux: string, st: TuneState): void {
  const next = { ...(tunesByNetwork[net] ?? {}) }
  delete next[mux]
  next[mux] = st
  let over = Object.keys(next).length - TUNES_MAX
  for (const k of Object.keys(next)) {
    if (over <= 0) break
    if (k === mux || next[k].state === 'scanning') continue
    delete next[k]
    over--
  }
  tunesByNetwork[net] = next
}

function polOf(v: unknown, def: Pol): Pol {
  return polSide(v) ?? def
}

const whereText = (freq: number, pol: Pol) => `${(freq / 1000).toFixed(3)} MHz ${pol}`

/* a tune started (in a dialog, or by the blindscan for its new carriers) */
export function tuneStarted(net: string, m: Record<string, unknown>): void {
  const uuid = String(m.mux)
  if (tunesByNetwork[net]?.[uuid]?.state === 'scanning') return
  const freq = Number(m.freq ?? 0)
  const pol = polOf(m.pol, 'H')
  setTune(net, uuid, {
    reqFreq: freq,
    freq,
    pol,
    state: 'scanning',
    text: t('Scanning {0} MHz {1}…', (freq / 1000).toFixed(3), pol),
  })
}

/* what the demodulator locked: "DVB-S2 8PSK 2/3, 29949 kS/s, TS" (the
 * modulation written as the tree writes it) */
export function lockedText(m: Record<string, unknown>): string {
  const str = (x: unknown) => (typeof x === 'string' && x !== 'AUTO' && x !== 'NONE' ? x : '')
  const mod = [str(m.delsys), modulationName(str(m.modulation)), str(m.fec)]
    .filter(Boolean)
    .join(' ')
  return [
    mod,
    `${(Number(m.sr ?? 0) / 1000).toFixed(0)} kS/s`,
    matypeText(typeof m.matype === 'number' ? m.matype : undefined),
  ]
    .filter(Boolean)
    .join(', ')
}

/* a tune has ended: what it got */
export function tuneEnded(net: string, m: Record<string, unknown>): void {
  const uuid = String(m.mux)
  const prev = tunesByNetwork[net]?.[uuid]
  const ok = m.result === 'ok'
  /* its scan was stopped for good (by the user): it got nothing */
  const stopped = m.result === 'stopped'
  const freq = Number(m.freq ?? prev?.freq ?? 0)
  const pol = polOf(m.pol, prev?.pol ?? 'H')
  const where = whereText(freq, pol)
  const subs = Number(m.submuxes ?? 0)
  let text: string
  if (stopped)
    text = m.deleted
      ? t('{0}: the scan was stopped - the new mux is deleted again', where)
      : t('{0}: the scan was stopped', where)
  else if (ok && typeof m.same_name === 'string')
    text = t('{0}: locked the transponder {1}, which the network has', where, m.same_name)
  else if (ok && m.probing)
    /* the scan has ended; the whole comes with the next message */
    text = t('{0}: locked ({1}) - the stages are still looking at it…', where, lockedText(m))
  else if (ok && subs)
    text = tn(
      '{0}: locked ({1}) - the mux is kept, with {2} sub-mux',
      '{0}: locked ({1}) - the mux is kept, with {2} sub-muxes',
      subs,
      where,
      lockedText(m),
      subs
    )
  else if (ok) text = t('{0}: locked ({1}) - the mux is kept', where, lockedText(m))
  else if (m.locked)
    /* a carrier, but no tables in it (not a TS, or a TS without SI) */
    text = m.deleted
      ? t(
          '{0}: locked ({1}), but the scan got no data - the new mux is deleted again',
          where,
          lockedText(m)
        )
      : t('{0}: locked ({1}), but the scan got no data', where, lockedText(m))
  else
    text = m.deleted
      ? t('{0}: no lock on the carrier - the new mux is deleted again', where)
      : t('{0}: no lock on the carrier', where)
  const mux = !ok ? undefined : typeof m.same === 'string' ? m.same : m.deleted ? undefined : uuid
  setTune(net, uuid, {
    reqFreq: prev?.reqFreq ?? freq,
    freq,
    pol,
    state: stopped ? 'unknown' : ok ? 'ok' : m.locked ? 'nodata' : 'fail',
    text,
    mux,
    content: m.content && typeof m.content === 'object' ? (m.content as TsContent) : undefined,
    probing: ok && !!m.probing,
  })
}

let tracking: (() => void) | null = null

/* Follow the tunes of all networks: their messages, for as long as the page
 * is open (a dialog calls it; the first one starts it) */
export function trackTunes(): void {
  if (tracking) return
  tracking = cometClient.on('blindscan', (m) => {
    const msg = m as Record<string, unknown>
    if (typeof msg.mux !== 'string' || typeof msg.uuid !== 'string') return
    if (msg.state === 'tuning') tuneStarted(msg.uuid, msg)
    else tuneEnded(msg.uuid, msg)
  })
}

/* (for the tests: no tunes, and none followed) */
export function forgetTunes(): void {
  tracking?.()
  tracking = null
  for (const k of Object.keys(tunesByNetwork)) delete tunesByNetwork[k]
}

/* The tunes of a network still scanning whose last word never came (the
 * connection to the server was gone a while), by its muxes as the server
 * has them now: a mux no longer queued or scanning has ended its scan, the
 * scan result says how; a mux that is gone was a new one, deleted again -
 * how its tune went is not known. After such a gap (probing) also the
 * tunes that locked and wait for the word of the stages: it may be the one
 * that was missed, and the rows say what the stages found (a word that
 * still comes writes the tune anew). The rows must be a load that came:
 * no rows of a load that failed make every tune one whose mux is gone */
export function settleTunes(net: string, rows: MuxRow[], probing = false): void {
  const byUuid = new Map(rows.map((r) => [r.uuid, r]))
  for (const [uuid, s] of Object.entries(tunesByNetwork[net] ?? {})) {
    if (s.state !== 'scanning' && !(probing && s.probing)) continue
    const row = byUuid.get(uuid)
    if (row && scanQueued(row)) continue
    const where = whereText(s.freq, s.pol)
    const result = row?.scan_result
    const ok = !!row && scanOk(row)
    const locked = result === SCAN_RESULT_FAIL && row?.scan_lock === SCAN_LOCK_YES
    const failed = result === SCAN_RESULT_FAIL && !locked
    setTune(net, uuid, {
      ...s,
      state: ok ? 'ok' : locked ? 'nodata' : failed ? 'fail' : 'unknown',
      text: row
        ? t('{0}: the scan has ended: {1}', where, scanResultText(row) || t('no result'))
        : t('{0}: ended, how is not known - the mux is gone', where),
      mux: ok ? uuid : undefined,
      probing: false,
    })
  }
}

/* the last tune at a carrier or transponder (middle freq, half its width):
 * same polarisation, asked for or locked within it (500 kHz at least) */
export function triedAt(
  tunes: TuneState[],
  pol: Pol,
  freq: number,
  half: number
): TuneState | null {
  const tol = Math.max(500, half)
  let last: TuneState | null = null
  for (const s of tunes)
    if (
      s.pol === pol &&
      (Math.abs(s.reqFreq - freq) <= tol ||
        (s.state !== 'scanning' && Math.abs(s.freq - freq) <= tol))
    )
      last = s
  return last
}

/* the MATYPE field of a mux row ("0xF2 (single stream, TS)", as the
 * server writes it): what is in the brackets */
export function matypeField(text: string | undefined): string {
  if (!text) return ''
  const m = /^0x[0-9A-Fa-f]+ \((.*)\)$/.exec(text)
  return m ? m[1] : text
}

/* the MATYPE of a DVB-S2 stream: TS or a generic stream (GSE comes as
 * one), single or multistream, CCM or ACM/VCM; TS/GS 10, reserved in
 * DVB-S2, is GSE-HEM in DVB-S2X */
export function matypeText(m: number | undefined): string {
  if (m === undefined || m < 0) return ''
  const types = ['generic packetized', 'generic continuous', 'GSE-HEM', 'TS']
  const out = [types[(m >> 6) & 3]]
  if (!(m & 0x20)) out.push('multistream')
  if (!(m & 0x10)) out.push('ACM/VCM')
  return out.join(', ')
}

type Translate = (text: string, ...args: string[]) => string

/* EN 300 468 / ISO 13818-1 table ids */
const TABLE_NAMES: Array<[number, number, string]> = [
  [0x00, 0x00, 'PAT'],
  [0x01, 0x01, 'CAT'],
  [0x02, 0x02, 'PMT'],
  [0x03, 0x03, 'TSDT'],
  [0x3a, 0x3d, 'DSM-CC'],
  [0x3e, 0x3e, 'MPE'],
  [0x40, 0x41, 'NIT'],
  [0x42, 0x42, 'SDT'],
  [0x46, 0x46, 'SDT'],
  [0x4a, 0x4a, 'BAT'],
  [0x4e, 0x6f, 'EIT'],
  [0x70, 0x70, 'TDT'],
  [0x71, 0x71, 'RST'],
  [0x72, 0x72, 'ST'],
  [0x73, 0x73, 'TOT'],
  [0x74, 0x74, 'AIT'],
  [0x7e, 0x7e, 'DIT'],
  [0x7f, 0x7f, 'SIT'],
  [0x80, 0x81, 'ECM'],
  [0x82, 0x8f, 'EMM'],
]

const ES_NAMES: Record<string, string> = {
  mpeg2video: 'MPEG-2 video',
  h264: 'H.264 video',
  hevc: 'HEVC video',
  mpegaudio: 'MPEG audio',
  'aac-adts': 'AAC audio (ADTS)',
  'aac-latm': 'AAC audio (LATM)',
  ac3: 'AC-3 audio',
  ac4: 'AC-4 audio',
  teletext: 'teletext',
  subtitles: 'DVB subtitles',
}

function hex(v: number, n: number): string {
  return `0x${v.toString(16).toUpperCase().padStart(n, '0')}`
}

/* the tables of the signalling of a return channel, EN 301 790 (DVB-RCS,
 * table 28) and EN 301 545-2 (DVB-RCS2, its new ones): in the range DVB
 * leaves to users (others use it too: the EPG of OpenTV), named on a mux
 * with such signalling only */
const RCS_TABLE_NAMES: Record<number, string> = {
  0x41: 'RMT',
  0xa0: 'SCT',
  0xa1: 'FCT',
  0xa2: 'TCT',
  0xa3: 'SPT',
  0xa4: 'CMT',
  0xa5: 'TBTP',
  0xa6: 'PCR payload',
  0xaa: 'TMST',
  0xab: 'FCT2',
  0xac: 'BCT',
  0xad: 'TBTP2',
  0xae: 'TMST2',
  0xaf: 'FAT',
  0xb0: 'TIM',
  0xb1: 'LL-FEC parity',
  0xb2: 'MMT2',
}

/* the names of table ids, each once (rcs: of a mux with the signalling of a
 * return channel) */
export function tableNames(ids: number[], rcs = false): string[] {
  const out: string[] = []
  for (const id of ids) {
    const n =
      (rcs ? RCS_TABLE_NAMES[id] : undefined) ??
      TABLE_NAMES.find(([a, b]) => id >= a && id <= b)?.[2] ??
      hex(id, 2)
    if (!out.includes(n)) out.push(n)
  }
  return out
}

/* bits in a time: "4.2 Mbit/s", "192 kbit/s" */
export function rateText(bits: number, us: number): string {
  if (us <= 0) return ''
  const kbps = (bits * 1000) / us
  return kbps >= 1000 ? `${(kbps / 1000).toFixed(1)} Mbit/s` : `${Math.round(kbps)} kbit/s`
}

/* a PES by its stream id */
function pesName(sid: number): string {
  if (sid >= 0xe0 && sid <= 0xef) return 'video'
  if (sid >= 0xc0 && sid <= 0xdf) return 'audio'
  if (sid === 0xbd) return 'private stream 1'
  return `PES ${hex(sid, 2)}`
}

/* what a PID carries, by its statistics over us microseconds: the BBFrames
 * of the demodulator, the elementary stream or the PES, the tables of its
 * sections (none: an empty list; rcs: as tableNames(); plain: the tables
 * by their names alone, "PAT" for "sections PAT") */
export function pidContent(p: PidStat, us: number, t: Translate, rcs = false, plain = false): string[] {
  const what: string[] = []
  if (p.bbframes) {
    const b = p.bbframes
    what.push(
      t('BBFrames of the demodulator: {0}/s', ((b.frames * 1e6) / Math.max(1, us)).toFixed(0)),
      t('data {0}', rateText(b.dfl_bits, us))
    )
    const mt = matypeText(b.matype)
    if (mt) what.push(mt)
    if (b.isi_counter)
      what.push(t('MATYPE-2 counts the frames ({0} values): one stream', String(b.isi_counter)))
    else if (b.isis?.length) what.push(`ISI ${b.isis.join(', ')}`)
    if (b.hem) what.push(t('high efficiency mode'))
  } else if (p.es && ES_NAMES[p.es]) what.push(ES_NAMES[p.es])
  else if (p.stream_id !== undefined) what.push(pesName(p.stream_id))
  const tables = tableNames([...(p.tables ?? []), ...(p.short ?? [])], rcs)
  if (tables.length && plain)
    what.push(tables.map((n) => (n.startsWith('0x') ? t('table {0}', n) : n)).join(', '))
  else if (tables.length) what.push(t('sections {0}', tables.join(', ')))
  return what
}

/* the statistics of the PIDs as lines: the total, then a line per PID */
export function contentLines(c: TsContent, t: Translate): string[] {
  if (!c.packets) return [t('No TS packets')]
  const lines = [
    tn(
      '{0} in {1} s, {2} PID, null packets {3} %',
      '{0} in {1} s, {2} PIDs, null packets {3} %',
      c.pids,
      rateText(c.packets * 1504, c.us),
      (c.us / 1e6).toFixed(1),
      c.pids,
      ((100 * c.nulls) / c.packets).toFixed(0)
    ) + (c.tei ? `, ${tn('{0} packet with errors', '{0} packets with errors', c.tei)}` : ''),
  ]
  for (const p of c.list ?? []) {
    const what = pidContent(p, c.us, t)
    if (p.scrambled) what.push(t('scrambled {0} %', ((100 * p.scrambled) / p.packets).toFixed(0)))
    if (!what.length) what.push(t('no PES, no sections'))
    if (p.cc) what.push(tn('{0} continuity error', '{0} continuity errors', p.cc))
    lines.push(
      `PID ${p.pid} (${hexId(p.pid)}): ${rateText(p.packets * 1504, c.us)} · ${what.join(' · ')}`
    )
  }
  return lines
}

const subCollator = new Intl.Collator(undefined, { numeric: true, sensitivity: 'base' })

/* the sub-muxes of a mux, those of its sub-muxes after each (depth: 1 for
 * its own); each level by name as the tree has them, "ISI 5" before "ISI
 * 171" (the grid comes in the order of the server) */
export function subMuxesOf(rows: MuxRow[], uuid: string): Array<{ row: MuxRow; depth: number }> {
  const out: Array<{ row: MuxRow; depth: number }> = []
  const seen = new Set<string>([uuid])
  const name = (r: MuxRow) => r.sub_name || r.name || r.uuid
  const walk = (parent: string, depth: number) => {
    const level = rows
      .filter((r) => r.parent === parent && !seen.has(r.uuid))
      .sort((a, b) => subCollator.compare(name(a), name(b)))
    for (const r of level) {
      if (seen.has(r.uuid)) continue
      seen.add(r.uuid)
      out.push({ row: r, depth })
      walk(r.uuid, depth + 1)
    }
  }
  walk(uuid, 1)
  return out
}

/* what the probes of the stages found in a mux, a line each */
export interface StageFind {
  key: string
  /* 0: in the mux itself, 1: in a sub-mux of it, ... */
  depth: number
  text: string
}

/* What the stages found in a mux and below it: its sub-muxes - what each is
 * called below its parent, the stage that makes it, what it carries, the
 * result of its scan and its services - and, after the mux or sub-mux it
 * was found in, what makes no sub-mux (`found_streams`: an input stream or
 * a PID that carries IP alone, a stream nothing here unpacks) */
export function stageFinds(rows: MuxRow[], uuid: string, t: Translate): StageFind[] {
  const out: StageFind[] = []
  const found = (r: MuxRow, depth: number) => {
    parseFoundStreams(r.found_streams).forEach((f, i) => {
      const chain = chainText(f.stages)
      out.push({
        key: `${r.uuid}:${i}`,
        depth,
        text:
          (f.label ? `${chain} "${f.label}"` : chain) +
          (f.info ? `: ${f.info}` : '') +
          ` · ${t('no sub-mux')}`,
      })
    })
  }
  const mux = rows.find((r) => r.uuid === uuid)
  if (mux) found(mux, 0)
  for (const { row: r, depth } of subMuxesOf(rows, uuid)) {
    out.push({
      key: r.uuid,
      depth: depth - 1,
      text: [
        r.sub_name || r.name || r.uuid,
        [r.sub_type, r.sub_info].filter(Boolean).join(': '),
        scanResultText(r),
        r.num_svc ? tn('{0} service', '{0} services', r.num_svc) : '',
      ]
        .filter(Boolean)
        .join(' · '),
    })
    found(r, depth)
  }
  return out
}

/* ---- the live view (BlindscanLive, mpegts/network/blindscan_live) ---- */

/* what the second tuner of a live view has: state off, waiting (the RF
 * input is not set up yet), searching, locked, lost, failed; C/N 0.01 dB
 * and level 0.01 dBm; what it locked to */
export interface LiveLock {
  tuner?: string
  state?: string
  freq?: number
  sr?: number
  cnr?: number
  level?: number
  found?: string
  found_sr?: number
  found_freq?: number
  error?: string
}

/* a message of a live view: a sweep of its window (kHz, levels 0.01 dB of
 * the driver's scale), or its end (state done, failed,
 * cancelled, with why) */
export interface LiveSweep {
  uuid: string
  /* the run it is of (the answer to the start has it) */
  run?: number
  state: string
  frontend?: string
  center?: number
  span?: number
  pol?: string
  ms?: number
  freq?: number[]
  level?: number[]
  lock?: LiveLock
  error?: string
}

/* the highest level of a sweep and where it is */
export function livePeak(freq: number[], level: number[]): { freq: number; level: number } | null {
  let at = -1
  for (let i = 0; i < level.length; i++) if (at < 0 || level[i] > level[at]) at = i
  return at < 0 ? null : { freq: freq[at], level: level[at] }
}

/* the 10th percentile of the levels: the noise of a window wider than the
 * carrier in it */
export function liveP10(level: number[]): number | null {
  if (!level.length) return null
  const s = [...level].sort((a, b) => a - b)
  return s[Math.floor(s.length / 10)]
}

/* max hold: the highest level of each bucket of the window (lo to hi, kHz)
 * that any sweep had - the sweeps' points move by a step, the buckets stay.
 * A bucket no sweep reached is -Infinity */
export function holdMerge(
  hold: number[] | null,
  freq: number[],
  level: number[],
  lo: number,
  hi: number,
  buckets: number
): number[] {
  const out =
    hold && hold.length === buckets ? [...hold] : new Array<number>(buckets).fill(-Infinity)
  if (!(hi > lo) || buckets <= 0) return out
  const width = (hi - lo) / buckets
  for (let i = 0; i < freq.length; i++) {
    if (freq[i] < lo || freq[i] > hi) continue
    const b = Math.min(buckets - 1, Math.floor((freq[i] - lo) / width))
    if (level[i] > out[b]) out[b] = level[i]
  }
  return out
}

/* The C/N (Es/N0, dB) a carrier has by the spectrum: its level above the
 * noise floor (dB) is that of signal and noise over noise in its band - the
 * band of a carrier is flat over its symbol rate, so the signal over the
 * noise there is Es/N0. No lock needed; it is as good as the floor (one
 * between carriers holds their skirts: it comes out too low then). null:
 * nothing above the floor */
export function esn0FromAbove(aboveDb: number | null): number | null {
  if (aboveDb === null || !(aboveDb > 0.05)) return null
  return 10 * Math.log10(Math.pow(10, aboveDb / 10) - 1)
}

/* the noise floor of a sweep (0.01 dB): its deepest stretch of bin kHz,
 * each stretch its mean taken as power - the floor as the sweep sees it now
 * (between carriers: no lower than there); null for a sweep without one */
export function sweepFloor(freq: number[], level: number[], bin = 2000): number | null {
  if (!freq.length || freq.length !== level.length) return null
  const lo = freq[0]
  const sums = new Map<number, { sum: number; n: number }>()
  for (let i = 0; i < freq.length; i++) {
    const b = Math.floor((freq[i] - lo) / bin)
    const e = sums.get(b) ?? { sum: 0, n: 0 }
    e.sum += Math.pow(10, level[i] / 1000)
    e.n++
    sums.set(b, e)
  }
  let min: number | null = null
  for (const e of sums.values()) {
    const v = 1000 * Math.log10(e.sum / e.n)
    if (min === null || v < min) min = v
  }
  return min
}

/* the mean level (0.01 dB) of the points within half (kHz) of f0, taken as
 * power: the level of a carrier, steadier than its highest point; null
 * where the sweep has none there */
export function bandMean(freq: number[], level: number[], f0: number, half: number): number | null {
  let sum = 0
  let n = 0
  for (let i = 0; i < freq.length; i++) {
    if (Math.abs(freq[i] - f0) > half) continue
    sum += Math.pow(10, level[i] / 1000)
    n++
  }
  return n ? 1000 * Math.log10(sum / n) : null
}
