/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 L-S-D
 *
 * The live view of the PIDs of a mux or sub-mux (api mpegts/mux/pids): the
 * server counts from the start of the view on, the page asks every second
 * and takes the rates from one answer to a later one.
 */
import { matypeText, pidContent, rateText, tableNames, type PidStat, type TsContent } from './blindscan'
import { hexId } from './muxTree'
import { hexBytes } from './nit'
import type { FindNode, Inside } from './muxInside'
import type { PatProgram } from './siTables'

type Translate = (text: string, ...args: string[]) => string

/* what a PID is to a service of the mux (its name, '' none; its SID):
 * "PMT", "PCR", "H264", "AC3 deu", "ECM 0D95"; for a stream of its PMT
 * that is none of its components: what the PMT notes of it ("software
 * update, Televes S.A.", '' nothing), its stream type, and the tables its
 * RCS content descriptor names where that holds */
export interface PidUse {
  service: string
  sid?: number
  what: string
  type?: number
  rcs?: number[]
}

/* an answer: the statistics since the start (us: from the first packet to
 * the last) */
export interface PidLive extends TsContent {
  /* ms since the view started */
  age?: number
  /* data came */
  running?: boolean
  /* the input it runs on */
  tuner?: string
  /* the way a satellite mux is tuned through now ('fixed' dish or 'rotor'),
   * so a capture of the view can take the same way and turn no dish */
  way?: 'fixed' | 'rotor'
  /* why it does not run (it tries again), or why there is no view */
  error?: string
  /* it does not run, and a tuner would take the mux by turning a dish: the
   * view does that only when asked with "move" */
  dish_held?: boolean
  /* the page has the permission to turn a dish for the view: the server
   * remembers it as long as the page keeps asking */
  move?: boolean
  /* PID (decimal) -> its uses by the services of the mux */
  services?: Record<string, PidUse[]>
  /* the PIDs of the signalling of a return channel (DVB-RCS): their
   * tables are named so */
  rcs?: number[]
  /* SID -> the UUID of its service */
  uuids?: Record<string, string>
  /* SID -> what the sub-muxes carried in that programme are called: the
   * networks their NITs named at their last scan */
  carried?: Record<string, string[]>
  /* the streams inside the mux (muxInside.ts), or why there are none */
  inside?: Inside
  inside_error?: string
  /* the tables the view keeps (PAT, CAT, NIT, SDT, BAT, EIT of now and
   * next, TDT, TOT): which view this is, how often a section came or
   * changed, and the sections (hex) that did since the answer the page
   * asked with (siTables.ts) */
  view?: number
  gen?: number
  sections?: string[]
}

/* PID -> the CA systems whose EMMs the CAT sends on it */
export type EmmPids = Map<number, number[]>
const NO_EMM: EmmPids = new Map()

/* the EMM PIDs of the sections of a CAT (hex): its CA descriptors
 * (ISO 13818-1, 2.6.16) */
export function catEmm(sections: string[]): EmmPids {
  const out: EmmPids = new Map()
  for (const b of sections.map(hexBytes)) {
    if (b.length < 8 || b[0] !== 0x01) continue
    const full = 3 + (((b[1] & 15) << 8) | b[2])
    const end = b.length >= full ? full - 4 : b.length
    for (let o = 8; o + 2 <= end && o + 2 + b[o + 1] <= end; o += 2 + b[o + 1]) {
      if (b[o] !== 0x09 || b[o + 1] < 4) continue
      const caid = (b[o + 2] << 8) | b[o + 3]
      const pid = ((b[o + 4] & 0x1f) << 8) | b[o + 5]
      const list = out.get(pid)
      if (!list) out.set(pid, [caid])
      else if (!list.includes(caid)) list.push(caid)
    }
  }
  return out
}

/* "EMM 0D95, 1830" */
function emmText(caids: number[]): string {
  return `EMM ${caids.map((c) => c.toString(16).toUpperCase().padStart(4, '0')).join(', ')}`
}

/* before a view: whether one runs, whether the mux runs, whether it can
 * only begin by moving a dish */
