<!--
  SPDX-License-Identifier: GPL-3.0-or-later
  Copyright (C) 2026 L-S-D
-->
<script setup lang="ts">
/*
 * MuxPidsDialog — what the PIDs of a mux or sub-mux carry, live. Its first
 * view is a tree, as the tables of the mux tell of it: the PAT, below it
 * the programmes it lists - each with the PID of its PMT and its name -,
 * below each its PIDs; the CAT with its EMM PIDs; the other tables; the
 * PIDs no table names and the null packets. Each row has its rate and a
 * bar for its share of the mux, and above them stands the whole mux by
 * kind (picture, sound, tables and data, null packets). A second view
 * lists the PIDs flat, a row per PID that can be sorted. The server tunes
 * the mux for it at the weight of a user scan (a viewer keeps the tuner)
 * and counts from then on; the dialog asks every second and takes the
 * rates over the last few seconds. Closing it ends the view (a page that
 * stops asking ends it too). The view turns no dish by itself: where the
 * mux comes only by turning one - at once, or when the tune without did
 * not lock - it asks for a click first. A service can be played, or taken raw (its PIDs as they
 * come, with a PAT, SDT and EIT of it alone), a PID raw by itself. More
 * views show the tables of the mux - NIT, SDT, EIT of now and next, BAT:
 * the server sends their sections again when they changed. The streams
 * inside the mux - what the stages of sub-muxes find in it, live - stand
 * below the PID that carries them; one that is a transport stream of its
 * own is unpacked while its row is open, and shows its own tree there.
 */
import { computed, onBeforeUnmount, ref, watch } from 'vue'
import Dialog from 'primevue/dialog'
import DataTable from 'primevue/datatable'
import Column from 'primevue/column'
import Button from 'primevue/button'
import { Binary, ChevronDown, ChevronRight, Download, Layers, Lock, Play } from 'lucide-vue-next'
import { useI18n } from '@/composables/useI18n'
import {
  catEmm,
  pidRows,
  pidText,
  pidTotals,
  pidTree,
  rawPidPath,
  rawServicePath,
  NULL_PID,
  pidFrames,
  withoutFrames,
  type KindShare,
  type PidKind,
  type PidRow,
  type PidTree,
  type TreeGroup,
  type TreeRow,
  type Frames,
} from './muxPids'
import {
  CAPTURE_SECS,
  captureName,
  capturePath,
  cutRows,
  findName,
  frameFinds,
  framesName,
  framesPath,
  insideFinds,
  insideRows,
  isFindKey,
  openStreams,
  type FindNode,
  type InsideFind,
  type OpenKind,
} from './muxInside'
import { idText, parseNit, serviceList, serviceSummary, type NitNetwork, type NitTs } from './nit'
import type { HeadIds, MuxHead } from './muxTree'
import {
  eventText,
  muxTime,
  offsetsText,
  parseEit,
  parseSdt,
  patPrograms,
  patTsid,
  runningText,
  sdtActualIds,
  sectionsOf,
  utcText,
  type EitService,
  type SdtIds,
  type SdtService,
} from './siTables'
import { usePidLive } from './usePidLive'
import { serverUrl } from '@/utils/base'
import { openPlay } from '@/utils/playUrl'

const { t, tn } = useI18n()

const props = defineProps<{
  uuid: string | null
  name: string
  /* what the view is headed by (the tree knows): the carrier, and the way
   * from it down to a sub-mux; none: the name alone */
  head?: MuxHead | null
  visible: boolean
}>()
const emit = defineEmits<{ 'update:visible': [value: boolean] }>()

const visibleProxy = computed({
  get: () => props.visible,
  set: (v) => emit('update:visible', v),
})

/* The course of the view (usePidLive.ts): its state, the last answers - the
 * newest last -, and the sections the page has of the tables of the mux
 * and of the streams inside it that are unpacked. */
const pidLive = usePidLive({ openStreams: shownStreams, onNewView: forgetFinds })
const { state, failure, noTuner, mayMove, answers, sections, insideSecs, allowMove } = pidLive
/* what the dialog shows: the PIDs by service, the PIDs flat, or a table */
const view = ref<'tree' | 'pids' | 'nit' | 'sdt' | 'eit' | 'bat'>('tree')

/* The sections of some tables. Every section that comes replaces the map
 * of them all - a TDT does every few seconds -, so the list stays the one
 * it was while none of its tables changed: only what reads a table that
 * changed is worked out again. */
function tableSections(...tables: number[]) {
  return computed<string[]>((before) => {
    const now = sectionsOf(sections.value, ...tables)
    if (before && before.length === now.length && before.every((h, i) => h === now[i]))
      return before
    return now
  })
}
const patSecs = tableSections(0x00)
const catSecs = tableSections(0x01)
const nitSecs = tableSections(0x40, 0x41)
const batSecs = tableSections(0x4a)
const sdtSecs = tableSections(0x42, 0x46)
const eitSecs = tableSections(0x4e)
const timeSecs = tableSections(0x70, 0x73)

const cur = computed(() => answers.value[answers.value.length - 1] ?? null)
const from = computed(() => (answers.value.length > 1 ? answers.value[0] : null))
const emm = computed(() => catEmm(catSecs.value))
const pat = computed(() => patPrograms(patSecs.value))
const rows = computed<PidRow[]>(() =>
  cur.value ? pidRows(cur.value, from.value, t, emm.value) : []
)
/* A transponder read as BBFrames: the frames are what it has - the line
 * over the table tells of them, the tree shows their input streams. The
 * PID the driver packs them in stands in the list of the PIDs alone. */
const frames = computed<Frames | null>(() =>
  cur.value ? pidFrames(cur.value, from.value, t) : null
)
const totals = computed(
  () => frames.value?.line ?? (cur.value ? pidTotals(cur.value, from.value, t) : '')
)
const EMPTY_TREE: PidTree = { tables: [], net: null, programs: [], other: null, nulls: null, usage: [], max: 0 }
const tree = computed<PidTree>(() =>
  cur.value
    ? pidTree(
        withoutFrames(cur.value),
        from.value ? withoutFrames(from.value) : null,
        t,
        emm.value,
        pat.value
      )
    : EMPTY_TREE
)

/* The programmes below the PAT: by SID, or the largest first. */
const order = ref<'sid' | 'rate'>('sid')

/* Which rows show what stands below them. The PAT does: its programmes
 * are the overview of the mux. A programme shows its PIDs on a mux of
 * few, the CAT its EMM PIDs where they are few - until "all" or "none" is
 * asked for; a click on a row turns that one over. */
const FEW_SERVICES = 8
const FEW_SUBS = 12
const FEW_FINDS = 24
const openMode = ref<'auto' | 'all' | 'none'>('auto')
/* the rows opened or closed by a click: such a row stays as it was set,
 * also when the rule for the others would show it differently later (a
 * programme more, a find more) */
const chosen = ref(new Map<string, boolean>())

/* (a programme whose PIDs carry streams shows them, and that PID the
 * streams; a find the finds in its output where they are few; a stream is
 * unpacked when it is asked for - by a click, or by "all") */
