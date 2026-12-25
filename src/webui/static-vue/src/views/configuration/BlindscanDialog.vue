<!--
  SPDX-License-Identifier: GPL-3.0-or-later
  Copyright (C) 2026 Tvheadend contributors
-->
<script setup lang="ts">
/*
 * BlindscanDialog — the blindscan of a DVB-S network (Neumo driver).
 *
 * Starts one (polarisations, range) and follows it; shows the spectrum of
 * each polarisation above its noise floor, and below it in lanes the
 * transponders of the network and the carriers found. A click picks a
 * frequency (a carrier, a transponder, or a point of a curve) and tunes
 * there blind, with the symbol rate of the carrier or one given: the mux
 * there, or a new one that is kept only when it locks
 * (`mpegts/network/blindscan_tune`). Drag to zoom, double click for all. A
 * click on a tune that locked, or on the services of a mux picked, shows
 * what the mux carries: its tuning, sub-muxes and services. A mux picked
 * that the spectrum shows no carrier for can go: deleted, or ignored (it
 * stays known, and no scan makes it again).
 */

import { computed, nextTick, onBeforeUnmount, ref, shallowRef, watch } from 'vue'
import Dialog from 'primevue/dialog'
import Button from 'primevue/button'
import { Loader2, Lock } from 'lucide-vue-next'
import BlindscanPointer from './BlindscanPointer.vue'
import BlindscanLive from './BlindscanLive.vue'
import { apiCall } from '@/api/client'
import { cometClient } from '@/api/comet'
import type { IdnodeNotification } from '@/types/comet'
import { useI18n } from '@/composables/useI18n'
import { useStaleDataRecovery } from '@/composables/useStaleDataRecovery'
import { useConfirmDialog } from '@/composables/useConfirmDialog'
import { useToastNotify } from '@/composables/useToastNotify'
import { apiErrorMessage } from '@/utils/apiErrorMessage'
import { serialized } from '@/utils/serialized'
import {
  caidList,
  containsMatch,
  exactMatch,
  MUX_FIELDS,
  SCAN_RESULT_PARTIAL,
  scanResultText,
  SERVICE_FIELDS,
  servicesByMux,
  serviceKindName,
  serviceTypeTitle,
  tuningLabel,
  type MuxRow,
  type ServiceRow,
} from './muxTree'
import {
  aboveFloor,
  decimate,
  graphMuxes,
  levelAt,
  levelRange,
  hitLane,
  muxesOfCarrier,
  muxOfCarrier,
  muxScan,
  contentLines,
  matypeField,
  polSelOf,
  setTune,
  settleTunes,
  stageFinds,
  subMuxesOf,
  ticks,
  trackTunes,
  triedAt,
  tunesByNetwork,
  type BlindscanCarrier,
  type BlindscanPol,
  type BlindscanResult,
  type GraphMux,
  type MuxScan,
  type Pol,
  type PolSel,
  type TsContent,
  type TuneState,
} from './blindscan'

const { t, tn } = useI18n()
const toast = useToastNotify()

interface Props {
  visible: boolean
  networkUuid: string | null
  /* a fixed dish and the rotor both reach its position (scanWays.ts) */
  bothWays?: boolean
  networkName: string
}

const props = defineProps<Props>()
const emit = defineEmits<{
  'update:visible': [value: boolean]
}>()

const visibleProxy = computed({
  get: () => props.visible,
  set: (v) => emit('update:visible', v),
})

const POLS: Pol[] = ['H', 'V']
const POINTS = 20000

/* (shallow: a result is replaced as a whole, and its curves of 20000 points
 * each are read as they are - a deep ref tracked every point read) */
const result = shallowRef<BlindscanResult | null>(null)
const progress = shallowRef<BlindscanResult | null>(null)
/* the polarisations to take and to show: those of a running blindscan */
const polSel = ref<PolSel>('HV')
/* the way to the position (a network a fixed dish and the rotor both
 * reach): '' any, the fixed dish, the rotor - the tunes of carriers too */
const pathSel = ref<'' | 'fixed' | 'rotor'>('')
/* after the spectrum: a tune at each new carrier this far above the noise */
const lockNew = ref(false)
const lockSnrDb = ref(3)
const startMhz = ref(10700)
const endMhz = ref(12750)

/* What the dialog takes, MHz: the bands of satellite LNBs (C to Ku), and
 * of them as much as the server scans in one go. The fields do not hold
 * to their min and max by themselves (an empty one is ""); the server
 * refuses a range it cannot use, with a reason in its own words - the
 * dialog says it first (linuxdvb_blindscan.c: start below end, 3 GHz at
 * most) */
const BAND_MIN_MHZ = 3000
const BAND_MAX_MHZ = 13000
const RANGE_MAX_MHZ = 3000
const isNum = (v: unknown): v is number => typeof v === 'number' && Number.isFinite(v)
const inBand = (v: unknown): v is number => isNum(v) && v >= BAND_MIN_MHZ && v <= BAND_MAX_MHZ

/* why a blindscan cannot start with what is typed in, '' it can */
const startProblem = computed(() => {
  if (!inBand(startMhz.value) || !inBand(endMhz.value))
    return t('From and To must be between {0} and {1} MHz', BAND_MIN_MHZ, BAND_MAX_MHZ)
  if (startMhz.value >= endMhz.value) return t('From must be below To')
  if (endMhz.value - startMhz.value > RANGE_MAX_MHZ)
    return t('From and To may be {0} MHz apart at most', RANGE_MAX_MHZ)
  if (lockNew.value && !(isNum(lockSnrDb.value) && lockSnrDb.value >= 0 && lockSnrDb.value <= 30))
    return t('The SNR to lock from must be between 0 and 30 dB')
  return ''
})
const view = ref<[number, number] | null>(null)
const busy = ref(false)

/* the frequency picked in the graph, for a tune: as the panel has it (the
 * carrier and the mux there follow from it, see pickFound) */
interface Pick {
  freqMhz: number
  pol: Pol
  /* the mux that was clicked or chosen, while the frequency and the
   * polarisation are those it was picked with: what is deleted or ignored
   * is that one, not another one there */
  mux: { uuid: string; freqMhz: number; pol: Pol } | null
  srAuto: boolean
  srK: number
  rangeMhz: number | null
}
const pick = ref<Pick | null>(null)

/* what a mux carries, shown below the graph */
interface MuxDetail {
  /* the mux, none when the tune deleted it again */
  uuid: string | null
  /* what the scan of the tune got: the statistics of the PIDs */
  content: TsContent | null
  label: string
  loading: boolean
  services: ServiceRow[]
  error: string
}
/* (replaced as a whole, as the mux rows and the spectrum are: shallow) */
const detail = shallowRef<MuxDetail | null>(null)

/* the live view below the graph (BlindscanLive), opened at a pick; key: a
 * new one for each opening */
interface LiveAt {
  freqMhz: number
  pol: Pol
  srHz: number
  key: number
}
const liveAt = ref<LiveAt | null>(null)
let liveKey = 0

const running = computed(() => progress.value?.state === 'running')
const shown = (p: Pol) => polSel.value.includes(p)
watch(
  () => (running.value ? polSelOf(progress.value?.run_pols) : null),
  (rp) => {
    if (rp) polSel.value = rp
  }
)
/* the share of the slices taken, for the bar */
const progressPct = computed(() => {
  const p = progress.value
  if (!p?.slices) return 0
  return Math.min(100, Math.max(0, (100 * Math.max(0, (p.slice ?? 0) - 1)) / p.slices))
})
/* the mux grid of the network, replaced as a whole by every load: shallow
 * (a deep ref would follow every field of every row read) */
const muxRows = shallowRef<MuxRow[]>([])
/* the network whose muxes the last load brought, '' when it failed */
let muxesLoaded = ''
const muxes = computed<GraphMux[]>(() => graphMuxes(muxRows.value))

/* the muxes of the network: its transponders in the lanes. One load at a
 * time (the answers in order), of the network shown when it starts */
const loadMuxes = serialized<void>(fetchMuxes, () => 'muxes')

async function fetchMuxes() {
  const uuid = props.networkUuid
  if (!uuid || disposed) return
  try {
    const grid = await apiCall<{ entries?: MuxRow[] }>('mpegts/mux/grid', {
      start: 0,
      limit: 100000,
      hidemode: 'none',
      list: MUX_FIELDS,
      filter: [{ type: 'string', field: 'network_uuid', value: exactMatch(uuid) }],
    })
    if (uuid === props.networkUuid && !disposed) {
      muxRows.value = (grid.entries ?? []).filter((r) => r.network_uuid === uuid)
      muxesLoaded = uuid
    }
  } catch (e) {
    muxesLoaded = ''
    if (uuid === props.networkUuid && !disposed)
      toast.error(`${t('Failed to load the muxes')}: ${apiErrorMessage(e)}`)
  }
}

