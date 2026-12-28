/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 L-S-D
 *
 * The streams inside a mux in the live view of its PIDs: what the stages
 * of sub-muxes find in it while the view runs (the server looks as a scan
 * does, and goes on), below the PID that carries it - an MPE PID with its
 * multicast groups, a DAB ensemble in one of them. A find that is a
 * transport stream of its own is unpacked while its row is open: its PIDs
 * come as those of the mux do, with its PAT, its SDT and its programme
 * maps, and show as a tree of their own below it. A stream of a scrambled
 * programme is looked at through the descrambler of that programme: what
 * that look does - it waits for the key, there is none - is a row below
 * the PID until a find of it stands there.
 */
import { rateText, type TsContent } from './blindscan'
import {
  pidTree,
  sameView,
  treeRows,
  wayArg,
  type Frames,
  type PidLive,
  type PidTree,
  type PidUse,
  type TreeRow,
} from './muxPids'
import {
  addSections,
  parsePmt,
  parseSdt,
  patPrograms,
  sectionsOf,
  type PatProgram,
  type PmtProgram,
  type Sections,
} from './siTables'

type Translate = (text: string, ...args: string[]) => string

/* a find as the server tells it */
export interface InsideFind {
  id: number
  /* the find it was found in the output of (-1: in the mux) */
  parent: number
  /* its stage ("mpe") and what that calls itself ("MPE") */
  stage: string
  title: string
  address: string
  label?: string
  info?: string
  /* what it carries for the most part ("edi") */
  content?: string
  /* what its stage gives: "TS", "IP", "GS" */
  out: string
  /* a transport stream of its own: unpacked while the page asks for it */
  stream?: boolean
  /* told only: nothing here unpacks it */
  told?: boolean
  /* found through the descrambler of a programme: its SID */
  via?: number
  /* its stage did not open; too many streams are unpacked at once */
  failed?: boolean
  busy?: boolean
  /* its stage runs: how often it was opened, and its output since */
  open?: boolean
  run?: number
  units?: number
  bytes?: number
  /* (a stream) the sub-mux tvheadend has of it, what that is called by
   * itself, the network its NIT named at its last scan, and the services
   * of it by SID: their UUIDs and names */
  mux?: string
  name?: string
  network?: string
  uuids?: Record<string, string>
  names?: Record<string, string>
  /* (unpacked) its PIDs, and the sections of its PAT, SDT and programme
   * maps that came or changed since the answer the page asked with */
  ts?: TsContent
  sections?: string[]
}

/* a stream of a scrambled programme that is looked at through the
 * descrambler of that programme (or was, and is again after a rest) */
export interface InsideThrough {
  sid: number
  /* the PID of the stream (its first) */
  pid: number
  stage: string
  title: string
  address: string
  /* the look waits for the first descrambled packet; they come; none came
   * (no key), it is tried again after a rest; the programme did not start */
  state: 'wait' | 'open' | 'nokey' | 'failed'
  /* what tvheadend said of it */
  why?: string
  /* its finds now, and how often its probe looked and closed */
  finds: number
  looks: number
}

export interface Inside {
  /* the clock of the answer, microseconds */
  us: number
  /* how often a section of a stream came or changed */
  gen: number
  packets: number
  /* the mux did not start for it */
  failed?: boolean
  finds: InsideFind[]
  through?: InsideThrough[]
  /* there are more streams to look at through a descrambler than the view
   * takes at once */
  through_full?: boolean
}

/* the sections the page has of the streams that are unpacked, by find,
 * with the run they are of */
export type InsideSections = Map<number, { run: number; secs: Sections }>

/* ... with those of an answer: a stream that was opened anew starts
 * empty, one that is unpacked no more is forgotten */
