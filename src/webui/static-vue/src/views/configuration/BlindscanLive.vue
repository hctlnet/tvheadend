<!--
  SPDX-License-Identifier: GPL-3.0-or-later
  Copyright (C) 2026 Tvheadend contributors
-->
<script setup lang="ts">
/*
 * BlindscanLive — the live view of a blindscan, to point a dish by hand:
 * the spectrum of a narrow window again and again
 * (`mpegts/network/blindscan_live`, each sweep a Comet message
 * "blindscan_live"). The dish stays where it stands while it runs; where it
 * stands is not known to the server afterwards (the next tune sends it to
 * its position). A second tuner of the RF input may lock to a carrier of
 * the window meanwhile and tell its C/N and level with each sweep. The
 * server ends the view when the page has not asked for it for 15 s: the
 * page asks every 5 s while it runs, and stops it when it closes.
 *
 * Levels are the driver's (dB, not calibrated); "above the floor" is above
 * the noise floor of the network's last blindscan at the window, else above
 * the 10th percentile of the window.
 */

import { computed, onBeforeUnmount, ref, shallowRef, watch } from 'vue'
import Button from 'primevue/button'
import { apiCall } from '@/api/client'
import { cometClient } from '@/api/comet'
import { useI18n } from '@/composables/useI18n'
import { apiErrorMessage } from '@/utils/apiErrorMessage'
import {
  bandMean,
  esn0FromAbove,
  holdMerge,
  interpolate,
  sweepFloor,
  liveP10,
  livePeak,
  ticks,
  type BlindscanPol,
  type LiveLock,
  type LiveSweep,
  type Pol,
} from './blindscan'

const { t } = useI18n()

interface Props {
  networkUuid: string
  /* where the window is first, and its polarisation */
  freqMhz: number
  pol: Pol
  /* the symbol rate of the carrier there (symbols/s), 0 none known */
  srHz: number
  /* the polarisation of the network's last blindscan (levels and floor in
   * 0.01 dB of the driver), drawn grey for comparison */
  reference: BlindscanPol | null
}
const props = defineProps<Props>()
const emit = defineEmits<{ close: [] }>()

const SPANS = [10, 20, 40, 60, 100, 200]
const PING_MS = 5000
const BUCKETS = 500

/* a window a bit wider than the carrier when the last blindscan tells the
 * noise floor there, else some three times as wide: noise on both sides.
 * (A sweep takes some 0.35 s and 14 ms a MHz) */
function spanFor(srHz: number, floorKnown: boolean): number {
  const want = (srHz / 1e6) * 1.35 * (floorKnown ? 1.2 : 3)
  return SPANS.find((s) => s >= want) ?? SPANS[SPANS.length - 1]
}

const centerMhz = ref(Number(props.freqMhz.toFixed(3)))
const spanMhz = ref(props.srHz ? spanFor(props.srHz, !!props.reference?.floor?.length) : 20)
const pol = ref<Pol>(props.pol)
const running = ref(false)
const status = ref('')
const failed = ref(false)
const sweep = shallowRef<LiveSweep | null>(null)
const hold = shallowRef<number[] | null>(null)
const showHold = ref(true)
/* the best above the floor since the window was set (or reset), and when */
const best = ref<number | null>(null)
const lock = shallowRef<LiveLock | null>(null)
const lockSrK = ref(props.srHz ? Math.round(props.srHz / 1000) : 27500)
const lockFreqMhz = ref(Number(props.freqMhz.toFixed(3)))
const bestCnr = ref<number | null>(null)
let pingTimer: number | undefined
let askTimer: number | undefined
let disposed = false

const lo = computed(() => (centerMhz.value - spanMhz.value / 2) * 1000)
const hi = computed(() => (centerMhz.value + spanMhz.value / 2) * 1000)

function windowArgs() {
  return {
    uuid: props.networkUuid,
    freq: Math.round(centerMhz.value * 1000),
    span: Math.round(spanMhz.value * 1000),
    pol: pol.value,
  }
}

const windowProblem = computed(() => {
  const c = centerMhz.value as unknown
  if (typeof c !== 'number' || !Number.isFinite(c) || c < 1000 || c > 30000)
    return t('The middle must be a frequency in MHz')
  return ''
})