/* the polarisations of the result, their levels above the noise floor */
const aboveFloorPols = computed(() => {
  const out: Partial<Record<Pol, BlindscanPol>> = {}
  for (const p of POLS) {
    const d = result.value?.pols?.[p]
    if (d && d.freq.length) out[p] = aboveFloor(d)
  }
  return out
})

function polData(p: Pol): BlindscanPol | null {
  return aboveFloorPols.value[p] ?? null
}

/* the frequencies of the result, or of the range asked for */
const fullRange = computed<[number, number]>(() => {
  let lo = Infinity
  let hi = -Infinity
  for (const p of POLS) {
    const d = polData(p)
    if (!d) continue
    lo = Math.min(lo, d.freq[0])
    hi = Math.max(hi, d.freq[d.freq.length - 1])
  }
  if (isFinite(lo)) return [lo, hi]
  /* (the range typed in, while it is one) */
  return inBand(startMhz.value) && inBand(endMhz.value) && startMhz.value < endMhz.value
    ? [startMhz.value * 1000, endMhz.value * 1000]
    : [10700000, 12750000]
})
const range = computed<[number, number]>(() => view.value ?? fullRange.value)

/* ---- loading and following ---- */

/* An answer may come when what asked for it is gone: the dialog closed,
 * opened for another network, or unmounted with its view. Each of these
 * starts a new generation; what an older one gets is dropped, and nothing
 * it would start (a poll, a load) starts */
let gen = 0
let disposed = false
const current = (g: number) => g === gen && !disposed

let pollTimer: number | undefined

/* A request that fails is sent once more after a moment, because often the
 * connection was only interrupted for a short time */
const RETRY_MS = 1500

async function load(
  g: number,
  uuid: string,
  points: number,
  retry = true
): Promise<BlindscanResult | null> {
  try {
    return await apiCall<BlindscanResult>('mpegts/network/blindscan_result', { uuid, points })
  } catch (e) {
    if (!current(g)) return null
    if (!retry) {
      toast.error(`${t('Failed to load the blindscan')}: ${apiErrorMessage(e)}`)
      return null
    }
  }
  await new Promise<void>((next) => {
    window.setTimeout(next, RETRY_MS)
  })
  return current(g) ? load(g, uuid, points, false) : null
}

/* the whole result; of loads that overlap, the answer to the last one (the
 * answers may come in another order) */
let fullSeq = 0
async function loadFull() {
  const uuid = props.networkUuid
  if (!uuid || disposed) return
  const g = gen
  const seq = ++fullSeq
  const r = await load(g, uuid, POINTS)
  if (r && current(g) && seq === fullSeq) {
    result.value = r
    progress.value = r
  }
}

function follow() {
  window.clearTimeout(pollTimer)
  const uuid = props.networkUuid
  if (!uuid || disposed) return
  const g = gen
  pollTimer = window.setTimeout(async () => {
    const r = await load(g, uuid, 10)
    if (!r || !current(g)) return
    progress.value = r
    if (r.state === 'running') follow()
    else await loadFull()
  }, 1500)
}

watch(
  () => [props.visible, props.networkUuid] as const,
  async ([v]) => {
    gen++
    window.clearTimeout(pollTimer)
    if (!v) return
    const g = gen
    result.value = null
    progress.value = null
    view.value = null
    pathSel.value = ''
    pick.value = null
    detail.value = null
    liveAt.value = null
    muxRows.value = []
    muxesLoaded = ''
    void loadAndSettle(false)
    await loadFull()
    if (!current(g)) return
    /* what the result has (a running blindscan: its own, by the watch) */
    if (!running.value) polSel.value = polSelOf(POLS.filter((p) => polData(p)).join('')) ?? 'HV'
    if (running.value) follow()
  },
  { immediate: true }
)

/* Muxes changed (a tune, a scan): their lanes again, a second later - when
 * a mux of the network shown (a sub-mux too) changed or went, or one was
 * made (the message does not say in which network). What waits for that
 * load runs after it */
let muxTimer: number | undefined
let afterMuxLoad: Array<() => void> = []
function loadMuxesSoon(then?: () => void) {
  if (then) afterMuxLoad.push(then)
  if (muxTimer !== undefined) return
  muxTimer = window.setTimeout(() => {
    muxTimer = undefined
    const done = afterMuxLoad
    afterMuxLoad = []
    void loadMuxes().then(() => {
      for (const f of done) f()
    })
  }, 1000)
}
const muxCometOff = cometClient.on('mpegts_mux', (m) => {
  if (!props.visible || disposed) return
  const msg = m as IdnodeNotification
  const shown = new Set(muxRows.value.map((r) => r.uuid))
  const touched = [...(msg.change ?? []), ...(msg.delete ?? [])].some((u) => shown.has(u))
  if (touched || (msg.create ?? []).length > 0) loadMuxesSoon()
})

/* the tunes of any network are kept by trackTunes (first: it has them
 * when the listener below hears of them) */
trackTunes()
const cometOff = cometClient.on('blindscan', (m) => {
  const msg = m as Record<string, unknown>
  if (typeof msg.mux === 'string' && typeof msg.uuid === 'string') {
    if (msg.state !== 'tuning') onTuneResult(msg.uuid, msg.mux)
    return
  }
  if (!props.visible || msg.uuid !== props.networkUuid) return
  if (msg.state === 'running') {
    progress.value = { ...(progress.value ?? {}), ...(msg as BlindscanResult) }
  } else if (typeof msg.state === 'string') {
    /* (the scan has ended, even if its result cannot be loaded) */
    progress.value = { ...(progress.value ?? {}), ...(msg as BlindscanResult) }
    window.clearTimeout(pollTimer)
    void loadFull()
  }
})

/* the muxes of the network shown, then the tunes of it whose last word
 * never came (the connection was gone a while): by what their muxes say -
 * if they came (a load that failed says nothing of a mux). afterGap: the
 * word of the stages may be the one that was missed */
async function loadAndSettle(afterGap: boolean) {
  await loadMuxes()
  const uuid = props.networkUuid
  if (uuid && props.visible && !disposed && muxesLoaded === uuid)
    settleTunes(uuid, muxRows.value, afterGap)
}

/* after a long Comet gap (tab asleep, server restarted): all again */
useStaleDataRecovery({
  refetch: () => {
    if (!props.visible || disposed) return
    void loadFull()
    void loadAndSettle(true)
  },
})

onBeforeUnmount(() => {
  disposed = true
  gen++
  cometOff()
  muxCometOff()
  window.clearTimeout(pollTimer)
  window.clearTimeout(muxTimer)
})

async function start() {
  const uuid = props.networkUuid
  if (!uuid || startProblem.value) return
  const g = gen
  busy.value = true
  try {
    const r = await apiCall<{ started?: boolean; error?: string }>('mpegts/network/blindscan', {
      uuid,
      pols: polSel.value,
      start: Math.round(startMhz.value * 1000),
      end: Math.round(endMhz.value * 1000),
      lock_snr: lockNew.value ? Math.round(lockSnrDb.value * 100) : undefined,
      path: pathSel.value || undefined,
    })
    if (!r.started) toast.error(r.error ?? t('The blindscan did not start'))
    else if (current(g)) {
      progress.value = {
        ...(progress.value ?? {}),
        state: 'running',
        run_pols: polSel.value,
        slice: 0,
        slices: 0,
        error: undefined,
      }
      follow()
    }
  } catch (e) {
    toast.error(`${t('Failed to start the blindscan')}: ${apiErrorMessage(e)}`)
  } finally {
    busy.value = false
  }
}

async function stop() {
  if (!props.networkUuid) return
  try {
    await apiCall('mpegts/network/blindscan_stop', { uuid: props.networkUuid })
  } catch (e) {
    toast.error(`${t('Failed to stop the blindscan')}: ${apiErrorMessage(e)}`)
  }
}