export interface PidCheck {
  live?: boolean
  active?: boolean
  /* (the mux does not run) the inputs that take it now, and of them those
   * that do without moving a dish */
  tuners?: number
  still?: number
  moves_dish?: boolean
}

export interface PidRow {
  pid: number
  /* bits/s since the answer compared with (else since the start) */
  rate: number
  rateText: string
  /* % of all packets in that time */
  share: number
  /* since the start */
  packets: number
  scrambled: number
  cc: number
  content: string
  services: string
  /* TS packets in the time the rate is taken over, and that time (us) */
  n: number
  us: number
  uses: PidUse[]
  /* what its packets show ('' nothing): "h264", and its PES stream id */
  es: string
  streamId?: number
  /* the CA systems whose EMMs the CAT sends on it (none: empty) */
  emm: number[]
}

const BITS = 188 * 8

/* PIDs with a fixed meaning (ISO 13818-1, EN 300 468) */
const KNOWN_PIDS: Record<number, string> = {
  0x0000: 'PAT',
  0x0001: 'CAT',
  0x0002: 'TSDT',
  0x0010: 'NIT',
  0x0011: 'SDT, BAT',
  0x0012: 'EIT',
  0x0013: 'RST',
  0x0014: 'TDT, TOT',
}

export const NULL_PID = 0x1fff

/* a stream type by its kind (as the streams of a service name it) */
function streamTypeText(type: number): string {
  const h = `0x${type.toString(16).toUpperCase().padStart(2, '0')}`
  if (type === 0x05) return `private sections (${h})`
  if (type === 0x06) return `PES private data (${h})`
  if (type >= 0x0a && type <= 0x0d) return `DSM-CC (${h})`
  if (type >= 0x80) return `private (${h})`
  return `stream type ${h}`
}

/* what a PID is to a service: "H264", "AC3 deu", "RCS: TBTP",
 * "private (0x89)" */
export function useWhat(u: PidUse, t: Translate): string {
  if (u.type === undefined) return u.what
  const parts: string[] = []
  if (u.rcs) parts.push(t('RCS: {0}', u.rcs.length ? tableNames(u.rcs, true).join(', ') : '?'))
  if (u.what) parts.push(u.what)
  return parts.length ? parts.join(', ') : streamTypeText(u.type)
}

/* a use of a PID: "SID 4403 BBC FIRST (H264)", "SID 1 (RCS:
 * TBTP)" */
export function useText(u: PidUse, t: Translate): string {
  const what = useWhat(u, t)
  const head = u.sid !== undefined ? [t('SID {0}', String(u.sid)), u.service].filter(Boolean).join(' ') : u.service
  return what ? `${head} (${what})` : head
}

/* whether two answers are of the same view of the server (an answer that
 * does not tell its view counts as the same) */
export function sameView(cur: PidLive, from: PidLive): boolean {
  return cur.view === undefined || from.view === undefined || cur.view === from.view
}

/* the answer the rates are taken against (null: none, they are those since
 * the start of the view) and the time they are taken over */
export interface RateWindow {
  base: PidLive | null
  us: number
}

/*
 * The window the rates of the answer cur are taken over. from was asked a
 * few seconds before it. Where both are of the same view and packets came
 * in between, the rates are those since from. Where both are of the same
 * view and no packet came, the stream has stopped: every rate is zero, over
 * the time between the two answers (the server measures the time from the
 * first packet to the last, which stands still then). Without an answer
 * before, or with one of another view or of a view that started again, the
 * rates are those since the start.
 */
export function rateWindow(cur: PidLive, from: PidLive | null): RateWindow {
  if (from && sameView(cur, from)) {
    if (from.us < cur.us && from.packets <= cur.packets) return { base: from, us: cur.us - from.us }
    if (from.us === cur.us && from.packets === cur.packets && cur.packets > 0) {
      const asked =
        cur.age !== undefined && from.age !== undefined ? (cur.age - from.age) * 1000 : 0
      return { base: from, us: asked > 0 ? asked : cur.us }
    }
  }
  return { base: null, us: cur.us }
}

/* the rows of the PIDs, by PID: the rates since the answer from (null:
 * since the start), what each carries, its services (emm: the EMM PIDs
 * of the CAT) */