function baseOpen(kind: OpenKind, kids: number, programs: number): boolean {
  if (kind === 'pat') return true
  if (openMode.value !== 'auto') return openMode.value === 'all'
  if (kind === 'table') return kids <= FEW_SUBS
  if (kind === 'carry' || kind === 'carrier') return true
  if (kind === 'find') return kids <= FEW_FINDS
  if (kind === 'stream') return false
  return programs <= FEW_SERVICES
}

/* the streams inside the mux, as the stages find them (of BBFrames: as
 * their input streams) */
const finds = computed<FindNode[]>(() => {
  const found = cur.value ? insideFinds(cur.value, from.value, insideSecs.value, t) : []
  return frames.value ? frameFinds(found, frames.value, t) : found
})

const treeList = computed<TreeRow[]>(() =>
  insideRows(
    tree.value,
    finds.value,
    (key, kids, kind, programs) => chosen.value.get(key) ?? baseOpen(kind, kids, programs),
    order.value === 'rate',
    !!frames.value
  )
)

/* The rows the tree draws (a PAT can list tens of thousands of programmes,
 * and every row is drawn again with each answer), and how many it leaves
 * out. */
const shown = computed(() => cutRows(treeList.value))

/* the streams the server is asked to unpack: those the tree shows open */
function shownStreams(): number[] {
  return openStreams(shown.value.rows)
}

function toggle(r: TreeRow) {
  if (!r.kids) return
  const next = new Map(chosen.value)
  next.set(r.key, !r.open)
  chosen.value = next
}

function openAll(open: boolean) {
  openMode.value = open ? 'all' : 'none'
  chosen.value = new Map()
}

/* Another view of the server numbers its finds anew, so what was chosen
 * for the rows of finds is forgotten: a stream is unpacked only when it is
 * asked for in the view that runs. */
function forgetFinds() {
  chosen.value = new Map([...chosen.value].filter(([key]) => !isFindKey(key)))
}

/* Play: a service the usual way, or raw - its PIDs as they come with the
 * tables around it; a PID raw by itself. In the external player, as the
 * Play of the tree. */
function serviceUuid(r: TreeRow): string | null {
  const g = r.group
  if (!g || g.sid === undefined) return null
  /* (a programme of a stream inside: the service of its sub-mux) */
  const uuids = r.inside ? r.inside.find.uuids : cur.value?.uuids
  return uuids?.[String(g.sid)] ?? null
}

function playService(r: TreeRow) {
  const uuid = serviceUuid(r)
  if (!uuid || !r.group) return
  const title = r.group.name ? `?title=${encodeURIComponent(r.group.name)}` : ''
  openPlay(`stream/service/${uuid}${title}`)
}

function playRawService(g: TreeGroup) {
  const path = props.uuid ? rawServicePath(props.uuid, g, cur.value?.services, cur.value?.way) : null
  if (path) openPlay(path)
}

function playRawPid(pid: number) {
  if (props.uuid) openPlay(rawPidPath(props.uuid, pid, cur.value?.way))
}

/* The capture of a find that gives IP datagrams - an MPE PID, a GSE stream:
 * a link the browser downloads, a pcap file of some seconds. '' none */
function captureUrl(f: InsideFind): string {
  const path = props.uuid
    ? capturePath(props.uuid, cur.value?.inside?.finds ?? [], f, undefined, cur.value?.way)
    : null
  return path ? serverUrl(path) : ''
}

/* ... and of the baseband frames a row stands for - an input stream of a
 * carrier, a find that gives frames: what is left to look at where nothing
 * here unpacks a stream */
function framesUrl(n: FindNode): string {
  const path = props.uuid
    ? framesPath(props.uuid, cur.value?.inside?.finds ?? [], n, undefined, cur.value?.way)
    : null
  return path ? serverUrl(path) : ''
}

function kindName(kind: PidKind): string {
  if (kind === 'video') return t('Video')
  if (kind === 'audio') return t('Audio')
  if (kind === 'data') return t('Tables and data')
  return t('Null packets')
}

function kindTitle(k: KindShare): string {
  return `${kindName(k.kind)}: ${pct(k.share) || '0'} % · ${k.rateText}`
}

function groupName(g: TreeGroup): string {
  if (g.type === 'other') return t('PIDs of no table')
  if (g.type === 'null') return t('Null packets')
  if (!g.known && g.sid !== undefined) return t('Programme {0}', idText(g.sid))
  /* (a carrier without a name of its own: by what it carries, as the tree
   * calls the sub-mux that stands for it) */
  return g.name || g.inner || t('(no name)')
}

/* ... and that the name is not its own */
function groupNameTitle(g: TreeGroup): string | undefined {
  return g.type === 'service' && g.known && !g.name && g.inner
    ? t('It has no name of its own: the network of the transport stream it carries')
    : undefined
}

/* the PID column of a group: the PMT of a programme, else how many PIDs */
function groupPid(g: TreeGroup): string {
  if (g.type === 'null') return pidText(NULL_PID)
  if (g.type === 'other') return tn('{0} PID', '{0} PIDs', g.pids.length)
  return g.pmt >= 0 ? t('PMT {0}', pidText(g.pmt)) : ''
}

/* what a service is made of: its picture and sound, the same ones counted
 * ("H264 · MPEG2AUDIO ger ×3 · AC3 ger") */
function groupSummary(g: TreeGroup): string {
  if (g.type !== 'service') return ''
  const count = new Map<string, number>()
  for (const p of g.pids)
    if (p.kind === 'video' || p.kind === 'audio') count.set(p.what, (count.get(p.what) ?? 0) + 1)
  const made = [...count].map(([what, n]) => (n > 1 ? `${what} ×${n}` : what)).join(' · ')
  return [made, g.note].filter(Boolean).join(' · ')
}

/* ... and what its PIDs carry inside them ("carries MPE") */
function rowSummary(r: TreeRow): string {
  if (!r.group) return ''
  return [groupSummary(r.group), r.carries ? t('carries {0}', r.carries) : ''].filter(Boolean).join(' · ')
}

/* What is to say of a find: what its probe tells, and why it shows nothing
 * below it. */
/* where it is, but for a PID - the row above tells that one - and an
 * input stream - its name does */
function findAddress(n: FindNode): string {
  return /^(pid|stream)=\d+$/.test(n.find.address) ? '' : n.find.address
}

function findInfo(r: TreeRow): string {
  const n = r.find
  if (!n) return ''
  const f = n.find
  const parts = [f.info ?? '']
  if (f.via !== undefined) parts.push(t('descrambled through programme {0}', String(f.via)))
  if (f.told) parts.push(t('nothing here unpacks it'))
  else if (f.failed) parts.push(t('its stage does not open'))
  else if (f.busy) parts.push(t('too many streams are unpacked at once'))
  else if (f.stream && r.open && !f.open) parts.push(t('unpacking…'))
  else if (f.stream && f.open && !f.ts?.packets) parts.push(t('no packets yet'))
  return parts.filter(Boolean).join(' · ')
}

/* the length of a bar: the largest group that carries something is the
 * full length (the null packets can be more: full too); a row of a stream
 * inside by the largest of that stream (scale) */
