<!--
  SPDX-License-Identifier: GPL-3.0-or-later
  Copyright (C) 2026 Tvheadend contributors
-->
<script setup lang="ts">
/*
 * ChannelVariantsDialog — regional variants: services that carry the same
 * programme but for some regional windows (ORF 2, the German third
 * programmes) as one channel, with the variant to choose like an audio
 * track.
 *
 * The server proposes the groups: services of one mux with the same video
 * and audio PIDs. Nothing is grouped by itself: a group is ticked, its
 * names are corrected where the broadcaster uses abbreviations, and applied.
 * A service the server does not propose for a group (in another mux, with
 * other PIDs) is searched by its name and added by hand.
 */
import { computed, ref, shallowRef, watch } from 'vue'
import Dialog from 'primevue/dialog'
import Button from 'primevue/button'
import { Loader2 } from 'lucide-vue-next'
import { apiCall } from '@/api/client'
import { useI18n } from '@/composables/useI18n'
import { useToastNotify } from '@/composables/useToastNotify'
import { apiErrorMessage } from '@/utils/apiErrorMessage'
import {
  addService,
  applyConf,
  defaultName,
  groupOf,
  groupProblem,
  inChannel,
  keepEdits,
  removeService,
  sameGroup,
  setDefault,
  shownGroups,
  variantNames,
  type Group,
  type Proposal,
  type ProposalService,
} from './channelVariants'
import { useVariantServiceSearch } from './useVariantServiceSearch'

const { t, tn } = useI18n()
const toast = useToastNotify()

const props = defineProps<{ visible: boolean }>()
const emit = defineEmits<{ 'update:visible': [value: boolean] }>()

const visibleProxy = computed({
  get: () => props.visible,
  set: (v) => emit('update:visible', v),
})

const groups = ref<Group[]>([])
const currentId = ref('')
const loading = ref(false)
const applying = ref(false)
const error = shallowRef('')
/* (kept apart, because a search that works again must not clear the message of
 * the last apply) */
const searchError = shallowRef('')
const filter = ref({ text: '', network: '', unsure: false, done: false })
/* take the services out of the other channels that have them */
const move = ref(true)
const removeEmpty = ref(false)

const networks = computed(() => [...new Set(groups.value.map((g) => g.network))].sort())
const shown = computed(() => shownGroups(groups.value, filter.value))
const current = computed(() => shown.value.find((g) => g.id === currentId.value) ?? null)
/* (ticked, then hidden by a filter: not applied unseen) */
const picked = computed(() => shown.value.filter((g) => g.picked))
const names = computed(() => (current.value ? variantNames(current.value) : []))

function problemText(g: Group): string {
  switch (groupProblem(g)) {
    case 'name':
      return t('The channel needs a name')
    case 'variant':
      return t('Every service needs the name of its variant')
    case 'single':
      return t('At least two different variants are needed')
    case 'default':
      return t('One of the variants must be the default')
    default:
      return ''
  }
}
const problem = computed(() => {
  const g = picked.value.find((p) => groupProblem(p) !== '')
  return g ? `${g.name || g.services[0]?.name}: ${problemText(g)}` : ''
})

/* (an answer of a load before the last one is too late) */
let loads = 0

/* applied: the groups that are done with; what was edited in the others
 * stays (undefined: the dialog was opened, all anew) */
async function load(applied?: ReadonlySet<string>): Promise<void> {
  const mine = ++loads
  loading.value = true
  error.value = ''
  try {
    const r = await apiCall<{ entries?: Proposal[] }>('channel/variants/proposals')
    if (mine !== loads) return
    const fresh = (r.entries ?? []).map(groupOf)
    const before = groups.value.find((g) => g.id === currentId.value)
    const lost: string[] = []
    groups.value = applied ? keepEdits(fresh, groups.value, applied, lost) : fresh
    if (lost.length > 0)
      error.value = t(
        'The services have changed, so the entries for these groups are lost: {0}',
        lost.join(', ')
      )
    /* (the group that was applied with a service added by hand is another
     * one for the server now) */
    if (!current.value && before) currentId.value = sameGroup(shown.value, before)
    if (!current.value) currentId.value = shown.value[0]?.id ?? ''
  } catch (e) {
    if (mine === loads) error.value = apiErrorMessage(e)
  } finally {
    if (mine === loads) loading.value = false
  }
}

function onDefault(g: Group, ev: Event): void {
  setDefault(g, (ev.target as HTMLSelectElement).value)
}

function otherChannels(g: Group, s: ProposalService): string {
  return s.channels
    .filter((c) => c.uuid !== g.channel)
    .map((c) => c.name)
    .join(', ')
}