export function pidRows(cur: PidLive, from: PidLive | null, t: Translate, emm: EmmPids = NO_EMM): PidRow[] {
  const { base, us } = rateWindow(cur, from)
  const before = new Map<number, PidStat>((base?.list ?? []).map((p) => [p.pid, p]))
  const total = cur.packets - (base?.packets ?? 0)
  const rcs = new Set(cur.rcs ?? [])
  const list = [...(cur.list ?? [])]
  /* the null packets: in the totals, as a PID of their own when the list
   * has none */
  if (cur.nulls && !list.some((p) => p.pid === NULL_PID))
    list.push({ pid: NULL_PID, packets: cur.nulls })
  const nullsBefore = base?.nulls ?? 0
  return list
    .map((p) => {
      const was =
        p.pid === NULL_PID && !before.has(NULL_PID) ? nullsBefore : (before.get(p.pid)?.packets ?? 0)
      const n = Math.max(0, p.packets - was)
      const what =
        p.pid === NULL_PID ? [t('null packets')] : pidContent(p, cur.us, t, rcs.has(p.pid), true)
      if (!what.length && KNOWN_PIDS[p.pid]) what.push(KNOWN_PIDS[p.pid])
      /* (the signal has the frames, the PID is how the driver passes them) */
      if (p.bbframes) what.unshift(t('packed by the driver'))
      /* (a scrambled payload tells nothing of itself) */
      if (!what.length && p.scrambled) what.push(t('scrambled'))
      const uses = cur.services?.[String(p.pid)] ?? []
      const cas = emm.get(p.pid) ?? []
      /* (a PMT can list a PID twice as the same thing: told once) */
      const named = [...new Set(uses.map((u) => useText(u, t)))]
      if (cas.length) named.push(`CAT (${emmText(cas)})`)
      return {
        pid: p.pid,
        rate: us > 0 ? (n * BITS * 1e6) / us : 0,
        rateText: rateText(n * BITS, us),
        share: total > 0 ? (100 * n) / total : 0,
        packets: p.packets,
        scrambled: p.packets ? (100 * (p.scrambled ?? 0)) / p.packets : 0,
        cc: p.cc ?? 0,
        content: what.join(' · '),
        services: named.join(', '),
        n,
        us,
        uses,
        es: p.es ?? '',
        streamId: p.stream_id,
        emm: cas,
      }
    })
    .sort((a, b) => a.pid - b.pid)
}

/* the line over the table: the rate of the mux, its null packets and
 * packets with errors, the PIDs, the time measured */
export function pidTotals(cur: PidLive, from: PidLive | null, t: Translate): string {
  if (!cur.packets) return ''
  const { base, us } = rateWindow(cur, from)
  const n = cur.packets - (base?.packets ?? 0)
  const nulls = cur.nulls - (base?.nulls ?? 0)
  const out = [
    rateText(n * BITS, us),
    t('null packets {0} %', n > 0 ? ((100 * nulls) / n).toFixed(0) : '0'),
    t('{0} PIDs', String(cur.pids)),
  ]
  if (cur.tei) out.push(t('{0} packets with errors', String(cur.tei)))
  out.push(t('{0} s measured', (cur.us / 1e6).toFixed(0)))
  return out.join(' · ')
}

/*
 * A transponder read as BBFrames. The driver (Neumo) passes the frames
 * packed in the TS packets of one PID: that PID, the rate of its packets
 * and the null packets between them are of the driver. The signal has the
 * frames, each of an input stream - or of the one stream of the carrier.
 */
export interface FrameStream {
  /* the input stream (-1: the one stream of the carrier) */
  isi: number
  /* its data fields: their rate, and % of those of the carrier */
  rateText: string
  share: number
}
export interface Frames {
  /* the PID the driver packs the frames in */
  pid: number
  /* the line over the table: frames a second, the data in them, what
   * their MATYPE says, the input streams, the time measured */
  line: string
  streams: FrameStream[]
  /* the largest share of a stream: the full length of the bars */
  max: number
}

/* the frames of the answer cur, null: it is no such transponder; the
 * rates since the answer from (null: since the start) */