function barWidth(share: number, scale?: number): string {
  const max = scale ?? tree.value.max
  if (share <= 0 || max <= 0) return '0'
  return `${Math.min(100, Math.max(0.5, (100 * share) / max)).toFixed(1)}%`
}
const networks = computed(() => parseNit(nitSecs.value))
const bouquets = computed(() => parseNit(batSecs.value, [0x4a]))
/* the networks or the bouquets, as the view shows them */
const nets = computed<NitNetwork[]>(() => (view.value === 'bat' ? bouquets.value : networks.value))

/* the SDT: the services of this transport stream, and of the others it
 * tells of when asked for */
const sdt = computed(() => parseSdt(sdtSecs.value))
const sdtActual = computed(() => sdt.value.filter((s) => s.actual))
const sdtOther = ref(false)
const sdtRows = computed<SdtService[]>(() => (sdtOther.value ? sdt.value : sdtActual.value))
const sdtOthers = computed(() => sdt.value.length - sdtActual.value.length)
/* The ids the SDT of this transport stream tells of it, and beside them
 * those it is expected to tell: the transport stream id of the PAT, and
 * the original network the NIT of the network has for that transport
 * stream (none where the NIT does not list it, or under more than one). An
 * SDT with another transport stream id is not the one of the stream by its
 * ids, and its services are taken only when it names all of the PAT. */
const sdtIds = computed(() => sdtActualIds(sdtSecs.value))
const sdtExpected = computed(() => {
  const tsid = patTsid(patSecs.value)
  const listed = networks.value.filter((n) => n.actual).flatMap((n) => n.ts)
  const onids = [...new Set(listed.filter((x) => x.tsid === tsid).map((x) => x.onid))]
  return { tsid, onid: onids.length === 1 ? onids[0] : undefined }
})
const sdtExpectedText = computed(() => {
  const e = sdtExpected.value
  return [
    e.tsid === undefined ? '' : t('TSID {0} by the PAT', idText(e.tsid)),
    e.onid === undefined ? '' : t('ONID {0} by the NIT', idText(e.onid)),
  ]
    .filter(Boolean)
    .join(' · ')
})
function sdtIdsDiffer(ids: SdtIds): boolean {
  const e = sdtExpected.value
  return (e.tsid !== undefined && e.tsid !== ids.tsid) || (e.onid !== undefined && e.onid !== ids.onid)
}

/* the EIT: what runs now and next, with the names the SDT gives */
const eit = computed(() => parseEit(eitSecs.value))
const sdtNames = computed(
  () => new Map(sdt.value.map((s) => [`${s.onid}.${s.tsid}.${s.sid}`, s.name] as const))
)
function eitName(e: EitService): string {
  return sdtNames.value.get(`${e.onid}.${e.tsid}.${e.sid}`) ?? ''
}

/* the time the mux sends, and the local time offsets of its TOT (the
 * first few) */
const MAX_OFFSETS = 4
const time = computed(() => {
  const m = muxTime(timeSecs.value)
  if (!m) return ''
  const parts = [t('Time of the mux: {0} UTC', utcText(m.utc))]
  if (m.offsets.length) {
    const more = m.offsets.length > MAX_OFFSETS ? ', …' : ''
    parts.push(offsetsText(m.offsets.slice(0, MAX_OFFSETS)) + more)
  }
  return parts.join(' · ')
})

/* why the view does not look for streams inside the mux, '' it does (where
 * the view itself does not run, the line that says so tells why) */
const insideWarning = computed(() => {
  const a = cur.value
  if (!a || a.error) return ''
  if (a.inside_error) return t('Cannot look for streams inside the mux: {0}', a.inside_error)
  if (a.inside?.failed)
    return t('Cannot look for streams inside the mux: the mux did not start for it')
  return ''
})

watch(
  () => [props.visible, props.uuid] as const,
  ([v, uuid]) => {
    pidLive.stop()
    if (!v || !uuid) return
    /* (the rows of a new view open by the rule again) */
    openMode.value = 'auto'
    chosen.value = new Map()
    void pidLive.open(uuid)
  },
  { immediate: true }
)

onBeforeUnmount(pidLive.stop)

/* The head: the carrier - its position, its place in the band, its symbol
 * rate, the network its NIT names - and below it, for a sub-mux, the way
 * down to that. The network of the mux in view is the one its NIT names
 * now, once that has come; till then, and for the levels above it, the one
 * the last scan kept. So the ids of the transport stream, after the
 * network: of the mux in view the transport stream its PAT tells and the
 * original network the SDT of this one tells, once they have come. */
const liveNetwork = computed(() => networks.value.find((n) => n.actual)?.name || '')
const liveIds = computed(() => {
  const own = sdtActual.value[0]
  return { onid: own?.onid, tsid: patTsid(patSecs.value) ?? own?.tsid }
})
function idsText(ids: HeadIds, inView: boolean): string[] {
  if (ids.eid) return [t('EId {0}', ids.eid)]
  const live = inView ? liveIds.value : undefined
  const onid = ids.made_onid ? undefined : (live?.onid ?? ids.onid)
  const tsid = ids.made_tsid ? undefined : (live?.tsid ?? ids.tsid)
  return [
    onid === undefined ? '' : t('ONID {0}', idText(onid)),
    tsid === undefined ? '' : t('TSID {0}', idText(tsid)),
  ]
}
const header = computed(() => {
  const h = props.head
  if (!h) return props.name || t('PIDs')
  const inView = !h.way.length
  const network = inView ? liveNetwork.value || h.network : h.network
  return [...h.carrier, network, ...idsText(h.ids, inView)].filter(Boolean).join(' · ')
})
const way = computed(() => {
  const levels = props.head?.way ?? []
  return levels.map((w, i) => {
    const inView = i === levels.length - 1
    const network = inView ? liveNetwork.value || w.network : w.network
    return [w.text, network, ...idsText(w.ids, inView)].filter(Boolean).join(' · ')
  })
})

function nitOther(ts: NitTs): string {
  return ts.descs.map((d) => (d.text ? `${d.name}: ${d.text}` : d.name)).join('; ')
}

function pct(v: number): string {
  if (v >= 10) return v.toFixed(0)
  if (v >= 0.1) return v.toFixed(1)
  return v > 0 ? '<0.1' : ''
}
</script>