/* What a missing tick means for a service of an existing channel */
function unusedHint(g: Group, s: ProposalService): string {
  if (g.channel === '') return ''
  return inChannel(g, s) ? t('Leaves the channel') : t('Not in the channel')
}

/* The mux, with its network where that is not the one of the group */
function muxOf(g: Group, s: ProposalService): string {
  return s.network && s.network !== g.network ? `${s.network} · ${s.mux}` : s.mux
}

/* the search for services to add to the group by hand */
const {
  text: addText,
  found,
  more: foundMore,
  searching,
  searched,
  reset: searchReset,
} = useVariantServiceSearch({
  name: () => current.value?.name,
  onError: (e) => {
    searchError.value = apiErrorMessage(e)
  },
  onFound: () => {
    searchError.value = ''
  },
})

const foundShown = computed(() => {
  const have = new Set(current.value?.services.map((s) => s.uuid))
  return found.value.filter((s) => !have.has(s.uuid))
})

/* (what was found is for the group that was shown) */
watch(currentId, searchReset)

/* (added to be applied: the group is ticked with it) */
function onAdd(g: Group, s: ProposalService): void {
  addService(g, s)
  g.picked = true
}

async function apply(): Promise<void> {
  const list = picked.value
  if (list.length === 0 || problem.value || applying.value || loading.value) return
  applying.value = true
  error.value = ''
  const applied = new Set<string>()
  let failed = ''
  try {
    const r = await apiCall<{ uuid?: string[]; failed?: number[] }>('channel/variants/apply', {
      conf: list.map((g) => applyConf(g, move.value, removeEmpty.value)),
    })
    const bad = new Set(r.failed ?? [])
    list.forEach((g, i) => {
      if (!bad.has(i)) applied.add(g.id)
    })
    toast.success(
      tn('{0} channel has its variants now.', '{0} channels have their variants now.', applied.size)
    )
    if (bad.size > 0)
      failed = t('Some groups were not applied: a service or channel of them is gone')
  } catch (e) {
    /* nothing was applied: all stays as it was typed */
    tell(apiErrorMessage(e))
    applying.value = false
    return
  }
  /* (still applying while the new state loads: no second click sends the old one) */
  if (props.visible) await load(applied)
  applying.value = false
  if (failed) tell(error.value ? `${failed}. ${error.value}` : failed)
}

/* Shows an error of the apply in the dialog, or as a separate message if the
 * dialog has been closed in the meantime */
function tell(text: string): void {
  if (props.visible) error.value = text
  else toast.error(text)
}

/* Load the proposals when the dialog opens. When it closes, discard a load
 * that is still pending and clear the search. This watcher runs immediately
 * during setup, so it has to come after everything it uses. */
watch(
  () => props.visible,
  (v) => {
    if (v) void load()
    else {
      loads++
      searchReset()
      searchError.value = ''
    }
  },
  { immediate: true }
)
</script>