export function pidFrames(cur: PidLive, from: PidLive | null, t: Translate): Frames | null {
  const p = cur.list?.find((x) => x.bbframes)
  const b = p?.bbframes
  if (!p || !b) return null
  const { base, us } = rateWindow(cur, from)
  const was = base?.list?.find((x) => x.pid === p.pid)?.bbframes
  const since = (now: number | undefined, before: number | undefined) =>
    Math.max(0, (now ?? 0) - (before ?? 0))
  const bits = since(b.dfl_bits, was?.dfl_bits)
  const isis = b.isi_counter ? [] : (b.isis ?? [])
  const streams: FrameStream[] = isis.length
    ? isis.map((isi, i) => {
        const j = was?.isis?.indexOf(isi) ?? -1
        const n = since(b.isi_bits?.[i], j >= 0 ? was?.isi_bits?.[j] : 0)
        return { isi, rateText: rateText(n, us), share: bits > 0 ? (100 * n) / bits : 0 }
      })
    : [{ isi: -1, rateText: rateText(bits, us), share: bits > 0 ? 100 : 0 }]
  const line = [
    t('BBFrames {0}/s', ((since(b.frames, was?.frames) * 1e6) / Math.max(1, us)).toFixed(0)),
    t('data {0}', rateText(bits, us)),
  ]
  const mt = matypeText(b.matype)
  if (mt) line.push(mt)
  if (b.isi_counter)
    line.push(t('MATYPE-2 counts the frames ({0} values): one stream', String(b.isi_counter)))
  else if (isis.length) line.push(t('{0} input streams', String(isis.length)))
  if (b.hem) line.push(t('high efficiency mode'))
  if (cur.tei) line.push(t('{0} packets with errors', String(cur.tei)))
  line.push(t('{0} s measured', (cur.us / 1e6).toFixed(0)))
  return {
    pid: p.pid,
    line: line.join(' · '),
    streams,
    max: Math.max(0, ...streams.map((x) => x.share)),
  }
}

/* An answer without what is of the driver alone: the PID the frames are
 * packed in, and the null packets between its packets. The tuner delivers
 * the frames in place of a transport stream, so no null packet is of the
 * signal. What is left is what else came, if anything. */
export function withoutFrames(live: PidLive): PidLive {
  const p = live.list?.find((x) => x.bbframes)
  if (!p) return live
  return {
    ...live,
    list: live.list?.filter((x) => x !== p && x.pid !== NULL_PID),
    packets: Math.max(0, live.packets - p.packets - live.nulls),
    nulls: 0,
    pids: Math.max(0, live.pids - 1),
  }
}

/* a PID as the table shows it: decimal and hex */
export function pidText(pid: number): string {
  return `${pid} (${hexId(pid)})`
}

/*
 * The PIDs as a tree: the fixed tables (below the CAT the EMM PIDs it
 * names), then each service with the PIDs of its PMT, then the PIDs no
 * table names, then the null packets - with what each takes of the mux,
 * by kind.
 */

/* what a PID is in the picture of the whole mux: picture, sound, all else
 * that carries something (tables, keys, subtitles, data), or nothing */
export type PidKind = 'video' | 'audio' | 'data' | 'null'
export const PID_KINDS: PidKind[] = ['video', 'audio', 'data', 'null']

export interface KindShare {
  kind: PidKind
  /* % of all packets */
  share: number
  rateText: string
}

export interface TreePid {
  pid: number
  /* what it is to the row it stands below: "PMT", "H264", "AC3 deu",
   * "ECM 0D95", "EMM 0D95"; without one what its packets show */
  what: string
  kind: PidKind
  rateText: string
  share: number
  scrambled: number
  cc: number
  /* what its packets show */
  content: string
  /* more than one service names it (or a service and the CAT): it counts
   * in each */
  shared: boolean
  /* an EMM PID of the CAT: a row below the one of that table - and the
   * PID of the row it stands below (-1 none) */
  sub: boolean
  under: number
  /* the PID the PAT names for the network: the row tells of it only, the
   * PID counts where it stands */
  ref: boolean
}