<template>
  <Dialog
    v-model:visible="visibleProxy"
    modal
    :draggable="false"
    :dismissable-mask="true"
    :header="header"
    class="mux-pids"
    :style="{ width: '1240px', maxWidth: 'calc(100vw - 32px)', maxHeight: '90vh' }"
    :breakpoints="{ '768px': '100vw' }"
  >
    <ol v-if="way.length" class="mux-pids__way" :aria-label="t('The way to this sub-mux')">
      <li v-for="(w, i) in way" :key="i">{{ w }}</li>
    </ol>
    <div v-if="state === 'checking'" class="mux-pids__muted">{{ t('Loading…') }}</div>
    <div v-else-if="state === 'confirm'" class="mux-pids__confirm">
      <p>
        {{
          t(
            'The view tunes this mux as a scan would: that sends the rotor of a dish to it. The dish turns if it stands elsewhere, or if tvheadend does not know yet where it stands.'
          )
        }}
      </p>
      <Button size="small" :label="t('Start (the dish may turn)')" @click="allowMove" />
    </div>
    <div v-else-if="state === 'failed'" class="mux-pids__error" role="alert">{{ failure }}</div>
    <template v-else>
      <div class="mux-pids__head">
        <span class="mux-pids__views" role="group" :aria-label="t('View')">
          <Button
            size="small"
            :label="t('Services')"
            :outlined="view !== 'tree'"
            :aria-pressed="view === 'tree'"
            class="mux-pids__view"
            @click="view = 'tree'"
          />
          <Button
            size="small"
            :label="t('PIDs')"
            :outlined="view !== 'pids'"
            :aria-pressed="view === 'pids'"
            class="mux-pids__view"
            @click="view = 'pids'"
          />
          <Button
            size="small"
            :label="networks.length ? t('NIT ({0})', String(networks.length)) : t('NIT')"
            :outlined="view !== 'nit'"
            :aria-pressed="view === 'nit'"
            class="mux-pids__view"
            @click="view = 'nit'"
          />
          <Button
            size="small"
            :label="sdtActual.length ? t('SDT ({0})', String(sdtActual.length)) : t('SDT')"
            :outlined="view !== 'sdt'"
            :aria-pressed="view === 'sdt'"
            class="mux-pids__view"
            @click="view = 'sdt'"
          />
          <Button
            size="small"
            :label="eit.length ? t('EIT ({0})', String(eit.length)) : t('EIT')"
            :outlined="view !== 'eit'"
            :aria-pressed="view === 'eit'"
            class="mux-pids__view"
            @click="view = 'eit'"
          />
          <Button
            v-if="bouquets.length || view === 'bat'"
            size="small"
            :label="t('BAT ({0})', String(bouquets.length))"
            :outlined="view !== 'bat'"
            :aria-pressed="view === 'bat'"
            class="mux-pids__view"
            @click="view = 'bat'"
          />
        </span>
        <span v-if="cur?.tuner">{{ cur.tuner }}</span>
        <span v-if="noTuner && !cur?.running" class="mux-pids__warn">
          {{ t('No tuner takes the mux now: the view waits for one') }}
        </span>
        <span v-if="cur?.inside?.through_full" class="mux-pids__warn">
          {{ t('More scrambled streams than the view looks into through the descrambler at once: some are not shown') }}
        </span>
        <span v-if="insideWarning" class="mux-pids__warn mux-pids__inside-warn">{{
          insideWarning
        }}</span>
        <span v-if="totals">{{ totals }}</span>
        <span v-else-if="!cur?.error" class="mux-pids__muted">{{ t('Waiting for data…') }}</span>
        <!-- (the frames of a transponder read as BBFrames, as the driver packs them) -->
        <button
          v-if="frames && totals"
          type="button"
          class="mux-pids__act mux-pids__raw mux-pids__raw-frames"
          :title="t('Raw: the BBFrames as the driver passes them (packed in PID {0})', String(frames.pid))"
          :aria-label="t('Play the BBFrames raw')"
          @click="playRawPid(frames.pid)"
        >
          <Binary :size="14" :stroke-width="2" />
        </button>
        <span v-if="cur?.error" class="mux-pids__warn">
          {{ t('Not running: {0} (tried again)', cur.error) }}
        </span>
        <!-- (the view holds every dish still: a tuner would take the mux by turning one) -->
        <span v-if="cur?.dish_held && !mayMove" class="mux-pids__warn mux-pids__held">
          {{ t('No tuner takes the mux without turning a dish') }}
          <Button size="small" :label="t('Turn the dish')" class="mux-pids__turn" @click="allowMove" />
        </span>
        <span v-if="time" class="mux-pids__time">{{ time }}</span>
      </div>
      <div v-if="view === 'tree'" class="mux-pids__tree-view">
        <p v-if="!treeList.length" class="mux-pids__muted">
          {{ cur?.running ? t('No PIDs.') : t('No data yet.') }}
        </p>
        <template v-else>
          <!-- the whole mux by kind: the bar, and its legend with the numbers -->
          <div class="mux-pids__usage">
            <!-- (BBFrames have no kinds: their input streams are the rows) -->
            <div
              v-if="tree.usage.length"
              class="mux-pids__usage-bar"
              role="img"
              :aria-label="tree.usage.map(kindTitle).join(', ')"
            >
              <span
                v-for="k in tree.usage"
                :key="k.kind"
                class="mux-pids__seg"
                :class="`mux-pids__seg--${k.kind}`"
                :style="{ flexGrow: k.share }"
                :title="kindTitle(k)"
              />
            </div>
            <ul class="mux-pids__legend">
              <li v-for="k in tree.usage" :key="k.kind" class="mux-pids__legend-item">
                <span class="mux-pids__key" :class="`mux-pids__seg--${k.kind}`" />
                {{ kindName(k.kind) }}
                <span class="mux-pids__muted">{{ pct(k.share) || '0' }} % · {{ k.rateText }}</span>
              </li>
            </ul>
            <span class="mux-pids__tools">
              <label class="mux-pids__order">
                {{ t('Order') }}
                <select v-model="order" class="mux-pids__select">
                  <option value="sid">{{ t('by SID') }}</option>
                  <option value="rate">{{ t('largest first') }}</option>
                </select>
              </label>
              <Button size="small" text :label="t('Expand all')" class="mux-pids__open-all" @click="openAll(true)" />
              <Button size="small" text :label="t('Collapse all')" class="mux-pids__close-all" @click="openAll(false)" />
            </span>
          </div>
          <div class="mux-pids__scroll">
            <table class="mux-pids__tree">
              <thead>
                <tr>
                  <th>{{ t('Table / programme / stream') }}</th>
                  <th>{{ t('PID') }}</th>
                  <th class="mux-pids__num">{{ t('Rate') }}</th>
                  <th class="mux-pids__num">%</th>
                  <th
                    class="mux-pids__bar-head"
                    :title="t('The share of the mux: the full length is the largest programme')"
                  >
                    {{ t('Share of the mux') }}
                  </th>
                  <th class="mux-pids__num">{{ t('Scrambled %') }}</th>
                  <th class="mux-pids__num">{{ t('CC errors') }}</th>
                  <th>{{ t('Content') }}</th>
                  <th class="mux-pids__acts-head">{{ t('Play') }}</th>
                </tr>
              </thead>
              <tbody>
                <template v-for="r in shown.rows" :key="r.key">
                  <tr
                    v-if="r.group"
                    class="mux-pids__group"
                    :class="{ 'mux-pids__group--leaf': !r.kids }"
                    :data-level="r.level"
                    @click="toggle(r)"
                  >
                    <td class="mux-pids__name mux-pids__group-name" :style="{ '--lvl': r.level }">
                      <button
                        v-if="r.kids"
                        type="button"
                        class="mux-pids__toggle"
                        :aria-expanded="r.open"
                        :aria-label="r.open ? t('Collapse') : t('Expand')"
                        @click.stop="toggle(r)"
                      >
                        <ChevronDown v-if="r.open" :size="14" :stroke-width="2" />
                        <ChevronRight v-else :size="14" :stroke-width="2" />
                      </button>
                      <span v-else class="mux-pids__toggle-space" />
                      <span class="mux-pids__title" :title="groupNameTitle(r.group)">{{ groupName(r.group) }}</span>
                      <span v-if="r.group.known && r.group.sid !== undefined" class="mux-pids__muted">{{
                        t('SID {0}', idText(r.group.sid))
                      }}</span>
                      <Lock
                        v-if="r.group.scrambled"
                        class="mux-pids__lock"
                        :size="12"
                        :stroke-width="2"
                        :aria-label="t('scrambled')"
                      />
                    </td>
                    <td class="mux-pids__nowrap" :class="{ 'mux-pids__muted': r.group.type === 'other' }">
                      {{ groupPid(r.group) }}
                    </td>
                    <td class="mux-pids__num">{{ r.group.rateText }}</td>
                    <td class="mux-pids__num">{{ pct(r.group.share) }}</td>
                    <td>
                      <div class="mux-pids__bar" :style="{ width: barWidth(r.group.share, r.scale) }">
                        <span
                          v-for="k in r.group.kinds"
                          :key="k.kind"
                          class="mux-pids__seg"
                          :class="`mux-pids__seg--${k.kind}`"
                          :style="{ flexGrow: k.share }"
                          :title="kindTitle(k)"
                        />
                      </div>
                    </td>
                    <td />
                    <td class="mux-pids__num">{{ r.group.cc || '' }}</td>
                    <!-- (it breaks between what it lists, not within "AAC-LATM") -->
                    <td class="mux-pids__muted">
                      <span v-for="(part, i) in rowSummary(r).split(' · ')" :key="i"
                        >{{ i ? ' · ' : '' }}<span class="mux-pids__nowrap">{{ part }}</span></span
                      >
                    </td>
                    <td class="mux-pids__acts">
                      <template v-if="r.group.type === 'service' && r.group.known && r.group.sid !== undefined">
                        <button
                          v-if="serviceUuid(r)"
                          type="button"
                          class="mux-pids__act mux-pids__play"
                          :title="t('Play this service')"
                          :aria-label="t('Play this service')"
                          @click.stop="playService(r)"
                        >
                          <Play :size="14" :stroke-width="2" />
                        </button>
                        <button
                          v-if="!r.inside"
                          type="button"
                          class="mux-pids__act mux-pids__raw"
                          :title="
                            t(
                              'Raw: the PIDs of this service as they come, with a PAT, SDT and EIT that tell of it alone'
                            )
                          "
                          :aria-label="t('Play this service raw')"
                          @click.stop="playRawService(r.group)"
                        >
                          <Binary :size="14" :stroke-width="2" />
                        </button>
                      </template>
                    </td>
                  </tr>
                  <tr
                    v-else-if="r.find"
                    class="mux-pids__find"
                    :class="{ 'mux-pids__find--leaf': !r.kids, 'mux-pids__find--stream': r.find.find.stream }"
                    :data-level="r.level"
                    :data-find="r.find.find.id"
                    @click="toggle(r)"
                  >
                    <td class="mux-pids__name mux-pids__find-name" :style="{ '--lvl': r.level }">
                      <button
                        v-if="r.kids"
                        type="button"
                        class="mux-pids__toggle"
                        :aria-expanded="r.open"
                        :aria-label="r.open ? t('Collapse') : t('Expand')"
                        @click.stop="toggle(r)"
                      >
                        <ChevronDown v-if="r.open" :size="14" :stroke-width="2" />
                        <ChevronRight v-else :size="14" :stroke-width="2" />
                      </button>
                      <span v-else class="mux-pids__toggle-space" />
                      <span v-if="r.find.find.title" class="mux-pids__stage">{{ r.find.find.title }}</span>
                      <span v-if="findName(r.find.find)" class="mux-pids__title">{{ findName(r.find.find) }}</span>
                      <span
                        v-if="r.find.find.network"
                        class="mux-pids__network"
                        :title="t('The network its NIT named at the last scan')"
                        >{{ r.find.find.network }}</span
                      >
                      <span v-if="!r.find.find.stream && r.kids" class="mux-pids__muted">({{ r.kids }})</span>
                    </td>
                    <td class="mux-pids__nowrap mux-pids__muted">{{ findAddress(r.find) }}</td>
                    <td class="mux-pids__num">{{ r.find.carrier?.rateText ?? r.find.rateText }}</td>
                    <!-- (an input stream of BBFrames: what it takes of the carrier) -->
                    <template v-if="r.find.carrier">
                      <td class="mux-pids__num">{{ pct(r.find.carrier.share) }}</td>
                      <td>
                        <div
                          class="mux-pids__bar"
                          :style="{ width: barWidth(r.find.carrier.share, r.find.carrier.max) }"
                        >
                          <span
                            class="mux-pids__seg mux-pids__seg--data"
                            :title="`${pct(r.find.carrier.share) || '0'} % · ${r.find.carrier.rateText}`"
                          />
                        </div>
                      </td>
                    </template>
                    <!-- (what its probe tells is a line of its own length: it
                         takes the columns a find has nothing for) -->
                    <td
                      :colspan="r.find.carrier ? 3 : 5"
                      class="mux-pids__muted mux-pids__find-info"
                      :title="findInfo(r)"
                    >
                      {{ findInfo(r) }}
                    </td>
                    <td class="mux-pids__acts">
                      <a
                        v-if="framesUrl(r.find)"
                        class="mux-pids__act mux-pids__frames"
                        :href="framesUrl(r.find)"
                        :download="framesName(name, r.find)"
                        :title="t('Capture: its baseband frames of {0} seconds, as a pcap file (a frame in a UDP packet each)', String(CAPTURE_SECS))"
                        :aria-label="t('Capture its baseband frames')"
                        @click.stop
                      >
                        <Layers :size="14" :stroke-width="2" />
                      </a>
                      <a
                        v-if="captureUrl(r.find.find)"
                        class="mux-pids__act mux-pids__capture"
                        :href="captureUrl(r.find.find)"
                        :download="captureName(name, r.find.find)"
                        :title="t('Capture: its multicast and broadcast IP packets of {0} seconds, as a pcap file', String(CAPTURE_SECS))"
                        :aria-label="t('Capture its IP packets')"
                        @click.stop
                      >
                        <Download :size="14" :stroke-width="2" />
                      </a>
                    </td>
                  </tr>
                  <tr
                    v-else-if="r.pid"
                    class="mux-pids__pid"
                    :class="{
                      'mux-pids__pid--top': r.level === 0,
                      'mux-pids__pid--sub': r.pid.sub,
                      'mux-pids__pid--head': r.kids > 0,
                      'mux-pids__pid--ref': r.pid.ref,
                    }"
                    :data-level="r.level"
                    @click="toggle(r)"
                  >
                    <td class="mux-pids__name mux-pids__pid-name" :style="{ '--lvl': r.level }">
                      <button
                        v-if="r.kids"
                        type="button"
                        class="mux-pids__toggle mux-pids__subtoggle"
                        :aria-expanded="r.open"
                        :aria-label="r.open ? t('Collapse') : t('Expand')"
                        @click.stop="toggle(r)"
                      >
                        <ChevronDown v-if="r.open" :size="14" :stroke-width="2" />
                        <ChevronRight v-else :size="14" :stroke-width="2" />
                      </button>
                      <span v-else class="mux-pids__toggle-space" />
                      <span class="mux-pids__what" :class="{ 'mux-pids__title': r.level === 0 }">{{
                        r.pid.what || '–'
                      }}</span>
                      <span v-if="r.kids" class="mux-pids__muted">({{ r.kids }})</span>
                      <span
                        v-if="r.pid.shared"
                        class="mux-pids__muted"
                        :title="t('More than one service or table names this PID: it counts in each')"
                      >
                        {{ t('(shared)') }}
                      </span>
                    </td>
                    <td class="mux-pids__nowrap" :class="{ 'mux-pids__muted': r.pid.ref }">
                      {{ pidText(r.pid.pid) }}
                    </td>
                    <td class="mux-pids__num">{{ r.pid.rateText }}</td>
                    <td class="mux-pids__num">{{ pct(r.pid.share) }}</td>
                    <td>
                      <div
                        v-if="!r.pid.ref"
                        class="mux-pids__bar"
                        :style="{ width: barWidth(r.pid.share, r.scale) }"
                      >
                        <span
                          class="mux-pids__seg"
                          :class="`mux-pids__seg--${r.pid.kind}`"
                          :title="`${kindName(r.pid.kind)}: ${pct(r.pid.share) || '0'} % · ${r.pid.rateText}`"
                        />
                      </div>
                    </td>
                    <td class="mux-pids__num">{{ pct(r.pid.scrambled) }}</td>
                    <td class="mux-pids__num">{{ r.pid.cc || '' }}</td>
                    <!-- (what the packets show, where the name does not say it already) -->
                    <td>{{ r.pid.what.startsWith(r.pid.content) ? '' : r.pid.content }}</td>
                    <td class="mux-pids__acts">
                      <button
                        v-if="!r.pid.ref && !r.inside"
                        type="button"
                        class="mux-pids__act mux-pids__raw"
                        :title="t('Raw: this PID alone, as it comes')"
                        :aria-label="t('Play this PID raw')"
                        @click.stop="playRawPid(r.pid.pid)"
                      >
                        <Binary :size="14" :stroke-width="2" />
                      </button>
                    </td>
                  </tr>
                </template>
              </tbody>
            </table>
            <p v-if="shown.more" class="mux-pids__muted mux-pids__more">
              {{ tn('{0} more row is not shown.', '{0} more rows are not shown.', shown.more) }}
            </p>
          </div>
        </template>
      </div>
      <DataTable
        v-else-if="view === 'pids'"
        :value="rows"
        data-key="pid"
        sort-field="pid"
        :sort-order="1"
        scrollable
        scroll-height="60vh"
        striped-rows
        size="small"
        class="mux-pids__table"
      >
        <template #empty>
          <p class="mux-pids__muted">{{ cur?.running ? t('No PIDs.') : t('No data yet.') }}</p>
        </template>
        <Column field="pid" :header="t('PID')" sortable style="width: 120px">
          <template #body="{ data: row }">{{ pidText((row as PidRow).pid) }}</template>
        </Column>
        <Column field="rate" :header="t('Rate')" sortable style="width: 110px" class="mux-pids__num">
          <template #body="{ data: row }">{{ (row as PidRow).rateText }}</template>
        </Column>
        <Column field="share" header="%" sortable style="width: 60px" class="mux-pids__num">
          <template #body="{ data: row }">{{ pct((row as PidRow).share) }}</template>
        </Column>
        <Column field="services" :header="t('Services')" sortable />
        <Column field="content" :header="t('Content')" sortable style="min-width: 180px" />
        <Column
          field="scrambled"
          :header="t('Scrambled %')"
          sortable
          style="width: 95px"
          class="mux-pids__num"
        >
          <template #body="{ data: row }">{{ pct((row as PidRow).scrambled) }}</template>
        </Column>
        <Column field="cc" :header="t('CC errors')" sortable style="width: 90px" class="mux-pids__num">
          <template #body="{ data: row }">{{ (row as PidRow).cc || '' }}</template>
        </Column>
      </DataTable>
      <DataTable
        v-else-if="view === 'sdt'"
        :value="sdtRows"
        scrollable
        scroll-height="60vh"
        striped-rows
        size="small"
        sort-field="sid"
        :sort-order="1"
        class="mux-pids__table mux-pids__sdt"
      >
        <template v-if="sdtOthers || sdtIds.length" #header>
          <p v-for="ids in sdtIds" :key="`${ids.tsid}.${ids.onid}`" class="mux-pids__sdt-ids">
            {{ t('This SDT tells of its transport stream: TSID {0} · ONID {1}', idText(ids.tsid), idText(ids.onid)) }}
            <span
              v-if="sdtExpectedText"
              class="mux-pids__sdt-expected"
              :class="sdtIdsDiffer(ids) ? 'mux-pids__warn' : 'mux-pids__muted'"
            >
              ·
              {{
                sdtIdsDiffer(ids)
                  ? t('not as expected: {0}', sdtExpectedText)
                  : t('expected: {0}', sdtExpectedText)
              }}
            </span>
          </p>
          <label v-if="sdtOthers" class="mux-pids__check">
            <input v-model="sdtOther" type="checkbox" class="mux-pids__sdt-other" />
            {{ t('Also the services of other transport streams ({0})', String(sdtOthers)) }}
          </label>
        </template>
        <template #empty>
          <span class="mux-pids__muted">{{ cur?.running ? t('No SDT yet.') : t('No data yet.') }}</span>
        </template>
        <Column v-if="sdtOther" :header="t('TS')" sortable field="tsid" style="width: 150px">
          <template #body="{ data: sv }">
            {{ (sv as SdtService).actual ? t('this one') : `${(sv as SdtService).tsid} / ${idText((sv as SdtService).onid)}` }}
          </template>
        </Column>
        <Column field="sid" :header="t('SID')" sortable style="width: 130px">
          <template #body="{ data: sv }">{{ idText((sv as SdtService).sid) }}</template>
        </Column>
        <Column field="name" :header="t('Name')" sortable style="min-width: 180px" />
        <Column field="provider" :header="t('Provider')" sortable style="min-width: 140px" />
        <Column field="kind" :header="t('Type')" sortable style="width: 90px" />
        <Column field="running" :header="t('Status')" sortable style="width: 110px">
          <template #body="{ data: sv }">{{ runningText((sv as SdtService).running) }}</template>
        </Column>
        <Column field="scrambled" :header="t('Scrambled')" sortable style="width: 100px">
          <template #body="{ data: sv }">{{ (sv as SdtService).scrambled ? t('yes') : '' }}</template>
        </Column>
        <Column :header="t('EIT on this mux')" style="width: 170px">
          <template #body="{ data: sv }">
            {{
              [
                (sv as SdtService).eitNowNext ? t('now/next') : '',
                (sv as SdtService).eitSchedule ? t('schedule') : '',
              ]
                .filter(Boolean)
                .join(', ')
            }}
          </template>
        </Column>
      </DataTable>
      <DataTable
        v-else-if="view === 'eit'"
        :value="eit"
        scrollable
        scroll-height="60vh"
        striped-rows
        size="small"
        sort-field="sid"
        :sort-order="1"
        class="mux-pids__table mux-pids__eit"
      >
        <template #empty>
          <span class="mux-pids__muted">
            {{ cur?.running ? t('No EIT of now and next on this mux (yet).') : t('No data yet.') }}
          </span>
        </template>
        <Column field="sid" :header="t('SID')" sortable style="width: 130px">
          <template #body="{ data: e }">{{ idText((e as EitService).sid) }}</template>
        </Column>
        <Column :header="t('Service')" style="min-width: 160px">
          <template #body="{ data: e }">{{ eitName(e as EitService) }}</template>
        </Column>
        <Column :header="t('Now')" style="min-width: 240px">
          <template #body="{ data: e }">
            <span :title="(e as EitService).now?.text">{{ eventText((e as EitService).now) }}</span>
          </template>
        </Column>
        <Column :header="t('Next')" style="min-width: 240px">
          <template #body="{ data: e }">
            <span :title="(e as EitService).next?.text">{{ eventText((e as EitService).next) }}</span>
          </template>
        </Column>
      </DataTable>
      <div v-else class="mux-pids__nit">
        <p v-if="!nets.length" class="mux-pids__muted">
          {{ !cur?.running ? t('No data yet.') : view === 'bat' ? t('No BAT yet.') : t('No NIT yet.') }}
        </p>
        <section v-for="n in nets" :key="`${view}.${n.actual}.${n.nid}`" class="mux-pids__net">
          <h3 class="mux-pids__net-head">
            <template v-if="view === 'bat'">{{ t('Bouquet') }}</template>
            <template v-else>{{ n.actual ? t('Its network') : t('Another network') }}</template>: {{ n.name || '–' }}
            <span class="mux-pids__muted">
              <template v-if="n.orbits.length">· {{ n.orbits.join(', ') }}</template>
              ·
              {{ view === 'bat' ? t('bouquet id {0}', idText(n.nid)) : t('network id {0}', idText(n.nid)) }}
              · {{ t('version {0}', String(n.version)) }} ·
              {{ t('{0} of {1} sections', String(n.sections), String(n.last + 1)) }}
            </span>
          </h3>
          <ul v-if="n.descs.length" class="mux-pids__descs">
            <li v-for="(d, i) in n.descs" :key="i">
              <span class="mux-pids__desc-name">{{ d.name }}</span> {{ d.text }}
            </li>
          </ul>
          <DataTable
            v-if="n.ts.length"
            :value="n.ts"
            striped-rows
            size="small"
            class="mux-pids__table"
          >
            <Column field="tsid" :header="t('TSID')" sortable style="width: 90px" />
            <Column field="onid" :header="t('ONID')" sortable style="width: 90px">
              <template #body="{ data: ts }">{{ idText((ts as NitTs).onid) }}</template>
            </Column>
            <Column
              v-if="n.orbits.length"
              field="orbit"
              :header="t('Position')"
              sortable
              style="width: 90px"
            />
            <Column
              v-if="view !== 'bat'"
              field="delivery"
              :header="t('Tuning')"
              sortable
              style="min-width: 260px"
            />
            <Column :header="t('Services')" :style="{ width: view === 'bat' ? '260px' : '170px' }">
              <template #body="{ data: ts }">
                <span :title="serviceList((ts as NitTs).services)">
                  {{ serviceSummary((ts as NitTs).services) }}
                </span>
              </template>
            </Column>
            <Column :header="t('Other descriptors')">
              <template #body="{ data: ts }">{{ nitOther(ts as NitTs) }}</template>
            </Column>
          </DataTable>
        </section>
      </div>
    </template>
  </Dialog>