const statusText = computed(() => {
  const p = progress.value
  if (!p) return ''
  if (p.state === 'running') {
    return p.slices
      ? t('Slice {0} of {1} ({2})', String(p.slice ?? 0), String(p.slices), p.pol ?? '')
      : t('Starting…')
  }
  const parts: string[] = []
  if (p.state === 'failed') parts.push(`${t('Failed')}: ${p.error ?? ''}`)
  else if (p.state === 'cancelled') parts.push(t('Stopped'))
  if (result.value?.time) {
    const when = new Date(result.value.time * 1000).toLocaleString()
    /* a polarisation from an earlier run: with its time */
    const older = (x: Pol) => {
      const pt = polData(x)?.time
      return pt && result.value?.time && result.value.time - pt > 60
        ? ` (${new Date(pt * 1000).toLocaleString()})`
        : ''
    }
    /* ... and the element it was taken through */
    const through = (x: Pol) => {
      const el = polData(x)?.element
      return el ? ` [${el}]` : ''
    }
    const counts = POLS.filter((x) => polData(x))
      .map((x) => `${x} ${polData(x)?.carriers?.length ?? 0}${older(x)}${through(x)}`)
      .join(', ')
    parts.push(
      t(
        'Spectrum of {0} ({1}), carriers {2}, {3} without a mux',
        when,
        result.value.frontend ?? '',
        counts,
        String(newCount.value)
      )
    )
  } else if (!p.state || p.state === 'none') {
    parts.push(t('No blindscan of this network yet'))
  }
  return parts.join(' · ')
})

/* the carriers found, each with the transponder it is (null: none yet) */
interface Found {
  pol: Pol
  c: BlindscanCarrier
  mux: GraphMux | null
}
const found = computed<Found[]>(() => {
  const out: Found[] = []
  for (const p of POLS)
    for (const c of polData(p)?.carriers ?? [])
      out.push({ pol: p, c, mux: muxOfCarrier(c, p, muxes.value) })
  return out
})
const newCount = computed(() => found.value.filter((f) => !f.mux).length)

/* ---- the graph ---- */

const W = 1000
const X0 = 56
const X1 = W - 12
const Y0 = 12
const Y1 = 250
const LANE_Y = 286
const LANE_H = 13
const LANE_GAP = 5
const LANES: Array<{ pol: Pol; kind: 'mux' | 'found' }> = [
  { pol: 'H', kind: 'mux' },
  { pol: 'H', kind: 'found' },
  { pol: 'V', kind: 'mux' },
  { pol: 'V', kind: 'found' },
]
/* the lanes of the polarisations shown */
const lanes = computed(() => LANES.filter((ln) => shown(ln.pol)))
const H = computed(() => LANE_Y + lanes.value.length * (LANE_H + LANE_GAP) + 4)

function laneY(i: number): number {
  return LANE_Y + i * (LANE_H + LANE_GAP)
}

const levels = computed<[number, number]>(() => {
  const [lo, hi] = range.value
  return levelRange(
    POLS.filter((p) => shown(p))
      .map((p) => polData(p))
      .filter((d): d is BlindscanPol => !!d),
    lo,
    hi
  )
})

function x(f: number): number {
  const [lo, hi] = range.value
  return X0 + ((f - lo) / (hi - lo)) * (X1 - X0)
}
function fAt(px: number): number {
  const [lo, hi] = range.value
  return lo + ((px - X0) / (X1 - X0)) * (hi - lo)
}
function y(l: number): number {
  const [lo, hi] = levels.value
  return Y1 - ((l - lo) / (hi - lo)) * (Y1 - Y0)
}

const curves = computed(() =>
  POLS.filter((p) => shown(p) && polData(p)).map((p) => {
    const d = polData(p)!
    const pts = decimate(d.freq, d.level, range.value[0], range.value[1], (X1 - X0) * 2)
    return {
      pol: p,
      points: pts.map(([f, l]) => `${x(f).toFixed(1)},${y(l).toFixed(1)}`).join(' '),
    }
  })
)

const xTicks = computed(() => ticks(range.value[0] / 1000, range.value[1] / 1000, 10))
const yTicks = computed(() => ticks(levels.value[0] / 100, levels.value[1] / 100, 6))

interface LaneRect {
  key: string
  lane: number
  x: number
  w: number
  cls: string
  title: string
  found?: Found
  mux?: GraphMux
  /* the last tune there (in this page) */
  tried?: TuneState | null
}

function clipRect(lo: number, hi: number): { x: number; w: number } | null {
  const [a, b] = range.value
  if (hi < a || lo > b) return null
  const x0 = x(Math.max(lo, a))
  const x1 = x(Math.min(hi, b))
  return { x: x0, w: Math.max(1.5, x1 - x0) }
}

const MUX_SCAN_TEXT: Record<MuxScan, () => string> = {
  ok: () => t('scan OK'),
  locked: () => t('locked, but the scan got no data'),
  fail: () => t('scan failed'),
  ignore: () => t('scan ignored'),
  none: () => t('not scanned'),
}

function muxState(m: GraphMux): string {
  if (m.enabled === -1) return t('ignored')
  if (m.enabled === 0) return t('disabled')
  if (m.scanResult === SCAN_RESULT_PARTIAL) return t('scan OK (partial)')
  return MUX_SCAN_TEXT[muxScan(m)]()
}

/* the rectangles tried already, for their dots */
const triedRects = computed(() => laneRects.value.filter((r) => r.tried))

const laneRects = computed<LaneRect[]>(() => {
  const out: LaneRect[] = []
  lanes.value.forEach((ln, i) => {
    if (ln.kind === 'mux') {
      /* (of some over each other those in use on top, see hitLane) */
      for (const m of [...muxes.value].sort((a, b) => +(a.enabled === 1) - +(b.enabled === 1))) {
        if (m.pol !== ln.pol) continue
        /* as wide as a carrier found: its symbol rate, where half the
         * power is (the occupied width is more by the rolloff) */
        const half = (m.sr || 1000000) / 1000 / 2
        const r = clipRect(m.freq - half, m.freq + half)
        if (!r) continue
        const cls = m.enabled !== 1 ? 'off' : muxScan(m)
        const tried = triedAt(tuneArr.value, m.pol, m.freq, half)
        out.push({
          key: `m${m.uuid}`,
          lane: i,
          ...r,
          cls: `bs-mux bs-mux--${cls}`,
          title:
            `${m.name} · ${(m.sr / 1000).toFixed(0)} kS/s · ${muxState(m)}` +
            (tried ? ` · ${t('tried')}: ${tried.text}` : ''),
          mux: m,
          tried,
        })
      }
    } else {
      for (const f of found.value) {
        if (f.pol !== ln.pol) continue
        const r = clipRect(f.c.freq - f.c.bw / 2, f.c.freq + f.c.bw / 2)
        if (!r) continue
        const tried = triedAt(tuneArr.value, f.pol, f.c.freq, f.c.bw / 2)
        out.push({
          key: `c${f.pol}${f.c.freq}`,
          lane: i,
          ...r,
          cls: `bs-found bs-found--${f.pol} ${f.mux ? 'bs-found--known' : 'bs-found--new'}`,
          title:
            `${(f.c.freq / 1000).toFixed(3)} MHz ${f.pol} · ~${(f.c.sr / 1000).toFixed(0)} kS/s · ${(f.c.snr / 100).toFixed(1)} dB${f.mux ? ` · ${f.mux.name}` : ` · ${t('no mux')}`}` +
            (tried ? ` · ${t('tried')}: ${tried.text}` : ''),
          found: f,
          tried,
        })
      }
    }
  })
  return out
})

/* ---- pointer: hover, drag to zoom, click to pick ---- */

const svgEl = ref<SVGSVGElement | null>(null)
/* the x of the pointer over the graph, null off it: in a plain holder that
 * the template of the dialog does not read - a move renders BlindscanPointer
 * alone (the cursor, the drag, the hint), not the lanes, the detail and the
 * tunes */
const hover = { x: ref<number | null>(null) }
const dragFrom = ref<number | null>(null)

function svgPoint(e: PointerEvent | MouseEvent): { px: number; py: number } {
  const r = svgEl.value!.getBoundingClientRect()
  return {
    px: ((e.clientX - r.left) * W) / r.width,
    py: ((e.clientY - r.top) * H.value) / r.height,
  }
}

function onDown(e: PointerEvent) {
  const { px, py } = svgPoint(e)
  if (px < X0 || px > X1 || py > Y1) return
  dragFrom.value = px
}
function onMove(e: PointerEvent) {
  const { px } = svgPoint(e)
  hover.x.value = px >= X0 && px <= X1 ? px : null
}
function onUp(e: PointerEvent) {
  const { px, py } = svgPoint(e)
  const from = dragFrom.value
  dragFrom.value = null
  if (from !== null && Math.abs(px - from) > 8) {
    const a = fAt(Math.max(X0, Math.min(from, px)))
    const b = fAt(Math.min(X1, Math.max(from, px)))
    if (b - a > 500) view.value = [a, b]
    return
  }
  if (px < X0 || px > X1) return
  /* the pick before the first of clicks close together: what a double
   * click goes back to */
  const now = Date.now()
  if (now - lastClick.at > DBLCLICK_MS) lastClick.pick = pick.value
  lastClick.at = now
  pickAt(px, py)
}
function onLeave() {
  hover.x.value = null
  dragFrom.value = null
}
function resetZoom() {
  view.value = null
}

