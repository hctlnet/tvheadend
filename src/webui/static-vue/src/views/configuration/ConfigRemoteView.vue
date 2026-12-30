<!--
  SPDX-License-Identifier: GPL-3.0-or-later
  Copyright (C) 2026 Tvheadend contributors
-->
<script setup lang="ts">
/*
 * Configuration → Remote Control.
 *
 * The TVs that the web remote (`/remote/`) controls: add, edit, remove, choose
 * who may use them, and pair. Backed by `src/remote/remote.c`, which keeps the
 * TVs as plain records and not as idnodes, so this is a page of its own instead
 * of an IdnodeGrid.
 *
 * `remote/tv/list` has the settings (never the password or the pairing key, only
 * whether there is one), `remote/status` what the TVs are doing. The server
 * talks to a TV only while somebody asks for its status, so the page polls while
 * it is visible and stops otherwise.
 */
import { computed, onBeforeUnmount, onMounted, reactive, ref, useId } from 'vue'
import Dialog from 'primevue/dialog'
import MultiSelect from 'primevue/multiselect'
import { apiCall } from '@/api/client'
import { ApiError } from '@/api/errors'
import { useConfirmDialog } from '@/composables/useConfirmDialog'
import { useI18n } from '@/composables/useI18n'
import { useToastNotify } from '@/composables/useToastNotify'
import { serverUrl } from '@/utils/base'

const { t } = useI18n()
const toast = useToastNotify()
const confirm = useConfirmDialog()

const POLL_MS = 2000
/* where TVF listens: a Samsung uses 8080 itself */
const PORTS = { lg: 8080, samsung: 8081, tvf: 8081 }

type Kind = keyof typeof PORTS

interface RemoteTv {
  uuid: string
  kind: Kind
  name: string
  address: string
  mac: string
  users: string[]
  tvf_port: number
  tvf_username: string
  has_password: boolean
  has_key: boolean
}

interface RemoteStatus {
  uuid: string
  power: 'unknown' | 'off' | 'on' | 'starting'
  paired?: boolean
  pairing?: boolean
  tvf?: boolean
  tvfProblem?: 'login' | 'silent'
  msgSeq?: number
  msg?: string
}

const tvs = ref<RemoteTv[]>([])
const status = ref(new Map<string, RemoteStatus>())
const users = ref<string[]>([])
const loaded = ref(false)
const error = ref('')

const remoteUrl = new URL(serverUrl('remote/'), document.baseURI).href

/* ---- What the TVs are doing ---- */

let timer: ReturnType<typeof setTimeout> | undefined
let stopped = false
let polling = false

function message(code: string): { ok: boolean; text: string } | null {
  switch (code) {
    case 'pair_ok':
      return { ok: true, text: t('The TV is paired.') }
    case 'pair_refused':
      return { ok: false, text: t('The TV has declined the pairing.') }
    case 'not_reachable':
      return { ok: false, text: t('The TV does not answer. Is it switched on, and is the address right?') }
    case 'not_paired':
      return { ok: false, text: t('The TV is not paired.') }
    case 'other_tv':
      return { ok: false, text: t('This is not the TV that was paired. Pair it again if it was replaced or reset.') }
    case 'failed':
      return { ok: false, text: t('The TV has not accepted that.') }
    default:
      return null
  }
}

async function poll() {
  clearTimeout(timer)
  if (stopped || polling || document.hidden) return
  polling = true
  try {
    const res = await apiCall<{ tvs: RemoteStatus[] }>('remote/status')
    for (const s of res.tvs) {
      const before = status.value.get(s.uuid)
      if (!before || !s.msg || s.msgSeq === before.msgSeq) continue
      const m = message(s.msg)
      const name = tvs.value.find((tv) => tv.uuid === s.uuid)?.name
      if (m?.ok) toast.success(m.text, { summary: name })
      else if (m) toast.warn(m.text, { summary: name })
      if (m?.ok) void load()
    }
    status.value = new Map(res.tvs.map((s) => [s.uuid, s]))
  } catch {
    /* the next poll tries again; the header shows a lost connection */
    status.value = new Map()
  }
  polling = false
  if (!stopped) timer = setTimeout(poll, POLL_MS)
}