</template>

<style scoped>
/* the way to a sub-mux: a line below the title, each level after a mark */
.mux-pids__way {
  display: flex;
  flex-wrap: wrap;
  gap: 0 var(--tvh-space-2);
  margin: 0 0 var(--tvh-space-3);
  padding: 0;
  list-style: none;
  font-size: var(--tvh-text-sm);
  color: var(--tvh-text-muted);
}
.mux-pids__way li::before {
  content: '›';
  margin-right: var(--tvh-space-2);
}
.mux-pids__way li:last-child {
  color: var(--tvh-text);
}
.mux-pids__head {
  display: flex;
  flex-wrap: wrap;
  gap: var(--tvh-space-2) var(--tvh-space-4);
  margin-bottom: var(--tvh-space-3);
  font-size: var(--tvh-text-sm);
}
.mux-pids__muted {
  color: var(--tvh-text-muted);
}
.mux-pids__warn {
  color: var(--tvh-warning, var(--tvh-error));
}
.mux-pids__held {
  display: inline-flex;
  align-items: center;
  gap: var(--tvh-space-2);
}
.mux-pids__error {
  color: var(--tvh-error);
  font-size: var(--tvh-text-sm);
}
.mux-pids__confirm {
  display: flex;
  flex-direction: column;
  align-items: flex-start;
  gap: var(--tvh-space-3);
}
.mux-pids__views {
  display: inline-flex;
  gap: var(--tvh-space-1);
}
.mux-pids__nit {
  max-height: 60vh;
  overflow: auto;
  font-size: var(--tvh-text-sm);
}
.mux-pids__net + .mux-pids__net {
  margin-top: var(--tvh-space-4);
}
.mux-pids__net-head {
  margin: 0 0 var(--tvh-space-2);
  font-size: var(--tvh-text-lg);
  font-weight: 600;
}
.mux-pids__net-head .mux-pids__muted {
  font-weight: 400;
}
.mux-pids__descs {
  margin: 0 0 var(--tvh-space-2);
  padding-left: var(--tvh-space-4);
}
.mux-pids__desc-name {
  font-weight: 600;
}
/* The kinds of the bars: three hues that stay apart in every pair, also
 * for colour-blind readers, each stepped for its surface; the null packets
 * are no kind of content: a grey. Names and numbers stand beside them. */