/* A double click shows all, and picks nothing: its two clicks have picked
 * already (pointerup tells no count of clicks), the pick from before them
 * is back */
const DBLCLICK_MS = 500
const lastClick: { at: number; pick: Pick | null } = { at: -Infinity, pick: null }
function onDblclick() {
  if (Date.now() - lastClick.at <= DBLCLICK_MS) pick.value = lastClick.pick
  resetZoom()
}

/* the frequency and the levels at an x of the graph */
function hoverTextAt(px: number): string {
  const f = fAt(px)
  const parts = [`${(f / 1000).toFixed(3)} MHz`]
  for (const p of POLS) {
    const d = polData(p)
    if (!d || !shown(p)) continue
    const l = levelAt(d.freq, d.level, f)
    if (l !== null) parts.push(`${p} ${(l / 100).toFixed(1)} dB`)
  }
  return parts.join('  ')
}

/* ---- pick and tune ---- */

function carrierAt(p: Pol, f: number): Found | null {
  for (const fd of found.value)
    if (fd.pol === p && Math.abs(fd.c.freq - f) <= fd.c.bw / 2) return fd
  return null
}

function pickAt(px: number, py: number) {
  const f = fAt(px)
  /* a lane: what is there */
  const li = lanes.value.findIndex((_, i) => py >= laneY(i) - 1 && py <= laneY(i) + LANE_H + 1)
  if (li >= 0) {
    const hit = hitLane(laneRects.value, li, px)[0]
    if (!hit) return
    if (hit.found) setPick(hit.found.c.freq, hit.found.pol, hit.found, hit.found.mux)
    else if (hit.mux)
      setPick(hit.mux.freq, hit.mux.pol, carrierAt(hit.mux.pol, hit.mux.freq), hit.mux)
    return
  }
  if (py > Y1) return
  /* the curve: the polarisation shown with the higher level there */
  let pol: Pol | null = null
  let best = -Infinity
  for (const p of POLS) {
    const d = polData(p)
    if (!d || !shown(p)) continue
    const l = levelAt(d.freq, d.level, f)
    if (l !== null && l > best) {
      best = l
      pol = p
    }
  }
  if (!pol) return
  const fd = carrierAt(pol, f)
  setPick(fd ? fd.c.freq : Math.round(f), pol, fd, fd?.mux ?? null)
}

/* a pick, with the symbol rate of the carrier or mux there */
function setPick(freq: number, pol: Pol, fd: Found | null, mux: GraphMux | null) {
  const sr = fd ? fd.c.sr : mux ? mux.sr : 27500000
  const freqMhz = Math.round(freq) / 1000
  pick.value = {
    freqMhz,
    pol,
    mux: mux ? { uuid: mux.uuid, freqMhz, pol } : null,
    srAuto: !!fd,
    srK: Math.round(sr / 1000),
    rangeMhz: null,
  }
}

const pickX = computed(() => (pick.value ? x(pick.value.freqMhz * 1000) : null))

/* Without a pointer: a pick at a carrier of the list of the new ones, or
 * at the middle of the graph to type the frequency in; the frequency of the
 * panel gets the focus */
const pickFreqInput = ref<HTMLInputElement | null>(null)
const newCarriers = computed(() => found.value.filter((f) => !f.mux))
/* (the list is made when it is opened only: a satellite has hundreds) */
const newCarriersOpen = ref(false)
async function pickByKeys(f: Found | null) {
  if (f) setPick(f.c.freq, f.pol, f, null)
  else {
    const [lo, hi] = range.value
    setPick(Math.round((lo + hi) / 2), POLS.find((p) => shown(p)) ?? 'H', null, null)
  }
  await nextTick()
  pickFreqInput.value?.focus()
}

/* What is at the pick as the panel has it now - its frequency and
 * polarisation may be changed there: the carrier found there, and the mux
 * the server tunes for it (lb_mux_at: the transponder whose band holds the
 * frequency, by the symbol rate sent), none where it makes a new one */
const pickFound = computed(() => {
  const p = pick.value
  return p && isNum(p.freqMhz) ? carrierAt(p.pol, p.freqMhz * 1000) : null
})
/* (the field of the symbol rate follows the carrier while its box is
 * ticked: it shows what the tune will take, and what is there when the box
 * is cleared) */
watch(pickFound, (fd) => {
  const p = pick.value
  if (p && p.srAuto && fd) p.srK = Math.round(fd.c.sr / 1000)
})
/* the symbol rate of a tune: the carrier's, while there is one, or the one given */
const pickSr = computed(() => {
  const p = pick.value
  if (!p) return 0
  return p.srAuto && pickFound.value ? pickFound.value.c.sr : p.srK * 1000
})
const pickMuxes = computed<GraphMux[]>(() => {
  const p = pick.value
  if (!p || !isNum(p.freqMhz)) return []
  const at = { freq: Math.round(p.freqMhz * 1000), sr: pickSr.value, bw: 0, snr: 0, peak: 0 }
  return muxesOfCarrier(at, p.pol, muxes.value)
})
/* ... the one picked, else the nearest */
const pickMux = computed<GraphMux | null>(() => {
  const p = pick.value
  const c = p?.mux
  const chosen =
    c && c.freqMhz === p.freqMhz && c.pol === p.pol && muxes.value.find((m) => m.uuid === c.uuid)
  return chosen || (pickMuxes.value[0] ?? null)
})
/* A mux selected in the panel where several overlap. If a carrier was found
 * at the pick, the pick stays there and the mux is tuned to that carrier, even
 * if its own frequency is outdated. Without a carrier the pick moves to the
 * mux, as it does for a click on the mux in its lane, because the symbol rate
 * has to be that of the mux as well. */
function chooseMux(uuid: string) {
  const p = pick.value
  const m = muxes.value.find((x) => x.uuid === uuid)
  if (!p || !m) return
  if (pickFound.value) p.mux = { uuid, freqMhz: p.freqMhz, pol: p.pol }
  else setPick(m.freq, m.pol, carrierAt(m.pol, m.freq), m)
}

/* why there is no tune with what the panel has, '' there is: a frequency
 * of the band, a symbol rate and a search range as the fields have them */
const tuneProblem = computed(() => {
  const p = pick.value
  if (!p) return ''
  if (!inBand(p.freqMhz))
    return t('The frequency must be between {0} and {1} MHz', BAND_MIN_MHZ, BAND_MAX_MHZ)
  if (!(p.srAuto && pickFound.value) && !(isNum(p.srK) && p.srK >= 100 && p.srK <= 100000))
    return t('The symbol rate must be between 100 and 100000 kS/s')
  const r = p.rangeMhz as unknown
  if (r !== null && r !== '' && !(isNum(r) && r >= 1 && r <= 40))
    return t('The search range must be between 1 and 40 MHz')
  return ''
})
/* the last tune at the pick (the carrier, else the mux) */
const pickTried = computed(() => {
  const p = pick.value
  if (!p) return null
  const fd = pickFound.value
  const mux = pickMux.value
  const half = fd ? fd.c.bw / 2 : mux ? (mux.sr || 1000000) / 1000 / 2 : 0
  return triedAt(tuneArr.value, p.pol, Math.round(p.freqMhz * 1000), half)
})

/* the tunes of this network (kept while the page is open) */
const tunes = computed<Record<string, TuneState>>(
  () => tunesByNetwork[props.networkUuid ?? ''] ?? {}
)
const tuneArr = computed(() => Object.values(tunes.value))

/* the live view at the pick: the symbol rate of the carrier there, or the
 * one given */
function openLive() {
  const p = pick.value
  if (!p || !inBand(p.freqMhz)) return
  liveAt.value = { freqMhz: p.freqMhz, pol: p.pol, srHz: pickSr.value, key: ++liveKey }
}

