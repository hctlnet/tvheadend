<!--
  SPDX-License-Identifier: GPL-3.0-or-later
  Copyright (C) 2026 Tvheadend contributors
-->
<script setup lang="ts">
/*
 * MuxAddSubMuxDialog — asks for the chain of stages and the label of a
 * sub-mux to add to a mux.
 *
 * Opened by the mux tree (DvbMuxTreeView). The first stage takes what
 * the mux gives its stages (`kind`: TS, GS, IQ); one that gives no TS
 * asks for the stage after it, until one gives a TS (a sub-mux is a TS).
 * Each stage has an address in what it takes, free text the stage checks
 * ("stream=3", "pid=4096", "239.1.2.3:1234"; empty: none). It emits the
 * chain ("stage address / stage address") and the label; the caller
 * makes the request (`decap/submux/create`) and closes it when the server
 * has taken it: while it waits (`busy`) and after a refusal (`error`) what
 * was typed in stays.
 */
import { computed, ref, useId, watch } from 'vue'
import Button from 'primevue/button'
import Dialog from 'primevue/dialog'
import { useI18n } from '@/composables/useI18n'
import { stagesFrom, type DecapStage } from '@/views/configuration/muxTree'

const props = defineProps<{
  visible: boolean
  /* the name of the mux, for the text */
  muxName: string
  /* what the mux gives its stages */
  kind: string
  /* all stages of the server */
  stages: DecapStage[]
  /* the request is on its way */
  busy?: boolean
  /* what the server said against the last one */
  error?: string
}>()

const emit = defineEmits<{
  close: []
  add: [req: { chain: string; label: string }]
}>()

const { t } = useI18n()

const baseId = useId()
const labelId = `${baseId}-label`

interface Step {
  stage: string
  address: string
}

const steps = ref<Step[]>([])
const label = ref('')

function stageOf(name: string): DecapStage | undefined {
  return props.stages.find((s) => s.name === name)
}

/* the most stages a chain has (SUBMUX_CHAIN_MAX, mpegts_submux.c) */
const CHAIN_MAX = 8

/* the stages a step can take: after the first, what the one before gives */
function optionsAt(i: number, list: Step[] = steps.value): DecapStage[] {
  const kind = i === 0 ? props.kind : stageOf(list[i - 1]?.stage ?? '')?.out
  return stagesFrom(props.stages, kind)
}

/* the steps after a change: a stage that gives no TS needs one after it
 * (a new step takes the stage when there is only one), the steps after
 * one that gives a TS go */
function fillSteps(from: Step[]): Step[] {
  const next = from.slice()
  for (let i = 0; i < CHAIN_MAX; i++) {
    if (i === next.length) {
      const opts = optionsAt(i, next)
      next.push({ stage: opts.length === 1 ? opts[0].name : '', address: '' })
    }
    const s = stageOf(next[i].stage)
    if (!s || s.out === 'TS') return next.slice(0, i + 1)
  }
  return next.slice(0, CHAIN_MAX)
}

function onStage(i: number, ev: Event): void {
  const next = steps.value.slice(0, i + 1)
  next[i] = { ...next[i], stage: (ev.target as HTMLSelectElement).value }
  steps.value = fillSteps(next)
}

function onAddress(i: number, ev: Event): void {
  const next = steps.value.slice()
  next[i] = { ...next[i], address: (ev.target as HTMLInputElement).value }
  steps.value = next
}

/* "/" parts the stages of a chain: an address has none */
function addressBad(s: Step): boolean {
  return s.address.includes('/')
}

const chain = computed(() =>
  steps.value
    .map((s) => {
      const a = s.address.trim()
      return a ? `${s.stage} ${a}` : s.stage
    })
    .join(' / '),
)

const canAdd = computed(() => {
  const last = steps.value[steps.value.length - 1]
  return (
    steps.value.length > 0 &&
    steps.value.every((s) => !!stageOf(s.stage) && !addressBad(s)) &&
    stageOf(last.stage)?.out === 'TS'
  )
})

function onAdd(): void {
  if (canAdd.value && !props.busy) emit('add', { chain: chain.value, label: label.value.trim() })
}

function stageLabel(s: DecapStage): string {
  return `${s.title} (${s.name}) — ${s.in} → ${s.out}`
}

/* each time it opens: empty */
watch(
  () => props.visible,
  (open) => {
    if (!open) return
    steps.value = fillSteps([])
    label.value = ''
  },
  { immediate: true },
)

/* the stage of a step gets the focus when the step shows */
const vFocus = { mounted: (el: HTMLElement) => el.focus() }
</script>