async function ask(extra: Record<string, unknown> = {}): Promise<boolean> {
  if (windowProblem.value) return false
  try {
    const r = await apiCall<{ started?: boolean; error?: string }>(
      'mpegts/network/blindscan_live',
      {
        ...windowArgs(),
        ...extra,
      }
    )
    if (disposed) return false
    if (!r.started) {
      failed.value = true
      status.value = r.error ?? t('The live view did not start')
      stopTimers()
      running.value = false
      return false
    }
    return true
  } catch (e) {
    if (disposed) return false
    failed.value = true
    status.value = `${t('The live view failed')}: ${apiErrorMessage(e)}`
    return false
  }
}

function stopTimers() {
  window.clearInterval(pingTimer)
  window.clearTimeout(askTimer)
  pingTimer = undefined
}

async function start() {
  failed.value = false
  status.value = t('Starting…')
  resetHold()
  running.value = true
  if (!(await ask())) return
  window.clearInterval(pingTimer)
  pingTimer = window.setInterval(() => void ask(), PING_MS)
}

async function stop() {
  stopTimers()
  if (!running.value) return
  running.value = false
  try {
    await apiCall('mpegts/network/blindscan_stop', { uuid: props.networkUuid })
  } catch {
    /* (it ends by itself after 15 s) */
  }
}

/* another window: asked for at once (a little later while typing) */
watch([centerMhz, spanMhz, pol], () => {
  resetHold()
  if (!running.value) return
  window.clearTimeout(askTimer)
  askTimer = window.setTimeout(() => void ask(), 300)
})

function resetHold() {
  hold.value = null
  best.value = null
  bestCnr.value = null
}

async function lockOn() {
  const f = Math.round(lockFreqMhz.value * 1000)
  const sr = Math.round(lockSrK.value * 1000)
  bestCnr.value = null
  await ask({ lock: 1, lock_freq: f, lock_sr: sr })
}

async function lockOff() {
  await ask({ lock: 1, lock_freq: 0 })
  lock.value = null
}

const cometOff = cometClient.on('blindscan_live', (m) => {
  const msg = m as unknown as LiveSweep
  if (disposed || msg.uuid !== props.networkUuid) return
  if (msg.state !== 'running') {
    stopTimers()
    running.value = false
    failed.value = msg.state === 'failed'
    status.value =
      msg.state === 'cancelled'
        ? t('Stopped')
        : `${msg.state === 'failed' ? t('Failed') : t('Ended')}${msg.error ? `: ${msg.error}` : ''}`
    return
  }
  if (!running.value) return
  lock.value = msg.lock ?? null
  const c = msg.lock?.cnr
  if (msg.lock?.state === 'locked' && typeof c === 'number')
    bestCnr.value = bestCnr.value === null ? c : Math.max(bestCnr.value, c)
  if (!msg.freq || !msg.level) return
  /* (a sweep of the window asked for before: not mixed in) */
  if (
    msg.center !== Math.round(centerMhz.value * 1000) ||
    msg.span !== Math.round(spanMhz.value * 1000)
  )
    return
  sweep.value = msg
  status.value = t('{0} ms a sweep, {1}', String(msg.ms ?? ''), msg.frontend ?? '')
  hold.value = holdMerge(hold.value, msg.freq, msg.level, lo.value, hi.value, BUCKETS)
  const a = above.value
  if (a !== null) best.value = best.value === null ? a : Math.max(best.value, a)
})

onBeforeUnmount(() => {
  disposed = true
  cometOff()
  void stop()
})

/* ---- what a sweep says ---- */

const peak = computed(() => {
  const s = sweep.value
  return s?.freq && s.level ? livePeak(s.freq, s.level) : null
})
/* the noise floor: the last blindscan's at the middle, else the window's */
const floorRef = computed(() => {
  const r = props.reference
  if (!r?.floor_freq?.length || !r.floor?.length) return null
  return interpolate(r.floor_freq, r.floor, centerMhz.value * 1000)
})
const floor = computed(
  () => floorRef.value ?? (sweep.value?.level ? liveP10(sweep.value.level) : null)
)
/* the carrier of the fields below the readings: its mean level (the
 * middle 80 % of its symbol rate), else the peak of the window */
