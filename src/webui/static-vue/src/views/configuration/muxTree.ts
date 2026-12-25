// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Tvheadend contributors

/*
 * The muxes of a network as a tree: transponders and the sub-muxes
 * unpacked from them (input streams of a multistream transponder, T2-MI,
 * DAB ensembles, TS in IP) and theirs.
 *
 * A sub-mux names the mux it is in in `parent` (uuid; "" at the top) and
 * how it is unpacked from the stream of that mux in `chain`: "stage
 * address / stage address ...", e.g. "bbf-ts stream=3" or "gse
 * stream=171 / dab-edi 239.199.2.1:1234". The depth is not limited here.
 *
 * Only a TS makes a sub-mux, so a stage at the start of a chain that gives
 * no TS (the GSE stream an ensemble is in) is no mux. The sub-muxes of a
 * mux whose chains start with the same such stage go below a group node
 * for it, as it is on air: transponder → "ISI 171" → ensembles. So do the
 * streams of one PID with IP in it (MPE) when there is more than one: the
 * services of a DVB-NIP stream, the ensembles or the TS of several
 * multicast groups - transponder → "DVB-NIP-01" → the streams, each at
 * its group and port. What a scan found in a mux that makes no sub-mux
 * (`found_streams`: an empty GSE stream, a PID with IP in it) names such a
 * group, or is a node of its own. These virtual nodes have no mux behind
 * them.
 *
 * Pure functions, no Vue: the view (DvbMuxTreeView.vue) renders the
 * nodes and keeps the expanded state. The labels go through the static
 * `t()`.
 */
import { t } from '@/composables/useI18n'

/* the fields of an `api/mpegts/mux/grid` row the tree uses */
export interface MuxRow {
  uuid: string
  name?: string
  network_uuid?: string
  /* the mux this one is in ("" or none at the top), and how it is
   * unpacked from its stream */
  parent?: string
  chain?: string
  /* the service of the parent the stream is carried in (its SID; 0 none):
   * that service is the carrier of this sub-mux */
  parent_service?: number
  /* what the probe that found it calls the stages of its chain */
  label?: string
  /* what it is called below its parent (the service it is carried in, its
   * own name), the title of the last stage of its chain, what it carries
   * ("" at the top or none) */
  sub_name?: string
  sub_type?: string
  sub_info?: string
  /* what it carries for the most part, by the probe of its parent ("tellicast") */
  sub_content?: string
  /* what it gives the stages below it: TS, GS (BBFrames) or IQ */
  stream_kind?: string
  /* the input stream of a DVB-S2 mux, -1 none */
  stream_id?: number
  /* a DVB-S transponder tuned for its BBFrames */
  frames?: boolean
  /* DVB-S2: "0xF2 (single stream, TS)" (`dvb_mux_dvbs_class_matype_get`) */
  matype?: string
  /* what its last scan found in it that makes no sub-mux (no TS, or one
   * nothing here unpacks): a line "chain\tlabel\tinfo\tsid" each, the chain
   * from this mux */
  found_streams?: string
  pnetwork_name?: string | null
  delsys?: string
  modulation?: string
  constellation?: string
  fec?: string
  symbolrate?: number
  rolloff?: string
  pilot?: string
  pls_mode?: string
  pls_code?: number
  bandwidth?: string
  scan_result?: number
  scan_state?: number
  num_svc?: number
  num_chn?: number
  enabled?: number
  /* Hz, or kHz for satellite muxes (see muxFrequency.ts) */
  frequency?: number
  polarisation?: string
  /* an IPTV mux: what its playlist or its user calls it - none when it has
   * no name (a string the server has not set is not sent) */
  iptv_muxname?: string
  /* an IPTV mux: whether its command is started again; a field of the
   * IPTV mux class alone, always sent (a boolean) */
  iptv_respawn?: boolean
  /* how it was received while its last scan ran, where a receiver told (a
   * tuner, a stage that demodulates): whether that had a lock (0 not told, 1
   * no, 2 yes), the mean signal strength and the mean SNR, each by its scale
   * (0 none, 1 relative 0...65535, 2 thousandths of a dBm / dB) */
  scan_lock?: number
  scan_signal?: number
  scan_signal_scale?: number
  scan_snr?: number
  scan_snr_scale?: number
  /* the transport stream id of its PAT and the original network id of its
   * SDT; 65536 none read yet. Of a TS a stage makes they are what that stage
   * puts there: the ensemble id of a DAB ensemble as its transport stream id */
  tsid?: number
  onid?: number
  /* a satellite mux: the C/N (dB) it needs - its worst MODCOD of the last
   * 30 days, none seen: the MODCOD of its tuning (0 none known) - and that
   * MODCOD; the C/N measured through each way of its network, short
   * (`cn_scan`, see cnWays) and in words; the data errors through each way
   * in words (`q_ways`) */
  cn_need?: number
  modcod_worst?: string
  cn_scan?: string
  cn_ways?: string
  q_ways?: string
  [key: string]: unknown
}

/* the fields of the mux grid the tree uses: the `list` of its requests,
 * the server sends only these (and the uuid) */
export const MUX_FIELDS = [
  'name', 'network_uuid', 'parent', 'chain', 'parent_service', 'label', 'sub_name', 'sub_type', 'sub_info', 'sub_content', 'stream_kind',
  'stream_id', 'frames', 'matype', 'found_streams',
  'pnetwork_name', 'delsys', 'modulation', 'constellation', 'fec', 'symbolrate', 'rolloff', 'pilot',
  'pls_mode', 'pls_code', 'bandwidth', 'scan_result', 'scan_state', 'num_svc', 'num_chn', 'enabled',
  'frequency', 'polarisation', 'tsid', 'onid',
  /* (what the scan result and the levels of a scan are read by) */
  'scan_lock', 'scan_signal_scale', 'scan_snr_scale',
  /* (what an IPTV mux is known by) */
  'iptv_muxname', 'iptv_respawn',
  /* (the C/N a satellite mux needs, and that measured through its ways) */
  'cn_need', 'modcod_worst', 'cn_scan', 'cn_ways', 'q_ways',
].join(',')

/* a stage of the server (`api/decap/stage/list`): what it takes and gives
 * (TS, GS, IP, IQ) */
export interface DecapStage {
  name: string
  title: string
  in: string
  out: string
  plugin?: string
  in_pids?: boolean
  out_pids?: boolean
  side?: boolean
  /* it builds its TS and makes up these ids of it: not of the signal */
  made_tsid?: boolean
  made_onid?: boolean
  /* it only tells a probe the names of streams: no chain goes through it */
  names_only?: boolean
}

/* a stage of a chain: its name and its address in what it takes ("" the
 * only one) */
export interface ChainStage {
  name: string
  address: string
}

/* The orbital position of a network as the server gives it ("19.2E",
 * "0.8W", "5W"; empty: none): degrees, east positive, west negative;
 * undefined without one. */
export function orbitalOf(pos: unknown): number | undefined {
  const m = /^\s*(\d{1,3})(?:\.(\d))?\s*([EW])\s*$/i.exec(typeof pos === 'string' ? pos : '')
  if (!m) return undefined
  const deg = Number(m[1]) + (m[2] ? Number(m[2]) / 10 : 0)
  if (deg > 180) return undefined
  return m[3].toUpperCase() === 'W' ? -deg : deg
}

const collator = new Intl.Collator(undefined, { numeric: true, sensitivity: 'base' })

/* the numbers in a text: a hexadecimal one ("0x01FF", as the tree writes
 * ids), or runs of digits with dots between them */
const NUMBERS = /(0x[0-9A-Fa-f]+|\d+(?:\.\d+)*)/

/* two numbers of a text: hexadecimal ones by their value, before the others;
 * one with a single dot is a decimal ("10720.691" before "10720.7", "91.55"
 * before "91.8"), one with more dots is compared part by part, as an
 * address ("230.0.0.6" before "230.0.0.10"); a decimal before an address
 * (so that the order is one: "1.10" < "1.9.0" as "1.9" < "1.9.0") */
function compareNumbers(a: string, b: string): number {
  const ah = /^0x/i.test(a)
  const bh = /^0x/i.test(b)
  if (ah || bh) return ah && bh ? parseInt(a, 16) - parseInt(b, 16) : ah ? -1 : 1
  const ap = a.split('.')
  const bp = b.split('.')
  if (ap.length <= 2 && bp.length <= 2) return Number(a) - Number(b)
  if (ap.length <= 2 || bp.length <= 2) return ap.length - bp.length
  for (let i = 0; i < Math.min(ap.length, bp.length); i++) {
    const d = Number(ap[i]) - Number(bp[i])
    if (d) return d
  }
  return ap.length - bp.length
}

/* The order of the labels in the tree: the text as the language has it
 * (case and accents aside), the numbers in it by their value - a decimal
 * one too, which the numeric order of a collator reads as two whole
 * numbers ("10720.7" before "10720.691") */