export interface TreeGroup {
  key: string
  type: 'service' | 'other' | 'null'
  /* a programme: its name ('' none) and SID */
  name: string
  sid?: number
  /* ... and what it carries is called, where tvheadend has sub-muxes of
   * that: their networks ('' none) - a carrier mostly has no name itself */
  inner: string
  /* ... the PID of its PMT - the one the PAT names, without that the one
   * tvheadend knows (-1 none) -, whether tvheadend has a service of it,
   * and what is odd about it ('' nothing): "not in the PAT" */
  pmt: number
  known: boolean
  note: string
  rateText: string
  share: number
  /* a PID of it carries scrambled packets */
  scrambled: boolean
  cc: number
  pids: TreePid[]
  /* its share by kind, in the order of PID_KINDS, without the empty ones */
  kinds: KindShare[]
}

/* The mux as its tables tell of it: the PAT with the programmes it lists,
 * each with its PIDs; the other tables; what none of them names. */
export interface PidTree {
  /* the PIDs of the tables, each a row: the PAT (PID 0) has the
   * programmes below it, the CAT its EMM PIDs (the rows with sub) */
  tables: TreePid[]
  /* the PID the PAT names for the network (null none) */
  net: TreePid | null
  /* the programmes: those of the PAT and the services tvheadend knows,
   * by SID (what a PAT that is read does not list comes last) */
  programs: TreeGroup[]
  /* the PIDs no table and no service names, and the null packets */
  other: TreeGroup | null
  nulls: TreeGroup | null
  /* the whole mux by kind (each PID once) */
  usage: KindShare[]
  /* the largest share of a row that carries something: the full length
   * of the bars */
  max: number
}

/* the component types of the server that are picture and sound
 * (streaming_component_type2txt) */
const VIDEO_TYPES = new Set(['MPEG2VIDEO', 'H264', 'HEVC', 'VP8', 'VP9', 'THEORA'])
const AUDIO_TYPES = new Set(['MPEG2AUDIO', 'AC3', 'EAC3', 'AAC', 'AAC-LATM', 'AC-4', 'VORBIS', 'OPUS', 'FLAC'])
/* ... and what the packets start with (the PID of no service) */
const VIDEO_ES = new Set(['mpeg2video', 'h264', 'hevc'])
const AUDIO_ES = new Set(['mpegaudio', 'aac-adts', 'aac-latm', 'ac3', 'ac4'])

/* the order of the PIDs of a service: its PMT, picture, sound, the rest,
 * then its keys and a PCR of its own */
function useRank(what: string, kind: PidKind): number {
  if (what === 'PMT') return 0
  if (kind === 'video') return 1
  if (kind === 'audio') return 2
  if (what.startsWith('ECM')) return 4
  if (what === 'PCR') return 5
  return 3
}

function useKind(u: PidUse): PidKind {
  if (u.type !== undefined) return 'data'
  const type = u.what.split(' ')[0]
  if (VIDEO_TYPES.has(type)) return 'video'
  if (AUDIO_TYPES.has(type)) return 'audio'
  return 'data'
}

function rowKind(r: PidRow): PidKind {
  if (r.pid === NULL_PID) return 'null'
  if (r.uses.length) return useKind(r.uses[0])
  if (VIDEO_ES.has(r.es)) return 'video'
  if (AUDIO_ES.has(r.es)) return 'audio'
  if (!r.es && r.streamId !== undefined) {
    if (r.streamId >= 0xe0 && r.streamId <= 0xef) return 'video'
    if (r.streamId >= 0xc0 && r.streamId <= 0xdf) return 'audio'
  }
  return 'data'
}

/* the kinds that have packets, in their order */
function kindShares(parts: { kind: PidKind; n: number }[], total: number, us: number): KindShare[] {
  return PID_KINDS.map((kind) => {
    const n = parts.reduce((sum, x) => (x.kind === kind ? sum + x.n : sum), 0)
    return { kind, n }
  })
    .filter((k) => k.n > 0)
    .map((k) => ({ kind: k.kind, share: total > 0 ? (100 * k.n) / total : 0, rateText: rateText(k.n * BITS, us) }))
}