const carrierLevel = computed(() => {
  const s = sweep.value
  const f0 = lockFreqMhz.value * 1000
  const half = lockSrK.value * 0.4
  if (!s?.freq || !s.level || !Number.isFinite(f0) || !(half > 0)) return null
  return bandMean(s.freq, s.level, f0, half)
})
const above = computed(() => {
  const l = carrierLevel.value ?? peak.value?.level
  return typeof l === 'number' && floor.value !== null ? (l - floor.value) / 100 : null
})
/* the C/N of the carrier by the spectrum - without a lock (of a carrier
 * with its symbol rate: its mean level, not a peak), above the floor of the
 * same sweep: the floor of the last blindscan is of other levels (they are
 * the driver's, as its gain was then) */
const floorNow = computed(() => {
  const s = sweep.value
  return s?.freq && s.level ? sweepFloor(s.freq, s.level) : null
})
const cnSpectrum = computed(() =>
  carrierLevel.value !== null && floorNow.value !== null
    ? esn0FromAbove((carrierLevel.value - floorNow.value) / 100)
    : null
)
/* another carrier: its best anew */
watch([lockFreqMhz, lockSrK], () => (best.value = null))

/* ---- the graph ---- */

const W = 1000
const H = 240
const X0 = 50
const X1 = W - 10
const Y0 = 10
const Y1 = H - 26

/* the level range: what is shown widens, it does not jump with each sweep */
const range = ref<[number, number] | null>(null)
watch([sweep, floor], () => {
  const s = sweep.value
  if (!s?.level?.length) return
  let mn = Math.min(...s.level)
  let mx = Math.max(...s.level)
  if (floor.value !== null) mn = Math.min(mn, floor.value)
  mn -= 200
  mx += 200
  const r = range.value
  range.value = r ? [Math.min(r[0], mn), Math.max(r[1], mx)] : [mn, mx]
})
watch([centerMhz, spanMhz, pol], () => (range.value = null))

function x(f: number): number {
  return X0 + ((f - lo.value) / (hi.value - lo.value)) * (X1 - X0)
}
function y(l: number): number {
  const r = range.value ?? [-9000, -5000]
  return Y1 - ((l - r[0]) / (r[1] - r[0])) * (Y1 - Y0)
}
function line(freq: number[], level: number[]): string {
  const out: string[] = []
  for (let i = 0; i < freq.length; i++) {
    if (freq[i] < lo.value || freq[i] > hi.value || !Number.isFinite(level[i])) continue
    out.push(`${x(freq[i]).toFixed(1)},${y(level[i]).toFixed(1)}`)
  }
  return out.join(' ')
}
const livePoints = computed(() =>
  sweep.value?.freq && sweep.value.level ? line(sweep.value.freq, sweep.value.level) : ''
)
const holdPoints = computed(() => {
  const h = hold.value
  if (!h || !showHold.value) return ''
  const w = (hi.value - lo.value) / h.length
  return line(
    h.map((_, i) => lo.value + (i + 0.5) * w),
    h
  )
})
const refPoints = computed(() => {
  const r = props.reference
  return r && r.freq && r.level && pol.value === props.pol ? line(r.freq, r.level) : ''
})
const xTicks = computed(() => ticks(lo.value / 1000, hi.value / 1000, 8))
const yTicks = computed(() => {
  const r = range.value
  return r ? ticks(r[0] / 100, r[1] / 100, 6) : []
})
/* the carrier of the second tuner: its band */
const lockBand = computed(() => {
  const l = lock.value
  if (!l?.freq || !l.sr || l.state === 'off') return null
  const half = (l.sr / 1000) * 0.675
  const a = Math.max(X0, x(l.freq - half))
  const b = Math.min(X1, x(l.freq + half))
  return b > a ? { x: a, w: b - a, mid: x(l.freq) } : null
})

/* a click in the graph: the middle there */
const svgEl = ref<SVGSVGElement | null>(null)
function onClick(ev: MouseEvent) {
  const el = svgEl.value
  if (!el) return
  const rect = el.getBoundingClientRect()
  const px = ((ev.clientX - rect.left) / rect.width) * W
  if (px < X0 || px > X1) return
  const f = lo.value + ((px - X0) / (X1 - X0)) * (hi.value - lo.value)
  centerMhz.value = Number((f / 1000).toFixed(3))
}