export function compareText(a: string, b: string): number {
  const at = a.split(NUMBERS)
  const bt = b.split(NUMBERS)
  for (let i = 0; i < Math.min(at.length, bt.length); i++) {
    /* (split with a group: the numbers at the odd places) */
    const d = i % 2 ? compareNumbers(at[i], bt[i]) : collator.compare(at[i], bt[i])
    if (d) return d
  }
  return at.length - bt.length
}

/* The kinds of networks the tree groups them by, in its order: those of
 * the DVB tuners, IPTV (its automatic networks too), the software defined
 * radios - by the class of the network (the field "class" of its row) */
export const NETWORK_GROUPS = ['dvb', 'iptv', 'sdr'] as const
export type NetworkGroup = (typeof NETWORK_GROUPS)[number]

export function networkGroup(cls: unknown): NetworkGroup {
  if (typeof cls !== 'string') return 'dvb'
  if (cls === 'iptv_network' || cls === 'iptv_auto_network') return 'iptv'
  if (cls === 'dvb_network_sdr') return 'sdr'
  return 'dvb'
}

/* The order of the networks in the tree: by their orbital position from
 * west to east, then by name; the networks without one (cable, terrestrial,
 * IPTV, a satellite network whose position is not set) after them, by
 * name. */
export function compareNetworks(
  a: { name: string; orbital?: number },
  b: { name: string; orbital?: number },
): number {
  const byName = compareText(a.name, b.name)
  if (a.orbital === undefined || b.orbital === undefined) {
    if (a.orbital === b.orbital) return byName
    return a.orbital === undefined ? 1 : -1
  }
  return a.orbital - b.orbital || byName
}

/* a chain cut into its stages, as the server cuts it
 * (`submux_chain_cut`): at each "/", the name up to the first space, the
 * address after it, spaces around both dropped */
export function parseChain(chain: string | undefined): ChainStage[] {
  if (!chain) return []
  return chain
    .split('/')
    .map((part) => part.replace(/^ +| +$/g, ''))
    .filter(Boolean)
    .map((part) => {
      const i = part.indexOf(' ')
      return i < 0 ? { name: part, address: '' } : { name: part.slice(0, i), address: part.slice(i + 1).replace(/^ +/, '') }
    })
}

/* a stage as text: "gse stream=171", "bbf-ts" */
export function stageText(s: ChainStage): string {
  return s.address ? `${s.name} ${s.address}` : s.name
}

/* the input stream a stage picks out of the BBFrames: "bbf-ts stream=N"
 * or "gse stream=N" → N, else null */
function inputStreamOf(s: ChainStage): number | null {
  if (s.name !== 'bbf-ts' && s.name !== 'gse') return null
  const m = /^stream=(\d{1,3})$/.exec(s.address)
  return m ? Number(m[1]) : null
}

/* a mux unpacked from another one */
export function isSubMux(row: MuxRow): boolean {
  return !!row.parent || !!row.chain
}

/* a mux of a radio: a carrier at its frequency - an FM or AM station, a
 * DAB block. (The window of the spectrum the radio is tuned to for it is
 * its parent on the server, and no row: the server does not list it) */
export function isRadioCarrier(row: MuxRow): boolean {
  return row.delsys === 'SDR'
}

/* the name of the stage that makes a sub-mux: the last one of its chain */
function lastStage(row: MuxRow): string {
  const stages = parseChain(row.chain)
  return stages.length ? stages[stages.length - 1].name : ''
}

/* the stages that receive one station: the TS they make has one service,
 * never more - a frequency holds one station */
const STATION_STAGES = new Set(['fm', 'am'])

/* A station: a sub-mux that can have one service only. The tree shows the
 * two as one row - the station by its name, at its frequency */
export function isStation(row: MuxRow): boolean {
  return STATION_STAGES.has(lastStage(row))
}

/* An IPTV mux: its stream is fetched from an address, not received. By a
 * field of its class the grid always sends (not by its name: one without a
 * name has none) - and not a sub-mux in an IPTV network, which is of that
 * class too but unpacked from its parent */
export function isIptv(row: MuxRow): boolean {
  return row.iptv_respawn !== undefined && !isSubMux(row)
}

/* A mux the tree shows as one row with its service: a station - it can
 * have one only -, and an IPTV mux that has exactly one, as nearly all
 * have (one programme at an address). By the number of its services, not by
 * a setting: an address with a TS of several shows them below it, as any
 * mux does - and so does a mux in which something else was found */
export function isOneRow(node: MuxTreeNode): boolean {
  if (isStation(node.row)) return true
  return isIptv(node.row) && node.children.length === 0 && node.row.num_svc === 1
}

/* the stages that make the TS of a DAB ensemble */
const ENSEMBLE_STAGES = new Set(['dab-edi', 'dab-eti', 'dab-tsni'])

export function isEnsemble(row: MuxRow): boolean {
  return ENSEMBLE_STAGES.has(lastStage(row))
}

/* an id of 16 bits in hex: four digits, "0xA101" */
export function hexId(id: number): string {
  return `0x${id.toString(16).toUpperCase().padStart(4, '0')}`
}

/* The ensemble id (EId) of a DAB ensemble: the stage that makes its TS
 * puts it there as the transport stream id. '' not an ensemble, none read
 * yet, or an ensemble without FIC (0xFFFF: it has no id) */
export function ensembleId(row: MuxRow): string {
  if (!isEnsemble(row) || row.tsid === undefined || row.tsid < 0 || row.tsid >= 0xffff) return ''
  return hexId(row.tsid)
}

/* an id of 16 bits a mux has read, undefined none (yet) */
function readId(id: number | undefined): number | undefined {
  return id === undefined || id < 0 || id > 0xffff ? undefined : id
}

/* the stage that makes a sub-mux - the last one of its chain -, as the
 * server lists it; undefined a mux at the top, or a stage it does not know */
export function stageOf(row: MuxRow, stages: DecapStage[]): DecapStage | undefined {
  const name = lastStage(row)
  return name ? stages.find((s) => s.name === name) : undefined
}

/* The transport stream id of a mux, undefined none: none read yet, or one
 * the stage that makes its TS made up itself (`made_tsid`) - that tells
 * nothing of what is received. Of a DAB ensemble it is the ensemble id */
export function muxTsid(row: MuxRow, stage?: DecapStage): number | undefined {
  return stage?.made_tsid ? undefined : readId(row.tsid)
}

/* ... and its original network id */
export function muxOnid(row: MuxRow, stage?: DecapStage): number | undefined {
  return stage?.made_onid ? undefined : readId(row.onid)
}

/* how the tree writes a SID, TSID or ONID: in decimal, as tvheadend does
 * everywhere, or in hex ("0xA101": as DAB and RDS write theirs) */
export type IdFormat = 'dec' | 'hex'

export function idText(id: number | undefined, format: IdFormat): string {
  if (id === undefined) return ''
  return format === 'hex' ? hexId(id) : String(id)
}

/* what a stream carries for the most part, as the probe of its stage tells
 * it (`content` of a find, `sub_content` of a sub-mux), by its name */
const CONTENT_NAMES: Record<string, string> = {
  tellicast: 'TelliCast',
  'dvb-nip': 'DVB-NIP',
  rtp: 'RTP',
  'rtp-ts': 'TS in RTP',
  ts: 'TS',
  edi: 'DAB EDI',
  rtcp: 'RTCP',
}

export function contentName(content: string | undefined): string {
  return content ? (CONTENT_NAMES[content] ?? content) : ''
}

/* a type with what the stream carries behind it: "MPE · TelliCast" */
export function withContent(type: string, content: string | undefined): string {
  const c = contentName(content)
  if (!c) return type
  return type ? `${type} · ${c}` : c
}

/* the type of a mux as the tree shows it: a sub-mux by the stage that makes
 * it, a mux at the top by what it gives its stages */
export function muxTypeLabel(row: MuxRow): string {
  if (isSubMux(row)) {
    if (row.sub_type) return row.sub_type
    const stages = parseChain(row.chain)
    return stages.length ? stages[stages.length - 1].name : ''
  }
  if (row.stream_kind === 'IQ') return t('IQ')
  if (row.frames === true || row.stream_kind === 'GS') return t('BBFrames')
  return t('TS')
}

/* a string filter of the grids is a case-insensitive extended regular
 * expression on the server (`idnode_filter_add_str`): the one that finds
 * exactly this text */
export function exactMatch(text: string): string {
  return `^${containsMatch(text)}$`
}

/* ... and the one that finds the text anywhere */
export function containsMatch(text: string): string {
  return text.replace(/[.[\]()*+?{}|^$\\]/g, '\\$&')
}

/* mm_scan_state (MM_SCAN_STATE_* in src/input/mpegts.h): idle, queued
 * for a scan, in the idle scan queue of the network (the muxes rotate
 * there with "Idle scan muxes"), scanning */