type Tone = 'ok' | 'warn' | 'idle'

function state(tv: RemoteTv): { tone: Tone; text: string } {
  const s = status.value.get(tv.uuid)
  if (s?.pairing) return { tone: 'warn', text: t('Confirm on the TV') }
  if (tv.kind === 'lg' && (!tv.has_key || s?.paired === false)) return { tone: 'warn', text: t('Not paired') }
  if (s?.power === 'starting') return { tone: 'idle', text: t('Switching on') }
  if (s?.power === 'off') {
    return { tone: 'idle', text: tv.kind === 'tvf' ? t('Off, or TVF is not open') : t('Off or not reachable') }
  }
  if (s?.power !== 'on') return { tone: 'idle', text: t('Checking') }
  if (s.tvfProblem === 'login') return { tone: 'warn', text: t('TVF wants a login') }
  if (s.tvfProblem === 'silent') return { tone: 'warn', text: t('TVF does not answer on this port') }
  /* all but the power key works without */
  if (tv.kind === 'samsung' && !tv.has_key) return { tone: 'warn', text: t('On, pair it to switch it on and off') }
  return { tone: 'ok', text: s.tvf ? t('On, TVF is open') : t('On') }
}

/* ---- Loading ---- */

async function load() {
  try {
    const res = await apiCall<{ entries: RemoteTv[] }>('remote/tv/list')
    tvs.value = res.entries
    error.value = ''
  } catch (e) {
    error.value = e instanceof Error ? e.message : String(e)
  }
  loaded.value = true
}

async function loadUsers() {
  try {
    const res = await apiCall<{ entries?: Array<{ key?: unknown }> }>('access/entry/userlist')
    users.value = (res.entries ?? [])
      .map((e) => e.key)
      .filter((k): k is string => typeof k === 'string' && k !== '' && k !== '*')
  } catch {
    users.value = []
  }
}

function onVisible() {
  if (!document.hidden) void poll()
}

onMounted(async () => {
  document.addEventListener('visibilitychange', onVisible)
  void loadUsers()
  await load()
  void poll()
})
onBeforeUnmount(() => {
  stopped = true
  clearTimeout(timer)
  document.removeEventListener('visibilitychange', onVisible)
})

/* ---- Pairing and removing ---- */

async function pair(tv: RemoteTv) {
  try {
    await apiCall('remote/command', { tv: tv.uuid, cmd: 'pair' })
    toast.info(t('The TV asks whether this remote control may connect. Confirm that with its own remote control.'), {
      summary: tv.name,
      life: 15000,
    })
    clearTimeout(timer)
    timer = setTimeout(poll, 400)
  } catch (e) {
    toast.error(e instanceof Error ? e.message : String(e))
  }
}

async function remove(tv: RemoteTv) {
  const ok = await confirm.ask(t('Do you really want to remove "{0}"?', tv.name), { severity: 'danger' })
  if (!ok) return
  try {
    await apiCall('remote/tv/delete', { uuid: tv.uuid })
  } catch (e) {
    toast.error(e instanceof Error ? e.message : String(e))
  }
  await load()
}

/* ---- The form ---- */

const id = useId()
const editing = ref<RemoteTv | null>(null)
const open = ref(false)
const saving = ref(false)
const formError = ref('')
const form = reactive({
  name: '',
  kind: 'lg' as Kind,
  address: '',
  mac: '',
  users: [] as string[],
  tvf_port: String(PORTS.lg),
  tvf_username: '',
  tvf_password: '',
})

/* Users that are gone stay in the list until somebody takes them out. */
const userOptions = computed(() => [...new Set([...users.value, ...form.users])].sort((a, b) => a.localeCompare(b)))

/* the port goes along as long as nobody has chosen another one */
function setKind(kind: Kind) {
  if (form.tvf_port === String(PORTS[form.kind])) form.tvf_port = String(PORTS[kind])
  form.kind = kind
}