async function tune() {
  const p = pick.value
  const net = props.networkUuid
  if (!p || !net || tuneProblem.value) return
  const sr = pickSr.value
  const freq = Math.round(p.freqMhz * 1000)
  /* a mux chosen at the pick (still matching the fields) is named by its
   * uuid: the server tunes that one, not the one nearest to the frequency
   * (two of a network may be at one frequency). The fields say where the
   * carrier is - a mux that is outdated is tuned there, not where it was.
   * A frequency typed in, or a carrier with no transponder yet, is tuned by
   * the fields alone */
  const c = p.mux
  const chosen =
    c && c.freqMhz === p.freqMhz && c.pol === p.pol && muxes.value.some((m) => m.uuid === c.uuid)
      ? c
      : null
  try {
    const args: Record<string, string | number> = {
      uuid: net,
      range: p.rangeMhz ? Math.round(p.rangeMhz * 1000) : 0,
    }
    /* any way: the one the spectrum of the polarisation was taken through -
     * its carriers are seen there */
    const path = pathSel.value || polData(p.pol)?.path
    if (path) args.path = path
    if (chosen) args.mux = chosen.uuid
    args.freq = freq
    args.pol = p.pol
    args.sr = Math.round(sr)
    const r = await apiCall<{ started?: boolean; mux?: string; error?: string }>(
      'mpegts/network/blindscan_tune',
      args
    )
    if (!r.started || !r.mux) {
      toast.error(r.error ?? t('The tune did not start'))
      return
    }
    /* (of the network it was asked for in, whatever is shown now) */
    setTune(net, r.mux, {
      reqFreq: freq,
      freq,
      pol: p.pol,
      state: 'scanning',
      text: t('Scanning {0} MHz {1}…', (freq / 1000).toFixed(3), p.pol),
    })
    /* (the tree is left to the messages of the mux, as at the end of a
     * tune: it marks or loads the network by its own rule) */
  } catch (e) {
    toast.error(`${t('Failed to tune')}: ${apiErrorMessage(e)}`)
  }
}

/* ---- a mux of the lanes away ---- */

const confirmDialog = useConfirmDialog()
/* a delete or ignore of the mux at the pick is on its way */
const muxBusy = ref(false)

/* a mux as a question names it: its name, its state and its services (with
 * those of its sub-muxes) - the same carrier may be there twice, with the
 * same name */
function servicesBelow(m: GraphMux): number {
  const own = muxRows.value.find((r) => r.uuid === m.uuid)
  return [own, ...subMuxesOf(muxRows.value, m.uuid).map((x) => x.row)].reduce(
    (n, r) => n + (r?.num_svc ?? 0),
    0
  )
}
function muxInWords(m: GraphMux): string {
  const n = servicesBelow(m)
  return `${m.name} (${muxState(m)}, ${tn('{0} service', '{0} services', n)})`
}

/* The mux at the pick deleted, with its sub-muxes and services. A scan
 * that finds it again (in a NIT, a blindscan tune that locks) makes it
 * new; the lanes follow by the messages of the mux */
async function deleteMux() {
  const m = pickMux.value
  if (!m || muxBusy.value) return
  const ok = await confirmDialog.ask(
    t(
      'Do you really want to delete the mux {0}? Its sub-muxes and services go with it; a scan that finds it again makes it new.',
      muxInWords(m)
    ),
    { severity: 'danger' }
  )
  if (!ok) return
  muxBusy.value = true
  try {
    await apiCall('idnode/delete', { uuid: JSON.stringify([m.uuid]) })
  } catch (e) {
    toast.error(`${t('Failed to delete')}: ${apiErrorMessage(e)}`)
  } finally {
    muxBusy.value = false
  }
}

/* The mux at the pick ignored: it stays as a known transponder, so that
 * neither a NIT nor a blindscan makes it again, and its services go - for
 * good, so it is asked for when there are some */
async function ignoreMux() {
  const m = pickMux.value
  if (!m || muxBusy.value || m.enabled === -1) return
  if (servicesBelow(m)) {
    const ok = await confirmDialog.ask(
      t(
        'Do you really want to ignore the mux {0}? Its services are deleted, channels lose them.',
        muxInWords(m)
      ),
      { severity: 'danger' }
    )
    if (!ok) return
  }
  muxBusy.value = true
  try {
    await apiCall('idnode/save', { node: JSON.stringify({ uuid: m.uuid, enabled: -1 }) })
  } catch (e) {
    toast.error(`${t('Failed to save')}: ${apiErrorMessage(e)}`)
  } finally {
    muxBusy.value = false
  }
}

/* a tune of the network shown has ended (trackTunes has kept what it got):
 * the muxes again with the changes that come with it, then in the detail
 * what the stages found. (The tree follows the muxes by their own messages) */
function onTuneResult(net: string, uuid: string) {
  if (!props.visible || net !== props.networkUuid || disposed) return
  const mux = tunesByNetwork[net]?.[uuid]?.mux
  loadMuxesSoon(() => {
    /* shown already: what the stages found comes in */
    const s = tunesByNetwork[net]?.[uuid]
    if (s && mux && detail.value?.uuid === mux && net === props.networkUuid)
      void showMux(mux, s.content ?? null, s.text)
  })
}

/* ---- what a mux carries ---- */

const detailRow = computed(() => muxRows.value.find((r) => r.uuid === detail.value?.uuid) ?? null)
const detailSubs = computed(() => {
  const u = detail.value?.uuid
  return u ? subMuxesOf(muxRows.value, u).map((x) => x.row) : []
})
/* what the stages found in the mux of the detail and below it: its
 * sub-muxes, and what makes none */
const detailFinds = computed(() => {
  const u = detail.value?.uuid
  return u ? stageFinds(muxRows.value, u, t) : []
})
/* the stages still look at the mux of the detail */
const detailProbing = computed(() => {
  const u = detail.value?.uuid
  return !!u && tuneArr.value.some((x) => x.mux === u && x.probing)
})
/* the services of the mux, then those of its sub-muxes, each by name as
 * the tree has them (the enabled ones first, "Service 9" before "Service
 * 10") */
const detailServices = computed(() => {
  const d = detail.value
  if (!d) return []
  const byMux = servicesByMux(d.services)
  const order = [d.uuid ?? '', ...detailSubs.value.map((r) => r.uuid)]
  const out = order.flatMap((u) => byMux.get(u) ?? [])
  for (const [u, list] of byMux) if (!order.includes(u)) out.push(...list)
  return out
})

/* a tune: its mux (if kept) and what its scan got */
function showTune(s: TuneState) {
  if (s.mux) void showMux(s.mux, s.content ?? null, s.text)
  else {
    /* (what a load of the services before gets is not this) */
    detailSeq++
    detail.value = {
      uuid: null,
      content: s.content ?? null,
      label: s.text,
      loading: false,
      services: [],
      error: '',
    }
  }
}

/* the services of a mux: the answer to the last request only, while the
 * detail still shows that mux of the network */
let detailSeq = 0
async function showMux(uuid: string, content?: TsContent | null, label?: string) {
  const seq = ++detailSeq
  const net = props.networkUuid
  const still = () => seq === detailSeq && detail.value?.uuid === uuid && net === props.networkUuid
  const ids = [uuid, ...subMuxesOf(muxRows.value, uuid).map((x) => x.row.uuid)]
  /* the content of the last tune of the mux */
  const c =
    content ??
    tuneArr.value.filter((x) => x.mux === uuid && x.content).slice(-1)[0]?.content ??
    null
  const base = { uuid, content: c, label: label ?? '' }
  detail.value = { ...base, loading: true, services: [], error: '' }
  try {
    /* one request for the mux and its sub-muxes: the server goes through
     * all services for each */
    const grid = await apiCall<{ entries?: ServiceRow[] }>('mpegts/service/grid', {
      start: 0,
      limit: 100000,
      hidemode: 'none',
      list: SERVICE_FIELDS,
      filter: [
        {
          type: 'string',
          field: 'multiplex_uuid',
          value: `^(${ids.map(containsMatch).join('|')})$`,
        },
      ],
    })
    if (!still()) return
    const wanted = new Set(ids)
    detail.value = {
      ...base,
      loading: false,
      services: (grid.entries ?? []).filter((x) => wanted.has(x.multiplex_uuid ?? '')),
      error: '',
    }
  } catch (e) {
    if (still()) detail.value = { ...base, loading: false, services: [], error: apiErrorMessage(e) }
  }
}

/* the names of the muxes, for the sub-mux of a service in the detail */
const muxNames = computed(() => new Map(muxRows.value.map((r) => [r.uuid, r.name ?? ''])))
function subMuxName(uuid: string | undefined): string {
  return muxNames.value.get(uuid ?? '') ?? ''
}

/* what the scan of the tune in the detail got, as lines */
const detailContent = computed(() =>
  detail.value?.content ? contentLines(detail.value.content, t) : []
)