.mux-pids__tree-view {
  --mux-pids-video: #257de0;
  --mux-pids-audio: #f47230;
  --mux-pids-data: #00b894;
  --mux-pids-null: #b6bdc8;
  font-size: var(--tvh-text-sm);
}
[data-theme='dark'] .mux-pids__tree-view,
[data-theme='access'] .mux-pids__tree-view {
  --mux-pids-video: #338ced;
  --mux-pids-audio: #e76624;
  --mux-pids-data: #00a888;
  --mux-pids-null: #5b6573;
}
.mux-pids__seg {
  flex: 1 1 0;
  min-width: 0;
  height: 100%;
}
.mux-pids__seg--video {
  background: var(--mux-pids-video);
}
.mux-pids__seg--audio {
  background: var(--mux-pids-audio);
}
.mux-pids__seg--data {
  background: var(--mux-pids-data);
}
.mux-pids__seg--null {
  background: var(--mux-pids-null);
}
.mux-pids__usage {
  display: flex;
  flex-wrap: wrap;
  align-items: center;
  gap: var(--tvh-space-2) var(--tvh-space-4);
  margin-bottom: var(--tvh-space-3);
}
/* (the gaps between the segments show the surface) */
.mux-pids__usage-bar {
  display: flex;
  flex: 1 0 100%;
  gap: 2px;
  height: 14px;
  border-radius: 4px;
  overflow: hidden;
}
.mux-pids__legend {
  display: flex;
  flex-wrap: wrap;
  gap: var(--tvh-space-1) var(--tvh-space-4);
  margin: 0;
  padding: 0;
  list-style: none;
}
.mux-pids__legend-item {
  display: inline-flex;
  align-items: center;
  gap: var(--tvh-space-1);
}
.mux-pids__key {
  display: inline-block;
  width: 10px;
  height: 10px;
  border-radius: 2px;
}
.mux-pids__tools {
  display: inline-flex;
  align-items: center;
  gap: var(--tvh-space-2);
  margin-left: auto;
}
.mux-pids__order {
  display: inline-flex;
  align-items: center;
  gap: var(--tvh-space-1);
}
.mux-pids__select {
  padding: 2px 6px;
  background: var(--tvh-bg-page);
  color: var(--tvh-text);
  border: 1px solid var(--tvh-border);
  border-radius: var(--tvh-radius-sm);
  font: inherit;
}
.mux-pids__scroll {
  max-height: 56vh;
  overflow: auto;
}
.mux-pids__tree {
  width: 100%;
  border-collapse: collapse;
  font-variant-numeric: tabular-nums;
}
.mux-pids__tree th {
  position: sticky;
  top: 0;
  z-index: 1;
  padding: 6px 8px;
  background: var(--tvh-bg-surface);
  border-bottom: 1px solid var(--tvh-border);
  font-weight: 600;
  text-align: left;
  white-space: nowrap;
}
.mux-pids__tree td {
  padding: 4px 8px;
  border-bottom: 1px solid var(--tvh-border);
  vertical-align: middle;
}
.mux-pids__tree th.mux-pids__num,
.mux-pids__tree td.mux-pids__num {
  text-align: right;
  white-space: nowrap;
}
.mux-pids__nowrap {
  white-space: nowrap;
}
.mux-pids__time {
  flex-basis: 100%;
  color: var(--tvh-text-muted);
}
.mux-pids__sdt-ids {
  margin: 0 0 var(--tvh-space-1);
  font-weight: normal;
}
.mux-pids__check {
  display: inline-flex;
  align-items: center;
  gap: var(--tvh-space-2);
  font-weight: normal;
}
.mux-pids__acts-head {
  width: 1%;
}
.mux-pids__acts {
  white-space: nowrap;
  text-align: right;
}
.mux-pids__act {
  display: inline-flex;
  align-items: center;
  justify-content: center;
  width: 1.5rem;
  height: 1.5rem;
  padding: 0;
  border: none;
  border-radius: var(--tvh-radius-sm);
  background: none;
  color: var(--tvh-text-muted);
  cursor: pointer;
  vertical-align: middle;
}
.mux-pids__act:hover {
  background: color-mix(in srgb, var(--tvh-primary) var(--tvh-hover-strength), transparent);
  color: var(--tvh-text);
}
.mux-pids__act:focus-visible {
  outline: 2px solid var(--tvh-focus);
}
/* (the capture is a link: it looks as the buttons beside it) */
a.mux-pids__act {
  text-decoration: none;
}
/* (a row with rows below it) */
.mux-pids__pid--head {
  cursor: pointer;
}
.mux-pids__pid--head:hover {
  background: color-mix(in srgb, var(--tvh-primary) var(--tvh-hover-strength), transparent);
}
.mux-pids__bar-head {
  width: 18%;
  min-width: 140px;
}
/* a stream a stage found: the row of a find, the stage as a label */
.mux-pids__find {
  cursor: pointer;
}
.mux-pids__find--leaf {
  cursor: default;
}
.mux-pids__find:not(.mux-pids__find--leaf):hover {
  background: color-mix(in srgb, var(--tvh-primary) var(--tvh-hover-strength), transparent);
}
.mux-pids__find-info {
  max-width: 0;
  overflow: hidden;
  text-overflow: ellipsis;
  white-space: nowrap;
}
.mux-pids__stage {
  display: inline-block;
  padding: 0 6px;
  border: 1px solid var(--tvh-border);
  border-radius: 9px;
  font-size: 0.85em;
  line-height: 1.5;
  color: var(--tvh-text-muted);
}
.mux-pids__group {
  cursor: pointer;
}
.mux-pids__group--leaf {
  cursor: default;
}
.mux-pids__group:not(.mux-pids__group--leaf):hover {
  background: color-mix(in srgb, var(--tvh-primary) var(--tvh-hover-strength), transparent);
}
/* (the name of a row: a step in for each level of the tree) */
.mux-pids__name {
  padding-left: calc(8px + var(--lvl, 0) * 1.3rem) !important;
  white-space: nowrap;
}
/* (what a PID is can be a line of its own: the BBFrames of a demodulator;
 * it breaks, the columns after it stay where they are) */