export function addInside(have: InsideSections, inside: Inside | undefined): InsideSections {
  const out: InsideSections = new Map()
  for (const f of inside?.finds ?? []) {
    if (!f.stream || !f.open || f.run === undefined) continue
    const old = have.get(f.id)
    const base: Sections = old && old.run === f.run ? old.secs : new Map()
    out.set(f.id, { run: f.run, secs: f.sections ? addSections(base, f.sections) : base })
  }
  return out
}

/* A find in the tree: with the finds in its output, its rate, and - a
 * stream that is unpacked - its PIDs as a tree. */
export interface FindNode {
  find: InsideFind
  /* the PID of the stream it was found in that carries it (-1 not told) */
  pid: number
  kids: FindNode[]
  /* of its output ('' not open, or no answer before to compare with) */
  rateText: string
  tree: PidTree | null
  /* an input stream of a carrier read as BBFrames: what it takes of the
   * carrier (max: the largest share of one, the full length of the bars) */
  carrier?: { rateText: string; share: number; max: number }
}

function hex4(v: number): string {
  return v.toString(16).toUpperCase().padStart(4, '0')
}

/* what the PIDs of a stream are to its programmes, as its own tables tell
 * it: the PAT (where the maps are), the maps (the streams, the keys, a
 * PCR of its own); name: what a programme is called */
export function streamUses(
  pat: PatProgram[],
  pmts: Map<number, PmtProgram>,
  name: (sid: number) => string
): Record<string, PidUse[]> {
  const out: Record<string, PidUse[]> = {}
  const add = (pid: number, use: PidUse) => {
    if (pid <= 0 || pid >= 0x1fff) return
    ;(out[String(pid)] ??= []).push(use)
  }
  for (const p of pat) {
    if (!p.program) continue
    const sid = p.program
    const service = name(sid)
    add(p.pid, { service, sid, what: 'PMT' })
    const m = pmts.get(sid)
    if (!m) continue
    for (const s of m.streams)
      add(s.pid, s.what ? { service, sid, what: s.what } : { service, sid, what: '', type: s.type })
    const keys = new Map<number, number[]>()
    for (const e of m.ecm) keys.set(e.pid, [...(keys.get(e.pid) ?? []), e.caid])
    for (const [pid, caids] of keys) add(pid, { service, sid, what: `ECM ${caids.map(hex4).join(' ')}` })
    if (m.pcr !== 0x1fff && !m.streams.some((s) => s.pid === m.pcr)) add(m.pcr, { service, sid, what: 'PCR' })
  }
  return out
}

/* the PID an address names ("pid=101", "pid=4096;plp=0"), -1 none */
function addressPid(address: string): number {
  const m = /(?:^|;)pid=(\d+)/.exec(address)
  return m ? Number(m[1]) : -1
}

/* the tree of a stream that is unpacked: its PIDs, with what its own
 * tables say of them (the names of the SDT; without one what tvheadend
 * calls the service) */
function streamTree(f: InsideFind, was: InsideFind | undefined, secs: Sections, t: Translate): PidTree | null {
  if (!f.ts) return null
  const pat = patPrograms(sectionsOf(secs, 0x00))
  const sdt = new Map(parseSdt(sectionsOf(secs, 0x42)).map((s) => [s.sid, s.name] as const))
  const name = (sid: number) => sdt.get(sid) || f.names?.[String(sid)] || ''
  const cur: PidLive = {
    ...f.ts,
    services: streamUses(pat, parsePmt(sectionsOf(secs, 0x02)), name),
    uuids: f.uuids,
  }
  const from: PidLive | null = was?.ts && was.run === f.run ? { ...was.ts } : null
  return pidTree(cur, from, t, undefined, pat)
}

/* What a find is called: its label - until a probe knows one it tells the
 * address as the label -, without one the name of the sub-mux tvheadend
 * has of it. */
export function findName(f: InsideFind): string {
  return (f.label && f.label !== f.address ? f.label : '') || f.name || ''
}

/* how long a capture from the view takes, in seconds: a file that ends by
 * itself (a browser keeps a download only when it ended) */