const lockText = computed(() => {
  const l = lock.value
  if (!l) return ''
  switch (l.state) {
    case 'waiting':
      return t('waiting for the RF input')
    case 'searching':
      return t('searching')
    case 'locked':
      return t('locked')
    case 'lost':
      return t('lock lost, searching again')
    case 'failed':
      return `${t('failed')}: ${l.error ?? ''}`
    default:
      return t('off')
  }
})
function db(v: number | null | undefined, unit = 'dB'): string {
  return typeof v === 'number' ? `${(v / 100).toFixed(1)} ${unit}` : '–'
}
</script>

<template>
  <div class="bsl">
    <div class="bsl-bar">
      <strong class="bsl-title">{{ t('Live view') }}</strong>
      <label class="bsl-field">
        <span>{{ t('Middle (MHz)') }}</span>
        <input v-model.number="centerMhz" type="number" step="0.1" />
      </label>
      <label class="bsl-field">
        <span>{{ t('Width (MHz)') }}</span>
        <select v-model.number="spanMhz">
          <option v-for="s in SPANS" :key="s" :value="s">{{ s }}</option>
        </select>
      </label>
      <label class="bsl-field">
        <span>{{ t('Polarisation') }}</span>
        <select v-model="pol">
          <option value="H">H</option>
          <option value="V">V</option>
        </select>
      </label>
      <Button
        v-if="!running"
        size="small"
        :label="t('Start')"
        :disabled="!!windowProblem"
        :title="windowProblem || undefined"
        @click="start"
      />
      <Button v-else size="small" severity="secondary" :label="t('Stop')" @click="stop" />
      <label class="bsl-check">
        <input v-model="showHold" type="checkbox" />
        {{ t('Max hold') }}
      </label>
      <Button size="small" text :label="t('Reset')" @click="resetHold" />
      <Button size="small" text :label="t('Close')" @click="emit('close')" />
    </div>
    <p class="bsl-note">
      {{
        t(
          'The dish stays where it stands while the live view runs. Afterwards its position is not known: the next tune sends it to the position of its element.'
        )
      }}
    </p>

    <div class="bsl-read">
      <div class="bsl-big">
        <span class="bsl-big-label">{{
          carrierLevel !== null ? t('Carrier above the floor') : t('Peak above the floor')
        }}</span>
        <span class="bsl-big-value">{{ above !== null ? `${above.toFixed(1)} dB` : '–' }}</span>
        <span class="bsl-big-sub">
          {{ t('best') }} {{ best !== null ? `${best.toFixed(1)} dB` : '–' }} ·
          <template v-if="carrierLevel !== null"
            >{{ t('carrier') }} {{ db(carrierLevel) }} ·
          </template>
          {{ t('peak') }}
          {{ db(peak?.level) }} {{ peak ? `@ ${(peak.freq / 1000).toFixed(2)} MHz` : '' }} ·
          {{
            floorRef !== null ? t('floor of the last blindscan') : t('floor: 10 % of the window')
          }}
          {{ db(floor) }}
        </span>
      </div>
      <div class="bsl-big">
        <span class="bsl-big-label">{{ t('C/N by the spectrum') }}</span>
        <span class="bsl-big-value">{{
          cnSpectrum !== null ? `≈ ${cnSpectrum.toFixed(1)} dB` : '–'
        }}</span>
        <span class="bsl-big-sub">
          {{ t('the carrier above the deepest 2 MHz of this sweep') }} {{ db(floorNow) }},
          {{ t('without a lock') }}<br />{{
            t('a floor between carriers is too high: then it is too low')
          }}
        </span>
      </div>
      <div class="bsl-big">
        <span class="bsl-big-label">{{ t('Second tuner: C/N') }}</span>
        <span class="bsl-big-value" :class="{ 'bsl-dim': lock?.state !== 'locked' }">{{
          lock?.state === 'locked' ? db(lock.cnr) : '–'
        }}</span>
        <span class="bsl-big-sub">
          <template v-if="lock">
            {{ lockText }} · {{ t('best') }} {{ db(bestCnr) }} · {{ t('level') }}
            {{ db(lock.level, 'dBm') }}
            <template v-if="lock.found">
              · {{ lock.found }}, {{ Math.round((lock.found_sr ?? 0) / 1000) }} kS/s @
              {{ ((lock.found_freq ?? 0) / 1000).toFixed(3) }} MHz</template
            >
            <br /><span class="bsl-tuner">{{ lock.tuner }}</span>
          </template>
          <template v-else>{{ t('not locking') }}</template>
        </span>
      </div>
    </div>

    <div class="bsl-bar bsl-bar--lock">
      <label class="bsl-field">
        <span>{{ t('Carrier (MHz)') }}</span>
        <input v-model.number="lockFreqMhz" type="number" step="0.001" />
      </label>
      <label class="bsl-field">
        <span>{{ t('Symbol rate (kS/s)') }}</span>
        <input v-model.number="lockSrK" type="number" min="100" max="100000" step="1" />
      </label>
      <Button
        size="small"
        :label="lock && lock.state !== 'off' ? t('Lock again') : t('Lock on a second tuner')"
        :disabled="!running"
        @click="lockOn"
      />
      <Button
        v-if="lock && lock.state !== 'off'"
        size="small"
        text
        :label="t('Lock off')"
        @click="lockOff"
      />
      <Button
        size="small"
        text
        :label="t('Middle of the window')"
        @click="lockFreqMhz = centerMhz"
      />
    </div>

    <svg
      ref="svgEl"
      class="bsl-graph"
      :viewBox="`0 0 ${W} ${H}`"
      role="img"
      :aria-label="t('Live spectrum')"
      @click="onClick"
    >
      <g class="bsl-axis">
        <template v-for="v in yTicks" :key="`y${v}`">
          <line :x1="X0" :x2="X1" :y1="y(v * 100)" :y2="y(v * 100)" class="bsl-grid" />
          <text :x="X0 - 6" :y="y(v * 100) + 4" text-anchor="end">{{ v }}</text>
        </template>
        <template v-for="v in xTicks" :key="`x${v}`">
          <line :x1="x(v * 1000)" :x2="x(v * 1000)" :y1="Y0" :y2="Y1" class="bsl-grid" />
          <text :x="x(v * 1000)" :y="Y1 + 16" text-anchor="middle">{{ v }}</text>
        </template>
        <text :x="X0 + 4" :y="Y0 + 10" class="bsl-unit">{{ t('dB (driver)') }}</text>
      </g>
      <rect
        v-if="lockBand"
        :x="lockBand.x"
        :y="Y0"
        :width="lockBand.w"
        :height="Y1 - Y0"
        class="bsl-lockband"
      />
      <line
        v-if="floor !== null && range"
        :x1="X0"
        :x2="X1"
        :y1="y(floor)"
        :y2="y(floor)"
        class="bsl-floor"
      />
      <polyline v-if="refPoints" :points="refPoints" class="bsl-ref" />
      <polyline v-if="holdPoints" :points="holdPoints" class="bsl-hold" />
      <polyline v-if="livePoints" :points="livePoints" :class="`bsl-live bsl-live--${pol}`" />
      <line
        v-if="peak && range"
        :x1="x(peak.freq)"
        :x2="x(peak.freq)"
        :y1="y(peak.level) - 8"
        :y2="y(peak.level) - 2"
        class="bsl-peak"
      />
    </svg>
    <div class="bsl-legend">
      <span class="bsl-key bsl-key--live" />{{ t('now') }} <span class="bsl-key bsl-key--hold" />{{
        t('max hold')
      }}
      <span class="bsl-key bsl-key--ref" />{{ t('last blindscan') }}
      <span class="bsl-key bsl-key--floor" />{{ t('noise floor') }} ·
      {{ t('click: the middle there') }}
    </div>
    <div class="bsl-status" :class="{ 'bsl-status--err': failed }">{{ status }}</div>
  </div>