const SCAN_STATE_IDLE = 0
export const SCAN_STATE_PEND = 1
export const SCAN_STATE_IPEND = 2
export const SCAN_STATE_ACTIVE = 3

/* a scan of the mux is queued or runs. Not so in the idle queue: a scan
 * asked for there queues the mux before the idle ones
 * (`mpegts_mux_class_scan_state_set`) */
export function scanQueued(row: MuxRow): boolean {
  const st = row.scan_state ?? SCAN_STATE_IDLE
  return st === SCAN_STATE_PEND || st === SCAN_STATE_ACTIVE
}

/* the server scans only an enabled mux (of an enabled network): a scan
 * of a disabled or ignored one is dropped without a word */
export function scanEnabled(row: MuxRow): boolean {
  return (row.enabled ?? 1) === 1
}

/* The muxes of a network that are enabled, with all they are in: a mux
 * that is not (disabled, or ignored) goes, and with it every mux unpacked
 * from it - whatever that one says of itself */
export function enabledMuxes(rows: MuxRow[]): MuxRow[] {
  return muxesWhere(rows, scanEnabled)
}

/* The muxes of a network that are not ignored (the twin of a transponder
 * of the satellite beside), with all they are in: an ignored one goes, and
 * every mux unpacked from it */
export function notIgnoredMuxes(rows: MuxRow[]): MuxRow[] {
  return muxesWhere(rows, (r) => (r.enabled ?? 1) !== -1)
}

/* the muxes that keep, and whose parents keep, up the chain */
function muxesWhere(rows: MuxRow[], keep: (r: MuxRow) => boolean): MuxRow[] {
  const byUuid = new Map(rows.map((r) => [r.uuid, r]))
  const known = new Map<string, boolean>()
  const on = (r: MuxRow, seen: Set<string>): boolean => {
    const was = known.get(r.uuid)
    if (was !== undefined) return was
    /* (a chain of parents that loops is no mux to show) */
    if (seen.has(r.uuid)) return false
    seen.add(r.uuid)
    const parent = r.parent ? byUuid.get(r.parent) : undefined
    const is = keep(r) && (!parent || on(parent, seen))
    known.set(r.uuid, is)
    return is
  }
  return rows.filter((r) => on(r, new Set()))
}

/* the muxes of the trees queued for a scan or being scanned (not the
 * ones in the idle queue) */
export function scanPending(nodes: MuxTreeNode[]): number {
  let n = 0
  for (const x of nodes) n += (!x.virtual && scanQueued(x.row) ? 1 : 0) + scanPending(x.children)
  return n
}

/* "PSK/8" → "8PSK", "QAM/256" → "256QAM", others as they are */
export function modulationName(m: string | undefined): string {
  if (!m || m === 'AUTO' || m === 'NONE') return ''
  const x = /^(PSK|QAM|APSK)\/(\d+)$/.exec(m)
  return x ? `${x[2]}${x[1]}` : m
}

/* rolloff "35" → "0.35", "5" → "0.05" */
function rolloffName(r: string | undefined): string {
  if (!r || r === 'NONE') return ''
  if (r === 'AUTO') return 'auto'
  const n = Number(r)
  return Number.isFinite(n) ? (n / 100).toFixed(2) : r
}

/* the tuning of a transponder in one line: delivery system, modulation
 * and FEC, symbol rate (kSym/s), PLS (when scrambled), rolloff, pilot -
 * the PLS before the two that are mostly auto: a cut line keeps it */
export function tuningLabel(row: MuxRow): string {
  const parts: string[] = []
  if (row.delsys) parts.push(row.delsys)
  const mod = modulationName(row.modulation ?? row.constellation)
  const fec = row.fec && row.fec !== 'AUTO' && row.fec !== 'NONE' ? row.fec : ''
  if (mod || fec) parts.push([mod, fec].filter(Boolean).join(' '))
  if (row.bandwidth && row.bandwidth !== 'AUTO') parts.push(row.bandwidth)
  if (row.symbolrate) parts.push(`SR ${Math.round(row.symbolrate / 1000)}`)
  const s2 = row.delsys === 'DVB-S2' || row.delsys === 'ISDB-S'
  /* Root 1 and Gold 0 are the same sequence: not scrambled */
  const mode = row.pls_mode
  const code = row.pls_code
  if (s2 && mode && code !== undefined && !(mode === 'ROOT' && code === 1) && !(mode === 'GOLD' && code === 0))
    parts.push(`PLS ${mode.charAt(0) + mode.slice(1).toLowerCase()} ${code}`)
  const ro = s2 ? rolloffName(row.rolloff) : ''
  if (ro) parts.push(`RO ${ro}`)
  if (s2 && row.pilot) parts.push(`Pilot ${row.pilot.toLowerCase()}`)
  return parts.join(' · ')
}

/* the fields of an `api/mpegts/service/grid` row the tree uses */
export interface ServiceRow {
  uuid: string
  /* the name of its network (`mn_display_name`) */
  network?: string
  svcname?: string
  sid?: number
  provider?: string
  dvb_servicetype?: number
  encrypted?: boolean
  caid?: string
  /* a constant key (BISS) is kept for it (`mpegts/service/biss`) */
  const_key?: boolean
  /* what its PMT lists, stream by stream ("MPEG2AUDIO fre", "private
   * (0x89)"): what it carries, whatever its service type says */
  streams?: string
  /* what the server takes it as: "TV" (television of no named size, its
   * picture never seen), "HDTV", "SDTV", "FHDTV", "UHDTV", "Radio",
   * or "Other" - also a service its SDT calls television or radio whose PMT
   * has no video or audio stream -, "HbbTV" for one with neither whose PMT
   * signals HbbTV applications, or "Unknown" while its streams were never
   * read */
  kind?: string
  /* what a service without sound and picture carries for receivers, as its
   * PMT tells: "Software update (Sagemcom Broadband SAS)" - or "(OUI
   * 00:60:4C)" -, "HbbTV application (M.E.N., https://...)" - the one it
   * starts by itself, where its AIT was read -, "Data carousel" - '' or
   * absent: nothing told */
  data?: string
  /* which tables of its own transponder listed it at the last scan that read
   * both whole: 0 no such scan yet, 1 neither, 2 the PAT only (no SDT entry),
   * 3 the SDT only (no PMT), 4 both */
  listed?: number
  channel?: string[]
  enabled?: boolean
  multiplex_uuid?: string
}

/* `listed` of a service */
export const LISTED_PAT_ONLY = 2
export const LISTED_SDT_ONLY = 3

/* the fields of the service grid the tree uses (`list`) */
export const SERVICE_FIELDS = [
  'svcname', 'sid', 'provider', 'dvb_servicetype', 'kind', 'data', 'listed', 'encrypted', 'caid', 'const_key', 'streams', 'channel',
  'enabled', 'multiplex_uuid', 'network',
].join(',')

/* service_type of the service descriptor (EN 300 468 table 87) */
const SERVICE_TYPES: Record<number, () => string> = {
  /* ("digital television service": it names no picture size) */
  0x01: () => t('TV'),
  0x02: () => t('Radio'),
  0x03: () => t('Teletext'),
  0x0a: () => t('Radio'),
  0x0c: () => t('Data'),
  0x10: () => t('MHP'),
  0x11: () => t('HD TV'),
  0x16: () => t('SD TV'),
  0x19: () => t('HD TV'),
  0x1c: () => t('3D TV'),
  /* (HEVC says the codec, not the picture: an HEVC service may be SD, HD or
   * UHD - only type 0x20 claims UHD) */
  0x1f: () => t('HEVC TV'),
  0x20: () => t('UHD TV'),
}

export function serviceTypeName(type: number | undefined): string {
  if (!type) return ''
  return SERVICE_TYPES[type]?.() ?? `0x${type.toString(16).padStart(2, '0')}`
}

/* the service types that say television or radio */
const AV_TYPES = new Set([0x01, 0x02, 0x0a, 0x11, 0x16, 0x19, 0x1c, 0x1f, 0x20])

/* what the server calls the kinds a service turns out as by its streams,
 * where no SDT told its type */
const KINDS: Record<string, () => string> = {
  /* (television of no named size, its picture never seen) */
  TV: () => t('TV'),
  SDTV: () => t('SD TV'),
  HDTV: () => t('HD TV'),
  FHDTV: () => t('Full HD TV'),
  UHDTV: () => t('UHD TV'),
  Radio: () => t('Radio'),
  Other: () => t('Other'),
  HbbTV: () => t('HbbTV'),
}

const TV_KINDS = new Set(['TV', 'SDTV', 'HDTV', 'FHDTV', 'UHDTV'])

/* The type column of a service. "Unknown" while its streams were never
 * read: a service that was not looked into may turn out as television of
 * any size, or as radio. One the SDT of its transponder lists and the PAT
 * does not has no PMT to read: "Missing in PAT" - looking into it again
 * tells no more. Else what its SDT calls it - but television only
 * with a video stream in its PMT, radio only with an audio stream (the
 * server tells: it takes such a service as "Other"); a service no SDT told
 * the type of: what its streams make it */