/* the head of the detail: the tuning as the tree writes it (with PLS and
 * rolloff), the input stream and what the MATYPE says, the result of the
 * scan as the tree has it ("LOCKED" a failed one with a lock), the
 * services and channels */
function detailHead(r: MuxRow): string {
  return [
    tuningLabel(r),
    r.stream_id !== undefined && r.stream_id >= 0 ? `ISI ${r.stream_id}` : '',
    matypeField(r.matype),
    scanResultText(r),
    `${tn('{0} service', '{0} services', r.num_svc ?? 0)}, ${tn('{0} channel', '{0} channels', r.num_chn ?? 0)}`,
  ]
    .filter(Boolean)
    .join(' · ')
}

/* the tunes, newest first, and how they went */
const tuneList = computed(() => Object.entries(tunes.value).reverse())
const tunesRunning = computed(
  () => Object.values(tunes.value).filter((x) => x.state === 'scanning' || x.probing).length
)
const tuneSummary = computed(() => {
  const all = Object.values(tunes.value)
  const n = (s: TuneState['state']) => all.filter((x) => x.state === s).length
  return t(
    'Tunes: {0} running, {1} locked, {2} locked without data, {3} without a lock',
    String(n('scanning')),
    String(n('ok')),
    String(n('nodata')),
    String(n('fail'))
  )
})

const header = computed(() => t('Blindscan: {0}', props.networkName))
</script>

