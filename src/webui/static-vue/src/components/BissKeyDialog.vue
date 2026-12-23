<!--
  SPDX-License-Identifier: GPL-3.0-or-later
  Copyright (C) 2026 Tvheadend contributors
-->
<script setup lang="ts">
/*
 * BissKeyDialog — asks for the constant key (BISS) of a service.
 *
 * Opened by the mux tree (DvbMuxTreeView). The key is typed as a BISS-1
 * session word (12 hex digits) or a whole control word (16); a key the
 * server keeps is never shown, only that there is one - it can be
 * replaced or removed. It emits the key as typed (`set`) or `remove`; the
 * caller makes the request (`mpegts/service/biss`) and closes it when the
 * server has taken it: while it waits (`busy`) and after a refusal
 * (`error`) what was typed in stays.
 */
import { computed, ref, useId, watch } from 'vue'
import Button from 'primevue/button'
import Dialog from 'primevue/dialog'
import { useI18n } from '@/composables/useI18n'
import { bissKeyDigits, bissKeyState } from '@/views/configuration/bissKey'

const props = defineProps<{
  visible: boolean
  /* the name of the service, for the text */
  serviceName: string
  /* the server keeps a key for it already */
  hasKey: boolean
  /* the request is on its way */
  busy?: boolean
  /* what the server said against the last one */
  error?: string
}>()

const emit = defineEmits<{
  close: []
  set: [key: string]
  remove: []
}>()

const { t } = useI18n()

const keyId = useId()
const key = ref('')

const state = computed(() => bissKeyState(key.value))

const problem = computed(() => {
  if (state.value === 'chars') return t('A key has hex digits only (0-9, a-f).')
  if (state.value === 'length') return t('A key has 12 or 16 hex digits: {0} typed.', bissKeyDigits(key.value))
  return ''
})

function onSet(): void {
  if (state.value === 'ok' && !props.busy) emit('set', key.value.trim())
}

function onRemove(): void {
  if (props.hasKey && !props.busy) emit('remove')
}

/* each time it opens: empty (what was typed is kept nowhere) */
watch(
  () => props.visible,
  () => {
    key.value = ''
  },
  { immediate: true },
)

const vFocus = { mounted: (el: HTMLElement) => el.focus() }
</script>

<template>
  <Dialog
    :visible="visible"
    :header="t('Constant key (BISS)')"
    modal
    :draggable="false"
    :style="{ width: '520px', maxWidth: 'calc(100vw - 32px)' }"
    @update:visible="(v) => { if (!v) emit('close') }"
  >
    <div class="biss-key">
      <p class="biss-key__note">
        {{
          hasKey
            ? t('A key is kept for {0}. It is not shown: type a new one to replace it, or remove it.', serviceName)
            : t('The key {0} is descrambled with: a CA client of its own keeps it for this service.', serviceName)
        }}
      </p>
      <div class="biss-key__field">
        <label :for="keyId" class="biss-key__label">{{ t('Key') }}</label>
        <input
          :id="keyId"
          v-model="key"
          v-focus
          class="biss-key__input"
          :class="{ 'biss-key__input--bad': !!problem }"
          :placeholder="t('12 hex digits (BISS-1), or the control word of 16')"
          :aria-invalid="problem ? 'true' : undefined"
          autocomplete="off"
          autocapitalize="off"
          spellcheck="false"
          @keydown.enter.prevent="onSet"
        />
      </div>
      <p v-if="problem" class="biss-key__error biss-key__problem">{{ problem }}</p>
      <p v-if="error" class="biss-key__error biss-key__refused" role="alert">{{ error }}</p>
    </div>
    <template #footer>
      <Button
        v-if="hasKey"
        severity="danger"
        outlined
        size="small"
        class="biss-key__remove"
        :disabled="busy"
        @click="onRemove"
      >
        {{ t('Remove key') }}
      </Button>
      <Button severity="secondary" outlined size="small" @click="emit('close')">
        {{ t('Cancel') }}
      </Button>
      <Button size="small" class="biss-key__set" :disabled="state !== 'ok' || busy" @click="onSet">
        {{ busy ? t('Saving…') : hasKey ? t('Replace key') : t('Set key') }}
      </Button>
    </template>
  </Dialog>
</template>

<style scoped>
.biss-key {
  display: flex;
  flex-direction: column;
  gap: var(--tvh-space-3);
  padding: var(--tvh-space-2) 0;
}

.biss-key__note {
  margin: 0;
  color: var(--tvh-text-muted);
  font-size: var(--tvh-text-md);
}

.biss-key__field {
  display: flex;
  align-items: center;
  gap: var(--tvh-space-3);
}

.biss-key__label {
  flex: 0 0 3rem;
  font-size: var(--tvh-text-md);
}

.biss-key__input {
  flex: 1 1 auto;
  min-width: 0;
  min-height: 36px;
  padding: 6px 10px;
  background: var(--tvh-bg-page);
  color: var(--tvh-text);
  border: 1px solid var(--tvh-border);
  border-radius: var(--tvh-radius-sm);
  font-family: var(--tvh-font-mono, monospace);
  font-size: var(--tvh-text-md);
}

.biss-key__input:focus {
  outline: 2px solid var(--tvh-primary);
  outline-offset: 1px;
}

.biss-key__input--bad {
  border-color: var(--tvh-error);
}

.biss-key__error {
  margin: 0;
  color: var(--tvh-error);
  font-size: var(--tvh-text-sm);
}
</style>