export function serviceKindName(s: ServiceRow): string {
  if (s.kind === 'Unknown') return s.listed === LISTED_SDT_ONLY ? t('Missing in PAT') : t('Unknown')
  /* no sound, no picture, an HbbTV application: that, whatever its SDT says
   * (19.2E 12633.9H SID 12606 calls itself television) */
  if (s.kind === 'HbbTV') return t('HbbTV')
  /* no television or radio, but DSM-CC: what its data is where the server
   * tells it (a carousel, a software update), else its PMT lists DSM-CC
   * alone - whatever its SDT says (9.5E 11785.1H SID 60000: the type 0x0b,
   * a mosaic, for a data carousel) */
  if (s.kind === 'Other' && s.data) return t('DSM-CC: {0}', serviceDataKind(s.data))
  if (s.kind === 'Other' && onlyDsmcc(s.streams)) return t('DSM-CC')
  if (s.kind === 'Other' && s.dvb_servicetype !== undefined && AV_TYPES.has(s.dvb_servicetype)) return t('Other')
  /* television of no named size: what the height of its picture made it,
   * once that was seen (the server tells "TV" until then) - or radio, when
   * its PMT holds sound and no picture (some stations tell radio so) */
  if (s.dvb_servicetype === 0x01 && s.kind && (TV_KINDS.has(s.kind) || s.kind === 'Radio')) return KINDS[s.kind]()
  /* a type of no television or radio (0x0c data broadcast: 9E 11220V SID
   * 8502, AAC radio) is no type for the server: what its streams make it */
  if (s.dvb_servicetype && !AV_TYPES.has(s.dvb_servicetype) && s.kind && (TV_KINDS.has(s.kind) || s.kind === 'Radio'))
    return KINDS[s.kind]()
  return serviceTypeName(s.dvb_servicetype) || (s.kind ? (KINDS[s.kind]?.() ?? '') : '')
}

/* the streams of a service as the server lists them: DSM-CC alone ("DSM-CC
 * (0x0D)"; one with a data broadcast id has what that says behind it, after
 * a colon and with commas: such a list is not taken here - the server tells
 * its data) */
function onlyDsmcc(streams: string | undefined): boolean {
  return !!streams && streams.split(', ').every((p) => /^DSM-CC \(0x0[A-D]\)$/.test(p))
}

/* What the server tells of the data of a service ("Software update (OUI
 * 00:02:78)", "Data carousel"): its kind, without the makers */
function serviceDataKind(data: string): string {
  if (data.startsWith('Software update')) return t('Software update')
  if (data === 'Data carousel') return t('Data carousel')
  if (data.startsWith('HbbTV application')) return t('HbbTV application')
  return data
}

/* What stands for the name of a service that has none: what its data is,
 * with the makers a software update is for - '' when nothing tells */
export function serviceDataName(s: ServiceRow): string {
  if (s.svcname || !s.data) return ''
  const at = s.data.indexOf(' (')
  return at < 0 ? serviceDataKind(s.data) : serviceDataKind(s.data) + s.data.slice(at)
}

/* what stands behind the type of a service: the type of its SDT and what
 * its PMT lists - or that it was never looked into */
export function serviceTypeTitle(s: ServiceRow): string | undefined {
  const parts: string[] = []
  const dvb = serviceTypeName(s.dvb_servicetype)
  if (s.kind === 'Unknown' && s.listed === LISTED_SDT_ONLY)
    parts.push(t('The SDT of its transponder lists it, the PAT does not: it has no PMT (a channel that is not on air)'))
  else if (s.kind === 'Unknown')
    parts.push(t('Its streams were never read: what it is shows when it is scanned or played'))
  if (dvb) parts.push(t('By its SDT: {0}', dvb))
  if (s.streams) parts.push(t('its PMT lists: {0}', s.streams))
  /* (the HbbTV application it starts by itself: name and address) */
  if (s.kind === 'HbbTV' && s.data?.includes(' ('))
    parts.push(t('its application: {0}', s.data.slice(s.data.indexOf(' (') + 2, -1)))
  /* (what it had the last time it was in the PAT) */
  if (s.kind !== 'Unknown' && s.listed === LISTED_SDT_ONLY) parts.push(t('not in the PAT at the last scan'))
  if (s.listed === LISTED_PAT_ONLY) parts.push(t('the SDT does not list it'))
  return parts.length ? parts.join(' — ') : undefined
}

/* "1883:003311,1863:003343" → "1883, 1863" (the CA systems, not the providers) */
export function caidList(caid: string | undefined): string {
  if (!caid) return ''
  const ids = caid
    .split(',')
    .map((c) => c.split(':')[0].trim())
    .filter(Boolean)
  return [...new Set(ids)].join(', ')
}

/* the services of a network by mux: the enabled ones by name, then the
 * disabled ones */
export function servicesByMux(rows: ServiceRow[]): Map<string, ServiceRow[]> {
  const map = new Map<string, ServiceRow[]>()
  for (const r of rows) {
    const key = r.multiplex_uuid ?? ''
    const l = map.get(key)
    if (l) l.push(r)
    else map.set(key, [r])
  }
  const off = (r: ServiceRow) => (r.enabled === false ? 1 : 0)
  for (const l of map.values())
    l.sort(
      (a, b) =>
        off(a) - off(b) || compareText(a.svcname ?? '', b.svcname ?? '') || (a.sid ?? 0) - (b.sid ?? 0),
    )
  return map
}

/* mm_scan_result (MM_SCAN_* in src/input/mpegts.h), named as in
 * scan_result_tab in src/input/mpegts/mpegts_mux.c */
const SCAN_RESULT_NONE = 0
const SCAN_RESULT_OK = 1
export const SCAN_RESULT_FAIL = 2
export const SCAN_RESULT_PARTIAL = 3
export const SCAN_RESULT_IGNORE = 4

const SCAN_RESULTS: Record<number, () => string> = {
  [SCAN_RESULT_NONE]: () => '',
  [SCAN_RESULT_OK]: () => t('OK'),
  [SCAN_RESULT_FAIL]: () => t('FAIL'),
  [SCAN_RESULT_PARTIAL]: () => t('OK (partial)'),
  [SCAN_RESULT_IGNORE]: () => t('IGNORE'),
}

export function scanResultName(result: number | undefined): string {
  return SCAN_RESULTS[result ?? SCAN_RESULT_NONE]?.() ?? String(result)
}

/* `scan_lock` of a mux (MM_SCAN_LOCK_* in src/input/mpegts.h) */
export const SCAN_LOCK_NO = 1
export const SCAN_LOCK_YES = 2

/* The scan result of a mux as it is shown: a failed scan of a mux its
 * receiver had a lock on is "LOCKED" - a carrier is there, what it carries
 * could not be read -, apart from "FAIL": nothing to lock on */
function scanResultWord(row: MuxRow): string {
  if (row.scan_result === SCAN_RESULT_FAIL && row.scan_lock === SCAN_LOCK_YES) return t('LOCKED')
  return scanResultName(row.scan_result)
}

/* The C/N measured through a way of the network of a satellite mux (its
 * satconf elements): the fixed dish or the rotor, at the last tune through
 * it - the FEC locked, it did not, no carrier at all, a carrier the
 * demodulator did not lock on (no C/N then), none measured */
export interface CnWay {
  way: 'fixed' | 'rotor'
  state: 'locked' | 'nofec' | 'nocarrier' | 'nolock' | 'none'
  /* dB; with locked and nofec */
  cn?: number
  /* the data through the way are bad: viewers take the other one */
  bad?: boolean
}

const CN_STATES: Record<string, CnWay['state']> = {
  l: 'locked',
  n: 'nofec',
  c: 'nocarrier',
  u: 'nolock',
  '-': 'none',
}

/* the ways of a mux by its `cn_scan` ("<way>:<state>[:<0.01 dB>][:b]" each,
 * way f or r, state l, n, c or -, b bad data - after an empty value field
 * where the way has no value); none for one no satconf receives */
export function cnWays(row: Pick<MuxRow, 'cn_scan'>): CnWay[] {
  const ways: CnWay[] = []
  for (const item of (row.cn_scan ?? '').split(' ')) {
    const [w, st, v, q] = item.split(':')
    const state = CN_STATES[st ?? '']
    if ((w !== 'f' && w !== 'r') || !state) continue
    const cn = v !== undefined && v !== '' ? Number(v) / 100 : undefined
    ways.push({
      way: w === 'f' ? 'fixed' : 'rotor',
      state,
      ...(cn !== undefined && !isNaN(cn) ? { cn } : {}),
      ...(q === 'b' ? { bad: true } : {}),
    })
  }
  return ways
}