<template>
  <Dialog
    v-model:visible="visibleProxy"
    modal
    maximizable
    :draggable="false"
    :header="t('Regional variants')"
    class="channel-variants-dialog"
    :style="{ width: '1100px', maxWidth: 'calc(100vw - 32px)' }"
    :breakpoints="{ '768px': '100vw' }"
  >
    <p class="cv-intro">
      {{
        t(
          'Services of one mux with the same video and audio: the same programme but for regional windows. As variants of one channel they share its place in the list, and the one to watch is chosen like an audio track.'
        )
      }}
    </p>
    <div class="cv-bar">
      <input
        v-model="filter.text"
        type="search"
        class="cv-input cv-search"
        :placeholder="t('Search…')"
        :aria-label="t('Search…')"
      />
      <select v-model="filter.network" class="cv-input" :aria-label="t('Network')">
        <option value="">{{ t('All networks') }}</option>
        <option v-for="n in networks" :key="n" :value="n">{{ n }}</option>
      </select>
      <label
        class="cv-check"
        :title="t('Groups whose services have the same streams, but not similar names')"
      >
        <input v-model="filter.unsure" type="checkbox" class="cv-unsure" />
        {{ t('Different names too') }}
      </label>
      <label class="cv-check">
        <input v-model="filter.done" type="checkbox" class="cv-done" />
        {{ t('Channels with variants too') }}
      </label>
      <Loader2 v-if="loading || applying" :size="16" class="cv-spin" />
    </div>
    <p v-if="error" class="cv-error" role="alert">{{ error }}</p>
    <p v-if="searchError" class="cv-error cv-search-error" role="alert">{{ searchError }}</p>
    <div class="cv-panes">
      <ul class="cv-list">
        <li
          v-for="g in shown"
          :key="g.id"
          class="cv-item"
          :class="{ 'cv-item--current': g.id === currentId }"
        >
          <input
            v-model="g.picked"
            type="checkbox"
            :aria-label="t('Apply {0}', g.name)"
            @change="currentId = g.id"
          />
          <button type="button" class="cv-item__name" @click="currentId = g.id">
            <span>{{ g.name }}</span>
            <small>
              {{ g.network }} · {{ tn('{0} service', '{0} services', g.services.length) }}
              <template v-if="g.done"> · {{ t('has its variants') }}</template>
            </small>
          </button>
        </li>
        <li v-if="!loading && shown.length === 0" class="cv-empty">
          {{ t('No such services.') }}
        </li>
      </ul>
      <div v-if="current" class="cv-detail">
        <div class="cv-fields">
          <label class="cv-field">
            <span>{{ t('Channel name') }}</span>
            <input v-model="current.name" type="text" class="cv-input cv-name" />
          </label>
          <label class="cv-field">
            <span>{{ t('Channel') }}</span>
            <select v-model="current.channel" class="cv-input cv-channel">
              <option v-for="c in current.channels" :key="c.uuid" :value="c.uuid">
                {{ c.name }}
              </option>
              <option value="">{{ t('New channel') }}</option>
            </select>
          </label>
          <label class="cv-field">
            <span>{{ t('Default variant') }}</span>
            <select
              class="cv-input cv-default"
              :value="defaultName(current)"
              @change="onDefault(current, $event)"
            >
              <option v-for="n in names" :key="n" :value="n">{{ n }}</option>
            </select>
          </label>
        </div>
        <table class="cv-table">
          <thead>
            <tr>
              <th />
              <th>{{ t('Variant') }}</th>
              <th>{{ t('Service') }}</th>
              <th>{{ t('SID') }}</th>
              <th>{{ t('Mux') }}</th>
              <th>{{ t('Other channels') }}</th>
              <th />
            </tr>
          </thead>
          <tbody>
            <tr v-for="s in current.services" :key="s.uuid" :class="{ 'cv-off': !s.use }">
              <td>
                <input v-model="s.use" type="checkbox" :aria-label="t('Use {0}', s.name)" />
              </td>
              <td>
                <input
                  v-model="s.variant"
                  type="text"
                  class="cv-input cv-variant"
                  :disabled="!s.use"
                  :aria-label="t('Variant of {0}', s.name)"
                />
              </td>
              <td>{{ s.name }}</td>
              <td>{{ s.sid }}</td>
              <td>{{ muxOf(current, s) }}</td>
              <td>{{ otherChannels(current, s) }}</td>
              <td>
                <button
                  v-if="s.added"
                  type="button"
                  class="cv-link cv-remove-service"
                  :title="t('Added by hand, not applied yet')"
                  @click="removeService(current, s.uuid)"
                >
                  {{ t('Remove') }}
                </button>
                <span v-else-if="!s.use" class="cv-unused">{{ unusedHint(current, s) }}</span>
              </td>
            </tr>
          </tbody>
        </table>
        <p v-if="problemText(current)" class="cv-error">{{ problemText(current) }}</p>
        <div class="cv-add">
          <label class="cv-field">
            <span>{{ t('Add a service') }}</span>
            <input
              v-model="addText"
              type="search"
              class="cv-input cv-add-text"
              :placeholder="t('A part of its name…')"
            />
          </label>
          <Loader2 v-if="searching" :size="16" class="cv-spin" />
        </div>
        <table v-if="foundShown.length > 0" class="cv-table cv-found">
          <tbody>
            <tr v-for="s in foundShown" :key="s.uuid">
              <td>
                <button type="button" class="cv-link cv-add-service" @click="onAdd(current, s)">
                  {{ t('Add') }}
                </button>
              </td>
              <td>{{ s.name }}</td>
              <td>{{ s.sid }}</td>
              <td>{{ muxOf(current, s) }}</td>
              <td>{{ otherChannels(current, s) }}</td>
            </tr>
          </tbody>
        </table>
        <p v-else-if="searched" class="cv-empty cv-none">
          {{
            found.length > 0
              ? t('All services found are in the group already.')
              : t('No such services.')
          }}
        </p>
        <p v-if="foundMore" class="cv-hint">
          {{ t('More services have this in their name: type more of it.') }}
        </p>
      </div>
    </div>
    <template #footer>
      <div class="cv-foot">
        <label class="cv-check">
          <input v-model="move" type="checkbox" class="cv-move" />
          {{ t('Take the services out of their other channels') }}
        </label>
        <label class="cv-check">
          <input v-model="removeEmpty" type="checkbox" class="cv-remove" :disabled="!move" />
          {{ t('Delete channels left without services') }}
        </label>
        <span class="cv-space" />
        <span v-if="problem" class="cv-error">{{ problem }}</span>
        <Button :label="t('Close')" severity="secondary" text @click="visibleProxy = false" />
        <Button
          class="cv-apply"
          :label="t('Apply ({0})', picked.length)"
          :disabled="picked.length === 0 || problem !== '' || applying || loading"
          @click="apply"
        />
      </div>
    </template>
  </Dialog>