.mux-pids__what {
  display: inline-block;
  /* (the button before it and the count after it stay in the cell) */
  max-width: min(26rem, calc(100% - 4rem));
  white-space: normal;
  vertical-align: middle;
}
.mux-pids__name > * + * {
  margin-left: var(--tvh-space-1);
}
.mux-pids__title {
  font-weight: 600;
}
/* the network of the sub-mux tvheadend has of a find: beside its name, as
 * the tree shows it beside a sub-mux */
.mux-pids__network {
  color: var(--tvh-text-muted);
}
.mux-pids__toggle {
  display: inline-flex;
  align-items: center;
  justify-content: center;
  width: 1.2rem;
  height: 1.2rem;
  padding: 0;
  border: none;
  border-radius: var(--tvh-radius-sm);
  background: none;
  color: var(--tvh-text-muted);
  cursor: pointer;
  vertical-align: -3px;
}
.mux-pids__toggle:focus-visible {
  outline: 2px solid var(--tvh-focus);
}
.mux-pids__toggle-space {
  display: inline-block;
  width: 1.2rem;
}
.mux-pids__lock {
  vertical-align: -1px;
  color: var(--tvh-text-muted);
}
/* (a bar grows from the left; its end is rounded) */
.mux-pids__bar {
  display: flex;
  gap: 2px;
  height: 10px;
  border-radius: 0 4px 4px 0;
  overflow: hidden;
}
.mux-pids__table {
  width: 100%;
  font-variant-numeric: tabular-nums;
}
.mux-pids__table :deep(td.mux-pids__num) {
  text-align: right;
}
</style>