/* the marks of the ways (the title of the cell names them) */
export const CN_WAY_MARK: Record<CnWay['way'], string> = { fixed: '▣', rotor: '↻' }
const CN_NOFEC = '✗'
const CN_NOCARRIER = '–'
const CN_BAD = '⚠'
/* between the ways: an em space (spaces of a cell run together) */
const CN_WAY_GAP = '\u2003'

function cnWayValue(w: CnWay, unit: boolean): string {
  const bad = w.bad ? ` ${CN_BAD}` : ''
  if (w.cn === undefined) return `${CN_NOCARRIER}${bad}`
  return `${w.cn.toFixed(1)}${unit ? ' dB' : ''}${w.state === 'nofec' ? ` ${CN_NOFEC}` : ''}${bad}`
}

/* The scan result of a mux as it is shown: a failed scan of a mux its
 * receiver had a lock on is "LOCKED" - a carrier is there, what it carries
 * could not be read -, apart from "FAIL": nothing to lock on.
 * A satellite mux with a C/N measured shows that in place of "OK": the
 * value alone where its network has one way ("12.9 dB", "FAIL 7.2 dB ✗"),
 * each way with its mark where it has two ("▣ 7.6 ✗ ↻ 12.9" - ✗ the FEC
 * did not lock, – no carrier; a way none was measured through is left out).
 * A result that is not OK is told with them in either case ("LOCKED ▣ 11.4
 * ↻ 12.1", "… (partial)"): a C/N does not say that the data was read.
 * No way with a C/N: the result as before ("FAIL") */
export function scanResultText(row: MuxRow): string {
  const word = scanResultWord(row)
  const ways = cnWays(row)
  const known = ways.filter((w) => w.state !== 'none')
  /* (no way gave a C/N - none measured, or no carrier through any: the
   * result of the scan as it is, "FAIL") */
  if (!known.some((w) => w.cn !== undefined) || row.scan_result === SCAN_RESULT_IGNORE) return word
  const values =
    ways.length > 1
      ? known.map((w) => `${CN_WAY_MARK[w.way]} ${cnWayValue(w, false)}`).join(CN_WAY_GAP)
      : cnWayValue(known[0]!, true)
  if (row.scan_result === SCAN_RESULT_OK || row.scan_result === SCAN_RESULT_NONE || row.scan_result === undefined)
    return values
  if (row.scan_result === SCAN_RESULT_PARTIAL) return `${values} (${t('partial')})`
  return `${word} ${values}`
}

/* the title of the scan result: the last scan, the marks and the C/N of
 * each way in words (when, the best of 30 days); '' nothing to add */
export function scanResultTitle(row: MuxRow): string {
  const ways = cnWays(row)
  if (!ways.some((w) => w.state !== 'none')) return ''
  const lines = [`${t('Last scan')}: ${scanResultWord(row) || '–'}`]
  if (ways.length > 1)
    lines.push(`${CN_WAY_MARK.fixed} ${t('fixed dish')}, ${CN_WAY_MARK.rotor} ${t('rotor')}`)
  lines.push(`${CN_NOFEC} ${t('FEC not locked')}, ${CN_NOCARRIER} ${t('no carrier, or no lock on it')}`)
  if (ways.some((w) => w.bad)) lines.push(`${CN_BAD} ${t('bad data: viewers take the other way')}`)
  if (row.cn_ways) lines.push(`C/N: ${row.cn_ways}`)
  if (row.q_ways) lines.push(`${t('Data')}: ${row.q_ways}`)
  return lines.join('\n')
}

/* the C/N a satellite mux needs, after its provider: "≥ 7.9 dB"; '' none
 * seen (no MODCOD yet) */
export function cnNeedText(row: Pick<MuxRow, 'cn_need'>): string {
  return typeof row.cn_need === 'number' && row.cn_need !== 0 ? `≥ ${row.cn_need.toFixed(1)} dB` : ''
}

/* (none seen - the mux never locked: the server takes the MODCOD of its
 * tuning) */
export function cnNeedTitle(row: Pick<MuxRow, 'cn_need' | 'modcod_worst' | 'modulation' | 'fec'>): string {
  if (row.modcod_worst)
    return t('C/N needed by {0}, the worst MODCOD of the last 30 days (ETSI, no margin)', row.modcod_worst)
  if (row.modulation && row.fec)
    return t('C/N needed by the tuning, {0} {1}: no MODCOD seen yet (ETSI, no margin)', row.modulation, row.fec)
  return t('C/N needed (ETSI, no margin)')
}

/* whether the receiver of a mux locked while its last scan ran; '' not told */
export function scanLockText(lock: number | undefined): string {
  return lock === SCAN_LOCK_YES ? t('Yes') : lock === SCAN_LOCK_NO ? t('No') : ''
}

/* a level a receiver told, by its scale: "-42.3 dBm" / "12.3 dB", or "67 %"
 * of a relative one; '' none */
export function levelText(value: number | undefined, scale: number | undefined, unit: 'dB' | 'dBm'): string {
  if (value === undefined) return ''
  if (scale === 2) return `${(value / 1000).toFixed(1)} ${unit}`
  if (scale === 1) return `${Math.round((value * 100) / 65535)} %`
  return ''
}

/* scanned with success: OK, or OK in part (MM_SCAN_CHECK_OK) */
export function scanOk(row: Pick<MuxRow, 'scan_result'>): boolean {
  return row.scan_result === SCAN_RESULT_OK || row.scan_result === SCAN_RESULT_PARTIAL
}

/* A node of the tree: a mux, or one with no mux behind it (`virtual`) - a
 * stream of a mux that gives no TS of its own and holds sub-muxes (an input
 * stream with GSE: a level), or what a scan found in a mux that makes no
 * sub-mux (a PID with IP that nothing here unpacks, an empty GSE stream).
 * Below a mux its sub-muxes stand on one level with its services; a PID
 * with one stream in it, a PID that gives no IP (T2-MI) or a multicast
 * group on the way to a sub-mux is no level - it is where the sub-mux is,
 * its address. */
export interface MuxTreeNode {
  key: string
  /* a virtual node: a stand-in with its key as the uuid, no mux fields */
  row: MuxRow
  /* what it is called below the node it hangs in: a sub-mux as the server
   * calls it (`sub_name`: the service it is carried in, its own name) */
  label: string
  /* has a parent that is not among the rows */
  orphan: boolean
  /* an input stream ("bbf-ts stream=N", "gse stream=N", below its mux): N,
   * for the order */
  stream: number | null
  /* the stages of its chain below the node it hangs in: where it is */
  path: ChainStage[]
  /* what these stages are, one after the other ("MPE · DAB (EDI)"); '' a
   * mux at the top */
  type: string
  /* a sub-mux: what the last scan found in the nearest stage on its way
   * that told something ("1 PLP" of the T2-MI PID it is in), "" nothing */
  wayInfo?: string
  /* a mux whose sub-muxes come out of a stream that is the whole of what
   * it gives, no level - the GSE of a transponder with one input stream: the
   * title of that stage (after its type) and what the last scan found in
   * the stream ("" nothing) */
  ownTitle?: string
  ownInfo?: string
  /* a virtual node: its last stage, the title of that stage (its type) and
   * what the last scan found in it ("" none) */
  virtual?: ChainStage & { title: string; info: string }
  /* a mux: the SIDs of its services that carry sub-muxes or finds of it
   * (their `parent_service`, the service of a find) - those stand in their
   * place, the services are not listed again */
  carriers?: number[]
  /* a sub-mux or a find carried in a service: that service, by the mux
   * it is a service of and its SID */
  carrier?: { mux: string; sid: number }
  /* a carrier of a radio - a station, a DAB block: at the top, labelled by
   * its frequency, as a transponder is - the place in the band comes first
   * everywhere */
  radio?: boolean
  /* ... and what it is called itself, where that is something else: the
   * name of an ensemble ("DAB+ Austria"). It follows the frequency in the
   * row, as the provider network follows a transponder */
  called?: string
  children: MuxTreeNode[]
}

/* a sub-mux is named by what carries it, then its own part: the label is
 * that part, "12226V ISI 14" below "12226V" → "ISI 14" (servers without
 * `sub_name`) */
export function shortName(name: string, parentName: string | undefined): string {
  if (parentName && name.startsWith(parentName + ' ') && name.length > parentName.length + 1)
    return name.slice(parentName.length + 1)
  return name
}

/* the type column of a node: the stages that lead to it from the node it
 * hangs in; of a mux at the top what it gives */
export function nodeType(node: MuxTreeNode): string {
  const own = node.ownTitle ? ` · ${node.ownTitle}` : ''
  if (node.type) return node.type + own
  if (node.virtual) return node.virtual.title
  /* a transponder with input streams: that it has several tells it apart -
   * BBFrames every DVB-S2 signal has */
  if (!isSubMux(node.row) && node.children.some((c) => c.stream !== null)) return t('Multistream')
  return muxTypeLabel(node.row) + own
}