/* (emm: the EMM PIDs of the CAT; pat: the programmes of the PAT) */
export function pidTree(
  cur: PidLive,
  from: PidLive | null,
  t: Translate,
  emm: EmmPids = NO_EMM,
  pat: PatProgram[] = []
): PidTree {
  const rows = pidRows(cur, from, t, emm)
  const live = new Set(rows.map((r) => r.pid))
  const names = new Map<number, string>()
  for (const uses of Object.values(cur.services ?? {}))
    for (const u of uses) if (u.sid !== undefined) names.set(u.sid, u.service)
  const us = rows[0]?.us ?? 0
  const total = rows.reduce((sum, r) => sum + r.n, 0)
  /* what the PAT says: the PID of the PMT of each programme, and the one
   * of the network */
  const pmts = new Map<number, number>()
  let netPid = -1
  for (const p of pat) {
    if (p.program) pmts.set(p.program, p.pid)
    else netPid = p.pid
  }
  interface Part {
    row: PidRow
    what: string
    kind: PidKind
    sub?: boolean
  }
  interface Bag {
    type: TreeGroup['type'] | 'tables'
    name: string
    sid?: number
    known: boolean
    list: Part[]
  }
  const bags = new Map<string, Bag>()
  /* in how many places a PID counts */
  const places = new Map<number, number>()
  const bag = (key: string, type: Bag['type'], name = '', sid?: number, known = false): Bag => {
    let g = bags.get(key)
    if (!g) bags.set(key, (g = { type, name, sid, known, list: [] }))
    return g
  }
  const into = (g: Bag, part: Part) => {
    g.list.push(part)
    places.set(part.row.pid, (places.get(part.row.pid) ?? 0) + 1)
  }
  /* (a programme of the PAT is one without a PID that carries packets too) */
  const hasService = (sid: number) => names.has(sid) || cur.uuids?.[String(sid)] !== undefined
  /* the programmes tvheadend has no service of, by the PID of their PMT */
  const strangers = new Map<number, Bag[]>()
  for (const [sid, pid] of pmts) {
    const g = bag(`sid:${sid}`, 'service', names.get(sid) ?? '', sid, hasService(sid))
    if (!g.known) strangers.set(pid, [...(strangers.get(pid) ?? []), g])
  }
  for (const row of rows) {
    if (row.pid === NULL_PID) {
      into(bag('null', 'null'), { row, what: row.content, kind: 'null' })
      continue
    }
    /* (a PMT can list a PID twice as the same thing: it is one row of its
     * programme then, and counts in it once) */
    const told = new Set<string>()
    for (const u of row.uses) {
      const key = u.sid !== undefined ? `sid:${u.sid}` : `svc:${u.service}`
      const what = useWhat(u, t)
      if (told.has(`${key}\n${what}`)) continue
      told.add(`${key}\n${what}`)
      into(bag(key, 'service', u.service, u.sid, true), { row, what, kind: useKind(u) })
    }
    const pmtOf = strangers.get(row.pid) ?? []
    for (const g of pmtOf) into(g, { row, what: 'PMT', kind: 'data' })
    /* (a PID of the fixed tables stays what it is) */
    if (row.emm.length && row.pid >= 0x20)
      into(bag('tables', 'tables'), { row, what: emmText(row.emm), kind: 'data', sub: true })
    else if (!row.uses.length && !pmtOf.length)
      into(bag(row.pid < 0x20 ? 'tables' : 'other', row.pid < 0x20 ? 'tables' : 'other'), {
        row,
        what: row.content,
        kind: rowKind(row),
      })
  }
  const treePid = (x: Part): TreePid => ({
    pid: x.row.pid,
    what: x.what,
    kind: x.kind,
    rateText: x.row.rateText,
    share: x.row.share,
    scrambled: x.row.scrambled,
    cc: x.row.cc,
    content: x.row.content,
    shared: (places.get(x.row.pid) ?? 0) > 1,
    sub: !!x.sub,
    under: x.sub ? 1 : -1,
    ref: false,
  })
  /* what is odd about a programme */
  const note = (g: Bag, pmt: number): string => {
    const l: string[] = []
    if (g.type === 'service' && !g.known) l.push(t('no service in tvheadend'))
    else if (g.type === 'service' && pat.length && !(g.sid !== undefined && pmts.has(g.sid)))
      l.push(t('not in the PAT'))
    if (g.type === 'service' && g.sid !== undefined && pmts.has(g.sid) && !live.has(pmt))
      l.push(t('no packets on the PID of its PMT'))
    return l.join(' · ')
  }
  const group = (key: string, g: Bag): TreeGroup => {
    const n = g.list.reduce((sum, x) => sum + x.row.n, 0)
    const list =
      g.type === 'service'
        ? [...g.list].sort((a, b) => useRank(a.what, a.kind) - useRank(b.what, b.kind) || a.row.pid - b.row.pid)
        : g.list
    const pmt =
      (g.sid !== undefined ? pmts.get(g.sid) : undefined) ?? list.find((x) => x.what === 'PMT')?.row.pid ?? -1
    return {
      key,
      type: g.type === 'tables' ? 'other' : g.type,
      name: g.name,
      sid: g.sid,
      inner: g.sid !== undefined ? (cur.carried?.[String(g.sid)] ?? []).join(', ') : '',
      pmt: g.type === 'service' ? pmt : -1,
      known: g.known,
      note: note(g, pmt),
      rateText: rateText(n * BITS, us),
      share: total > 0 ? (100 * n) / total : 0,
      scrambled: g.list.some((x) => x.row.scrambled > 0),
      cc: g.list.reduce((sum, x) => sum + x.row.cc, 0),
      pids: list.map(treePid),
      kinds: kindShares(
        g.list.map((x) => ({ kind: x.kind, n: x.row.n })),
        total,
        us
      ),
    }
  }
  /* (the EMM PIDs follow the CAT, PID 1) */
  const place = (x: Part) => (x.sub ? 1.5 : x.row.pid)
  const tables = [...(bags.get('tables')?.list ?? [])]
    .sort((a, b) => place(a) - place(b) || a.row.pid - b.row.pid)
    .map(treePid)
  const listed = (g: TreeGroup) => (g.sid !== undefined && pmts.has(g.sid) ? 0 : 1)
  const programs = [...bags.entries()]
    .filter(([, g]) => g.type === 'service')
    .map(([key, g]) => group(key, g))
    .sort(
      (a, b) =>
        listed(a) - listed(b) || (a.sid ?? 0x10000) - (b.sid ?? 0x10000) || a.name.localeCompare(b.name)
    )
  const one = (key: string) => (bags.has(key) ? group(key, bags.get(key) as Bag) : null)
  const other = one('other')
  const net: TreePid | null =
    netPid < 0
      ? null
      : {
          pid: netPid,
          what: t('Network PID'),
          kind: 'data',
          rateText: '',
          share: 0,
          scrambled: 0,
          cc: 0,
          content: live.has(netPid) ? '' : t('no packets on this PID'),
          shared: false,
          sub: false,
          under: -1,
          ref: true,
        }
  return {
    tables,
    net,
    programs,
    other,
    nulls: one('null'),
    usage: kindShares(
      rows.map((r) => ({ kind: rowKind(r), n: r.n })),
      total,
      us
    ),
    max: Math.max(0, ...programs.map((g) => g.share), other?.share ?? 0, ...tables.map((p) => p.share)),
  }
}