<template>
  <Dialog
    v-model:visible="visibleProxy"
    modal
    maximizable
    :draggable="false"
    :header="header"
    class="blindscan-dialog"
    :style="{ width: '1200px', maxWidth: 'calc(100vw - 32px)' }"
    :breakpoints="{ '768px': '100vw' }"
  >
    <div class="bs-bar">
      <label class="bs-field">
        <span>{{ t('Polarisation') }}</span>
        <select v-model="polSel" :disabled="running">
          <option value="HV">H + V</option>
          <option value="H">H</option>
          <option value="V">V</option>
        </select>
      </label>
      <label class="bs-field">
        <span>{{ t('Way') }}</span>
        <select
          v-model="pathSel"
          :disabled="running"
          :title="
            t(
              'Any: where a fixed dish and the rotor both reach, the rotor (the bigger dish), else the fixed dish when no tuner can take the rotor'
            )
          "
        >
          <option value="">{{ t('Any') }}</option>
          <option value="fixed" :disabled="!bothWays">{{ t('Fixed dish') }}</option>
          <option value="rotor" :disabled="!bothWays">{{ t('Rotor') }}</option>
        </select>
      </label>
      <label class="bs-field">
        <span>{{ t('From (MHz)') }}</span>
        <input
          v-model.number="startMhz"
          type="number"
          min="3000"
          max="13000"
          step="10"
          :disabled="running"
        />
      </label>
      <label class="bs-field">
        <span>{{ t('To (MHz)') }}</span>
        <input
          v-model.number="endMhz"
          type="number"
          min="3000"
          max="13000"
          step="10"
          :disabled="running"
        />
      </label>
      <label
        class="bs-check"
        :title="
          t(
            'After the spectrum, tune at each carrier found where the network has no transponder; a new mux is kept only when it locks'
          )
        "
      >
        <input v-model="lockNew" type="checkbox" :disabled="running" />
        {{ t('Then lock the new carriers') }}
      </label>
      <label v-if="lockNew" class="bs-field">
        <span>{{ t('From SNR (dB)') }}</span>
        <input
          v-model.number="lockSnrDb"
          type="number"
          min="0"
          max="30"
          step="0.5"
          :disabled="running"
        />
      </label>
      <Button
        v-if="!running"
        size="small"
        :label="t('Start blindscan')"
        :disabled="busy || !!startProblem"
        :title="startProblem || undefined"
        @click="start"
      />
      <Button v-else size="small" severity="danger" :label="t('Stop')" @click="stop" />
      <span class="bs-status" :class="{ 'bs-status--err': progress?.state === 'failed' }">
        <Loader2 v-if="running" :size="14" :stroke-width="2" class="bs-spin" aria-hidden="true" />
        {{ statusText }}
      </span>
      <span v-if="!running && startProblem" class="bs-status bs-status--err bs-range-problem">
        {{ startProblem }}
      </span>
    </div>
    <div
      v-if="running"
      class="bs-progress"
      role="progressbar"
      :aria-label="t('Blindscan')"
      aria-valuemin="0"
      aria-valuemax="100"
      :aria-valuenow="Math.round(progressPct)"
    >
      <div class="bs-progress__fill" :style="{ width: `${progressPct}%` }" />
    </div>
    <div class="bs-bar bs-bar--small">
      <Button v-if="view" size="small" text :label="t('Show all')" @click="resetZoom" />
      <Button size="small" text :label="t('Tune at a frequency…')" @click="pickByKeys(null)" />
      <BlindscanPointer
        part="hint"
        :at="hover"
        :text-at="hoverTextAt"
        :fallback="
          t(
            'Drag to zoom, double click to show all; click a carrier, a transponder or the curve to tune there'
          )
        "
      />
    </div>

    <svg
      ref="svgEl"
      class="bs-graph"
      :class="{ 'bs-graph--stale': running }"
      :viewBox="`0 0 ${W} ${H}`"
      role="img"
      :aria-label="t('Spectrum')"
      @pointerdown="onDown"
      @pointermove="onMove"
      @pointerup="onUp"
      @pointerleave="onLeave"
      @dblclick="onDblclick"
    >
      <defs>
        <pattern
          id="bs-hatch"
          width="6"
          height="6"
          patternUnits="userSpaceOnUse"
          patternTransform="rotate(45)"
        >
          <line x1="0" y1="0" x2="0" y2="6" class="bs-hatch-line" />
        </pattern>
      </defs>
      <g class="bs-axis">
        <template v-for="v in yTicks" :key="`y${v}`">
          <line :x1="X0" :x2="X1" :y1="y(v * 100)" :y2="y(v * 100)" class="bs-grid" />
          <text :x="X0 - 6" :y="y(v * 100) + 4" text-anchor="end">{{ v }}</text>
        </template>
        <template v-for="v in xTicks" :key="`x${v}`">
          <line :x1="x(v * 1000)" :x2="x(v * 1000)" :y1="Y0" :y2="Y1" class="bs-grid" />
          <text :x="x(v * 1000)" :y="Y1 + 16" text-anchor="middle">{{ v }}</text>
        </template>
        <text :x="X0 + 4" :y="Y0 - 2" class="bs-unit">{{ t('dB above the noise floor') }}</text>
        <text :x="X1" :y="Y1 + 30" text-anchor="end" class="bs-unit">MHz</text>
      </g>
      <line v-if="curves.length" :x1="X0" :x2="X1" :y1="y(0)" :y2="y(0)" class="bs-noise" />
      <g v-for="c in curves" :key="c.pol">
        <polyline :points="c.points" :class="`bs-curve bs-curve--${c.pol}`" />
      </g>
      <g>
        <text
          v-for="(ln, i) in lanes"
          :key="`l${ln.pol}${ln.kind}`"
          :x="X0 - 6"
          :y="laneY(i) + LANE_H - 2"
          text-anchor="end"
          :class="`bs-lane-label bs-lane-label--${ln.pol}`"
        >
          {{ ln.pol }} {{ ln.kind === 'mux' ? t('TP') : t('found') }}
        </text>
        <rect
          v-for="r in laneRects"
          :key="r.key"
          :x="r.x"
          :y="laneY(r.lane)"
          :width="r.w"
          :height="LANE_H"
          :class="r.cls"
        >
          <title>{{ r.title }}</title>
        </rect>
        <!-- tried already (in this page): how it went -->
        <circle
          v-for="r in triedRects"
          :key="`t${r.key}`"
          :cx="r.x + r.w / 2"
          :cy="laneY(r.lane) + LANE_H / 2"
          r="3.4"
          :class="`bs-tried bs-tried--${r.tried?.state}`"
        >
          <title>{{ r.title }}</title>
        </circle>
      </g>
      <line
        v-if="pickX !== null && pickX >= X0 && pickX <= X1"
        :x1="pickX"
        :x2="pickX"
        :y1="Y0"
        :y2="H - 4"
        class="bs-pick"
      />
      <BlindscanPointer
        part="graph"
        :at="hover"
        :drag-from="dragFrom"
        :top="Y0"
        :bottom="Y1"
        :end="H - 4"
      />
    </svg>

    <BlindscanLive
      v-if="liveAt && networkUuid"
      :key="liveAt.key"
      :network-uuid="networkUuid"
      :freq-mhz="liveAt.freqMhz"
      :pol="liveAt.pol"
      :sr-hz="liveAt.srHz"
      :path="pathSel"
      :references="result?.pols ?? null"
      @close="liveAt = null"
    />

    <details
      v-if="newCarriers.length"
      class="bs-new-carriers"
      @toggle="newCarriersOpen = ($event.target as HTMLDetailsElement).open"
    >
      <summary>
        {{ tn('{0} carrier without a mux', '{0} carriers without a mux', newCarriers.length) }}
      </summary>
      <ul v-if="newCarriersOpen">
        <li v-for="f in newCarriers" :key="`${f.pol}${f.c.freq}`">
          <button type="button" class="bs-link" @click="pickByKeys(f)">
            {{ (f.c.freq / 1000).toFixed(3) }} MHz {{ f.pol }} · ~{{
              (f.c.sr / 1000).toFixed(0)
            }}
            kS/s · {{ (f.c.snr / 100).toFixed(1) }} dB
          </button>
        </li>
      </ul>
    </details>
    <div v-if="pick" class="bs-pick-panel">
      <div class="bs-pick-info">
        <template v-if="pickFound">
          {{ t('Carrier') }} ~{{ (pickFound.c.sr / 1000).toFixed(0) }} kS/s,
          {{ (pickFound.c.snr / 100).toFixed(1) }} dB
        </template>
        <template v-else>{{ t('No carrier found here') }}</template>
        ·
        <label v-if="pickMux && pickMuxes.length > 1" class="bs-pick-mux">
          {{ t('{0} muxes here', pickMuxes.length) }}:
          <select
            :value="pickMux.uuid"
            @change="chooseMux(($event.target as HTMLSelectElement).value)"
          >
            <option v-for="m in pickMuxes" :key="m.uuid" :value="m.uuid">
              {{ m.name }} ({{ muxState(m) }})
            </option>
          </select>
        </label>
        <template v-else-if="pickMux"
          >{{ t('Mux') }} {{ pickMux.name }} ({{ muxState(pickMux) }})</template
        >
        <template v-else>{{ t('no mux: a new one is kept only when it locks') }}</template>
        <div v-if="pickTried" :class="`bs-tune--${pickTried.state}`">
          {{ t('Tried') }}: {{ pickTried.text }}
        </div>
      </div>
      <label class="bs-field">
        <span>{{ t('Frequency (MHz)') }}</span>
        <input ref="pickFreqInput" v-model.number="pick.freqMhz" type="number" step="0.001" />
      </label>
      <label class="bs-field">
        <span>{{ t('Polarisation') }}</span>
        <select v-model="pick.pol">
          <option value="H">H</option>
          <option value="V">V</option>
        </select>
      </label>
      <label v-if="pickFound" class="bs-check">
        <input v-model="pick.srAuto" type="checkbox" />
        {{ t('Symbol rate of the carrier') }}
      </label>
      <label class="bs-field">
        <span>{{ t('Symbol rate (kS/s)') }}</span>
        <input
          v-model.number="pick.srK"
          type="number"
          min="100"
          max="100000"
          step="1"
          :disabled="pick.srAuto && !!pickFound"
        />
      </label>
      <label class="bs-field">
        <span>{{ t('Search range (MHz)') }}</span>
        <input
          v-model.number="pick.rangeMhz"
          type="number"
          min="1"
          max="40"
          step="0.5"
          :placeholder="t('auto')"
        />
      </label>
      <Button
        size="small"
        :label="t('Tune and scan')"
        :disabled="!!tuneProblem"
        :title="tuneProblem || undefined"
        @click="tune"
      />
      <Button
        v-if="pickMux"
        size="small"
        text
        :label="t('Show the services')"
        @click="pickMux && showMux(pickMux.uuid)"
      />
      <Button
        size="small"
        text
        :label="t('Live view')"
        :disabled="running || !inBand(pick.freqMhz)"
        :title="t('The spectrum around here again and again, to point the dish by hand')"
        @click="openLive"
      />
      <Button
        v-if="pickMux && pickMux.enabled !== -1"
        size="small"
        text
        class="bs-mux-ignore"
        :label="t('Ignore the mux')"
        :disabled="muxBusy"
        :title="t('It stays known: neither a NIT nor a blindscan makes it again. Its services go.')"
        @click="ignoreMux"
      />
      <Button
        v-if="pickMux"
        size="small"
        text
        severity="danger"
        class="bs-mux-delete"
        :label="t('Delete the mux')"
        :disabled="muxBusy"
        :title="t('With its sub-muxes and services. A scan that finds it again makes it new.')"
        @click="deleteMux"
      />
      <Button size="small" text :label="t('Close')" @click="pick = null" />
      <span v-if="tuneProblem" class="bs-status--err bs-tune-problem">{{ tuneProblem }}</span>
    </div>
    <div v-if="detail" class="bs-detail">
      <div class="bs-detail-head">
        <Loader2
          v-if="detail.loading"
          :size="14"
          :stroke-width="2"
          class="bs-spin"
          aria-hidden="true"
        />
        <strong>{{ detailRow?.name ?? (detail.uuid ? t('Mux') : detail.label) }}</strong>
        <span v-if="detailRow" class="bs-muted">{{ detailHead(detailRow) }}</span>
        <span v-else-if="!detail.loading && detail.uuid" class="bs-muted">{{
          t('the mux is gone')
        }}</span>
        <Button
          size="small"
          text
          class="bs-detail-close"
          :label="t('Close')"
          @click="detail = null"
        />
      </div>
      <div v-if="detail.error" class="bs-status--err">{{ detail.error }}</div>
      <div v-if="detail.content" class="bs-content">
        <div class="bs-muted">{{ t('What the scan got') }}</div>
        <div v-for="(ln, i) in detailContent" :key="i" class="bs-content-line">
          {{ ln }}
        </div>
      </div>
      <div v-if="detailProbing" class="bs-muted">
        <Loader2 :size="12" :stroke-width="2" class="bs-spin" aria-hidden="true" />
        {{ t('The stages are still looking at it') }}
      </div>
      <div v-if="detailFinds.length" class="bs-content">
        <div class="bs-muted">{{ t('What the stages found in it') }}</div>
        <div
          v-for="f in detailFinds"
          :key="f.key"
          class="bs-content-line"
          :style="{ paddingLeft: `${f.depth * 16}px` }"
        >
          {{ f.text }}
        </div>
      </div>
      <div
        v-if="detail.uuid && !detail.loading && !detail.error && !detailServices.length"
        class="bs-muted"
      >
        {{ t('No services') }}
      </div>
      <div v-if="detailServices.length" class="bs-services-wrap">
        <table class="bs-services">
          <thead>
            <tr>
              <th>{{ t('Service') }}</th>
              <th>{{ t('Type') }}</th>
              <th>SID</th>
              <th v-if="detailSubs.length">{{ t('Sub-mux') }}</th>
              <th>{{ t('Provider') }}</th>
              <th>{{ t('Encrypted') }}</th>
              <th>{{ t('Channel') }}</th>
            </tr>
          </thead>
          <tbody>
            <tr v-for="sv in detailServices" :key="sv.uuid">
              <td>{{ sv.svcname || t('(no name)') }}</td>
              <td :title="serviceTypeTitle(sv)">{{ serviceKindName(sv) }}</td>
              <td class="bs-num">{{ sv.sid }}</td>
              <td v-if="detailSubs.length">
                {{ sv.multiplex_uuid === detail.uuid ? '' : subMuxName(sv.multiplex_uuid) }}
              </td>
              <td>{{ sv.provider }}</td>
              <td>
                <template v-if="sv.encrypted">
                  <Lock :size="12" :stroke-width="2" class="bs-lock" />
                  {{ caidList(sv.caid) }}
                </template>
              </td>
              <td>{{ sv.channel?.length ? t('yes') : '' }}</td>
            </tr>
          </tbody>
        </table>
      </div>
    </div>
    <div v-if="tuneList.length" class="bs-tunes-head">
      <Loader2
        v-if="tunesRunning"
        :size="14"
        :stroke-width="2"
        class="bs-spin"
        aria-hidden="true"
      />
      {{ tuneSummary }}
    </div>
    <ul v-if="tuneList.length" class="bs-tunes">
      <li v-for="[k, s] in tuneList" :key="k" :class="`bs-tune--${s.state}`">
        <Loader2
          v-if="s.state === 'scanning' || s.probing"
          :size="12"
          :stroke-width="2"
          class="bs-spin"
          aria-hidden="true"
        />
        <button
          v-if="s.mux || s.content"
          type="button"
          class="bs-link"
          :title="s.mux ? t('Show the services') : t('Show what the scan got')"
          @click="showTune(s)"
        >
          {{ s.text }}
        </button>
        <template v-else>{{ s.text }}</template>
      </li>
    </ul>
  </Dialog>