/* the address of a stage as the tree shows it: "PID 301" for "pid=301",
 * a multicast group without what follows it ("…;cmd=name"). A stream
 * ("stream=5"): nothing for an input stream of a transponder - its number
 * is in its name, "ISI 5" - but "PLP 5" for one of the T2 signal the stage
 * `before` unpacks from a PID. A PID in decimal or in hex ("PID 0x012D"),
 * as chosen */
export function addressText(s: ChainStage, before?: ChainStage, pids: IdFormat = 'dec'): string {
  const address = s.address.replace(/;.*$/, '')
  const stream = /^stream=(\d+)$/.exec(address)
  if (stream) return before?.name === 't2mi' ? t('PLP {0}', stream[1]) : ''
  const pid = /^pid=(\d+)$/.exec(address)
  return pid ? `PID ${idText(Number(pid[1]), pids)}` : address
}

/* the DAB blocks of band III by their centre frequency in kHz */
const DAB_BLOCKS: Record<number, string> = {
  174928: '5A', 176640: '5B', 178352: '5C', 180064: '5D', 181936: '6A', 183648: '6B', 185360: '6C', 187072: '6D',
  188928: '7A', 190640: '7B', 192352: '7C', 194064: '7D', 195936: '8A', 197648: '8B', 199360: '8C', 201072: '8D',
  202928: '9A', 204640: '9B', 206352: '9C', 208064: '9D', 209936: '10A', 211648: '10B', 213360: '10C', 215072: '10D',
  216928: '11A', 218640: '11B', 220352: '11C', 222064: '11D', 223936: '12A', 225648: '12B', 227360: '12C',
  229072: '12D', 230784: '13A', 232496: '13B', 234208: '13C', 235776: '13D', 237488: '13E', 239200: '13F',
}

/* a frequency of a radio in Hz: "187.072 MHz (6D)" - with the DAB block it
 * is the middle of -, "104.0 MHz", "9730 kHz" below 30 MHz */
export function radioFrequency(hz: number | undefined): string {
  if (!hz) return ''
  if (hz < 30_000_000) return `${Math.round(hz / 1000)} kHz`
  const block = DAB_BLOCKS[Math.round(hz / 1000)]
  /* (to the kHz, without the zeros at the end but one place at least:
   * "104.0", "90.75", "187.072") */
  const mhz = (hz / 1e6).toFixed(3).replace(/0+$/, '').replace(/\.$/, '.0')
  return block ? `${mhz} MHz (${block})` : `${mhz} MHz`
}

/* the address column of a node: where it is below the node it hangs in -
 * the addresses of the stages that lead to it, "PID 301 · 239.0.1.11:5001",
 * "PID 4096 · PLP 1". A carrier of a radio has none: it is at a frequency,
 * and that is what it is labelled by (what else its chain has - the PID a
 * stage of ours puts an ensemble on - is not of the signal) */
export function nodeAddress(node: MuxTreeNode, pids: IdFormat = 'dec'): string {
  if (node.radio) return ''
  return node.path
    .map((s, i) => addressText(s, node.path[i - 1], pids))
    .filter(Boolean)
    .join(' · ')
}

/* what a node carries, in one line: a sub-mux by the last scan of its
 * parent (else what that found in a stage on its way), a virtual node by
 * what the scan found in it, a mux whose sub-muxes are in one stream by
 * what the scan found in that */
export function nodeInfo(node: MuxTreeNode): string {
  if (node.virtual) return node.virtual.info
  return node.row.sub_info || node.ownInfo || node.wayInfo || ''
}

/* a service of a mux that carries one of its sub-muxes or finds */
export function isCarrier(node: MuxTreeNode, sid: number | undefined): boolean {
  return sid !== undefined && !!node.carriers?.includes(sid)
}

/* the services of a mux, undefined while they are not known */
export type LoadedServices = (node: MuxTreeNode) => readonly ServiceRow[] | undefined

/* The services of a mux that are its own: not those that carry its
 * sub-muxes or finds. A sub-mux can still name a service that has been
 * deleted, so the carriers are looked up among the services of the mux
 * once these are loaded. */
export function ownServiceCount(node: MuxTreeNode, loaded?: LoadedServices): number {
  const all = node.row.num_svc ?? 0
  if (!node.carriers?.length) return all
  const known = loaded?.(node)
  const carriers = known ? known.filter((s) => isCarrier(node, s.sid)).length : node.carriers.length
  return Math.max(0, all - carriers)
}

/* input streams by number, then the others by label, those of one label by
 * where they are; the carriers of a radio by their frequency ("91.55 MHz"
 * before "91.8 MHz", which the labels do not say) */
function compareNodes(a: MuxTreeNode, b: MuxTreeNode): number {
  const ai = a.stream !== null
  const bi = b.stream !== null
  if (ai !== bi) return ai ? -1 : 1
  if (ai && bi && a.stream !== b.stream) return (a.stream ?? 0) - (b.stream ?? 0)
  if (a.radio && b.radio && a.row.frequency !== b.row.frequency)
    return (a.row.frequency ?? 0) - (b.row.frequency ?? 0)
  return (
    compareText(a.label, b.label) ||
    compareText(nodeAddress(a), nodeAddress(b)) ||
    compareText(nodeType(a), nodeType(b))
  )
}

function sortTree(nodes: MuxTreeNode[]): void {
  nodes.sort(compareNodes)
  for (const n of nodes) sortTree(n.children)
}

/* the title of a stage by its name, undefined when it is not known */
export type StageTitle = (name: string) => string | undefined

/* what a stage gives ('TS', 'GS', 'IP', 'IQ'), by its name: from
 * `decap/stage/list` too */
export type StageOut = (name: string) => string | undefined

/* a find of `found_streams`: its chain from the mux it was found in, what
 * the probe calls it and what it found in it */
export interface FoundStream {
  stages: ChainStage[]
  label: string
  info: string
  /* the service of the mux the stream is in (its SID), none: undefined */
  service?: number
  /* what it carries for the most part ("tellicast"), not known: undefined */
  content?: string
}

/* `found_streams`: a line "chain\tlabel\tinfo\tsid\tcontent" each (label,
 * info, the SID of the service it is in and the content may be empty, the
 * last two missing) */
export function parseFoundStreams(text: string | undefined): FoundStream[] {
  if (!text) return []
  const out: FoundStream[] = []
  for (const line of text.split('\n')) {
    const [chain = '', label = '', info = '', sid = '', content = ''] = line.split('\t')
    const stages = parseChain(chain)
    if (!stages.length) continue
    const find: FoundStream = { stages, label: label.trim(), info: info.trim() }
    const service = /^\d+$/.test(sid.trim()) ? Number(sid) : 0
    if (service > 0) find.service = service
    if (content.trim()) find.content = content.trim()
    out.push(find)
  }
  return out
}

/* the label of a virtual node: "ISI 171" for an input stream of a
 * transponder, "PLP 1" for one of the T2 signal the stage before unpacks
 * from a PID (as addressText has it), else the title of its stage and the
 * address */
function virtualLabel(s: ChainStage, before: ChainStage | undefined, title: string, pids: IdFormat): string {
  const isi = inputStreamOf(s)
  if (isi !== null) return before?.name === 't2mi' ? t('PLP {0}', isi) : t('ISI {0}', isi)
  return s.address ? `${title} ${addressText(s, undefined, pids)}` : title
}

/* a chain as text: "gse stream=171 / dab-edi 239.199.2.1:1234" */
export const chainText = (stages: ChainStage[]) => stages.map(stageText).join(' / ')

/* what the stages of a path are, one after the other: their titles (of the
 * last one what the server calls it, where the title is not known). Not
 * the stages that only carry IP to the next one - MPE in a TS, GSE in
 * BBFrames: what is unpacked from IP (a DAB ensemble as EDI, a TS in UDP)
 * is called the same however the IP came; a row that is such a stage
 * itself keeps its title */
function pathType(path: ChainStage[], stageTitle: StageTitle, stageOut: StageOut, last?: string): string {
  const end = path.length - 1
  return path
    .map((s, i) => (i < end && stageOut(s.name) === 'IP' ? '' : stageTitle(s.name) || (i === end && last) || s.name))
    .filter((title) => title !== '')
    .join(' · ')
}

/* a virtual node of the mux `owner` for the chain `stages` from it, of
 * which `path` lies below the node it hangs in */
function virtualNode(
  owner: string,
  stages: ChainStage[],
  path: ChainStage[],
  stageTitle: StageTitle,
  stageOut: StageOut,
  pids: IdFormat,
): MuxTreeNode {
  const s = stages[stages.length - 1]
  const key = `${owner}/${chainText(stages)}`
  const title = stageTitle(s.name) || s.name
  return {
    key,
    row: { uuid: key },
    label: virtualLabel(s, stages[stages.length - 2], title, pids),
    orphan: false,
    stream: path.length === 1 ? inputStreamOf(s) : null,
    path,
    type: pathType(path, stageTitle, stageOut),
    virtual: { ...s, title, info: '' },
    children: [],
  }
}