<template>
  <Dialog
    :visible="visible"
    :header="t('Add sub-mux')"
    modal
    :draggable="false"
    :style="{ width: '520px', maxWidth: 'calc(100vw - 32px)' }"
    @update:visible="(v) => { if (!v) emit('close') }"
  >
    <div class="mux-add-sub">
      <p class="mux-add-sub__note">
        {{ t('A sub-mux of {0}: a TS unpacked from its stream ({1}) by one stage or more.', muxName, kind) }}
      </p>
      <p v-if="!optionsAt(0).length" class="mux-add-sub__error" role="alert">
        {{ t('No stage of the server takes this stream.') }}
      </p>
      <div v-for="(s, i) in steps" :key="i" class="mux-add-sub__step">
        <div class="mux-add-sub__field">
          <label :for="`${baseId}-stage-${i}`" class="mux-add-sub__label">
            {{ i === 0 ? t('Stage') : t('then') }}
          </label>
          <select
            :id="`${baseId}-stage-${i}`"
            v-focus
            class="mux-add-sub__input mux-add-sub__stage"
            :value="s.stage"
            @change="onStage(i, $event)"
          >
            <option value="" disabled>{{ t('Pick a stage') }}</option>
            <option v-for="o in optionsAt(i)" :key="o.name" :value="o.name">{{ stageLabel(o) }}</option>
          </select>
        </div>
        <div class="mux-add-sub__field">
          <label :for="`${baseId}-address-${i}`" class="mux-add-sub__label">{{ t('Address') }}</label>
          <input
            :id="`${baseId}-address-${i}`"
            class="mux-add-sub__input mux-add-sub__address"
            :class="{ 'mux-add-sub__input--bad': addressBad(s) }"
            :placeholder="t('stream=3, pid=4096, 239.1.2.3:1234 or none')"
            :aria-invalid="addressBad(s) ? 'true' : undefined"
            :value="s.address"
            @input="onAddress(i, $event)"
            @keydown.enter.prevent="onAdd"
          />
        </div>
        <p v-if="addressBad(s)" class="mux-add-sub__error">
          {{ t('An address has no "/": it parts the stages of a chain.') }}
        </p>
      </div>
      <div class="mux-add-sub__field">
        <label :for="labelId" class="mux-add-sub__label">{{ t('Label') }}</label>
        <input
          :id="labelId"
          v-model="label"
          class="mux-add-sub__input mux-add-sub__name"
          :placeholder="t('optional: the name of the sub-mux')"
          @keydown.enter.prevent="onAdd"
        />
      </div>
      <p v-if="steps.some((s) => s.stage)" class="mux-add-sub__chain">
        {{ t('Chain:') }} <code>{{ chain }}</code>
      </p>
      <p v-if="error" class="mux-add-sub__error mux-add-sub__refused" role="alert">{{ error }}</p>
    </div>
    <template #footer>
      <Button severity="secondary" outlined size="small" @click="emit('close')">
        {{ t('Cancel') }}
      </Button>
      <Button size="small" class="mux-add-sub__add" :disabled="!canAdd || busy" @click="onAdd">
        {{ busy ? t('Adding…') : t('Add') }}
      </Button>
    </template>
  </Dialog>
</template>

<style scoped>
.mux-add-sub {
  display: flex;
  flex-direction: column;
  gap: var(--tvh-space-3);
  padding: var(--tvh-space-2) 0;
}

.mux-add-sub__note {
  margin: 0;
  color: var(--tvh-text-muted);
  font-size: var(--tvh-text-md);
}

.mux-add-sub__step {
  display: flex;
  flex-direction: column;
  gap: var(--tvh-space-2);
}

.mux-add-sub__field {
  display: flex;
  align-items: center;
  gap: var(--tvh-space-3);
}

.mux-add-sub__label {
  flex: 0 0 5rem;
  font-size: var(--tvh-text-md);
}

.mux-add-sub__input {
  flex: 1 1 auto;
  min-width: 0;
  min-height: 36px;
  padding: 6px 10px;
  background: var(--tvh-bg-page);
  color: var(--tvh-text);
  border: 1px solid var(--tvh-border);
  border-radius: var(--tvh-radius-sm);
  font: inherit;
  font-size: var(--tvh-text-md);
}

.mux-add-sub__input:focus {
  outline: 2px solid var(--tvh-primary);
  outline-offset: 1px;
}

.mux-add-sub__input--bad {
  border-color: var(--tvh-error);
}

.mux-add-sub__error {
  margin: 0;
  color: var(--tvh-error);
  font-size: var(--tvh-text-sm);
}

.mux-add-sub__chain {
  margin: 0;
  color: var(--tvh-text-muted);
  font-size: var(--tvh-text-sm);
  overflow-wrap: anywhere;
}
</style>