</template>

<style scoped>
.bsl {
  margin: var(--tvh-space-2, 8px) 0;
  padding: var(--tvh-space-2, 8px);
  border: 1px solid var(--tvh-border);
  border-radius: var(--tvh-radius-sm, 4px);
  background: var(--tvh-bg-surface);
}
.bsl-bar {
  display: flex;
  flex-wrap: wrap;
  align-items: flex-end;
  gap: var(--tvh-space-3, 12px);
  margin-bottom: var(--tvh-space-2, 8px);
}
.bsl-title {
  align-self: center;
}
.bsl-field {
  display: flex;
  flex-direction: column;
  gap: 2px;
  font-size: var(--tvh-text-sm, 0.85rem);
  color: var(--tvh-text-muted);
}
.bsl-field input,
.bsl-field select {
  width: 8em;
  padding: 2px 4px;
  border: 1px solid var(--tvh-border);
  border-radius: var(--tvh-radius-sm, 4px);
  background: var(--tvh-bg-surface);
  color: var(--tvh-text);
}
.bsl-check {
  display: flex;
  align-items: center;
  gap: 4px;
  font-size: var(--tvh-text-sm, 0.85rem);
  color: var(--tvh-text-muted);
}
.bsl-note,
.bsl-legend,
.bsl-status {
  margin: 0 0 var(--tvh-space-2, 8px);
  font-size: var(--tvh-text-xs, 0.6875rem);
  color: var(--tvh-text-muted);
}
.bsl-status--err {
  color: var(--tvh-error);
}
.bsl-read {
  display: flex;
  flex-wrap: wrap;
  gap: var(--tvh-space-3, 12px);
  margin-bottom: var(--tvh-space-2, 8px);
}
.bsl-big {
  flex: 1 1 280px;
  display: flex;
  flex-direction: column;
  padding: var(--tvh-space-2, 8px);
  border: 1px solid var(--tvh-border);
  border-radius: var(--tvh-radius-sm, 4px);
}
.bsl-big-label {
  font-size: var(--tvh-text-sm, 0.85rem);
  color: var(--tvh-text-muted);
}
.bsl-big-value {
  font-size: 2.2rem;
  font-weight: 600;
  font-variant-numeric: tabular-nums;
  line-height: 1.2;
}
.bsl-big-sub {
  font-size: var(--tvh-text-xs, 0.6875rem);
  color: var(--tvh-text-muted);
  font-variant-numeric: tabular-nums;
}
.bsl-dim {
  color: var(--tvh-text-muted);
}
.bsl-tuner {
  opacity: 0.8;
}
.bsl-graph {
  width: 100%;
  height: auto;
  display: block;
  cursor: crosshair;
  user-select: none;
  border: 1px solid var(--tvh-border);
  border-radius: var(--tvh-radius-sm, 4px);
}
.bsl-axis text {
  font-size: var(--tvh-text-xs, 0.6875rem);
  fill: var(--tvh-text-muted);
}
.bsl-unit {
  font-style: italic;
}
.bsl-grid {
  stroke: var(--tvh-border);
  stroke-width: 0.5;
}
.bsl-live,
.bsl-hold,
.bsl-ref {
  fill: none;
  vector-effect: non-scaling-stroke;
}
.bsl-live {
  stroke-width: 1.4;
}
.bsl-live--H {
  stroke: var(--tvh-primary);
}
.bsl-live--V {
  stroke: var(--tvh-warning);
}
.bsl-hold {
  stroke: var(--tvh-success);
  stroke-width: 1;
  opacity: 0.6;
}
.bsl-ref {
  stroke: var(--tvh-text-muted);
  stroke-width: 1;
  stroke-dasharray: 3 2;
  opacity: 0.7;
}
.bsl-floor {
  stroke: var(--tvh-text-muted);
  stroke-width: 0.8;
  stroke-dasharray: 4 3;
  opacity: 0.6;
}
.bsl-lockband {
  fill: var(--tvh-success);
  opacity: 0.08;
}
.bsl-peak {
  stroke: var(--tvh-text);
  stroke-width: 1.5;
}
.bsl-legend {
  display: flex;
  flex-wrap: wrap;
  align-items: center;
  gap: 4px 10px;
  margin-top: 4px;
}
.bsl-key {
  display: inline-block;
  width: 16px;
  height: 0;
  margin-right: 4px;
  border-top: 2px solid;
  vertical-align: middle;
}
.bsl-key--live {
  border-color: var(--tvh-primary);
}
.bsl-key--hold {
  border-color: var(--tvh-success);
}
.bsl-key--ref {
  border-top-style: dashed;
  border-color: var(--tvh-text-muted);
}
.bsl-key--floor {
  border-top-style: dotted;
  border-color: var(--tvh-text-muted);
}
</style>
