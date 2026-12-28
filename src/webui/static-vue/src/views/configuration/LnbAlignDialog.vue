<!--
  SPDX-License-Identifier: GPL-3.0-or-later
  Copyright (C) 2026 Tvheadend contributors
-->
<script setup lang="ts">
/*
 * LnbAlignDialog — aligns an LNB of a DVB-S network (Neumo driver).
 *
 * The dialog shows the reference carriers of the low and the high band with
 * their true frequencies, and the corrections that are set for the LNB. "Align"
 * has a tuner measure both carriers and sets the new corrections
 * (`mpegts/network/lnb_align`) at every satconf element that uses this LNB, so
 * one alignment covers all positions of a dish with a rotor. The server stores
 * the carriers that were found as the reference carriers of the network. If the
 * network is received with several LNBs (a fixed dish and one with a rotor),
 * the user chooses the one to align.
 */
import { computed, onBeforeUnmount, ref, shallowRef, useId, watch } from 'vue'
import Dialog from 'primevue/dialog'
import Button from 'primevue/button'
import { Loader2 } from 'lucide-vue-next'
import { apiCall } from '@/api/client'
import { cometClient } from '@/api/comet'
import { useI18n } from '@/composables/useI18n'
import { useStaleDataRecovery } from '@/composables/useStaleDataRecovery'
import { useToastNotify } from '@/composables/useToastNotify'
import { apiErrorMessage } from '@/utils/apiErrorMessage'
import {
  bandsOf,
  carriersOfBand,
  carrierText,
  choiceProblem,
  khzOf,
  mhzText,
  savedChoice,
  signedKhz,
  type AlignCarrier,
  type AlignLnb,
  type AlignRef,
  type AlignStatus,
  type RefChoice,
} from './lnbAlign'

const props = defineProps<{
  visible: boolean
  networkUuid: string | null
  networkName: string
}>()
const emit = defineEmits<{ 'update:visible': [value: boolean] }>()

const { t } = useI18n()
const toast = useToastNotify()
const lnbId = useId()

const visibleProxy = computed({
  get: () => props.visible,
  set: (v) => emit('update:visible', v),
})

const status = shallowRef<AlignStatus | null>(null)
/* the LNB chosen; '' leaves the choice to the server */
const lnbSel = ref('')
/* the reference carriers of the low and the high band, as chosen here */
const choices = ref<RefChoice[]>([])
const busy = ref(false)

const lnbs = computed(() => status.value?.lnbs ?? [])
const lnb = computed(() => lnbs.value.find((l) => l.uuid === status.value?.lnb))
const carriers = computed(() => status.value?.carriers ?? [])
const running = computed(() => status.value?.run?.state === 'running')
/* the current or last alignment, if it is one of the LNB shown */
const run = computed(() => {
  const r = status.value?.run
  return r && (r.state === 'running' || r.lnb === status.value?.lnb) ? r : undefined
})
const bands = computed(() => bandsOf(carriers.value))

/* ---- loading and updating ---- */

/* answers that belong to an earlier opening or to another LNB are dropped */
let gen = 0
let disposed = false
let pollTimer: number | undefined
const POLL_MS = 1500

async function load(fresh: boolean): Promise<void> {
  const uuid = props.networkUuid
  if (!uuid || !props.visible || disposed) return
  const g = gen
  window.clearTimeout(pollTimer)
  try {
    const r = await apiCall<AlignStatus>('mpegts/network/lnb_align_status', {
      uuid,
      lnb: lnbSel.value || undefined,
    })
    if (g !== gen || disposed) return
    status.value = r
    lnbSel.value = r.lnb ?? ''
    /* (the choice made here is kept when only the state is updated) */
    if (fresh) choices.value = [0, 1].map((b) => savedChoice(r.carriers ?? [], b))
  } catch (e) {
    if (g !== gen || disposed) return
    if (fresh) toast.error(`${t('Failed to load the LNB alignment')}: ${apiErrorMessage(e)}`)
  }
  /* (the server announces every step with a message; polling makes up for one
   * that is lost) */
  if (running.value) pollTimer = window.setTimeout(() => void load(false), POLL_MS)
}