function edit(tv: RemoteTv | null) {
  editing.value = tv
  form.kind = tv?.kind ?? 'lg'
  form.name = tv?.name ?? ''
  form.address = tv?.address ?? ''
  form.mac = tv?.mac ?? ''
  form.users = [...(tv?.users ?? [])]
  form.tvf_port = String(tv?.tvf_port ?? PORTS.lg)
  form.tvf_username = tv?.tvf_username ?? ''
  form.tvf_password = ''
  formError.value = ''
  open.value = true
}

function invalid(): string {
  if (!form.name.trim()) return t('Enter a name.')
  if (!form.address.trim()) return t('Enter the address of the TV.')
  const mac = form.mac.replace(/[:\-\s]/g, '')
  if (form.kind !== 'tvf' && mac && !/^[0-9a-f]{12}$/i.test(mac)) return t('The MAC address has 12 digits, for example aa:bb:cc:dd:ee:ff.')
  const port = Number(form.tvf_port)
  if (!Number.isInteger(port) || port < 1 || port > 65535) return t('The port is a number from 1 to 65535.')
  return ''
}

async function save() {
  formError.value = invalid()
  if (formError.value || saving.value) return
  saving.value = true
  const username = form.tvf_username.trim()
  try {
    await apiCall('remote/tv/save', {
      uuid: editing.value?.uuid,
      kind: form.kind,
      name: form.name.trim(),
      address: form.address.trim(),
      mac: form.kind === 'tvf' ? '' : form.mac.trim(),
      users: form.users,
      tvf_port: Number(form.tvf_port),
      tvf_username: username,
      /* left empty it stays as it is, but not without the user name */
      tvf_password: username ? form.tvf_password || undefined : '',
    })
    open.value = false
    await load()
    void poll()
  } catch (e) {
    formError.value =
      e instanceof ApiError && e.status === 400
        ? t('The server did not accept this. Check the address and the MAC address.')
        : e instanceof Error
          ? e.message
          : String(e)
  } finally {
    saving.value = false
  }
}
</script>