</template>

<style scoped>
.cv-intro {
  margin: 0 0 var(--tvh-space-3);
  color: var(--tvh-text-muted);
}
.cv-bar,
.cv-fields,
.cv-foot {
  display: flex;
  flex-wrap: wrap;
  align-items: center;
  gap: var(--tvh-space-3);
}
.cv-bar {
  margin-bottom: var(--tvh-space-3);
}
.cv-foot {
  width: 100%;
}
.cv-space {
  flex: 1 1 auto;
}
.cv-input {
  padding: 4px 8px;
  border: 1px solid var(--tvh-border);
  border-radius: var(--tvh-radius-sm, 4px);
  background: var(--tvh-bg-surface);
  color: var(--tvh-text);
  font: inherit;
}
.cv-check {
  display: inline-flex;
  align-items: center;
  gap: 6px;
}
.cv-error {
  color: var(--tvh-error);
}
.cv-spin {
  animation: cv-spin 1.2s linear infinite;
}
@keyframes cv-spin {
  to {
    transform: rotate(360deg);
  }
}
@media (prefers-reduced-motion: reduce) {
  .cv-spin {
    animation: none;
  }
}
.cv-panes {
  display: grid;
  grid-template-columns: minmax(220px, 300px) 1fr;
  gap: var(--tvh-space-3);
  height: min(60vh, 620px);
}
.cv-list {
  margin: 0;
  padding: 0;
  overflow-y: auto;
  list-style: none;
  border: 1px solid var(--tvh-border);
  border-radius: var(--tvh-radius-sm, 4px);
}
.cv-item {
  display: flex;
  align-items: center;
  gap: 8px;
  padding: 0 8px;
  border-bottom: 1px solid var(--tvh-border);
}
.cv-item--current {
  background: color-mix(in srgb, var(--tvh-primary) 14%, transparent);
}
.cv-item__name {
  display: flex;
  flex: 1 1 auto;
  flex-direction: column;
  min-width: 0;
  padding: 6px 0;
  border: 0;
  background: none;
  color: var(--tvh-text);
  font: inherit;
  text-align: start;
  cursor: pointer;
}
.cv-item__name small {
  color: var(--tvh-text-muted);
}
.cv-empty {
  padding: var(--tvh-space-3);
  color: var(--tvh-text-muted);
}
.cv-detail {
  min-width: 0;
  overflow: auto;
}
.cv-field {
  display: flex;
  flex-direction: column;
  gap: 2px;
  color: var(--tvh-text-muted);
}
.cv-table {
  width: 100%;
  margin-top: var(--tvh-space-3);
  border-collapse: collapse;
}
.cv-table th,
.cv-table td {
  padding: 4px 8px;
  border-bottom: 1px solid var(--tvh-border);
  text-align: start;
}
.cv-table th {
  color: var(--tvh-text-muted);
  font-weight: 500;
}
.cv-off td {
  opacity: 0.5;
}
.cv-off td:last-child {
  opacity: 1;
}
.cv-unused {
  color: var(--tvh-text-muted);
}
.cv-add {
  display: flex;
  align-items: flex-end;
  gap: var(--tvh-space-3);
  margin-top: var(--tvh-space-3);
}
.cv-add-text {
  width: min(320px, 60vw);
}
.cv-found {
  margin-top: var(--tvh-space-2, 8px);
}
.cv-link {
  padding: 0;
  border: 0;
  background: none;
  color: var(--tvh-primary);
  font: inherit;
  cursor: pointer;
}
.cv-link:hover {
  text-decoration: underline;
}
.cv-hint {
  color: var(--tvh-text-muted);
}
@media (max-width: 767px) {
  .cv-panes {
    grid-template-columns: 1fr;
    height: auto;
  }
  .cv-list {
    max-height: 35vh;
  }
}
</style>