watch(
  () => [props.visible, props.networkUuid] as const,
  () => {
    gen++
    window.clearTimeout(pollTimer)
    status.value = null
    lnbSel.value = ''
    choices.value = []
    void load(true)
  },
  { immediate: true }
)

/* another LNB may receive other carriers in its bands */
function selectLnb(uuid: string) {
  gen++
  lnbSel.value = uuid
  void load(true)
}

const cometOff = cometClient.on('lnb_align', (m) => {
  if ((m as Record<string, unknown>).uuid === props.networkUuid) void load(false)
})
useStaleDataRecovery({ refetch: () => void load(false) })
onBeforeUnmount(() => {
  disposed = true
  cometOff()
  window.clearTimeout(pollTimer)
})

/* ---- the choice ---- */

function selectCarrier(band: number, uuid: string) {
  const c = carriers.value.find((x) => x.uuid === uuid)
  choices.value[band] = c ? { mux: uuid, mhz: mhzText(c.ref ?? c.freq) } : { mux: '', mhz: '' }
}

const problem = computed(() => {
  if (!choices.value.some((c) => c.mux)) return t('No reference carrier is selected')
  for (const c of choices.value) {
    const p = choiceProblem(c, carriers.value)
    if (p === 'number') return t('The true frequency must be a number (MHz)')
    if (p === 'beside') return t('The true frequency does not match the selected transponder')
  }
  return ''
})

async function start() {
  const uuid = props.networkUuid
  if (!uuid || problem.value) return
  const [low, high] = choices.value
  const khz = (c: RefChoice) => (c.mux ? (khzOf(c.mhz) ?? undefined) : undefined)
  busy.value = true
  try {
    const r = await apiCall<{ started?: boolean; error?: string }>('mpegts/network/lnb_align', {
      uuid,
      lnb: lnbSel.value || undefined,
      low: low.mux || undefined,
      low_freq: khz(low),
      high: high.mux || undefined,
      high_freq: khz(high),
    })
    if (!r.started) toast.error(r.error ?? t('The LNB alignment did not start'))
  } catch (e) {
    toast.error(`${t('Failed to start the LNB alignment')}: ${apiErrorMessage(e)}`)
  } finally {
    busy.value = false
  }
  void load(false)
}

async function stop() {
  if (!props.networkUuid) return
  try {
    await apiCall('mpegts/network/blindscan_stop', { uuid: props.networkUuid })
  } catch (e) {
    toast.error(`${t('Failed to stop the LNB alignment')}: ${apiErrorMessage(e)}`)
  }
}

/* ---- texts ---- */

function lnbText(l: AlignLnb): string {
  return `${l.path === 'rotor' ? t('Rotor') : t('Fixed dish')}: ${l.name || l.type} (${l.tuner})`
}
function bandText(band: number): string {
  return band ? t('High band') : t('Low band')
}
function optionText(c: AlignCarrier): string {
  return c.received ? carrierText(c) : `${carrierText(c)} (${t('not received')})`
}

/* the result for the reference carrier of a band */
function refOf(band: number): AlignRef | undefined {
  return run.value?.refs.find((r) => r.band === band)
}
function refText(band: number): string {
  const r = refOf(band)
  if (!r) return ''
  if (r.state === 'found') {
    const found = t('received {0} kHz off its true frequency', signedKhz(r.dev ?? 0))
    if (run.value?.state !== 'done') return found
    const change = `${signedKhz(r.corr_old ?? 0)} → ${signedKhz(r.corr_new ?? 0)}`
    return `${found}: ${t('correction {0} kHz', change)}`
  }
  if (r.state === 'failed') return r.error ?? t('not found')
  if (!running.value) return ''
  return r.state === 'running' ? t('Measuring…') : t('Waiting…')
}