/* a sub-mux (`node`) or a find (`find`) of a mux, with its chain from it */
interface TreeItem {
  node?: MuxTreeNode
  find?: FoundStream
  stages: ChainStage[]
}

/* The nodes below a mux: its sub-muxes, and what its last scan found in it
 * that is none. A node hangs below the sub-mux its chain starts with the
 * chain of; else below a stream its chain goes through that gives no TS of
 * its own - an input stream with GSE, or a PID with IP in it that more
 * nodes than one are in (a level, made for what is in it); else in the
 * mux. Nothing else on the way is a level.
 *
 * A node below a level that is called "<the level> · <its own>" (the
 * server names a sub-mux by the service it is carried in, then its own
 * name) is called by its own part there: the level says the rest.
 *
 * A find a sub-mux was made of is that sub-mux. A find other chains go
 * through tells what a level carries, or (a PID with a sub-mux in it) is
 * no node. Any other find is a node of its own, without a mux.
 *
 * A stream without an address the chains start with that gives IP - the
 * GSE of a transponder with one input stream - is all the mux gives: what
 * it is and what was found in it are of the mux (`own`), not of each
 * sub-mux in it. */
function childrenOf(
  owner: string,
  items: TreeItem[],
  stageTitle: StageTitle,
  stageOut: StageOut,
  pids: IdFormat,
): { nodes: MuxTreeNode[]; own?: { title: string; info: string } } {
  const top: MuxTreeNode[] = []
  const subs = new Map<string, MuxTreeNode>()
  const levels = new Map<string, MuxTreeNode>()
  const through = new Set<string>()
  const told = new Map<string, string>()
  for (const it of items) {
    if (it.node) subs.set(chainText(it.stages), it.node)
    if (it.find?.info) told.set(chainText(it.stages), it.find.info)
    for (let n = 1; n < it.stages.length; n++) through.add(chainText(it.stages.slice(0, n)))
  }
  /* how many nodes are in each stream on the way: the sub-muxes, and the
   * finds that are nodes (a chain once) */
  const inside = new Map<string, number>()
  const counted = new Set<string>()
  for (const it of items) {
    const key = chainText(it.stages)
    if (counted.has(key) || (!it.node && (subs.has(key) || through.has(key)))) continue
    counted.add(key)
    for (let n = 1; n < it.stages.length; n++) {
      const head = chainText(it.stages.slice(0, n))
      inside.set(head, (inside.get(head) ?? 0) + 1)
    }
  }
  /* a stream on the way that is a level: an input stream (with GSE), and a
   * PID that gives IP with more than one node in it */
  const isLevel = (s: ChainStage, key: string): boolean =>
    inputStreamOf(s) !== null || (stageOut(s.name) === 'IP' && s.address !== '' && (inside.get(key) ?? 0) > 1)
  /* the stream that is all the mux gives, as the first stage of a chain
   * that goes on */
  const isOwn = (stages: ChainStage[], n: number): boolean =>
    n === 1 && stages[0].address === '' && stageOut(stages[0].name) === 'IP'
  let own: { title: string; info: string } | undefined
  for (const it of items)
    if (it.stages.length > 1 && isOwn(it.stages, 1)) {
      const s = it.stages[0]
      own = { title: stageTitle(s.name) || s.name, info: told.get(chainText([s])) ?? '' }
      break
    }
  /* where a chain hangs: the list it goes into, and how many of its stages
   * lead there */
  const place = (stages: ChainStage[]): { into: MuxTreeNode[]; below: number } => {
    for (let n = stages.length - 1; n > 0; n--) {
      const head = stages.slice(0, n)
      const key = chainText(head)
      const sub = subs.get(key)
      if (sub) return { into: sub.children, below: n }
      if (!isLevel(head[n - 1], key)) continue
      let level = levels.get(key)
      if (!level) {
        const up = place(head)
        level = virtualNode(owner, head, head.slice(up.below), stageTitle, stageOut, pids)
        levels.set(key, level)
        up.into.push(level)
      }
      return { into: level.children, below: n }
    }
    return { into: top, below: 0 }
  }
  for (const it of items) {
    if (!it.node) continue
    const p = place(it.stages)
    it.node.path = it.stages.slice(p.below)
    it.node.type = withContent(pathType(it.node.path, stageTitle, stageOut, it.node.row.sub_type), it.node.row.sub_content)
    it.node.stream = it.node.path.length === 1 ? inputStreamOf(it.node.path[0]) : null
    for (let n = it.stages.length - 1; n > p.below && !it.node.wayInfo; n--)
      if (!isOwn(it.stages, n)) it.node.wayInfo = told.get(chainText(it.stages.slice(0, n)))
    p.into.push(it.node)
  }
  /* the finds that are nodes first: they make the levels they hang below
   * (a chain found twice is one node: its key is the chain) */
  const placed = new Set<string>()
  for (const it of items) {
    const key = chainText(it.stages)
    if (!it.find || subs.has(key) || through.has(key) || placed.has(key)) continue
    placed.add(key)
    const p = place(it.stages)
    const node = virtualNode(owner, it.stages, it.stages.slice(p.below), stageTitle, stageOut, pids)
    if (it.find.label) node.label = it.find.label
    if (node.virtual) node.virtual.info = it.find.info
    if (it.find.service) node.carrier = { mux: owner, sid: it.find.service }
    node.type = withContent(node.type, it.find.content)
    p.into.push(node)
  }
  for (const it of items) {
    const level = it.find ? levels.get(chainText(it.stages)) : undefined
    if (!it.find || !level?.virtual) continue
    if (it.find.label) level.label = it.find.label
    if (it.find.info) level.virtual.info = it.find.info
    if (it.find.service) level.carrier = { mux: owner, sid: it.find.service }
    /* (from its stages again: a chain found twice is told twice) */
    level.type = withContent(pathType(level.path, stageTitle, stageOut), it.find.content)
  }
  for (const level of levels.values()) {
    const prefix = `${level.label} · `
    for (const n of level.children)
      if (n.label.startsWith(prefix) && n.label.length > prefix.length) n.label = n.label.slice(prefix.length)
    /* (no find told the service the level is carried in: its nodes do) */
    const sids = new Set(level.children.map((n) => n.carrier?.sid ?? 0))
    if (!level.carrier && sids.size === 1 && !sids.has(0)) level.carrier = level.children[0].carrier
  }
  return { nodes: top, own }
}

/* (`pids`: how a PID is written in the label of a row made here; `stageOut`:
 * what the stages give, for the Type of a row - pathType) */
export function buildMuxTree(
  rows: MuxRow[],
  stageTitle: StageTitle = () => undefined,
  pids: IdFormat = 'dec',
  stageOut: StageOut = () => undefined,
): MuxTreeNode[] {
  const byUuid = new Map(rows.map((r) => [r.uuid, r]))

  /* the parent a row hangs below, null at the top (no parent, the
   * parent is not among the rows, or the chain loops) */
  function parentOf(row: MuxRow): MuxRow | null {
    const p = row.parent ? byUuid.get(row.parent) : undefined
    if (!p) return null
    const seen = new Set([row.uuid])
    for (let q: MuxRow | undefined = p; q; q = q.parent ? byUuid.get(q.parent) : undefined) {
      if (seen.has(q.uuid)) return null
      seen.add(q.uuid)
    }
    return p
  }

  const children = new Map<string, MuxRow[]>()
  const top: MuxRow[] = []
  for (const r of rows) {
    const p = parentOf(r)
    if (!p) {
      top.push(r)
      continue
    }
    const l = children.get(p.uuid)
    if (l) l.push(r)
    else children.set(p.uuid, [r])
  }

  function build(row: MuxRow, parentName: string | undefined): MuxTreeNode {
    const name = row.name ?? row.uuid
    const node: MuxTreeNode = {
      key: row.uuid,
      row,
      label: (parentName !== undefined && row.sub_name) || shortName(name, parentName),
      /* (the parent of a carrier of a radio is its window, which is no row) */
      orphan: !!row.parent && !byUuid.has(row.parent) && !isRadioCarrier(row),
      stream: null,
      path: parseChain(row.chain),
      type: '',
      children: [],
    }
    /* (one whose parent is missing stays at the top, with all of its chain) */
    node.type = withContent(pathType(node.path, stageTitle, stageOut, row.sub_type), row.sub_content)
    if (row.parent && row.parent_service) node.carrier = { mux: row.parent, sid: row.parent_service }
    const items: TreeItem[] = (children.get(row.uuid) ?? []).map((c) => ({
      node: build(c, name),
      stages: parseChain(c.chain),
    }))
    const finds = parseFoundStreams(row.found_streams)
    for (const f of finds) items.push({ find: f, stages: f.stages })
    /* (into the list it has: a sub-mux its parent hangs below it comes later) */
    const kids = childrenOf(row.uuid, items, stageTitle, stageOut, pids)
    node.children.push(...kids.nodes)
    if (kids.own) {
      node.ownTitle = kids.own.title
      node.ownInfo = kids.own.info
    }
    const carriers = [
      ...(children.get(row.uuid) ?? []).map((c) => c.parent_service ?? 0),
      ...finds.map((f) => f.service ?? 0),
    ].filter((sid) => sid > 0)
    if (carriers.length) node.carriers = [...new Set(carriers)]
    return node
  }

  /* A mux of a radio is a carrier at its frequency: it stands at the top,
   * by what receives it (the first stage of its chain) - one made by hand
   * and not found yet has no chain, and no type. By its frequency, as a
   * transponder is; what it is called (an ensemble) behind it */
  const tree: MuxTreeNode[] = []
  for (const n of top.map((r) => build(r, undefined))) {
    if (isRadioCarrier(n.row)) {
      n.radio = true
      n.type = pathType(n.path.slice(0, 1), stageTitle, stageOut, n.path.length === 1 ? n.row.sub_type : undefined)
      const frequency = radioFrequency(n.row.frequency)
      if (frequency) {
        if (n.row.sub_name && n.row.sub_name !== frequency) n.called = n.row.sub_name
        n.label = frequency
      }
    }
    tree.push(n)
  }
  sortTree(tree)
  return tree
}

