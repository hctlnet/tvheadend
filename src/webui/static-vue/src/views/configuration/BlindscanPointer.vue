<!--
  SPDX-License-Identifier: GPL-3.0-or-later
  Copyright (C) 2026 Tvheadend contributors
-->
<script setup lang="ts">
/*
 * BlindscanPointer — what follows the pointer over the graph of the
 * blindscan dialog: the cursor line and the rectangle of a drag (part
 * "graph", in its svg), or the frequency and the levels under the pointer
 * (part "hint"). The position comes in a holder the dialog does not read
 * itself, so a move renders this alone - not the lanes, the detail and the
 * tunes of the dialog.
 */
import type { Ref } from 'vue'

defineProps<{
  /* x of the pointer in the view box of the graph, null off it */
  at: { x: Ref<number | null> }
  part: 'graph' | 'hint'
  /* graph: where a drag started, the top and the bottom of the plot, where
   * the cursor ends */
  dragFrom?: number | null
  top?: number
  bottom?: number
  end?: number
  /* hint: the text at an x, and the one while the pointer is elsewhere */
  textAt?: (x: number) => string
  fallback?: string
}>()
</script>

<template>
  <g v-if="part === 'graph'">
    <line
      v-if="at.x.value !== null"
      :x1="at.x.value"
      :x2="at.x.value"
      :y1="top"
      :y2="end"
      class="bs-cursor"
    />
    <rect
      v-if="dragFrom !== null && dragFrom !== undefined && at.x.value !== null"
      :x="Math.min(dragFrom, at.x.value)"
      :y="top"
      :width="Math.abs(at.x.value - dragFrom)"
      :height="(bottom ?? 0) - (top ?? 0)"
      class="bs-drag"
    />
  </g>
  <span v-else class="bs-hint">{{
    at.x.value !== null && textAt ? textAt(at.x.value) : fallback
  }}</span>
</template>

<style scoped>
.bs-hint {
  font-size: var(--tvh-text-sm, 0.85rem);
  color: var(--tvh-text-muted);
  font-variant-numeric: tabular-nums;
}
.bs-cursor {
  stroke: var(--tvh-text-muted);
  stroke-width: 0.5;
  pointer-events: none;
}
.bs-drag {
  fill: var(--tvh-primary);
  opacity: 0.12;
  pointer-events: none;
}
</style>