const statusText = computed(() => {
  const r = run.value
  if (!r) return ''
  if (r.state === 'running')
    return r.path === 'rotor' && r.refs.every((x) => x.state === 'waiting')
      ? t('Moving the dish to this satellite…')
      : t('Measuring the reference carriers…')
  const when = r.time ? new Date(r.time * 1000).toLocaleString() : ''
  if (r.state === 'done')
    return (r.elements ?? 0) > 1
      ? t('Aligned at {0}, correction set at {1} satconf elements', when, r.elements ?? 0)
      : t('Aligned at {0}', when)
  if (r.state === 'cancelled') return t('Stopped, nothing was changed')
  return `${t('Nothing was changed')}: ${r.error ?? ''}`
})
</script>

<template>
  <Dialog
    v-model:visible="visibleProxy"
    modal
    :draggable="false"
    :header="t('LNB alignment: {0}', networkName)"
    :style="{ width: '920px', maxWidth: 'calc(100vw - 32px)' }"
  >
    <p class="la-intro">
      {{
        t(
          'Measures how far off its true frequency a reference carrier is received in each band, and corrects the local oscillators of the LNB accordingly.'
        )
      }}
    </p>
    <p v-if="status && !lnbs.length" class="la-problem">
      {{ t('No tuner that receives this network can do this') }}
    </p>
    <template v-if="lnb">
      <div class="la-field">
        <label :for="lnbId">{{ t('LNB') }}</label>
        <select
          :id="lnbId"
          class="la-lnb"
          :value="lnb.uuid"
          :disabled="running || lnbs.length < 2"
          @change="selectLnb(($event.target as HTMLSelectElement).value)"
        >
          <option v-for="l in lnbs" :key="l.uuid" :value="l.uuid">{{ lnbText(l) }}</option>
        </select>
      </div>
      <table class="la-table">
        <thead>
          <tr>
            <th>{{ t('Band') }}</th>
            <th>{{ t('Reference carrier') }}</th>
            <th
              :title="
                t(
                  'The published frequency of the transponder, not one measured with an LNB that has not been aligned'
                )
              "
            >
              {{ t('True frequency (MHz)') }}
            </th>
            <th>{{ t('Correction (kHz)') }}</th>
          </tr>
        </thead>
        <tbody>
          <tr v-for="b in bands" :key="b" class="la-row">
            <th scope="row">
              {{ bandText(b) }}
              <small>{{ t('LO {0} MHz', lnb.lo[b] / 1000) }}</small>
            </th>
            <td>
              <select
                class="la-carrier"
                :aria-label="`${bandText(b)}: ${t('Reference carrier')}`"
                :value="choices[b]?.mux ?? ''"
                :disabled="running"
                @change="selectCarrier(b, ($event.target as HTMLSelectElement).value)"
              >
                <option value="">{{ t('None (leave this band unchanged)') }}</option>
                <option v-for="c in carriersOfBand(carriers, b)" :key="c.uuid" :value="c.uuid">
                  {{ optionText(c) }}
                </option>
              </select>
              <small
                v-if="refText(b)"
                class="la-ref"
                :class="{ 'la-problem': refOf(b)?.state === 'failed' }"
                >{{ refText(b) }}</small
              >
            </td>
            <td :data-label="t('True frequency (MHz)')">
              <input
                v-if="choices[b]?.mux"
                v-model="choices[b].mhz"
                class="la-freq"
                type="text"
                inputmode="decimal"
                :aria-label="`${bandText(b)}: ${t('True frequency (MHz)')}`"
                :disabled="running"
              />
            </td>
            <td class="la-corr" :data-label="t('Correction (kHz)')">
              {{ signedKhz(lnb.corr[b]) }}
            </td>
          </tr>
        </tbody>
      </table>
      <div class="la-bar">
        <Button
          v-if="!running"
          size="small"
          class="la-start"
          :label="t('Align')"
          :disabled="busy || !!problem"
          :title="problem || undefined"
          @click="start"
        />
        <Button
          v-else
          size="small"
          severity="danger"
          class="la-stop"
          :label="t('Stop')"
          @click="stop"
        />
        <span v-if="!running && lnb.path === 'rotor'" class="la-note">{{
          t('Moves the dish to this satellite')
        }}</span>
        <span class="la-status" :class="{ 'la-problem': run?.state === 'failed' }" role="status">
          <Loader2 v-if="running" :size="14" :stroke-width="2" class="la-spin" aria-hidden="true" />
          {{ statusText }}
        </span>
      </div>
      <p v-if="problem && choices.some((c) => c.mux)" class="la-problem">{{ problem }}</p>
    </template>
  </Dialog>