export const CAPTURE_SECS = 10

/* the finds of an answer by their number: made once for a list (every row
 * of the tree asks for the chain of its find, with every answer) */
const BY_ID = new WeakMap<InsideFind[], Map<number, InsideFind>>()
function findsById(finds: InsideFind[]): Map<number, InsideFind> {
  let byId = BY_ID.get(finds)
  if (!byId) BY_ID.set(finds, (byId = new Map(finds.map((x) => [x.id, x] as const))))
  return byId
}

/* the stages from the mux in view down to a find, as the parts of a chain;
 * null: it - or a find above it - came through the descrambler of a
 * programme (the mux itself gives those packets scrambled), or a find
 * above it is not told */
function findChain(finds: InsideFind[], f: InsideFind): string[] | null {
  const byId = findsById(finds)
  const chain: string[] = []
  let x: InsideFind | undefined = f
  for (let n = 0; x; n++) {
    if (x.via !== undefined || n >= 8) return null
    chain.unshift(x.address ? `${x.stage} ${x.address}` : x.stage)
    if (x.parent < 0) return chain
    x = byId.get(x.parent)
  }
  return null
}

function chainPath(uuid: string, chain: string[], secs: number, way?: string): string {
  return `stream/mux/${uuid}?pcap=${encodeURIComponent(chain.join(' / '))}&secs=${secs}${wayArg(way)}`
}

