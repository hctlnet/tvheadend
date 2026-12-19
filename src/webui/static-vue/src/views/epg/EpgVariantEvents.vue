<!--
  SPDX-License-Identifier: GPL-3.0-or-later
  Copyright (C) 2026 Tvheadend contributors
-->
<script setup lang="ts">
/*
 * EpgVariantEvents — what the other regional variants of the channel show
 * during a programme (`epg/variants/list`: only what differs from the
 * default variant, whose schedule the EPG is). Nothing is shown for a
 * channel without variants, and at a time when all show the same.
 */
import { computed, ref, watch } from 'vue'
import { apiCall } from '@/api/client'
import { useI18n } from '@/composables/useI18n'
import { useToastNotify } from '@/composables/useToastNotify'
import { apiErrorMessage } from '@/utils/apiErrorMessage'

const fmtTimeOnly = (sec: number): string =>
  new Date(sec * 1000).toLocaleTimeString(undefined, { hour: '2-digit', minute: '2-digit' })

interface VariantEvent {
  variant: string
  start: number
  stop: number
  title?: string
  subtitle?: string
  summary?: string
  description?: string
}

const props = defineProps<{
  channelUuid?: string
  start?: number
  stop?: number
  canRecord: boolean
  /* the DVR profile, '' the default one */
  configUuid: string
}>()

const { t } = useI18n()
const toast = useToastNotify()

const events = ref<VariantEvent[]>([])
const recording = ref(false)

const shown = computed(() => {
  const { start, stop } = props
  if (typeof start !== 'number' || typeof stop !== 'number') return []
  return events.value.filter((e) => e.start < stop && e.stop > start)
})

/* (the answer for the channel before comes too late) */
let loads = 0

watch(
  () => props.channelUuid,
  async (channel) => {
    const mine = ++loads
    events.value = []
    if (!channel) return
    try {
      const r = await apiCall<{ entries?: VariantEvent[] }>('epg/variants/list', { channel })
      if (mine === loads) events.value = r.entries ?? []
    } catch {
      /* (an older server: no variants) */
    }
  },
  { immediate: true }
)

async function record(e: VariantEvent): Promise<void> {
  recording.value = true
  try {
    await apiCall('dvr/entry/create', {
      conf: {
        channel: props.channelUuid,
        variant: e.variant,
        start: e.start,
        stop: e.stop,
        disp_title: e.title ?? '',
        disp_subtitle: e.subtitle ?? '',
        config_name: props.configUuid,
      },
    })
    toast.success(t('Recording of {0} ({1}) scheduled', e.title ?? '', e.variant))
  } catch (err) {
    toast.error(`${t('Failed to schedule recording')}: ${apiErrorMessage(err)}`)
  } finally {
    recording.value = false
  }
}
</script>

<template>
  <details v-if="shown.length > 0" class="epg-variants" open>
    <summary class="epg-variants__title">{{ t('In other regions') }}</summary>
    <ul class="epg-variants__list">
      <li
        v-for="e in shown"
        :key="`${e.variant} ${e.start}`"
        class="epg-variants__item"
        :title="e.description || e.summary || undefined"
      >
        <span class="epg-variants__time">{{ fmtTimeOnly(e.start) }}–{{ fmtTimeOnly(e.stop) }}</span>
        <span class="epg-variants__name">{{ e.variant }}</span>
        <span class="epg-variants__event">
          {{ e.title }}<template v-if="e.subtitle"> · {{ e.subtitle }}</template>
        </span>
        <button
          v-if="canRecord && e.stop * 1000 > Date.now()"
          type="button"
          class="epg-variants__record"
          :disabled="recording"
          :aria-label="t('Record {0} ({1})', e.title ?? '', e.variant)"
          @click="record(e)"
        >
          {{ t('Record') }}
        </button>
      </li>
    </ul>
  </details>
</template>

<style scoped>
.epg-variants {
  padding: var(--tvh-space-3);
  border: 1px solid var(--tvh-border);
  border-radius: var(--tvh-radius-sm, 4px);
}
.epg-variants__title {
  font-weight: 600;
  cursor: pointer;
}
.epg-variants__list {
  display: grid;
  grid-template-columns: auto auto 1fr auto;
  gap: 6px 10px;
  align-items: center;
  margin: var(--tvh-space-2) 0 0;
  padding: 0;
  list-style: none;
}
.epg-variants__item {
  display: contents;
}
.epg-variants__time,
.epg-variants__name {
  color: var(--tvh-text-muted);
}
.epg-variants__event {
  min-width: 0;
  overflow-wrap: anywhere;
}
.epg-variants__record {
  padding: 2px 8px;
  border: 1px solid var(--tvh-border);
  border-radius: var(--tvh-radius-sm, 4px);
  background: var(--tvh-bg-surface);
  color: var(--tvh-text);
  font: inherit;
  cursor: pointer;
}
</style>