</template>

<style scoped>
.la-intro {
  margin: 0 0 var(--tvh-space-3, 12px);
  color: var(--tvh-text-muted);
}
.la-field {
  display: flex;
  align-items: center;
  gap: var(--tvh-space-2, 8px);
  margin-bottom: var(--tvh-space-3, 12px);
}
.la-field label {
  color: var(--tvh-text-muted);
}
.la-lnb,
.la-carrier,
.la-freq {
  padding: 3px 6px;
  border: 1px solid var(--tvh-border);
  border-radius: var(--tvh-radius-sm, 4px);
  background: var(--tvh-bg-surface);
  color: var(--tvh-text);
  font: inherit;
}
.la-lnb,
.la-carrier {
  max-width: 100%;
}
.la-freq {
  width: 7em;
  text-align: right;
  font-variant-numeric: tabular-nums;
}
.la-table {
  width: 100%;
  border-collapse: collapse;
}
.la-table th,
.la-table td {
  padding: 6px 8px;
  text-align: left;
  vertical-align: top;
}
.la-table thead th {
  border-bottom: 1px solid var(--tvh-border);
  font-size: var(--tvh-text-sm, 0.85rem);
  font-weight: 500;
  color: var(--tvh-text-muted);
}
.la-row small {
  display: block;
  margin-top: 2px;
  font-weight: normal;
  font-size: var(--tvh-text-sm, 0.85rem);
  color: var(--tvh-text-muted);
}
.la-corr {
  white-space: nowrap;
  font-variant-numeric: tabular-nums;
}
.la-bar {
  display: flex;
  flex-wrap: wrap;
  align-items: center;
  gap: var(--tvh-space-3, 12px);
  margin-top: var(--tvh-space-3, 12px);
}
.la-note {
  font-size: var(--tvh-text-sm, 0.85rem);
  color: var(--tvh-text-muted);
}
.la-status {
  display: inline-flex;
  align-items: center;
  gap: 6px;
}
.la-problem,
.la-row small.la-problem {
  color: var(--tvh-error);
}
.la-spin {
  animation: la-spin 1s linear infinite;
}
@keyframes la-spin {
  to {
    transform: rotate(360deg);
  }
}
/* on a narrow screen, the cells of a band are stacked and the numbers carry the
 * names of their columns */
@media (max-width: 767px) {
  .la-field {
    flex-direction: column;
    align-items: stretch;
  }
  .la-table thead {
    display: none;
  }
  .la-table,
  .la-table tbody,
  .la-row,
  .la-row > th {
    display: block;
  }
  .la-row {
    padding: 6px 0;
    border-top: 1px solid var(--tvh-border);
  }
  .la-row > td {
    display: block;
    padding-top: 0;
  }
  .la-row > td[data-label] {
    display: flex;
    align-items: center;
    justify-content: space-between;
    gap: var(--tvh-space-2, 8px);
  }
  .la-row > td[data-label]::before {
    content: attr(data-label);
    color: var(--tvh-text-muted);
  }
  .la-row > td:empty {
    display: none;
  }
  .la-carrier {
    width: 100%;
  }
}
@media (prefers-reduced-motion: reduce) {
  .la-spin {
    animation: none;
  }
}
</style>