<template>
  <section class="remote-config">
    <div class="remote-config__bar">
      <button type="button" class="remote-config__btn remote-config__btn--primary" @click="edit(null)">
        {{ t('Add TV') }}
      </button>
      <a class="remote-config__btn" :href="remoteUrl" target="_blank" rel="noopener">{{ t('Open the remote control') }}</a>
    </div>
    <p class="remote-config__hint">
      {{ t('The remote control for TVs with TVF runs in the browser of a phone, at this address:') }}
      <span class="remote-config__url">{{ remoteUrl }}</span>
      {{ t('Users need the right to use the web interface.') }}
    </p>

    <p v-if="error" class="remote-config__error" role="alert">{{ error }}</p>
    <p v-else-if="loaded && tvs.length === 0" class="remote-config__empty">
      {{ t('No TVs yet. Add one, then pair it while it is switched on.') }}
    </p>

    <table v-if="tvs.length > 0" class="remote-config__table">
      <thead>
        <tr>
          <th>{{ t('Name') }}</th>
          <th>{{ t('State') }}</th>
          <th>{{ t('Address') }}</th>
          <th>{{ t('Users') }}</th>
          <th><span class="remote-config__sr">{{ t('Actions') }}</span></th>
        </tr>
      </thead>
      <tbody>
        <tr v-for="tv in tvs" :key="tv.uuid">
          <td class="remote-config__name">{{ tv.name }}</td>
          <td :data-label="t('State')">
            <span class="remote-config__state" :class="`remote-config__state--${state(tv).tone}`">{{ state(tv).text }}</span>
          </td>
          <td :data-label="t('Address')">{{ tv.address }}</td>
          <td :data-label="t('Users')">{{ tv.users.join(', ') || t('All') }}</td>
          <td class="remote-config__actions">
            <button
              v-if="tv.kind !== 'tvf'"
              type="button"
              class="remote-config__btn"
              :class="{ 'remote-config__btn--primary': !tv.has_key }"
              :disabled="status.get(tv.uuid)?.pairing"
              @click="pair(tv)"
            >
              {{ tv.has_key ? t('Pair again') : t('Pair') }}
            </button>
            <button type="button" class="remote-config__btn" @click="edit(tv)">{{ t('Edit') }}</button>
            <button type="button" class="remote-config__btn" @click="remove(tv)">{{ t('Remove') }}</button>
          </td>
        </tr>
      </tbody>
    </table>

    <Dialog
      :visible="open"
      :header="editing ? t('Edit TV') : t('Add TV')"
      modal
      :draggable="false"
      :style="{ width: '520px', maxWidth: 'calc(100vw - 32px)', maxHeight: '90vh' }"
      :breakpoints="{ '768px': '100vw' }"
      @update:visible="(v) => (open = v)"
    >
      <form :id="`${id}-form`" class="remote-config__form" @submit.prevent="save">
        <label :for="`${id}-kind`">{{ t('Type') }}</label>
        <select :id="`${id}-kind`" :value="form.kind" @change="setKind(($event.target as HTMLSelectElement).value as Kind)">
          <option value="lg">{{ t('LG TV') }}</option>
          <option value="samsung">Samsung</option>
          <option value="tvf">{{ t('Other (TVF only)') }}</option>
        </select>

        <label :for="`${id}-name`">{{ t('Name') }}</label>
        <input :id="`${id}-name`" v-model="form.name" type="text" autocomplete="off" />

        <label :for="`${id}-address`">{{ t('Address') }}</label>
        <input :id="`${id}-address`" v-model="form.address" type="text" autocomplete="off" placeholder="192.168.1.20" />

        <label v-if="form.kind !== 'tvf'" :for="`${id}-mac`">{{ t('MAC address') }}</label>
        <div v-if="form.kind !== 'tvf'">
          <input :id="`${id}-mac`" v-model="form.mac" type="text" autocomplete="off" placeholder="aa:bb:cc:dd:ee:ff" />
          <small>{{ t('Found by itself while the TV is on. It switches the TV on, which its settings have to allow over the network.') }}</small>
        </div>

        <label :for="`${id}-users`">{{ t('Users') }}</label>
        <div>
          <MultiSelect
            v-model="form.users"
            :input-id="`${id}-users`"
            :options="userOptions"
            :placeholder="t('All')"
            :show-toggle-all="false"
            display="chip"
            class="remote-config__users"
          />
          <small>{{ t('Who may use this TV. Administrators always may.') }}</small>
        </div>

        <h3>{{ t('Kodi remote in the settings of TVF') }}</h3>

        <label :for="`${id}-port`">{{ t('HTTP port') }}</label>
        <input :id="`${id}-port`" v-model="form.tvf_port" type="text" inputmode="numeric" autocomplete="off" />

        <label :for="`${id}-user`">{{ t('Username') }}</label>
        <input :id="`${id}-user`" v-model="form.tvf_username" type="text" autocomplete="off" />

        <label :for="`${id}-pass`">{{ t('Password') }}</label>
        <input
          :id="`${id}-pass`"
          v-model="form.tvf_password"
          type="password"
          autocomplete="new-password"
          :placeholder="editing?.has_password ? t('Unchanged') : ''"
        />
      </form>
      <p v-if="formError" class="remote-config__error" role="alert">{{ formError }}</p>
      <template #footer>
        <button type="button" class="remote-config__btn" @click="open = false">{{ t('Cancel') }}</button>
        <button type="submit" :form="`${id}-form`" class="remote-config__btn remote-config__btn--primary" :disabled="saving">
          {{ t('Save') }}
        </button>
      </template>
    </Dialog>
  </section>
</template>

<style scoped>
.remote-config {
  height: 100%;
  overflow-y: auto;
  padding: var(--tvh-space-4);
  font-size: var(--tvh-text-md);
}

.remote-config__bar {
  display: flex;
  flex-wrap: wrap;
  gap: var(--tvh-space-2);
}

.remote-config__hint {
  max-width: 75ch;
  margin: var(--tvh-space-3) 0;
  color: var(--tvh-text-muted);
}

.remote-config__url {
  color: var(--tvh-text);
  overflow-wrap: anywhere;
}

.remote-config__empty {
  color: var(--tvh-text-muted);
  padding: var(--tvh-space-6) 0;
}

.remote-config__error {
  margin: var(--tvh-space-2) 0;
  color: var(--tvh-error);
}