</template>

<style scoped>
.bs-bar {
  display: flex;
  flex-wrap: wrap;
  align-items: flex-end;
  gap: var(--tvh-space-3, 12px);
  margin-bottom: var(--tvh-space-2, 8px);
}
.bs-bar--small {
  align-items: center;
}
.bs-field {
  display: flex;
  flex-direction: column;
  gap: 2px;
  font-size: var(--tvh-text-sm, 0.85rem);
  color: var(--tvh-text-muted);
}
.bs-field input,
.bs-field select {
  width: 9em;
  padding: 3px 6px;
  border: 1px solid var(--tvh-border);
  border-radius: var(--tvh-radius-sm, 4px);
  background: var(--tvh-bg-surface);
  color: var(--tvh-text);
  font: inherit;
}
.bs-status {
  display: inline-flex;
  align-items: center;
  gap: 6px;
  font-size: var(--tvh-text-sm, 0.85rem);
  color: var(--tvh-text-muted);
}
/* running: a blindscan or a tune */
.bs-spin {
  flex: none;
  vertical-align: -2px;
  animation: bs-spin 1.2s linear infinite;
}
@keyframes bs-spin {
  from {
    transform: rotate(0deg);
  }
  to {
    transform: rotate(360deg);
  }
}
@media (prefers-reduced-motion: reduce) {
  .bs-spin {
    animation: none;
  }
}
.bs-progress {
  height: 3px;
  margin: 0 0 var(--tvh-space-2, 8px);
  overflow: hidden;
  border-radius: 2px;
  background: var(--tvh-border);
}
.bs-progress__fill {
  height: 100%;
  background: var(--tvh-primary);
  transition: width 0.4s ease;
}
/* the spectrum shown is the one before: a new one is being taken */
.bs-graph--stale {
  opacity: 0.55;
}
.bs-status--err {
  color: var(--tvh-error);
}
.bs-graph {
  width: 100%;
  height: auto;
  display: block;
  user-select: none;
  touch-action: none;
  cursor: crosshair;
  background: var(--tvh-bg-surface);
  border: 1px solid var(--tvh-border);
  border-radius: var(--tvh-radius-sm, 4px);
}
.bs-axis text,
.bs-lane-label {
  font-size: var(--tvh-text-xs, 0.6875rem);
  fill: var(--tvh-text-muted);
}
.bs-unit {
  font-style: italic;
}
.bs-grid {
  stroke: var(--tvh-border);
  stroke-width: 0.5;
}
.bs-curve {
  fill: none;
  stroke-width: 1;
  vector-effect: non-scaling-stroke;
}
.bs-curve--H {
  stroke: var(--tvh-primary);
}
.bs-curve--V {
  stroke: var(--tvh-warning);
}
/* the labels of the lanes name the colours of the polarisations */
.bs-lane-label--H {
  fill: var(--tvh-primary);
}
.bs-lane-label--V {
  fill: var(--tvh-warning-text, var(--tvh-warning));
}
.bs-noise {
  stroke: var(--tvh-text-muted, currentColor);
  stroke-width: 0.8;
  stroke-dasharray: 4 3;
  opacity: 0.6;
}
.bs-mux--ok {
  fill: var(--tvh-success);
}
.bs-mux--locked {
  fill: var(--tvh-warning);
  opacity: 0.8;
}
.bs-mux--fail {
  fill: var(--tvh-error);
  opacity: 0.6;
}
.bs-mux--ignore {
  fill: var(--tvh-text-muted);
  opacity: 0.3;
}
.bs-mux--none {
  fill: var(--tvh-text-muted);
  opacity: 0.6;
}
.bs-mux--off {
  fill: url(#bs-hatch);
  stroke: var(--tvh-text-muted);
  stroke-width: 0.5;
}
.bs-hatch-line {
  stroke: var(--tvh-text-muted);
  stroke-width: 2;
}
.bs-found--H.bs-found--new {
  fill: var(--tvh-primary);
}
.bs-found--V.bs-found--new {
  fill: var(--tvh-warning);
}
.bs-found--known {
  fill: none;
  stroke-width: 1;
}
.bs-found--H.bs-found--known {
  stroke: var(--tvh-primary);
}
.bs-found--V.bs-found--known {
  stroke: var(--tvh-warning);
}
.bs-mux,
.bs-found {
  cursor: pointer;
}
.bs-pick {
  stroke: var(--tvh-text);
  stroke-width: 1;
  stroke-dasharray: 3 2;
  pointer-events: none;
}
.bs-pick-panel {
  display: flex;
  flex-wrap: wrap;
  align-items: flex-end;
  gap: var(--tvh-space-3, 12px);
  margin-top: var(--tvh-space-2, 8px);
  padding: var(--tvh-space-2, 8px);
  border: 1px solid var(--tvh-border);
  border-radius: var(--tvh-radius-sm, 4px);
}
.bs-pick-info {
  flex-basis: 100%;
  font-size: var(--tvh-text-sm, 0.85rem);
}
.bs-check {
  display: inline-flex;
  align-items: center;
  gap: 4px;
  font-size: var(--tvh-text-sm, 0.85rem);
}
.bs-muted {
  color: var(--tvh-text-muted);
}
.bs-detail {
  margin-top: var(--tvh-space-2, 8px);
  padding: var(--tvh-space-2, 8px);
  border: 1px solid var(--tvh-border);
  border-radius: var(--tvh-radius-sm, 4px);
  font-size: var(--tvh-text-sm, 0.85rem);
}
.bs-detail-head {
  display: flex;
  flex-wrap: wrap;
  align-items: center;
  gap: 6px 10px;
  margin-bottom: var(--tvh-space-1, 4px);
}
.bs-detail-close {
  margin-left: auto;
}
.bs-content {
  margin: var(--tvh-space-1, 4px) 0;
  max-height: 12em;
  overflow-y: auto;
}
.bs-content-line {
  font-variant-numeric: tabular-nums;
  white-space: pre;
}
.bs-services-wrap {
  max-height: 16em;
  overflow-y: auto;
  margin-top: var(--tvh-space-1, 4px);
}
.bs-services {
  width: 100%;
  border-collapse: collapse;
}
.bs-services th {
  position: sticky;
  top: 0;
  background: var(--tvh-bg-surface);
  text-align: left;
  font-weight: 600;
  color: var(--tvh-text-muted);
}
.bs-services th,
.bs-services td {
  padding: 2px 8px 2px 0;
  border-bottom: 1px solid var(--tvh-border);
  white-space: nowrap;
}
.bs-num {
  text-align: right;
  font-variant-numeric: tabular-nums;
}
.bs-lock {
  vertical-align: -1px;
}
/* a tune that locked: what it found, by a click */
.bs-new-carriers {
  margin-bottom: var(--tvh-space-2, 8px);
  font-size: var(--tvh-text-sm, 0.85rem);
}
.bs-new-carriers ul {
  max-height: 12em;
  margin: 4px 0 0;
  padding-left: 1.2em;
  overflow-y: auto;
}
.bs-link {
  padding: 0;
  border: 0;
  background: none;
  color: inherit;
  font: inherit;
  text-align: left;
  text-decoration: underline dotted;
  text-underline-offset: 2px;
  cursor: pointer;
}
.bs-link:hover,
.bs-link:focus-visible {
  text-decoration-style: solid;
}
.bs-tunes-head {
  display: flex;
  align-items: center;
  gap: 6px;
  margin-top: var(--tvh-space-2, 8px);
  font-size: var(--tvh-text-sm, 0.85rem);
  color: var(--tvh-text-muted);
}
.bs-tunes {
  max-height: 9em;
  overflow-y: auto;
  margin: var(--tvh-space-1, 4px) 0 0;
  padding-left: 1.2em;
  font-size: var(--tvh-text-sm, 0.85rem);
}
.bs-tune--ok {
  color: var(--tvh-success);
}
.bs-tried {
  stroke: var(--tvh-bg-surface);
  stroke-width: 1.2;
  fill: var(--tvh-text-muted);
}
.bs-tried--ok {
  fill: var(--tvh-success);
}
.bs-tried--nodata {
  fill: var(--tvh-warning);
}
.bs-tried--fail {
  fill: var(--tvh-error);
}
.bs-tune--nodata {
  color: var(--tvh-warning-text, var(--tvh-warning));
}
.bs-tune--fail {
  color: var(--tvh-error);
}
</style>