/* the services and channels of a node and of all sub-muxes below it (the
 * services that carry sub-muxes not with their parent) */
export function subtreeCounts(
  node: MuxTreeNode,
  loaded?: LoadedServices,
): { svc: number; chn: number } {
  let svc = ownServiceCount(node, loaded)
  let chn = node.row.num_chn ?? 0
  for (const c of node.children) {
    const sub = subtreeCounts(c, loaded)
    svc += sub.svc
    chn += sub.chn
  }
  return { svc, chn }
}

/* every node key with children: for "expand all" */
export function expandableKeys(nodes: MuxTreeNode[], out: string[] = []): string[] {
  for (const n of nodes) {
    if (n.children.length) {
      out.push(n.key)
      expandableKeys(n.children, out)
    }
  }
  return out
}

/* the keys of the nodes above the mux of this uuid, top first; null when
 * it is not in the trees */
export function pathTo(nodes: MuxTreeNode[], uuid: string): string[] | null {
  for (const n of nodes) {
    if (!n.virtual && n.row.uuid === uuid) return []
    const below = pathTo(n.children, uuid)
    if (below) return [n.key, ...below]
  }
  return null
}

/* the nodes from the top of a tree down to the mux uuid, that one last -
 * the levels without a mux on the way among them; null: not in the tree */
export function nodesTo(nodes: MuxTreeNode[], uuid: string): MuxTreeNode[] | null {
  for (const n of nodes) {
    if (!n.virtual && n.row.uuid === uuid) return [n]
    const below = nodesTo(n.children, uuid)
    if (below) return [n, ...below]
  }
  return null
}

/* an orbital position in degrees, east positive, as the NIT view writes
 * one: "19.2°E", "30°W"; '' none */
export function orbitalText(deg: number | undefined): string {
  if (deg === undefined || !Number.isFinite(deg)) return ''
  return `${Number(Math.abs(deg).toFixed(1))}°${deg < 0 ? 'W' : 'E'}`
}

/* What a view of a mux is headed by. The carrier at the top of its tree:
 * where that is (the orbital position of its network; a network without
 * one by its name), its place in the band as the tree labels it
 * ("12583.14V"; a carrier of a radio with what it is called), its symbol
 * rate (kSym/s) - and, apart, the network its NIT named. For a sub-mux the
 * way from the carrier down to it: each level as the tree calls it, with
 * its type and - where the label does not say it - its address, and the
 * network the NIT of that level named. The carrier and each level with
 * the ids of its transport stream. */
export interface MuxHead {
  carrier: string[]
  network: string
  ids: HeadIds
  way: { text: string; network: string; ids: HeadIds }[]
}

/* The ids of the transport stream of a mux, as its last scan read them:
 * its original network and its transport stream (undefined: none read) -
 * a DAB ensemble has its ensemble id for them. `made`: the stage that
 * makes the stream made that id up itself, the stream tells nothing by it. */
export interface HeadIds {
  onid?: number
  tsid?: number
  eid?: string
  made_onid?: boolean
  made_tsid?: boolean
}

export function headIds(row: MuxRow, stages: DecapStage[] = []): HeadIds {
  if (isEnsemble(row)) {
    const eid = ensembleId(row)
    return eid ? { eid } : {}
  }
  const stage = stageOf(row, stages)
  const ids: HeadIds = {}
  const onid = muxOnid(row, stage)
  const tsid = muxTsid(row, stage)
  if (onid !== undefined) ids.onid = onid
  if (tsid !== undefined) ids.tsid = tsid
  if (stage?.made_onid) ids.made_onid = true
  if (stage?.made_tsid) ids.made_tsid = true
  return ids
}

export function muxHead(
  nodes: MuxTreeNode[],
  uuid: string,
  net: { name: string; orbital?: number },
  pids: IdFormat = 'dec',
  stages: DecapStage[] = [],
): MuxHead | null {
  const line = nodesTo(nodes, uuid)
  if (!line) return null
  const top = line[0]
  const sr = top.row.symbolrate ? `SR ${Math.round(top.row.symbolrate / 1000)}` : ''
  const carrier = [orbitalText(net.orbital) || net.name, top.label, top.called ?? '', sr].filter(Boolean)
  const way = line.slice(1).map((n) => {
    const address = nodeAddress(n, pids)
    const more = [nodeType(n), address && !n.label.includes(address) ? address : ''].filter(Boolean).join(', ')
    return {
      text: more ? `${n.label} (${more})` : n.label,
      network: n.row.pnetwork_name || '',
      ids: headIds(n.row, stages),
    }
  })
  return { carrier, network: top.row.pnetwork_name || '', ids: headIds(top.row, stages), way }
}

/* the number of muxes in the tree (not the virtual nodes) */
export function countMuxes(nodes: MuxTreeNode[]): number {
  let n = 0
  for (const x of nodes) n += (x.virtual ? 0 : 1) + countMuxes(x.children)
  return n
}

/* the text a node is found by (lower case): a mux by its name and label,
 * type, chain, what it carries, provider network and tuning; a virtual
 * node by its label, type, stage and what was found in it */
export function muxSearchText(node: MuxTreeNode): string {
  const r = node.row
  const parts = node.virtual
    ? [node.label, node.virtual.title, stageText(node.virtual), node.virtual.info]
    : [r.name, node.label, node.called, r.label, r.sub_name, nodeType(node), r.chain, nodeInfo(node), r.pnetwork_name, tuningLabel(r)]
  return parts.filter(Boolean).join(' ').toLowerCase()
}

export interface TreeFilterResult {
  /* the nodes shown: a match, or a match below them */
  show: Set<string>
  /* the nodes opened for a match below them (sub-muxes or services) */
  open: Set<string>
  /* the nodes that match themselves: all below them stays browsable */
  self: Set<string>
}

/* which nodes a filter shows: `match` for the node itself, `servicesMatch`
 * for a match among the services of its mux */
export function filterTree(
  nodes: MuxTreeNode[],
  match: (n: MuxTreeNode) => boolean,
  servicesMatch: (n: MuxTreeNode) => boolean = () => false,
): TreeFilterResult {
  const res: TreeFilterResult = { show: new Set(), open: new Set(), self: new Set() }
  const walk = (n: MuxTreeNode): boolean => {
    let below = false
    for (const c of n.children) if (walk(c)) below = true
    const svc = servicesMatch(n)
    const self = match(n)
    if (self) res.self.add(n.key)
    if (below || svc) res.open.add(n.key)
    if (self || below || svc) {
      res.show.add(n.key)
      return true
    }
    return false
  }
  for (const n of nodes) walk(n)
  return res
}

/* the kinds of stream a chain of stages turns into a TS (TS itself: with
 * no stage, or by stages that keep it one) */
function kindsToTs(stages: DecapStage[]): Set<string> {
  const kinds = new Set(['TS'])
  let grew = true
  while (grew) {
    grew = false
    for (const s of stages)
      if (kinds.has(s.out) && !kinds.has(s.in)) {
        kinds.add(s.in)
        grew = true
      }
  }
  return kinds
}

/* the stages a chain can go on with from a stream of this kind: they take
 * it, and what they give ends in a TS (a sub-mux is a TS) */
export function stagesFrom(stages: DecapStage[], kind: string | undefined): DecapStage[] {
  if (!kind) return []
  const unpack = stages.filter((s) => !s.names_only)
  const toTs = kindsToTs(unpack)
  return unpack.filter((s) => s.in === kind && toTs.has(s.out))
}