.remote-config__table {
  width: 100%;
  border-collapse: collapse;
}

.remote-config__table th,
.remote-config__table td {
  padding: var(--tvh-space-2) var(--tvh-space-3);
  border-bottom: 1px solid var(--tvh-border);
  text-align: left;
}

.remote-config__table th {
  color: var(--tvh-text-muted);
  font-weight: 500;
}

.remote-config__name {
  font-weight: 600;
}

.remote-config__state::before {
  content: '';
  display: inline-block;
  width: 8px;
  height: 8px;
  margin-right: var(--tvh-space-2);
  border-radius: 50%;
  background: var(--tvh-text-muted);
}

.remote-config__state--ok::before {
  background: var(--tvh-success);
}

.remote-config__state--warn::before {
  background: var(--tvh-warning);
}

.remote-config__actions {
  white-space: nowrap;
}

.remote-config__table .remote-config__actions {
  text-align: right;
}

.remote-config__actions .remote-config__btn + .remote-config__btn {
  margin-left: var(--tvh-space-2);
}

.remote-config__sr {
  position: absolute;
  width: 1px;
  height: 1px;
  overflow: hidden;
  clip-path: inset(50%);
}

.remote-config__btn {
  display: inline-block;
  background: var(--tvh-bg-surface);
  color: var(--tvh-text);
  border: 1px solid var(--tvh-border);
  border-radius: var(--tvh-radius-sm);
  padding: 6px var(--tvh-space-3);
  font: inherit;
  text-decoration: none;
  cursor: pointer;
  transition: background var(--tvh-transition);
}

.remote-config__btn:hover:not(:disabled) {
  background: color-mix(in srgb, var(--tvh-primary) var(--tvh-hover-strength), transparent);
}

.remote-config__btn:focus-visible,
.remote-config__form :is(input, select):focus {
  outline: 2px solid var(--tvh-primary);
  outline-offset: 1px;
}

.remote-config__btn:disabled {
  opacity: 0.5;
  cursor: not-allowed;
}

.remote-config__btn--primary {
  background: var(--tvh-primary);
  color: var(--tvh-on-primary, #fff);
  border-color: var(--tvh-primary);
}

.remote-config__btn--primary:hover:not(:disabled) {
  background: color-mix(in srgb, var(--tvh-primary) 90%, black);
}

.remote-config__form {
  display: grid;
  grid-template-columns: max-content minmax(0, 1fr);
  align-items: baseline;
  gap: var(--tvh-space-3);
  padding: var(--tvh-space-2) 0;
}

.remote-config__form h3 {
  grid-column: 1 / -1;
  margin: var(--tvh-space-2) 0 0;
  font-size: var(--tvh-text-md);
  font-weight: 600;
}

.remote-config__form :is(input, select) {
  width: 100%;
  min-height: 36px;
  padding: 6px 10px;
  background: var(--tvh-bg-page);
  color: var(--tvh-text);
  border: 1px solid var(--tvh-border);
  border-radius: var(--tvh-radius-sm);
  font: inherit;
}

.remote-config__form small {
  display: block;
  margin-top: var(--tvh-space-1);
  color: var(--tvh-text-muted);
}

.remote-config__users {
  width: 100%;
}

@media (max-width: 767px) {
  .remote-config__table,
  .remote-config__table tbody,
  .remote-config__table tr,
  .remote-config__table td {
    display: block;
  }

  .remote-config__table thead {
    display: none;
  }

  .remote-config__table tr {
    padding: var(--tvh-space-3) 0;
    border-bottom: 1px solid var(--tvh-border);
  }

  .remote-config__table td {
    padding: 2px 0;
    border: 0;
  }

  .remote-config__table td[data-label]::before {
    content: attr(data-label) ': ';
    color: var(--tvh-text-muted);
  }

  .remote-config__table .remote-config__actions {
    margin-top: var(--tvh-space-2);
    text-align: left;
  }

  .remote-config__form {
    grid-template-columns: minmax(0, 1fr);
    gap: var(--tvh-space-1);
  }

  .remote-config__form label {
    margin-top: var(--tvh-space-2);
  }
}
</style>