function fileName(parts: string[]): string {
  return `${parts.filter(Boolean).join(' ')}.pcap`.replace(/[\\/:*?"<>|]+/g, '-')
}

/* The capture of the IP datagrams of a find, as the server gives it
 * ("stream/mux/…?pcap=<chain>": a pcap file of raw IP): the chain is the
 * stages from the mux in view down to the find. Of the datagrams those to
 * many - to a multicast group, to the broadcast address: what a carrier
 * sends to all who receive it, not the traffic of single hosts behind it
 * (the address without "only" has that too). null: the find gives no
 * datagrams, is told only, or has no chain. */
export function capturePath(
  uuid: string,
  finds: InsideFind[],
  f: InsideFind,
  secs = CAPTURE_SECS,
  way?: string
): string | null {
  if (f.out !== 'IP' || f.told) return null
  const chain = findChain(finds, f)
  return chain ? `${chainPath(uuid, chain, secs, way)}&only=multicast` : null
}

/* ... and what its file is called: the mux and the find */
export function captureName(mux: string, f: InsideFind): string {
  return fileName([mux, f.title, f.label || f.address])
}

/* The capture of the baseband frames a row stands for (a chain that ends
 * with "frames": each frame in a UDP packet made up for it) - what is left
 * to look at where no stage makes anything of a stream. Of an input stream
 * of a carrier read as BBFrames (the row of it: the find that unpacks it, or
 * the one made up for a stream nothing was found in), or of a find that
 * gives frames. null: the row stands for no frames. */
export function framesPath(
  uuid: string,
  finds: InsideFind[],
  node: FindNode,
  secs = CAPTURE_SECS,
  way?: string
): string | null {
  const f = node.find
  if (node.carrier) {
    const isi = addressStream(f.address)
    return chainPath(uuid, [isi >= 0 ? `frames stream=${isi}` : 'frames'], secs, way)
  }
  if (f.out !== 'GS' || f.told) return null
  const chain = findChain(finds, f)
  return chain ? chainPath(uuid, [...chain, 'frames'], secs, way) : null
}

export function framesName(mux: string, node: FindNode): string {
  const f = node.find
  if (!node.carrier) return fileName([mux, f.title, f.label || f.address, 'frames'])
  const isi = addressStream(f.address)
  return fileName([mux, isi >= 0 ? `ISI ${isi}` : '', 'frames'])
}

/* What a look through the descrambler of a programme says while no find
 * of it shows: '' for one whose finds do. */
export function throughText(th: InsideThrough, t: Translate): string {
  const sid = String(th.sid)
  const why = th.why ? ` (${th.why})` : ''
  if (th.state === 'wait') return t('waiting for the key of programme {0}', sid)
  if (th.state === 'nokey') return t('no key for programme {0}, asked again in a while', sid) + why
  if (th.state === 'failed') return t('programme {0} does not start', sid) + why
  /* (a state this page does not know: what the server says of it) */
  if (th.state !== 'open') return t('programme {0}: {1}', sid, th.why || String(th.state))
  if (th.finds) return ''
  return th.looks
    ? t('programme {0} is descrambled, no stream found in it', sid)
    : t('programme {0} is descrambled, looking what is in it', sid)
}

function byLabel(a: FindNode, b: FindNode): number {
  const text = (n: FindNode) => findName(n.find) || n.find.address
  return (
    a.pid - b.pid ||
    text(a).localeCompare(text(b), undefined, { numeric: true }) ||
    a.find.id - b.find.id
  )
}

/* The finds of an answer as trees: those found in the mux itself, each
 * with the finds in its output. The rates since the answer from (null:
 * none); secs: the sections of the streams that are unpacked. */
export function insideFinds(
  cur: PidLive,
  from: PidLive | null,
  secs: InsideSections,
  t: Translate
): FindNode[] {
  const inside = cur.inside
  if (!inside) return []
  /* (another view numbers its finds anew: nothing to compare with) */
  const earlier = from && sameView(cur, from) ? from.inside : undefined
  const before = new Map((earlier?.finds ?? []).map((f) => [f.id, f] as const))
  const us = earlier ? inside.us - earlier.us : 0
  /* (BBFrames come in one PID of the view) */
  const frames = cur.list?.find((p) => p.bbframes)?.pid ?? -1
  const nodes = new Map<number, FindNode>()
  for (const f of inside.finds) {
    const was = before.get(f.id)
    const same = !!f.open && !!was?.open && was.run === f.run && us > 0
    const pid = addressPid(f.address)
    nodes.set(f.id, {
      find: f,
      pid: pid >= 0 ? pid : f.parent < 0 ? frames : -1,
      kids: [],
      rateText: same ? rateText(Math.max(0, (f.bytes ?? 0) - (was?.bytes ?? 0)) * 8, us) : '',
      tree: f.stream && f.open ? streamTree(f, was, secs.get(f.id)?.secs ?? new Map(), t) : null,
    })
  }
  const roots: FindNode[] = []
  for (const n of nodes.values()) {
    const up = nodes.get(n.find.parent)
    if (up) up.kids.push(n)
    else roots.push(n)
  }
  /* (a look through a descrambler that has nothing to show yet: a row of
   * its own at the PID, as a find would be) */
  ;(inside.through ?? []).forEach((th, i) => {
    const info = throughText(th, t)
    if (!info) return
    roots.push({
      find: {
        id: -2000 - i,
        parent: -1,
        stage: '',
        title: '',
        address: `pid=${th.pid}`,
        label: t('Through the descrambler'),
        info,
        out: '',
      },
      pid: th.pid,
      kids: [],
      rateText: '',
      tree: null,
    })
  })
  for (const n of nodes.values()) n.kids.sort(byLabel)
  return roots.sort(byLabel)
}

/* the input stream an address names ("stream=12", "stream=12;pls=1"), -1
 * none: the one stream of its carrier */
function addressStream(address: string): number {
  const m = /(?:^|;)stream=(\d+)(?:;|$)/.exec(address)
  return m ? Number(m[1]) : -1
}

/*
 * The top of the tree of a carrier read as BBFrames: its input streams,
 * by ISI. An input stream is the find of the carrier itself that unpacks
 * it (roots: those of insideFinds()), with what the stream takes of the
 * carrier; one nothing was found in is a row of its own, so that the tree
 * shows all the carrier has. What was found in no input stream of the
 * frames comes after them.
 */
export function frameFinds(roots: FindNode[], frames: Frames, t: Translate): FindNode[] {
  const left = [...roots]
  const out: FindNode[] = []
  for (const s of frames.streams) {
    const carrier = { rateText: s.rateText, share: s.share, max: frames.max }
    const mine = left.filter((r) => addressStream(r.find.address) === s.isi)
    for (const r of mine) left.splice(left.indexOf(r), 1)
    /* (the numbers are of the stream: once) */
    if (mine.length) out.push({ ...mine[0], carrier }, ...mine.slice(1))
    else
      out.push({
        find: {
          id: -1000 - s.isi,
          parent: -1,
          stage: '',
          title: '',
          address: s.isi >= 0 ? `stream=${s.isi}` : '',
          label: s.isi >= 0 ? `ISI ${s.isi}` : t('Input stream'),
          out: '',
          told: true,
        },
        pid: -1,
        kids: [],
        rateText: '',
        tree: null,
        carrier,
      })
  }
  return [...out, ...left]
}

/* what a row with rows below it is: the PAT, another table, a programme
 * (or the PIDs of no table) - one whose PIDs carry streams -, a PID that
 * carries streams, a find with finds in its output, a stream to unpack */
export type OpenKind = 'pat' | 'table' | 'group' | 'carrier' | 'carry' | 'find' | 'stream'

/* whether the row key (with so many rows below it) shows them; programs:
 * how many programmes its stream has */
export type Open = (key: string, kids: number, kind: OpenKind, programs: number) => boolean

function kindOf(key: string, carriers: Set<string>): OpenKind {
  if (key === 'pat') return 'pat'
  if (key.startsWith('pid:')) return 'table'
  return carriers.has(key) ? 'carrier' : 'group'
}

/* the programmes of a tree (and its PIDs of no table) with a PID that
 * carries one of the finds: their keys */
function carrierKeys(tree: PidTree | null, finds: FindNode[]): Set<string> {
  const pids = new Set(finds.map((f) => f.pid))
  const out = new Set<string>()
  for (const g of tree ? [...tree.programs, tree.other] : [])
    if (g?.pids.some((p) => pids.has(p.pid))) out.add(g.key)
  return out
}

/* the PIDs a tree has rows of, shown or not */
function treePids(tree: PidTree | null): Set<number> {
  const out = new Set<number>()
  if (!tree) return out
  for (const p of tree.tables) out.add(p.pid)
  for (const g of [...tree.programs, tree.other]) for (const p of g?.pids ?? []) out.add(p.pid)
  return out
}

/* what the finds are, the same ones once: "MPE, DAB (ETI-NA)" */
function titles(finds: FindNode[]): string {
  return [...new Set(finds.map((f) => f.find.title).filter(Boolean))].join(', ')
}

/* a find, and below it - open - the finds in its output; a stream has its
 * own tree there, with the finds in it at their PIDs */
function addFind(out: TreeRow[], node: FindNode, open: Open, bySize: boolean, level: number, prefix: string) {
  const f = node.find
  const key = `${prefix}${f.stream ? 's' : 'f'}:${f.id}`
  const kids = f.stream ? 1 : node.kids.length
  const isOpen = kids > 0 && open(key, kids, f.stream ? 'stream' : 'find', 0)
  out.push({ key, level, kids, open: isOpen, group: null, pid: null, find: node })
  if (!isOpen) return
  if (!f.stream) {
    for (const k of node.kids) addFind(out, k, open, bySize, level + 1, prefix)
    return
  }
  const sub = `${key}/`
  const tree = node.tree
  const n = tree?.programs.length ?? 0
  const carriers = carrierKeys(tree, node.kids)
  const rows: TreeRow[] = tree
    ? treeRows(tree, (k, c) => open(sub + k, c, kindOf(k, carriers), n), bySize).map((r) => ({
        ...r,
        key: sub + r.key,
        level: r.level + level + 1,
        inside: node,
        scale: tree.max,
      }))
    : []
  out.push(...place(rows, tree, node.kids, open, bySize, level + 1, sub, node))
}

/* the rows of a stream with its finds: each below the first row of the
 * PID that carries it (a programme whose PIDs carry some says so); one
 * of no PID of the stream after its rows */
function place(
  rows: TreeRow[],
  tree: PidTree | null,
  finds: FindNode[],
  open: Open,
  bySize: boolean,
  level: number,
  prefix: string,
  inside?: FindNode
): TreeRow[] {
  if (!finds.length) return rows
  const has = treePids(tree)
  const byPid = new Map<number, FindNode[]>()
  const loose: FindNode[] = []
  for (const f of finds) {
    if (f.pid >= 0 && has.has(f.pid)) byPid.set(f.pid, [...(byPid.get(f.pid) ?? []), f])
    else loose.push(f)
  }
  const placed = new Set<number>()
  const out: TreeRow[] = []
  for (const r of rows) {
    if (r.group) {
      const carries = titles(r.group.pids.flatMap((p) => byPid.get(p.pid) ?? []))
      out.push(carries ? { ...r, carries } : r)
      continue
    }
    const here = r.pid && !r.pid.ref && !r.kids && !placed.has(r.pid.pid) ? byPid.get(r.pid.pid) : undefined
    if (!here || !r.pid) {
      out.push(r)
      continue
    }
    placed.add(r.pid.pid)
    const key = `${prefix}c:${r.key.slice(prefix.length)}`
    const isOpen = open(key, here.length, 'carry', 0)
    out.push({ ...r, key, kids: here.length, open: isOpen })
    if (isOpen) for (const f of here) addFind(out, f, open, bySize, r.level + 1, prefix)
  }
  for (const f of loose) addFind(out, f, open, bySize, level, prefix)
  if (inside) for (const r of out) r.inside ??= inside
  return out
}

/* The rows of the tree of a mux with the streams inside it (finds: those
 * found in the mux itself). top: the finds are the input streams of a
 * carrier read as BBFrames (frameFinds()) - they are what it has, and
 * come first. */
export function insideRows(
  tree: PidTree,
  finds: FindNode[],
  open: Open,
  bySize = false,
  top = false
): TreeRow[] {
  const n = tree.programs.length
  const carriers = top ? new Set<string>() : carrierKeys(tree, finds)
  const rows = treeRows(tree, (k, c) => open(k, c, kindOf(k, carriers), n), bySize)
  if (!top) return place(rows, tree, finds, open, bySize, 0, '')
  const out: TreeRow[] = []
  for (const f of finds) addFind(out, f, open, bySize, 0, '')
  return [...out, ...rows]
}

/* The rows a tree draws at most. A PAT can list tens of thousands of
 * programmes, and every row is drawn again with each answer: more rows
 * than these would stall the page. */
export const MAX_TREE_ROWS = 5000

/* the rows cut down to max, and how many are left out */
export function cutRows(rows: TreeRow[], max = MAX_TREE_ROWS): { rows: TreeRow[]; more: number } {
  return rows.length > max
    ? { rows: rows.slice(0, max), more: rows.length - max }
    : { rows, more: 0 }
}

/* Whether the key of a row names a find by the number the server gave it:
 * the row of a find, or a row below a stream that is unpacked. Such a key
 * holds for one view of the server only - another view numbers its finds
 * anew, in the order it comes upon them. */
export function isFindKey(key: string): boolean {
  return /(?:^|\/)[fs]:-?\d/.test(key)
}

/* the streams the rows show unpacked: what the page asks the server for */
export function openStreams(rows: TreeRow[]): number[] {
  return rows.filter((r) => r.open && r.find?.find.stream).map((r) => (r.find as FindNode).find.id)
}