/* A row of the tree as it shows: a programme or the PIDs no table names
 * (group), or a PID (pid) - a table, a stream of a programme, an EMM PID. */
export interface TreeRow {
  key: string
  /* how far in it stands: 0 a table, 1 a programme of the PAT, 2 its PIDs */
  level: number
  /* the rows it has below it (0: it does not open), and whether they show */
  kids: number
  open: boolean
  group: TreeGroup | null
  pid: TreePid | null
  /* (muxInside.ts) a stream a stage found in a PID, or in the output of
   * the find above it; and for a row of a stream that is unpacked: that
   * stream, and the largest share of a row of it (the full length of its
   * bars) */
  find?: FindNode
  inside?: FindNode
  scale?: number
  /* a programme whose PIDs carry streams: what those are ("MPE") */
  carries?: string
}

/* The rows of the tree, from the top: the PAT, below it the programmes it
 * lists, below each its PIDs; the CAT with its EMM PIDs; the other tables;
 * what no table names; the null packets. open tells whether a row that
 * has rows below it shows them (key: 'pat', 'pid:<n>' of a table, the key
 * of a group); bySize puts the largest programme first. A mux without a
 * PAT has its services after its tables. */
export function treeRows(
  tree: PidTree,
  open: (key: string, kids: number) => boolean,
  bySize = false
): TreeRow[] {
  const out: TreeRow[] = []
  const add = (key: string, level: number, kids: number, group: TreeGroup | null, pid: TreePid | null) => {
    const row = { key, level, kids, open: kids > 0 && open(key, kids), group, pid }
    out.push(row)
    return row.open
  }
  const addGroup = (g: TreeGroup, level: number) => {
    if (add(g.key, level, g.type === 'null' ? 0 : g.pids.length, g, null))
      for (const p of g.pids) add(`${g.key}:${p.pid}:${p.what}`, level + 1, 0, null, p)
  }
  const programs = bySize ? [...tree.programs].sort((a, b) => b.share - a.share) : tree.programs
  const pat = tree.tables.find((p) => p.pid === 0 && !p.sub)
  for (const p of tree.tables) {
    if (p.sub) continue
    if (p === pat) {
      if (add('pat', 0, programs.length + (tree.net ? 1 : 0), null, p)) {
        if (tree.net) add('net', 1, 0, null, tree.net)
        for (const g of programs) addGroup(g, 1)
      }
      continue
    }
    const subs = tree.tables.filter((x) => x.sub && x.under === p.pid)
    if (add(`pid:${p.pid}`, 0, subs.length, null, p))
      for (const x of subs) add(`pid:${p.pid}:${x.pid}`, 1, 0, null, x)
  }
  if (!pat) for (const g of programs) addGroup(g, 0)
  if (tree.other) addGroup(tree.other, 0)
  if (tree.nulls) addGroup(tree.nulls, 0)
  return out
}

/* the PIDs of the tables a stream of one service goes with: PAT, CAT, NIT,
 * SDT, EIT, TDT/TOT */
const RAW_TABLE_PIDS = [0x00, 0x01, 0x10, 0x11, 0x12, 0x14]

/* the raw stream of the mux uuid cut down to the PIDs of a service of the
 * tree (g: its group), with the tables around it - the PAT, the SDT and
 * the EIT of that stream tell of this service alone; the path for the
 * player ("stream/mux/…"), null where the group is no service of
 * tvheadend with a SID. services: what the answer says the PIDs are to
 * the services - the stream takes every PID of the service, also one that
 * has carried no packet since the view started (the rows of the tree are
 * only the PIDs that have) */
/* the "&path=…" of a capture that takes a given way, '' for none: so it
 * joins the tune of the live view and turns no dish */
export function wayArg(way?: string): string {
  return way === 'fixed' || way === 'rotor' ? `&path=${way}` : ''
}

export function rawServicePath(
  uuid: string,
  g: TreeGroup,
  services: Record<string, PidUse[]> = {},
  way?: string
): string | null {
  if (g.type !== 'service' || g.sid === undefined || !g.known) return null
  const named = Object.entries(services)
    .filter(([, uses]) => uses.some((u) => u.sid === g.sid))
    .map(([pid]) => Number(pid))
  const pids = [
    ...new Set([...RAW_TABLE_PIDS, g.pmt, ...named, ...g.pids.map((p) => p.pid)]),
  ].filter((pid) => Number.isInteger(pid) && pid >= 0 && pid < NULL_PID)
  pids.sort((a, b) => a - b)
  const title = encodeURIComponent(`${g.name || `SID ${g.sid}`} (raw)`)
  return `stream/mux/${uuid}?pids=${pids.join(',')}&program=${g.sid}&title=${title}${wayArg(way)}`
}

/* ... and of one PID alone, as it comes */
export function rawPidPath(uuid: string, pid: number, way?: string): string {
  return `stream/mux/${uuid}?pids=${pid}&title=${encodeURIComponent(`PID ${pid}`)}${wayArg(way)}`
}
