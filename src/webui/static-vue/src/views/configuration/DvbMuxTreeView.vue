<!--
  SPDX-License-Identifier: GPL-3.0-or-later
  Copyright (C) 2026 Tvheadend contributors
-->
<script setup lang="ts">
/*
 * Configuration → DVB Inputs → Muxes.
 *
 * The muxes as a tree: network → transponder → the sub-muxes unpacked from
 * it (input streams of a multistream transponder, T2-MI, DAB ensembles, TS
 * in IP) → theirs, and the services of each mux. A sub-mux names the mux it
 * is in (`parent`) and how it is unpacked from its stream (`chain`, "stage
 * address / stage address"); the Address column shows the addresses of the
 * stages on its way from the row above, the Type column their titles. A
 * stage at the start of several chains that gives no TS (the GSE stream DAB
 * ensembles are in, the PID with IP the services of a DVB-NIP stream are
 * in) is a group row of its own, and so is what a scan found
 * that makes no sub-mux (`found_streams`): rows with no mux behind them,
 * see muxTree.ts. A group with only one sub-mux that tells nothing more
 * (the single stream of a T2-MI PID) is no row: the sub-mux stands in its
 * place. A sub-mux carried in a service of its parent (`parent_service`),
 * and a find in a service of its mux, names that service, its carrier, in
 * its row (once: a group shows it for the rows below it); the carrier is
 * not among the services of that mux.
 * A double click opens the editor of the mux, service or network.
 *
 * Rows are selected by a click (Ctrl/Cmd adds one, Shift a range) or
 * their check box; the toolbar adds a mux (to the network of the
 * selection, else one picked), edits the selection (several of a kind at
 * once) and deletes it: the services selected, else the muxes, and a
 * network only when nothing else is selected.
 *
 * The filter finds muxes by name, label, type, chain, what they carry,
 * provider network and tuning (all networks are loaded for it) and by
 * state (scan failed, disabled); the rows above a match open.
 * It optionally looks in the names of the services too.
 *
 * Live: Comet notifications of muxes and services (collected for a
 * second) reload the networks they belong to when these are open; a
 * closed network is marked and loads when it opens. The server is asked
 * for the network of a new mux or service (`idnode/load`).
 * The "On" box of a row enables a mux or service at once.
 *
 * The networks come from `mpegts/network/grid` (all of them: the muxes
 * of an IPTV network are a flat list; in the order of their orbital
 * position from west to east, then by name, the ones without a position
 * after them: compareNetworks), the muxes of a network from
 * `mpegts/mux/grid` when it is first expanded, the stages of the server
 * from `decap/stage/list` (their titles name the group rows). The tree is
 * built in `muxTree.ts`. "Reload" loads all again, the network of an
 * edited mux reloads when its editor closes.
 *
 * The tree is a tab of its own (DvbInputsLayout.vue); the lists of the
 * networks, the muxes and the services are the tabs after it (the grids:
 * sortable columns, a filter per column, phone layout).
 *
 * Scan: the button of a row queues a scan of its mux (`mpegts/mux/scan`);
 * the button of a network row scans all its muxes (`mpegts/network/scan`,
 * as the networks grid does). At a position a fixed dish and the rotor
 * both reach, such a scan goes through the rotor when the dish stands
 * there, else through the fixed dish; Scan of the toolbar can take one way
 * for the selection, or both. The network is then reloaded every 2 s until
 * these scans are over (or until no mux has ended for ten minutes).
 *
 * Services: expanding a mux shows what it holds on one level below it -
 * its sub-muxes, groups and finds, then its services (type, SID, CA
 * systems, channels; the disabled ones last), not those that carry its
 * sub-muxes or finds. The services of a network are loaded when the
 * first mux of it with services is expanded, or a row carried in one of
 * them shows, and again after a scan or an edit.
 *
 * One row for a mux and its service: an IPTV mux that has exactly one
 * service (by their number: one with several shows them below it), with
 * the type of that service; and a station.
 *
 * Stations: a sub-mux that can have one service only (an FM or AM station)
 * is one row with that service, nothing to expand: its frequency first -
 * as every row below a network starts with where it is in the band -, the
 * name of the service behind it, its SID; the row is the mux (edit, scan,
 * "On"), Play plays the service. An ensemble found by a radio is labelled
 * so too: its frequency (with the DAB block), then its name.
 *
 * TSID and ONID: of every mux as its PAT and SDT tell them - none where
 * the stage that makes the TS of a sub-mux made the id up (`made_tsid`,
 * `made_onid` of the stage list: an FM station, an ensemble's ONID). The
 * TSID of a DAB ensemble is its ensemble id. SID, TSID and ONID are written
 * in decimal or in hex, as chosen in the menu of the columns; the PIDs of
 * the addresses likewise, chosen apart.
 *
 * Columns: the ones between the name and the "On" box are shown or hidden
 * in the menu of the toolbar, and every field the grids of the networks,
 * the muxes and the services show can be a column behind them
 * (muxTreeFields.ts: a row shows the fields its kind has, as its grid
 * does; the grids are asked for the fields shown only). A view is a set of
 * columns - a preset, or the user's own, made by choosing columns; it is
 * kept in the browser (muxTreeColumns.ts), with how ids and PIDs are
 * written. The name of a row takes the room of what is hidden. The tree
 * only shows the values: they are edited in the editor of a row.
 *
 * Large setups: only the rows in view are rendered (windowing, the row
 * height measured); the grids send only the fields the tree shows
 * (`list`); the search in service names is one request to the server
 * for the first SERVICE_HITS_MAX matches. Loads run one at a time per
 * network (`serialized`).
 *
 * Keyboard: the table is a treegrid with an active row (see onKeydown).
 *
 * What the grids had for their rows is here too: a network is added
 * (its class picked first), enabled by its "On" box, selected, edited,
 * deleted and scanned as a mux is; the services of the selection - or all
 * - go to the Service Mapper; "Maintenance" removes the services not seen
 * for a week; the Info button of a service shows its streams.
 *
 * Services by age: a choice shows only the services made lately, or not
 * seen for long, below their muxes (a search on the server by `created` /
 * `last_seen`, as the search in the service names).
 *
 * Hide: as the lists do by their Hide mode, the tree leaves out the
 * disabled networks and the inactive services, or all that is disabled;
 * or only the ignored muxes (see `hideMode`) - at first that.
 *
 * Sub-muxes: the button of a mux row adds one by hand: a chain of stages
 * that starts with one taking what the mux gives (`stream_kind`) and
 * ends in a TS, and an optional label (`decap/submux/create`).
 */
import {
  computed,
  nextTick,
  onBeforeUnmount,
  onMounted,
  onUpdated,
  ref,
  shallowRef,
  triggerRef,
  watch,
} from 'vue'
import Button from 'primevue/button'
import Popover from 'primevue/popover'
import {
  Activity,
  ChevronDown,
  ChevronRight,
  Crosshair,
  HelpCircle,
  Info,
  KeyRound,
  ListPlus,
  Lock,
  Pencil,
  Play,
  Plus,
  Radar,
  RefreshCw,
  ScanSearch,
  Trash2,
} from 'lucide-vue-next'
import IdnodeEditor from '@/components/IdnodeEditor.vue'
import BlindscanDialog from './BlindscanDialog.vue'
import LnbAlignDialog from './LnbAlignDialog.vue'
import MuxPidsDialog from './MuxPidsDialog.vue'
import { useCapabilitiesStore } from '@/stores/capabilities'
import IdnodePickEntityDialog from '@/components/IdnodePickEntityDialog.vue'
import ActionMenu from '@/components/ActionMenu.vue'
import CollapsibleSection from '@/components/CollapsibleSection.vue'
import IdnodePickClassDialog from '@/components/IdnodePickClassDialog.vue'
import ServiceMapperDialog from '@/components/ServiceMapperDialog.vue'
import MuxAddSubMuxDialog from '@/components/MuxAddSubMuxDialog.vue'
import BissKeyDialog from '@/components/BissKeyDialog.vue'
import ServiceStreamsDialog from '@/components/ServiceStreamsDialog.vue'
import SettingsPopover from '@/components/SettingsPopover.vue'
import SearchInput from '@/components/SearchInput.vue'
import { apiCall } from '@/api/client'
import { cometClient } from '@/api/comet'
import type { ActionDef } from '@/types/action'
import type { ColumnDef } from '@/types/column'
import type { IdnodeNotification } from '@/types/comet'
import { useStaleDataRecovery } from '@/composables/useStaleDataRecovery'
import { useAccessStore } from '@/stores/access'
import { useIdnodeClassStore } from '@/stores/idnodeClass'
import { useConfirmDialog } from '@/composables/useConfirmDialog'
import { useHelp } from '@/composables/useHelp'
import { useI18n } from '@/composables/useI18n'
import { useToastNotify } from '@/composables/useToastNotify'
import { useServiceMaintenance } from '@/composables/useServiceMaintenance'
import { apiErrorMessage } from '@/utils/apiErrorMessage'
import { openPlay } from '@/utils/playUrl'
import { serialized } from '@/utils/serialized'
import { formatMuxFrequency } from './muxFrequency'
import { allBothWays, hasBothWays, scanWayActions, type ScanWay } from './scanWays'
import { offersBissKey } from './bissKey'
import { subMuxesOf } from './blindscan'
import {
  columnLabel,
  COLUMN_PRESETS,
  COLUMN_WIDTH,
  ACTION_WIDTH,
  FIXED_WIDTH,
  NAME_MIN_WIDTH,
  CUSTOM_VIEW,
  defaultOptions,
  loadTreeOptions,
  saveTreeOptions,
  TREE_COLUMNS,
  viewColumns,
  type TreeColumn,
  type TreeOptions,
  type ViewColumns,
} from './muxTreeColumns'
import {
  fieldColumns,
  fieldLabel,
  fieldText,
  KIND_CLASS,
  listAddsField,
  type FieldColumn,
  type KindMeta,
  type RowKind as FieldKind,
} from './muxTreeFields'
import {
  buildMuxTree,
  caidList,
  containsMatch,
  countMuxes,
  exactMatch,
  expandableKeys,
  ensembleId,
  enabledMuxes,
  notIgnoredMuxes,
  filterTree,
  idText,
  isCarrier,
  isIptv,
  isOneRow,
  isSubMux,
  MUX_FIELDS,
  muxHead,
  muxSearchText,
  nodeAddress,
  nodeInfo,
  nodeType,
  muxOnid,
  muxTsid,
  ownServiceCount,
  pathTo,
  scanEnabled,
  scanPending,
  scanQueued,
  scanResultText,
  scanResultTitle,
  cnNeedText,
  cnNeedTitle,
  SCAN_RESULT_FAIL,
  SCAN_STATE_ACTIVE,
  SCAN_STATE_IPEND,
  SERVICE_FIELDS,
  servicesByMux,
  serviceDataName,
  serviceKindName,
  serviceTypeTitle,
  stagesFrom,
  stageText,
  subtreeCounts,
  stageOf,
  tuningLabel,
  type DecapStage,
  type IdFormat,
  type LoadedServices,
  type MuxHead,
  type MuxRow,
  type MuxTreeNode,
  type ServiceRow,
  type TreeFilterResult,
  compareNetworks,
  networkGroup,
  orbitalOf,
  NETWORK_GROUPS,
  type NetworkGroup,
} from './muxTree'

const { t, tn } = useI18n()
const access = useAccessStore()
const confirmDialog = useConfirmDialog()
const toast = useToastNotify()
const help = useHelp()

interface NetworkEntry {
  uuid: string
  name: string
  /* a disabled network scans none of its muxes */
  enabled: boolean
  /* its name in the rows of its muxes and services (`mn_display_name`:
   * "unknown" when it has none) */
  serverName: string
  numMux: number
  numSvc: number
  numChn: number
  /* its row of the networks grid: the fields shown as columns */
  row: Record<string, unknown>
  /* a DVB-S network (it has an orbital position): it can be blindscanned */
  dvbs: boolean
  /* its orbital position, degrees east (west negative): the order of the
   * tree; none set: undefined */
  orbital?: number
  /* the group of the tree it is in: DVB, IPTV, SDR */
  group: NetworkGroup
}

interface GridResponse<T> {
  entries?: T[]
}

interface FlatRow {
  key: string
  depth: number
  /* a group of networks: its kind and how many of them it shows */
  group?: { id: NetworkGroup; count: number }
  network?: NetworkEntry
  /* a mux */
  node?: MuxTreeNode
  /* a row with no mux behind it: a group of sub-muxes, a find of a scan */
  virtual?: MuxTreeNode
  hasChildren: boolean
  open: boolean
  loading?: boolean
  /* stands for the services of a mux that the Hide mode leaves out: their number */
  hidden?: number
  /* a network or transponder row: its name uses the address column too (a
   * transponder: its tuning there) */
  wide?: boolean
  /* a service of a mux */
  service?: ServiceRow
  /* the network of a mux, virtual or service row */
  net?: NetworkEntry
  /* a "Loading…" row of services: the network they are loaded for */
  servicesOf?: NetworkEntry
  /* a mux that the filter only shows because there is a match below it */
  way?: boolean
}

const networks = ref<NetworkEntry[]>([])
/* What is loaded is replaced as a whole, shallow: thousands of rows are
 * not made reactive one by one */
const trees = shallowRef<Record<string, MuxTreeNode[]>>({})
/* the rows the trees are built of, by network: built again when the
 * stages (their titles) come */
const muxRows = new Map<string, MuxRow[]>()
/* (the sets and maps of the view are replaced, never changed in place:
 * shallow, so that has() of each row is no dependency of its own) */
const loadingNets = shallowRef(new Set<string>())
const expanded = shallowRef(new Set<string>())
/* per network: its services by mux uuid (loaded when needed) */
const services = shallowRef<Record<string, Map<string, ServiceRow[]>>>({})
const onlyWithSubMuxes = ref(false)

/* Hide: what the grids of the muxes and of the services leave out by their
 * "Hide" mode (`hidemode` of the server, api_mpegts.c), here for the tree:
 *   none     nothing - the tree shows all, with what is disabled marked
 *   ignored  the muxes that are ignored (the twins of the transponders of
 *            the satellite beside), with what is unpacked from them; the
 *            rest as with none. Of the tree alone: the services are asked
 *            for with none. At first this one
 *   default  the disabled networks with all in them, and the services that
 *            are inactive: of a disabled mux, or not seen in a scan yet
 *   all      also every mux that is disabled or ignored, with what is
 *            unpacked from it, and every disabled service
 * The networks and the muxes are left out here (the tree has all of them
 * loaded, and a sub-mux goes with its parent); the services by the server,
 * which knows the ones not seen yet. Not kept: as in the grids, a choice of
 * the visit. */
type HideMode = 'none' | 'ignored' | 'default' | 'all'
const hideMode = ref<HideMode>('ignored')
/* the Hide mode of the server (the services): the tree hides the ignored muxes itself */
const serverHide = computed(() => (hideMode.value === 'ignored' ? 'none' : hideMode.value))
const hidesNetwork = (net: NetworkEntry) => serverHide.value !== 'none' && !net.enabled
/* ... of the service search: its hits on ignored muxes would have no row,
 * and take places of the limit (SERVICE_HITS_MAX) and count as found */
const searchHide = computed(() => hideMode.value)

/* Columns. A view is a set of them: a preset, or the user's own
 * ("Custom") - the columns of the tree it hides and the fields of the grids
 * it shows as columns behind them. Choosing a column makes the view shown
 * the user's own and goes on from it. The view, the user's own and how ids
 * and PIDs are written are kept in the browser. `col.sid` and so on tell
 * the template which columns of the tree are shown, `fieldCols` the fields */
const FIELD_COLUMNS = fieldColumns()
const treeOptions = loadTreeOptions(FIELD_COLUMNS.map((c) => c.field))
const viewKey = ref(treeOptions.view)
const customView = shallowRef<ViewColumns>(treeOptions.custom)
const idFormat = ref<IdFormat>(treeOptions.ids)
const pidFormat = ref<IdFormat>(treeOptions.pids)
const shownView = computed(() => viewColumns({ view: viewKey.value, custom: customView.value }))
const col = computed(
  () => Object.fromEntries(TREE_COLUMNS.map((c) => [c, !shownView.value.hidden.has(c)])) as Record<TreeColumn, boolean>,
)
const fieldCols = computed(() => FIELD_COLUMNS.filter((c) => shownView.value.fields.includes(c.field)))
/* the provider of a service has a column of its own: not with the name then */
const providerColumn = computed(() => shownView.value.fields.includes('provider'))
const currentOptions = computed<TreeOptions>(() => ({
  view: viewKey.value,
  custom: customView.value,
  ids: idFormat.value,
  pids: pidFormat.value,
}))
const optionsDefault = computed(() => defaultOptions(currentOptions.value))
watch(currentOptions, (o) => saveTreeOptions(o))
/* (the rows made of what a scan found carry a PID in their label) */
watch(pidFormat, () => rebuildTrees())

/* the user's own view, made of the one shown with this change */
function customize(change: (v: { hidden: Set<TreeColumn>; fields: Set<string> }) => void) {
  const v = { hidden: new Set(shownView.value.hidden), fields: new Set(shownView.value.fields) }
  change(v)
  customView.value = { hidden: v.hidden, fields: FIELD_COLUMNS.map((c) => c.field).filter((f) => v.fields.has(f)) }
  viewKey.value = CUSTOM_VIEW
}

const flip = <T,>(set: Set<T>, x: T) => (set.has(x) ? set.delete(x) : set.add(x))

function toggleColumn(c: TreeColumn) {
  customize((v) => flip(v.hidden, c))
}

function toggleField(field: string) {
  customize((v) => flip(v.fields, field))
}

function resetColumns() {
  viewKey.value = 'default'
  customView.value = { hidden: new Set(), fields: [] }
  idFormat.value = 'dec'
  pidFormat.value = 'dec'
}

/* The fields of the grids as columns: what they are called and the names
 * of their values come with the metadata of the three classes (asked for
 * once; before it is there a field goes by the label of its grid) */
const idnodeClass = useIdnodeClassStore()
const kindMeta = computed<KindMeta>(() => ({
  network: idnodeClass.get(KIND_CLASS.network),
  mux: idnodeClass.get(KIND_CLASS.mux),
  service: idnodeClass.get(KIND_CLASS.service),
}))
/* the field columns a kind of row has, for its group of the menu */
const FIELD_GROUPS: { kind: FieldKind; title: () => string; columns: FieldColumn[] }[] = [
  { kind: 'network', title: () => t('Network fields'), columns: FIELD_COLUMNS.filter((c) => c.defs.network) },
  { kind: 'mux', title: () => t('Mux fields'), columns: FIELD_COLUMNS.filter((c) => c.defs.mux) },
  { kind: 'service', title: () => t('Service fields'), columns: FIELD_COLUMNS.filter((c) => c.defs.service) },
]

function groupSummary(columns: FieldColumn[]): string {
  const n = columns.filter((c) => shownView.value.fields.includes(c.field)).length
  return n ? t('{0} of {1}', n, columns.length) : ''
}

/* the grids are asked for the fields shown only: with the fields the tree
 * is built of, those of the columns chosen */
const fieldsOf = (kind: FieldKind) => fieldCols.value.filter((c) => c.defs[kind]).map((c) => c.field)
/* (a field the tree is built of anyway - the frequency of a mux - is asked for once) */
const listOf = (base: string, kind: FieldKind) => [...new Set([...base.split(','), ...fieldsOf(kind)])].join(',')
const muxList = computed(() => listOf(MUX_FIELDS, 'mux'))
const serviceList = computed(() => listOf(SERVICE_FIELDS, 'service'))
/* a field chosen that the rows loaded do not have yet: they load again */
watch(muxList, (now, before) => {
  if (!listAddsField(now, before)) return
  for (const net of networks.value) if (hasMuxes(net.uuid)) void loadMuxes(net, false)
})
watch(serviceList, (now, before) => {
  if (!listAddsField(now, before)) return
  for (const net of networks.value) refreshServices(net)
  void searchServiceNames()
})

/* The row a field column has a value of, and its kind: a network, a mux or
 * a service - a station is both, its mux first; a row with no mux behind
 * it has none */
function fieldCell(
  r: FlatRow,
  fc: FieldColumn,
): { kind: FieldKind; row: Record<string, unknown>; def: ColumnDef } | null {
  const at = (kind: FieldKind, row: unknown) => {
    const def = fc.defs[kind]
    return def && row ? { kind, row: row as Record<string, unknown>, def } : null
  }
  if (r.network) return at('network', r.network.row)
  if (r.service) return at('service', r.service)
  if (r.node) return at('mux', r.node.row) ?? at('service', stationOf(r))
  return null
}

/* ... and its value as text, where the grid has no component for the cell */
function fieldCellText(r: FlatRow, fc: FieldColumn): string {
  const cell = fieldCell(r, fc)
  return cell ? fieldText(fc, cell.kind, cell.row, kindMeta.value) : ''
}

/* The px of the table at least: the room of the name, of what every row
 * has, of the columns of the tree shown and of the fields behind them - a
 * narrower view scrolls sideways (the widths of the columns are fixed: what
 * is left would be taken from the name alone, down to nothing) */
const tableMinWidth = computed(() => {
  const columns = TREE_COLUMNS.reduce((n, c) => n + (col.value[c] ? COLUMN_WIDTH[c] : 0), 0)
  const fields = fieldCols.value.reduce((n, c) => n + c.width, 0)
  return `calc(${NAME_MIN_WIDTH + FIXED_WIDTH.select + FIXED_WIDTH.on + columns + fields}px + ${ACTION_WIDTH})`
})
const px = (n: number) => ({ width: `${n}px` })

/* the views of the menu: the presets, then the user's own */
const VIEWS: { key: string; label: () => string }[] = [
  ...COLUMN_PRESETS.map((p) => ({ key: p.key, label: p.label })),
  { key: CUSTOM_VIEW, label: () => t('Custom') },
]

const ID_FORMATS: { value: IdFormat; label: () => string }[] = [
  { value: 'dec', label: () => t('Decimal') },
  { value: 'hex', label: () => t('Hexadecimal') },
]

/* how many of these columns are shown */
function shownOf(...cols: TreeColumn[]): number {
  return cols.filter((c) => col.value[c]).length
}

/* The name of a network row uses the columns before the scan result too,
 * that of a transponder row the SID and the address column; a row with
 * nothing in the columns (a "Loading…" row) has one cell for all of them */
const spanNetwork = computed(() => 1 + shownOf('address', 'sid', 'tsid', 'onid', 'type', 'ca'))

/* A row without an address - a transponder, a service, what a radio found
 * at a frequency - uses the address column for its name too: the column
 * next to it would be empty */
function noAddress(r: FlatRow): boolean {
  if (r.service) return true
  const node = r.node ?? r.virtual
  return !!node && !nodeAddress(node)
}

function nameSpan(r: FlatRow): number | undefined {
  if (r.network) return spanNetwork.value
  return col.value.address && noAddress(r) ? 2 : undefined
}
const spanColumns = computed(() => shownOf(...TREE_COLUMNS) + fieldCols.value.length)
/* the networks loaded once: an empty tree says why */
const networksLoaded = ref(false)

/* Errors: a failed load stays in a line above the tree until that load
 * succeeds (by what failed) */
const loadErrors = shallowRef(new Map<string, string>())
const loadError = computed(() => [...new Set(loadErrors.value.values())].join(' · '))

function setLoadError(what: string, e?: unknown) {
  const next = new Map(loadErrors.value)
  if (e === undefined) {
    if (!next.delete(what)) return
  } else next.set(what, apiErrorMessage(e))
  loadErrors.value = next
}

/* Loads: one request of a kind per network at a time (`serialized`) */
const loadNetworks = serialized<void>(fetchNetworks, () => 'networks')

async function fetchNetworks() {
  const namesBefore = new Map(networks.value.map((n) => [n.uuid, n.serverName]))
  try {
    const grid = await apiCall<GridResponse<Record<string, unknown>>>('mpegts/network/grid', {
      start: 0,
      limit: 10000,
    })
    networks.value = (grid.entries ?? [])
      .map((r) => ({
        uuid: String(r.uuid),
        name: String(r.networkname ?? r.uuid),
        enabled: r.enabled !== false,
        serverName: r.networkname ? String(r.networkname) : 'unknown',
        numMux: Number(r.num_mux ?? 0),
        numSvc: Number(r.num_svc ?? 0),
        numChn: Number(r.num_chn ?? 0),
        row: r,
        dvbs: r.orbital_pos !== undefined,
        orbital: orbitalOf(r.orbital_pos),
        group: networkGroup(r.class),
      }))
      .sort(compareNetworks)
    networksLoaded.value = true
    setLoadError('networks')
    dropGoneNetworks()
  } catch (e) {
    setLoadError('networks', e)
    return
  }
  /* Services are requested by the name of their network. After the network has
   * been renamed, a request with the old name may have returned nothing. */
  for (const n of networks.value) {
    const before = namesBefore.get(n.uuid)
    if (before !== undefined && before !== n.serverName) refreshServices(n)
  }
}

/* What is loaded of a network that is gone goes with it, however its going
 * came to be known (a delete here, a message of another window): its
 * muxes and services, the errors of their loads */
function dropGoneNetworks() {
  const known = new Set(networks.value.map((n) => n.uuid))
  const keep = <V>(m: Record<string, V>) => Object.fromEntries(Object.entries(m).filter(([u]) => known.has(u)))
  if (Object.keys(trees.value).some((u) => !known.has(u))) trees.value = keep(trees.value)
  if (Object.keys(services.value).some((u) => !known.has(u))) services.value = keep(services.value)
  for (const u of [...muxRows.keys()]) if (!known.has(u)) muxRows.delete(u)
  for (const set of [staleMuxes, staleServices])
    if ([...set.value].some((u) => !known.has(u))) set.value = new Set([...set.value].filter((u) => known.has(u)))
  for (const k of loadErrors.value.keys()) {
    const net = /^(?:muxes|services):(.*)$/.exec(k)?.[1]
    if (net && !known.has(net)) setLoadError(k)
  }
}

/* a network that is gone by the time its muxes or services come: they
 * are not put back */
const isKnown = (net: NetworkEntry) => networks.value.some((n) => n.uuid === net.uuid)
/* The current entry of a network. The entries are created anew whenever the
 * networks are loaded, while a scan that is followed or the editor of a mux may
 * still refer to an old one. */
const currentNet = (net: NetworkEntry) => networks.value.find((n) => n.uuid === net.uuid) ?? net

/* The networks whose services are being loaded (for the muxes: loadingNets) */
const loadingServices = new Set<string>()
/* Loaded, or being loaded for the first time. A change makes both load again,
 * because an answer that is on its way may be older than the change. */
const hasMuxes = (uuid: string) => !!trees.value[uuid] || loadingNets.value.has(uuid)
const hasServices = (uuid: string) => !!services.value[uuid] || loadingServices.has(uuid)

/* The stages of the server: what the sub-mux dialog offers, the titles of
 * the group rows. A server without them (or a failed load: "Reload" asks
 * again) has no button to add a sub-mux. */
const stages = shallowRef<DecapStage[]>([])
let stagesLoaded = false
const loadStages = serialized<void>(fetchStages, () => 'stages')

async function fetchStages() {
  try {
    const res = await apiCall<GridResponse<DecapStage>>('decap/stage/list', {})
    stages.value = Array.isArray(res?.entries) ? res.entries : []
    stagesLoaded = true
  } catch {
    return
  }
  /* the trees loaded before: their group rows by the titles now */
  rebuildTrees()
}

/* the trees loaded, built again of their rows */
function rebuildTrees() {
  const next: Record<string, MuxTreeNode[]> = {}
  for (const [uuid, tree] of Object.entries(trees.value)) {
    const rows = muxRows.get(uuid)
    next[uuid] = rows ? buildTree(rows) : tree
  }
  trees.value = next
}

function buildTree(rows: MuxRow[]): MuxTreeNode[] {
  const titles = new Map(stages.value.map((s) => [s.name, s.title]))
  const outs = new Map(stages.value.map((s) => [s.name, s.out]))
  /* (hidden with all that is disabled: the muxes that are, and what is unpacked from them) */
  return buildMuxTree(
    hideMode.value === 'all' ? enabledMuxes(rows) : hideMode.value === 'ignored' ? notIgnoredMuxes(rows) : rows,
    (name) => titles.get(name),
    pidFormat.value,
    (name) => outs.get(name),
  )
}

/* The muxes of a network: as many as are loaded, once they are - the
 * number of the networks grid is as old as its last load, and no message
 * of the network comes for a mux made in a disabled network or made
 * disabled (the scan queue takes none) -, else that number. (The rows are
 * set together with the tree: reading the tree makes it follow them) */
function muxCount(net: NetworkEntry): number {
  if (!trees.value[net.uuid]) return net.numMux
  const loaded = muxRows.get(net.uuid)?.length ?? net.numMux
  /* marked: its muxes changed since they were loaded, and a closed
   * network is not loaded again - the number of the networks grid may be
   * the newer one (a network loaded empty would never open otherwise) */
  return staleMuxes.value.has(net.uuid) ? Math.max(loaded, net.numMux) : loaded
}

/* the networks whose nodes open when their muxes are loaded */
const expandOnLoad = new Set<string>()
const loadMuxesOf = serialized(fetchMuxes, (net: NetworkEntry) => net.uuid)

/* the muxes of a network (expandNew: then open all its nodes) */
function loadMuxes(net: NetworkEntry, expandNew: boolean): Promise<void> {
  if (expandNew) expandOnLoad.add(net.uuid)
  /* (its mark goes when the request is sent: one set while the answer is
   * on its way asks again) */
  markStale(staleMuxes, net.uuid, false)
  return loadMuxesOf(net)
}

/* the muxes of a network, by its uuid. A string filter of a grid is an
 * extended regular expression on the server (`api_idnode.c`), so the
 * values are escaped and anchored (exactMatch). */
async function fetchMuxes(net: NetworkEntry) {
  loadingNets.value = withKey(loadingNets.value, net.uuid, true)
  try {
    /* (unsorted: the tree sorts its nodes itself) */
    const grid = await apiCall<GridResponse<MuxRow>>('mpegts/mux/grid', {
      start: 0,
      limit: 100000,
      hidemode: 'none',
      list: muxList.value,
      filter: [{ type: 'string', field: 'network_uuid', value: exactMatch(net.uuid) }],
    })
    if (!isKnown(net)) return
    const rows = (grid.entries ?? []).filter((r) => r.network_uuid === net.uuid)
    muxRows.set(net.uuid, rows)
    const tree = buildTree(rows)
    trees.value = { ...trees.value, [net.uuid]: tree }
    if (expandOnLoad.delete(net.uuid)) {
      const next = new Set(expanded.value)
      for (const k of expandableKeys(tree)) next.add(k)
      expanded.value = next
    }
    setLoadError(`muxes:${net.uuid}`)
  } catch (e) {
    if (isKnown(net)) setLoadError(`muxes:${net.uuid}`, e)
  } finally {
    loadingNets.value = withKey(loadingNets.value, net.uuid, false)
  }
}

/* the services of a network, by mux. A service row names its network,
 * it has no uuid of it: the server filters by the name, then the muxes
 * of the network keep its own services (the filter ignores case, and
 * two networks may have the same name). */
const loadServicesOf = serialized(fetchServices, (net: NetworkEntry) => net.uuid)

function loadServices(net: NetworkEntry): Promise<void> {
  markStale(staleServices, net.uuid, false)
  return loadServicesOf(net)
}

async function fetchServices(asked: NetworkEntry) {
  const net = currentNet(asked)
  loadingServices.add(net.uuid)
  try {
    const grid = await apiCall<GridResponse<ServiceRow>>('mpegts/service/grid', {
      start: 0,
      limit: 100000,
      hidemode: serverHide.value,
      list: serviceList.value,
      filter: [{ type: 'string', field: 'network', value: exactMatch(net.serverName) }],
    })
    if (!isKnown(net)) return
    const own = (grid.entries ?? []).filter((r) => {
      const mux = r.multiplex_uuid ? index.value.get(r.multiplex_uuid) : undefined
      return mux?.kind === 'mux' ? mux.net.uuid === net.uuid : r.network === net.serverName
    })
    services.value = { ...services.value, [net.uuid]: servicesByMux(own) }
    setLoadError(`services:${net.uuid}`)
  } catch (e) {
    if (isKnown(net)) setLoadError(`services:${net.uuid}`, e)
  } finally {
    loadingServices.delete(net.uuid)
  }
}

/* once requested, the services follow scans and edits */
function refreshServices(net: NetworkEntry) {
  if (hasServices(net.uuid)) void loadServices(net)
}

function serviceTitle(s: ServiceRow): string {
  const parts = [`SID ${s.sid}`]
  if (s.encrypted) parts.push(t('encrypted: {0}', s.caid ?? ''))
  if (s.const_key) parts.push(t('a constant key (BISS) is kept'))
  return parts.join(' — ')
}

/* a copy of the set with the key in it or not (the sets are replaced, so
 * their refs trigger) */
function withKey<T>(set: Set<T>, key: T, on: boolean): Set<T> {
  const next = new Set(set)
  if (on) next.add(key)
  else next.delete(key)
  return next
}

/* the rows a filter opened that were closed by hand: they stay closed
 * until the filter changes */
const filterClosed = shallowRef(new Set<string>())

function setOpen(key: string, open: boolean) {
  expanded.value = withKey(expanded.value, key, open)
  if (filterOn.value) filterClosed.value = withKey(filterClosed.value, key, !open)
}

async function toggleNetwork(net: NetworkEntry, open: boolean) {
  setOpen(net.uuid, open)
  if (!open) return
  /* (what changed while it was closed comes as it opens: the marks,
   * redeemStale below) */
  if (!trees.value[net.uuid]) await loadMuxes(net, true)
}

/* the groups of networks closed by hand (they open with the tree) */
const closedGroups = shallowRef(new Set<NetworkGroup>())

function toggle(row: FlatRow) {
  if (row.group) {
    closedGroups.value = withKey(closedGroups.value, row.group.id, row.open)
    return
  }
  if (row.network) {
    void toggleNetwork(row.network, !row.open)
    return
  }
  /* (opening a mux shows its services: their "Loading…" row makes them
   * wanted, servicesWanted below loads them) */
  setOpen(row.key, !row.open)
}

async function expandAll() {
  filterClosed.value = new Set()
  closedGroups.value = new Set()
  const next = new Set(expanded.value)
  for (const n of networks.value) if (muxCount(n) > 0) next.add(n.uuid)
  expanded.value = next
  await Promise.all(
    networks.value
      .filter((n) => muxCount(n) > 0 && (!trees.value[n.uuid] || staleMuxes.value.has(n.uuid)))
      .map((n) => loadMuxes(n, false)),
  )
  const all = new Set(expanded.value)
  for (const tree of Object.values(trees.value)) for (const k of expandableKeys(tree)) all.add(k)
  expanded.value = all
}

function collapseAll() {
  expanded.value = new Set()
  /* what a filter opened too */
  if (filterOn.value) filterClosed.value = new Set(visible.value.filter((r) => r.hasChildren).map((r) => r.key))
}

/* the help page of the muxes, as the grids have it */
function onHelp() {
  help.toggle('class/mpegts_mux').catch(() => {})
}

/* no muxes at all (no networks, or none with a mux) */
const noMuxes = computed(() => networksLoaded.value && networks.value.every((n) => muxCount(n) === 0))
/* a filter is on and no row is left, with all loaded that it looks at */
const nothingFound = computed(
  () =>
    filterOn.value &&
    networksLoaded.value &&
    visible.value.length === 0 &&
    loadingNets.value.size === 0 &&
    !searching.value,
)

/* Play: a mux or a service in the external player, as the Play column of
 * the grids (`/play/ticket/stream/...`) */
function playPath(r: FlatRow): string | null {
  const svc = r.service ?? stationOf(r)
  if (svc) return `stream/service/${svc.uuid}`
  if (r.node) return `stream/mux/${r.node.row.uuid}`
  return null
}

function play(r: FlatRow) {
  const path = playPath(r)
  if (!path) return
  const svc = r.service ?? stationOf(r)
  const title = svc
    ? svc.svcname ?? ''
    : [r.node?.row.name, r.net?.name].filter(Boolean).join(' / ')
  openPlay(title ? `${path}?title=${encodeURIComponent(title)}` : path)
}

/* all again: what is loaded is replaced in place (the open rows stay and
 * do not fall back to "Loading…"), what belonged to a network that is
 * gone is dropped (by the load of the networks), what is open but failed
 * to load is tried again - and the failure of a load that is not tried
 * again (a network closed since) is no longer said */
async function reload() {
  if (!stagesLoaded) void loadStages()
  await loadNetworks()
  const svcNets = new Map(servicesWanted.value)
  for (const n of networks.value) if (hasServices(n.uuid)) svcNets.set(n.uuid, n)
  const wanted = (n: NetworkEntry) =>
    hasMuxes(n.uuid) || (muxCount(n) > 0 && (expanded.value.has(n.uuid) || filterOn.value))
  for (const n of networks.value) {
    if (!wanted(n)) setLoadError(`muxes:${n.uuid}`)
    if (!svcNets.has(n.uuid)) setLoadError(`services:${n.uuid}`)
  }
  await Promise.all([
    ...networks.value.filter(wanted).map((n) => loadMuxes(n, false)),
    ...[...svcNets.values()].map((n) => loadServices(n)),
    searchServiceNames(),
  ])
}

/* the top nodes shown: with "only with sub-muxes" the transponders
 * that carry some, the sub-muxes without their parent and the carriers
 * of a radio */
function topNodes(tree: MuxTreeNode[]): MuxTreeNode[] {
  if (!onlyWithSubMuxes.value) return tree
  return tree.filter((n) => n.children.length > 0 || n.orphan || !!n.radio)
}

/* Filter: text (muxes, optionally service names), state. The text is sent to the
 * server as it was typed, because it depends on the locale of the server whether
 * the case of an umlaut is ignored. */
const filterText = ref('')
const filterQuery = ref('')
const filterLower = computed(() => filterQuery.value.toLowerCase())
let filterTimer: number | undefined
watch(filterText, (v) => {
  window.clearTimeout(filterTimer)
  filterTimer = window.setTimeout(() => (filterQuery.value = v.trim()), 250)
})
const stateFilter = ref<'all' | 'failed' | 'disabled'>('all')
const searchServices = ref(false)
/* Services by their age: the ones made lately - what a scan brought - or
 * the ones not seen for long, by the times the server keeps of a service
 * (`created`, `last_seen`): within a span up to now, or from a time picked
 * ("since ..."). A search on the server, as the one in the service names:
 * the services found show below their muxes, and nothing else - no mux
 * matches by itself then; a text of the filter narrows them by their names */
type AgeFilter = 'all' | 'new-1h' | 'new-24h' | 'new-7d' | 'new-since' | 'old-7d' | 'old-30d' | 'old-since'
const HOUR = 3600
const AGE_FILTERS: {
  value: AgeFilter
  label: () => string
  field?: 'created' | 'last_seen'
  /* the span up to now, s; none: from the time picked */
  seconds?: number
}[] = [
  { value: 'all', label: () => t('All services') },
  { value: 'new-1h', label: () => t('New services: last hour'), field: 'created', seconds: HOUR },
  { value: 'new-24h', label: () => t('New services: last 24 hours'), field: 'created', seconds: 24 * HOUR },
  { value: 'new-7d', label: () => t('New services: last 7 days'), field: 'created', seconds: 7 * 24 * HOUR },
  { value: 'new-since', label: () => t('New services since …'), field: 'created' },
  { value: 'old-7d', label: () => t('Services not seen for 7 days'), field: 'last_seen', seconds: 7 * 24 * HOUR },
  { value: 'old-30d', label: () => t('Services not seen for 30 days'), field: 'last_seen', seconds: 30 * 24 * HOUR },
  { value: 'old-since', label: () => t('Services not seen since …'), field: 'last_seen' },
]
const ageFilter = ref<AgeFilter>('all')
/* the time picked, as its input has it: local, "2026-11-27T09:30" */
const ageSince = ref('')
/* ... put there by us, not by the user: put anew when asked for again */
let ageSinceOurs = true
/* when a scan was last started here, ms: what "since" starts with - the
 * services a scan brought are the ones made since it began */
let scanStartedAt: number | null = null

const ageChoice = computed(() => AGE_FILTERS.find((a) => a.value === ageFilter.value))
const agePicksTime = computed(() => !!ageChoice.value?.field && ageChoice.value.seconds === undefined)

function localInput(d: Date): string {
  const p = (n: number) => String(n).padStart(2, '0')
  return `${d.getFullYear()}-${p(d.getMonth() + 1)}-${p(d.getDate())}T${p(d.getHours())}:${p(d.getMinutes())}`
}

/* "since ..." chosen: from the scan started here last, else from an hour ago */
watch(agePicksTime, (picks) => {
  if (picks && (ageSinceOurs || !ageSince.value)) {
    ageSince.value = localInput(new Date(scanStartedAt ?? Date.now() - HOUR * 1000))
    ageSinceOurs = true
  }
})

/* the age asked for: the field and the time (s) the services were made
 * after, or seen last before; null none - also a time not picked yet */
function ageBound(): { field: 'created' | 'last_seen'; at: number } | null {
  const a = ageChoice.value
  if (!a?.field) return null
  if (a.seconds !== undefined) return { field: a.field, at: Math.floor(Date.now() / 1000) - a.seconds }
  const ms = Date.parse(ageSince.value)
  return Number.isNaN(ms) ? null : { field: a.field, at: Math.floor(ms / 1000) }
}
const ageOn = computed(() => !!ageChoice.value?.field && (!agePicksTime.value || !Number.isNaN(Date.parse(ageSince.value))))

const filterOn = computed(() => filterQuery.value !== '' || stateFilter.value !== 'all' || ageOn.value)
onBeforeUnmount(() => window.clearTimeout(filterTimer))
/* another filter: what it opens is open again */
watch([filterQuery, stateFilter, searchServices, onlyWithSubMuxes, ageFilter, ageSince], () => (filterClosed.value = new Set()))

/* Is the mux in the selected state? A row without a mux has none. */
function stateMatches(n: MuxTreeNode): boolean {
  if (stateFilter.value === 'all') return true
  if (n.virtual) return false
  return stateFilter.value === 'failed' ? n.row.scan_result === SCAN_RESULT_FAIL : n.row.enabled !== 1
}

function muxMatches(n: MuxTreeNode): boolean {
  if (ageOn.value) return false
  if (filterLower.value && !muxSearchText(n).includes(filterLower.value)) return false
  return stateMatches(n)
}

/* Services: a search on the server for the text (anywhere in the name or
 * in the provider, ignoring case, as the mux filter), the first
 * SERVICE_HITS_MAX services found by each - not the services of every
 * network. The services of an age are searched for so too (more of them: a
 * scan of a satellite brings many) */
const SERVICE_HITS_MAX = 500
const SERVICE_AGE_MAX = 5000
const hitsOn = computed(() => (searchServices.value && filterQuery.value !== '') || ageOn.value)
/* the services found, by mux uuid */
const serviceHits = shallowRef(new Map<string, ServiceRow[]>())
const serviceHitsShown = ref(0)
const serviceHitsTotal = ref(0)
/* The current search, and the one that the results belong to. The results of
 * another search are not shown while a new one is running. */
const searchWanted = computed(() =>
  JSON.stringify([filterQuery.value, ageFilter.value, agePicksTime.value ? ageSince.value : '', searchHide.value]),
)
const searchDone = ref('')
const searching = computed(() => hitsOn.value && searchDone.value !== searchWanted.value)

const searchServiceNames = serialized<void>(fetchServiceHits, () => 'search')

function setServiceHits(found: ServiceRow[], total: number) {
  serviceHits.value = servicesByMux(found)
  serviceHitsShown.value = found.length
  serviceHitsTotal.value = total
}

async function fetchServiceHits() {
  if (!hitsOn.value) {
    setServiceHits([], 0)
    searchDone.value = ''
    setLoadError('search')
    return
  }
  const wanted = searchWanted.value
  /* The text is looked for in the name of a service and in its provider:
   * the server takes all the filters of a request together, so one request
   * for each of the two, and what both find once */
  const search = (field?: 'svcname' | 'provider') =>
    apiCall<GridResponse<ServiceRow> & { total?: number }>('mpegts/service/grid', {
      start: 0,
      limit: ageOn.value ? SERVICE_AGE_MAX : SERVICE_HITS_MAX,
      hidemode: searchHide.value,
      sort: 'svcname',
      dir: 'ASC',
      list: serviceList.value,
      filter: serviceSearchFilter(field),
    })
  try {
    const grids = await Promise.all(filterQuery.value ? [search('svcname'), search('provider')] : [search()])
    const found = new Map<string, ServiceRow>()
    let more = 0
    for (const grid of grids) {
      const rows = grid.entries ?? []
      for (const r of rows) found.set(r.uuid, r)
      more += Math.max((grid.total ?? 0) - rows.length, 0)
    }
    setServiceHits([...found.values()], found.size + more)
    setLoadError('search')
  } catch (e) {
    /* (previous results for the same text are kept) */
    if (searchDone.value !== wanted) setServiceHits([], 0)
    setLoadError('search', e)
  }
  searchDone.value = wanted
}

/* what the search asks the server for: the text in this field, the age */
function serviceSearchFilter(field?: 'svcname' | 'provider'): Record<string, unknown>[] {
  const filter: Record<string, unknown>[] = []
  if (field && filterQuery.value) filter.push({ type: 'string', field, value: containsMatch(filterQuery.value) })
  const age = ageBound()
  /* made after, or seen last before */
  if (age) filter.push({ type: 'numeric', field: age.field, comparison: age.field === 'created' ? 'gt' : 'lt', value: age.at })
  return filter
}

const filterResults = computed<Record<string, TreeFilterResult>>(() => {
  const out: Record<string, TreeFilterResult> = {}
  if (!filterOn.value) return out
  for (const net of networks.value) {
    out[net.uuid] = filterTree(topNodes(trees.value[net.uuid] ?? []), muxMatches, (n) => hitsOf(n).length > 0)
  }
  return out
})

/* The services of a mux that the search found, not those that carry its
 * sub-muxes (they belong to the sub-muxes). The selected state applies
 * to their mux: "Scan failed" shows no services of a mux whose scan succeeded. */
function hitsOf(node: MuxTreeNode): ServiceRow[] {
  if (!hitsOn.value || searching.value || node.virtual || !stateMatches(node)) return []
  return (serviceHits.value.get(node.row.uuid) ?? []).filter((s) => !isCarrier(node, s.sid))
}

/* The filter needs the muxes of all networks, as the services found are shown
 * below their muxes. This includes a network that is added or gets its first
 * mux while the filter is set. One that failed to load is not tried again
 * before "Reload". */
watch([filterOn, networks], () => {
  if (!filterOn.value) return
  for (const n of networks.value)
    if (muxCount(n) > 0 && !hasMuxes(n.uuid) && !loadErrors.value.has(`muxes:${n.uuid}`)) void loadMuxes(n, false)
})
watch([searchServices, filterQuery, ageFilter, ageSince], () => void searchServiceNames())
/* another Hide mode: the trees are built again of the muxes it leaves, the
 * services loaded come again as the server leaves them */
watch(hideMode, () => {
  rebuildTrees()
  for (const net of networks.value) refreshServices(net)
  void searchServiceNames()
})

/* The services of the muxes of a network if all of them are loaded (with a Hide
 * mode, the server leaves some out) */
function allServicesOf(net: NetworkEntry | undefined): LoadedServices {
  const byMux = net && serverHide.value === 'none' ? services.value[net.uuid] : undefined
  return (node) => byMux && (byMux.get(node.row.uuid) ?? [])
}

/* the depth of the muxes of a network: below its group and its row */
const MUX_DEPTH = 2

/* the name of a group of networks */
const GROUP_LABEL: Record<NetworkGroup, string> = { dvb: 'DVB', iptv: 'IPTV', sdr: 'SDR' }

/* The rows that remain after the filter and the Hide mode: only the visible
 * ones, or with `all` also those inside closed rows */
function flatRows(all: boolean): FlatRow[] {
  const out: FlatRow[] = []
  /* the services of a mux (loading: a row that says so), not those that
   * carry its sub-muxes; a filter on service names shows only the ones it
   * found (hits) */
  const pushServices = (net: NetworkEntry, node: MuxTreeNode, depth: number, hits?: ServiceRow[]) => {
    const row = node.row
    if (hits) {
      for (const svc of hits) out.push({ key: svc.uuid, depth, service: svc, net, hasChildren: false, open: false })
      return
    }
    const list = services.value[net.uuid]
    if (!list) {
      out.push({
        key: `${row.uuid}:services:loading`,
        depth,
        hasChildren: false,
        open: false,
        loading: true,
        servicesOf: net,
      })
      return
    }
    const own = (list.get(row.uuid) ?? []).filter((svc) => !isCarrier(node, svc.sid))
    for (const svc of own) out.push({ key: svc.uuid, depth, service: svc, net, hasChildren: false, open: false })
    /* (otherwise the mux would open to nothing although its count shows some) */
    if (!own.length && serverHide.value !== 'none')
      out.push({
        key: `${row.uuid}:services:hidden`,
        depth,
        net,
        hasChildren: false,
        open: false,
        hidden: ownServiceCount(node),
      })
  }
  const walk = (net: NetworkEntry, nodes: MuxTreeNode[], depth: number, f: TreeFilterResult | null, inMatch: boolean) => {
    const loaded = allServicesOf(net)
    for (const node of nodes) {
      if (f && !inMatch && !f.show.has(node.key)) continue
      const forced = !!f && !inMatch && f.open.has(node.key) && !filterClosed.value.has(node.key)
      const open = all || forced || expanded.value.has(node.key)
      const self = !!f && f.self.has(node.key)
      if (node.virtual) {
        out.push({ key: node.key, depth, virtual: node, net, hasChildren: node.children.length > 0, open })
        if (open) walk(net, node.children, depth + 1, f, inMatch || self)
        continue
      }
      const wide = depth === MUX_DEPTH && !isSubMux(node.row)
      /* (a station is one row with its service: that is not listed below it) */
      const svc = ownServiceCount(node, loaded) > 0 && !isOneRow(node)
      const way = !!f && !inMatch && !self
      out.push({ key: node.key, depth, node, net, hasChildren: node.children.length > 0 || svc, open, wide, way })
      if (!open) continue
      /* what it holds on one level: its sub-muxes, input streams and finds,
       * then its services - opened for a service match only the services found */
      walk(net, node.children, depth + 1, f, inMatch || self)
      const onlyHits = way && hitsOn.value
      if (svc) {
        const hits = onlyHits ? hitsOf(node) : undefined
        if (!onlyHits || hits?.length) pushServices(net, node, depth + 1, hits)
      }
    }
  }
  /* the networks shown, in their groups (one with none shown is left out) */
  const shown = networks.value.filter((net) => {
    if (hidesNetwork(net)) return false
    const f = filterOn.value ? filterResults.value[net.uuid] : null
    /* a filter shows the networks with a match (and those still loading) */
    return !(f && (muxCount(net) === 0 || (trees.value[net.uuid] && f.show.size === 0)))
  })
  for (const id of NETWORK_GROUPS) {
    const nets = shown.filter((net) => net.group === id)
    if (!nets.length) continue
    const groupOpen = all || !closedGroups.value.has(id)
    out.push({ key: `group:${id}`, depth: 0, group: { id, count: nets.length }, hasChildren: true, open: groupOpen })
    if (!groupOpen) continue
    for (const net of nets) {
      const f = filterOn.value ? filterResults.value[net.uuid] : null
      const open = all || (!!f && !filterClosed.value.has(net.uuid)) || expanded.value.has(net.uuid)
      out.push({ key: net.uuid, depth: 1, network: net, hasChildren: muxCount(net) > 0, open, wide: true })
      if (!open) continue
      /* (the tree first: the rows of a network loaded do not follow its loads) */
      if (!trees.value[net.uuid] && loadingNets.value.has(net.uuid))
        out.push({ key: `${net.uuid}:loading`, depth: MUX_DEPTH, hasChildren: false, open: false, loading: true })
      walk(net, topNodes(trees.value[net.uuid] ?? []), MUX_DEPTH, f, false)
    }
  }
  return out
}

const visible = computed(() => flatRows(false))

/* the networks whose services rows show "Loading…", and those of the
 * rows shown that are carried in a service (it names their carrier) or are
 * a station (its service names it): whatever opened them, their services
 * load (again after a failed load, by "Reload") */
const servicesWanted = computed(() => {
  const nets = new Map<string, NetworkEntry>()
  for (const r of visible.value) {
    if (r.servicesOf) nets.set(r.servicesOf.uuid, r.servicesOf)
    else if (r.net && !services.value[r.net.uuid] && (carried(r) || (r.node && isOneRow(r.node))))
      nets.set(r.net.uuid, r.net)
  }
  return nets
})
/* (the networks that come into it: one that is in it already has its load
 * on its way - another call would make it run twice) */
watch(
  () => [...servicesWanted.value.keys()].join(' '),
  (now, before) => {
    const had = new Set(before ? before.split(' ') : [])
    for (const [uuid, net] of servicesWanted.value) if (!had.has(uuid)) void loadServices(net)
  },
)

/* (of the networks there are: a load on its way when one went may come) */
const muxTotal = computed(() => networks.value.reduce((n, net) => n + countMuxes(trees.value[net.uuid] ?? []), 0))

/* Windowing: only the rows in view and OVERSCAN around them are
 * rendered, a spacer row stands for the ones above and below. A row is
 * one line (--tvh-row-height), its height measured from a rendered one. */
const scrollEl = ref<HTMLElement | null>(null)
const scrollTop = ref(0)
const viewHeight = ref(0)
const rowHeight = ref(36)
const OVERSCAN = 10
/* the rows rendered while the height of the view is not known */
const WINDOW_MIN = 100

/* (two numbers, not an object: a scroll within a row changes neither, and
 * nothing renders again for it) */
const windowEnd = computed(() => {
  const n = visible.value.length
  if (viewHeight.value <= 0) return Math.min(n, WINDOW_MIN)
  return Math.min(n, Math.ceil((scrollTop.value + viewHeight.value) / rowHeight.value) + OVERSCAN)
})
const windowStart = computed(() => {
  if (viewHeight.value <= 0) return 0
  return Math.min(windowEnd.value, Math.max(0, Math.floor(scrollTop.value / rowHeight.value) - OVERSCAN))
})
const windowRows = computed(() => visible.value.slice(windowStart.value, windowEnd.value))
const padTop = computed(() => windowStart.value * rowHeight.value)
const padBottom = computed(() => (visible.value.length - windowEnd.value) * rowHeight.value)

function onScroll() {
  if (scrollEl.value) scrollTop.value = scrollEl.value.scrollTop
}

function measureRows() {
  const el = scrollEl.value
  if (!el) return
  viewHeight.value = el.clientHeight
  const h = el.querySelector<HTMLElement>('tbody tr.mux-tree__row')?.getBoundingClientRect().height ?? 0
  if (h > 0 && Math.abs(h - rowHeight.value) > 0.5) rowHeight.value = h
}

let resizeObserver: ResizeObserver | undefined
onMounted(() => {
  measureRows()
  if (typeof ResizeObserver !== 'undefined' && scrollEl.value) {
    resizeObserver = new ResizeObserver(measureRows)
    resizeObserver.observe(scrollEl.value)
  }
})
onUpdated(measureRows)
onBeforeUnmount(() => resizeObserver?.disconnect())

/* Keyboard (a treegrid): the table takes the focus and keeps the active
 * row; the arrows move it, Right and Left open and close it (or go to
 * the first row below, the row above), Space selects it, Enter opens its
 * editor, Home, End, Page Up and Down jump. The active row is a bar (the
 * style below), so that one sees where the keys are before the view
 * scrolls. */
const activeKey = ref<string | null>(null)
const activeIndex = computed(() =>
  activeKey.value === null ? -1 : visible.value.findIndex((r) => r.key === activeKey.value),
)
const activeId = computed(() => (activeIndex.value >= 0 ? rowId(visible.value[activeIndex.value]) : undefined))

/* the key of a virtual row holds a chain: no spaces in an id */
function rowId(r: FlatRow): string {
  return `mux-tree-row-${encodeURIComponent(r.key)}`
}

/* row i in view, below the header row */
function scrollToRow(i: number) {
  const el = scrollEl.value
  if (!el || viewHeight.value <= 0) return
  const h = rowHeight.value
  if (i * h < el.scrollTop) el.scrollTop = i * h
  else if ((i + 2) * h > el.scrollTop + viewHeight.value) el.scrollTop = (i + 2) * h - viewHeight.value
  scrollTop.value = el.scrollTop
}

function setActive(i: number) {
  const n = visible.value.length
  if (!n) return
  const j = Math.max(0, Math.min(n - 1, i))
  activeKey.value = visible.value[j].key
  scrollToRow(j)
}

/* where the keys start: the first network in view (the tree opens with the
 * focus, its networks still loading) */
function firstActive(): number {
  const rows = visible.value
  for (let i = windowStart.value; i < rows.length; i++) if (rows[i].network) return i
  return windowStart.value
}

function onTableFocus() {
  if (activeIndex.value < 0) setActive(firstActive())
}

/* The tree takes the focus as it opens (a click on its tab): the keys are
 * its at once. The rows come later: the first network becomes the active
 * row once they are there, while the focus is still in the tree */
const tableEl = ref<HTMLElement | null>(null)
onMounted(() => tableEl.value?.focus({ preventScroll: true }))
watch(
  () => visible.value.length,
  () => {
    if (activeIndex.value < 0 && tableEl.value && document.activeElement === tableEl.value) setActive(firstActive())
  },
)

/* a button or a box of a row that gets the focus (a click on Play, Scan,
 * the "On" box): its row is the active one - the keys go on from there */
function onTableFocusin(ev: FocusEvent) {
  if (ev.target === ev.currentTarget) return
  const tr = (ev.target as HTMLElement).closest('tr')
  const r = tr?.id ? windowRows.value.find((x) => rowId(x) === tr.id) : undefined
  if (r) activeKey.value = r.key
}

const MOVE_KEYS = new Set(['ArrowDown', 'ArrowUp', 'ArrowLeft', 'ArrowRight', 'PageDown', 'PageUp', 'Home', 'End'])

function onKeydown(ev: KeyboardEvent) {
  /* the keys that move go to the tree from a button or a box of a row too:
   * one keeps the focus after a click (Play, while the player opens), and
   * the browser would scroll the view under it, the active row left
   * behind. Others (Space, Enter) and the other inputs keep their keys */
  if (ev.target !== ev.currentTarget) {
    const el = ev.target as HTMLElement
    const own = el instanceof HTMLButtonElement || (el instanceof HTMLInputElement && el.type === 'checkbox')
    if (!own || !MOVE_KEYS.has(ev.key)) return
    ;(ev.currentTarget as HTMLElement).focus({ preventScroll: true })
  }
  const i = activeIndex.value
  const r = i >= 0 ? visible.value[i] : undefined
  const page = Math.max(1, Math.floor(viewHeight.value / rowHeight.value) - 1)
  switch (ev.key) {
    case 'ArrowDown':
      setActive(i + 1)
      break
    case 'ArrowUp':
      setActive(i - 1)
      break
    case 'PageDown':
      setActive(i + page)
      break
    case 'PageUp':
      setActive(i - page)
      break
    case 'Home':
      setActive(0)
      break
    case 'End':
      setActive(visible.value.length - 1)
      break
    case 'ArrowRight':
      if (r?.hasChildren && !r.open) toggle(r)
      else if (r?.open) setActive(i + 1)
      break
    case 'ArrowLeft':
      if (r?.hasChildren && r.open) toggle(r)
      else if (r)
        for (let j = i - 1; j >= 0; j--)
          if (visible.value[j].depth < r.depth) {
            setActive(j)
            break
          }
      break
    case ' ':
      if (r) toggleRow(r)
      break
    case 'Enter':
      if (r) onRowDblclick(r)
      break
    default:
      return
  }
  ev.preventDefault()
}

/* every network, and every loaded mux and service: its kind and network */
type RowKind = 'network' | 'mux' | 'service'
interface RowEntry {
  kind: RowKind
  net: NetworkEntry
  /* a mux: its row and node */
  row?: MuxRow
  node?: MuxTreeNode
}

const index = computed(() => {
  const map = new Map<string, RowEntry>()
  for (const net of networks.value) {
    map.set(net.uuid, { kind: 'network', net })
    const add = (nodes: MuxTreeNode[]) => {
      for (const n of nodes) {
        if (!n.virtual) map.set(n.row.uuid, { kind: 'mux', net, row: n.row, node: n })
        add(n.children)
      }
    }
    add(trees.value[net.uuid] ?? [])
    for (const list of services.value[net.uuid]?.values() ?? [])
      for (const svc of list) map.set(svc.uuid, { kind: 'service', net })
  }
  /* the services found by name: in the network of their mux */
  for (const [mux, list] of serviceHits.value) {
    const e = map.get(mux)
    if (e?.kind === 'mux') for (const svc of list) if (!map.has(svc.uuid)) map.set(svc.uuid, { kind: 'service', net: e.net })
  }
  return map
})

/* Selection: networks, muxes and services, by uuid */
const selected = shallowRef(new Set<string>())
/* the row a Shift click selects from: by uuid, rows above it may have
 * opened or closed since */
let anchor: string | null = null
/* the network of the row clicked last: where Add puts a mux */
const focusNet = ref<NetworkEntry | null>(null)

/* everything that can be selected, including what is inside closed rows */
const selectable = computed(() => new Set(flatRows(true).map(selectableUuid)))

/* The selection. A row that has left the tree, because of another filter or Hide
 * mode, because it was deleted or because its scan no longer fails, is
 * deselected, as in the lists. Otherwise it would be deleted unnoticed along
 * with whatever is selected next. A row that is only hidden inside a closed one
 * stays selected, see selectionClosed. While a search is running, a
 * service that it may find again is not part of the selection, but it is kept. */
const selection = computed(() =>
  [...selected.value]
    .filter((u) => index.value.has(u) && selectable.value.has(u))
    .map((u) => ({ uuid: u, ...(index.value.get(u) as RowEntry) })),
)
watch([selection, searching], ([now, busy]) => {
  if (!busy && now.length < selected.value.size) setSelected(new Set(now.map((x) => x.uuid)))
})

/* how many of these selected rows are inside closed ones and thus not visible */
function rowsClosed(rows: { uuid: string }[]): number {
  if (!rows.length) return 0
  const seen = new Set(visible.value.map(selectableUuid))
  return rows.filter((x) => !seen.has(x.uuid)).length
}
const selectionClosed = computed(() => rowsClosed(selection.value))

/* networks, muxes and services; a virtual row is no mux to act on */
function selectableUuid(r: FlatRow): string | null {
  return r.service?.uuid ?? r.node?.row.uuid ?? r.network?.uuid ?? null
}

/* ... and what "select all" and a range include. Networks are left out: someone
 * who selects all visible rows to delete them does not mean the networks that
 * contain them. The same goes for a mux that a filter only shows because of a
 * match below it (a service that has not been seen for long, a sub-mux that
 * failed), because all other services of the mux would be deleted as well. Both
 * can still be selected one by one. */
function rangeUuid(r: FlatRow): string | null {
  return r.network || r.way ? null : selectableUuid(r)
}

function setSelected(next: Set<string>) {
  selected.value = next
}

function onRowClick(r: FlatRow, ev: MouseEvent) {
  activeKey.value = r.key
  const uuid = selectableUuid(r)
  if (!uuid) return
  focusNet.value = r.network ?? r.net ?? null
  const from =
    anchor && ev.shiftKey && !r.network
      ? visible.value.findIndex((x) => !x.network && selectableUuid(x) === anchor)
      : -1
  if (from >= 0) {
    const i = visible.value.findIndex((x) => x.key === r.key)
    const [a, b] = from < i ? [from, i] : [i, from]
    const next = new Set(ev.ctrlKey || ev.metaKey ? selected.value : [])
    /* the two rows that were clicked are always included */
    next.add(anchor as string).add(uuid)
    for (const row of visible.value.slice(a, b + 1)) {
      const u = rangeUuid(row)
      if (u) next.add(u)
    }
    setSelected(next)
    return
  }
  anchor = uuid
  if (ev.ctrlKey || ev.metaKey) toggleSelected(uuid)
  else setSelected(new Set([uuid]))
}

/* The checkbox of a row, or Space on the active one. As with a click on the
 * row, the next Shift click selects from here, and "Add" uses its network. */
function toggleRow(r: FlatRow) {
  const uuid = selectableUuid(r)
  if (uuid) {
    toggleSelected(uuid)
    anchor = uuid
  }
  focusNet.value = r.network ?? r.net ?? null
}

function toggleSelected(uuid: string) {
  const next = new Set(selected.value)
  if (next.has(uuid)) next.delete(uuid)
  else next.add(uuid)
  setSelected(next)
}

const visibleSelectable = computed(() => visible.value.map(rangeUuid).filter((u): u is string => !!u))
const allSelected = computed(
  () => visibleSelectable.value.length > 0 && visibleSelectable.value.every((u) => selected.value.has(u)),
)

function toggleAll() {
  setSelected(allSelected.value ? new Set() : new Set(visibleSelectable.value))
}

/* Editor: edit (one or several of a kind), create (a mux in a network, or
 * a network of a class picked) */
const editingUuid = ref<string | null>(null)
const editingUuids = ref<string[] | null>(null)
const editingTitle = ref('')
const creatingNet = ref<NetworkEntry | null>(null)
/* a network being added: its class (DVB-S, IPTV ...), picked first */
const creatingNetClass = ref<string | null>(null)
const netClassPickerVisible = ref(false)

function onNetClassPicked(classKey: string) {
  netClassPickerVisible.value = false
  creatingNetClass.value = classKey
  editingTitle.value = t('Add Network')
  editingNets = []
}
/* the networks that reload when the editor closes */
let editingNets: NetworkEntry[] = []

const createScope = computed(() =>
  creatingNet.value
    ? {
        classEndpoint: 'mpegts/network/mux_class',
        createEndpoint: 'mpegts/network/mux_create',
        params: { uuid: creatingNet.value.uuid },
      }
    : undefined,
)

function networkOf(row: MuxRow): NetworkEntry | null {
  return networks.value.find((n) => n.uuid === row.network_uuid) ?? null
}

/* a virtual row has no editor: it opens or closes */
function onRowDblclick(row: FlatRow) {
  if (row.service) {
    openEdit([row.service.uuid], 'service', row.net ? [row.net] : [])
  } else if (row.network) {
    editingUuid.value = row.network.uuid
    editingTitle.value = t('Edit Network')
    editingNets = []
  } else if (row.node) {
    const net = networkOf(row.node.row)
    openEdit([row.node.row.uuid], 'mux', net ? [net] : [])
  } else if (row.virtual && row.hasChildren) {
    toggle(row)
  }
}

function openEdit(uuids: string[], kind: RowKind, nets: NetworkEntry[]) {
  editingNets = nets
  if (uuids.length === 1) {
    editingUuid.value = uuids[0]
    editingTitle.value = kind === 'network' ? t('Edit Network') : kind === 'mux' ? t('Edit Mux') : t('Edit Service')
  } else {
    editingUuids.value = uuids
    editingTitle.value =
      kind === 'network'
        ? tn('Edit {0} network', 'Edit {0} networks', uuids.length)
        : kind === 'mux'
          ? tn('Edit {0} mux', 'Edit {0} muxes', uuids.length)
          : tn('Edit {0} service', 'Edit {0} services', uuids.length)
  }
}

/* edit: one kind only (a mux and a service have different fields) */
const canEdit = computed(() => {
  const kinds = new Set(selection.value.map((x) => x.kind))
  return kinds.size === 1
})

function onEdit() {
  if (!canEdit.value) return
  const sel = selection.value
  /* (networks edited: the networks load again, not the muxes of one) */
  openEdit(
    sel.map((x) => x.uuid),
    sel[0].kind,
    sel[0].kind === 'network' ? [] : [...new Set(sel.map((x) => x.net))],
  )
}

/* add: to the network of the selection (or the network row clicked),
 * else to one picked - not to a network that is gone since */
const pickerVisible = ref(false)

function onAdd() {
  const focused = networks.value.find((n) => n.uuid === focusNet.value?.uuid)
  const net = focused ?? selection.value[0]?.net ?? null
  if (net) openCreate(net)
  else pickerVisible.value = true
}

function onNetworkPicked(uuid: string, name: string) {
  pickerVisible.value = false
  openCreate(
    networks.value.find((n) => n.uuid === uuid) ?? {
      uuid,
      name,
      enabled: true,
      serverName: name,
      numMux: 0,
      numSvc: 0,
      numChn: 0,
      row: {},
      dvbs: false,
      group: 'dvb',
    },
  )
}

function openCreate(net: NetworkEntry) {
  creatingNet.value = net
  editingTitle.value = t('Add Mux to {0}', net.name)
  editingNets = [net]
}

/* the new mux or network is saved: the editor goes on with it */
function onCreated(uuid: string) {
  editingTitle.value = creatingNetClass.value ? t('Edit Network') : t('Edit Mux')
  creatingNet.value = null
  creatingNetClass.value = null
  editingUuid.value = uuid
}

function onEditorClose() {
  editingUuid.value = null
  editingUuids.value = null
  creatingNet.value = null
  creatingNetClass.value = null
  if (editingNets.length) {
    for (const net of editingNets) {
      void loadMuxes(net, false)
      refreshServices(net)
    }
  } else void loadNetworks()
  editingNets = []
}

/* What Delete deletes: rows of a single kind. If services are selected, only
 * these services; otherwise the selected muxes; a network only if nothing else
 * is selected. A click on a row selects it and the checkboxes add to that, so a
 * network or a mux clicked earlier can still be selected when someone ticks
 * services in order to delete them. The class goes along in the request, and the
 * server deletes nothing that is not of this class. */
const DELETE_KINDS: { kind: RowKind; cls: string; count: (n: number) => string }[] = [
  { kind: 'service', cls: 'service', count: (n) => tn('{0} service', '{0} services', n) },
  { kind: 'mux', cls: 'mpegts_mux', count: (n) => tn('{0} mux', '{0} muxes', n) },
  { kind: 'network', cls: 'mpegts_network', count: (n) => tn('{0} network', '{0} networks', n) },
]

/* The number of muxes that are deleted together with the selected ones because
 * they are unpacked from them, including those that the tree hides, but without
 * those that are selected themselves. */
function selectedSubMuxes(): number {
  const muxes = selection.value.filter((x) => x.kind === 'mux')
  const chosen = new Set(muxes.map((x) => x.uuid))
  const below = new Set<string>()
  for (const x of muxes)
    for (const { row } of subMuxesOf(muxRows.get(x.net.uuid) ?? [], x.uuid))
      if (!chosen.has(row.uuid)) below.add(row.uuid)
  return below.size
}

async function onDelete() {
  const parts = DELETE_KINDS.map((k) => ({ ...k, rows: selection.value.filter((x) => x.kind === k.kind) })).filter(
    (k) => k.rows.length,
  )
  if (!parts.length) return
  const { kind, cls, count, rows } = parts[0]
  const what = count(rows.length)
  /* Say explicitly that a network is deleted with all its muxes and services,
   * how many of the rows to delete are not visible, and what is kept although it
   * is selected. */
  const question = [
    kind === 'network'
      ? t('Do you really want to delete {0}? A network is deleted with all its muxes and services.', what)
      : t('Do you really want to delete {0}?', what),
  ]
  const below = kind === 'mux' ? selectedSubMuxes() : 0
  if (below)
    question.push(
      tn(
        'The {0} sub-mux unpacked from the selection is deleted as well, with its services.',
        'The {0} sub-muxes unpacked from the selection are deleted as well, with their services.',
        below,
      ),
    )
  const closed = rowsClosed(rows)
  if (closed) question.push(tn('{0} of them is in a closed row.', '{0} of them are in closed rows.', closed))
  const kept = parts.slice(1).map((k) => k.count(k.rows.length))
  if (kept.length) question.push(t('Also selected, but not deleted: {0}.', kept.join(', ')))
  const ok = await confirmDialog.ask(question.join(' '), { severity: 'danger' })
  if (!ok) return
  try {
    await apiCall('idnode/delete', { class: cls, uuid: JSON.stringify(rows.map((x) => x.uuid)) })
    /* (what was kept is deselected as well: another Delete must not take it) */
    setSelected(new Set())
  } catch (e) {
    /* (whatever still exists stays selected) */
    toast.error(`${t('Failed to delete')}: ${apiErrorMessage(e)}`)
  }
  if (kind === 'network') {
    void reload()
    return
  }
  for (const net of new Set(rows.map((x) => x.net))) {
    void loadMuxes(net, false)
    refreshServices(net)
  }
}

/* scan: the muxes of the selection that a scan does something for */
const selectedMuxes = computed(() =>
  selection.value.filter((x) => x.kind === 'mux' && x.net.enabled && !!x.row && scanEnabled(x.row)),
)

/* ... and the networks of it: scanned as a whole, as by the button of their row */
const selectedNets = computed(() =>
  selection.value.filter((x) => x.kind === 'network' && x.net.enabled && !scanningNets.value.has(x.net.uuid)),
)

/* The networks of the selection all have a fixed dish and a rotor, so one of
 * them can be chosen for the scan. This does not work for sub-muxes alone,
 * because they are received the same way as their transponder. */
const selectionBothWays = computed(
  () =>
    (selectedNets.value.length > 0 || selectedMuxes.value.some((x) => !!x.row && !isSubMux(x.row))) &&
    allBothWays([...selectedMuxes.value, ...selectedNets.value].map((x) => x.net.row)),
)

function onScanSelection(path?: ScanWay) {
  const whole = new Set(selectedNets.value.map((x) => x.net))
  for (const net of whole) void scanNetwork(net, path)
  const byNet = new Map<NetworkEntry, string[]>()
  for (const x of selectedMuxes.value)
    if (!whole.has(x.net)) byNet.set(x.net, [...(byNet.get(x.net) ?? []), x.uuid])
  if (byNet.size) void scanMuxes(byNet, path)
}

/* Scan of the toolbar: any way, or the one chosen */
const scanActions = computed<ActionDef[]>(() => {
  const none = !selectedMuxes.value.length && !selectedNets.value.length
  return [
    {
      id: 'scan',
      label: t('Scan'),
      icon: ScanSearch,
      tooltip: t('Scan the muxes and networks selected'),
      disabled: none,
      children: scanWayActions(t, {
        disabled: none,
        both: selectionBothWays.value,
        run: onScanSelection,
      }),
    },
  ]
})

/* Scans started here: their muxes per network, and the reload timers */
const SCAN_POLL_MS = 2000
/* a closed network shows of its scan only "scanning… · N" and its end */
const SCAN_POLL_CLOSED_MS = 10000
/* a scan is no longer followed if no mux has ended for this long */
const SCAN_STALL_MS = 600000 /* 10 min */
const scanning = new Map<string, Set<string>>()
const scanPolls = new Map<string, number>()
/* the time at which this happens, by network */
const scanUntil = new Map<string, number>()
/* the networks scanned as a whole: all their muxes count */
const scanningNets = shallowRef(new Set<string>())

function setNetScanning(net: NetworkEntry, on: boolean) {
  scanningNets.value = withKey(scanningNets.value, net.uuid, on)
}

/* the muxes of a network scanned as a whole still queued or scanning */
function networkScanLeft(net: NetworkEntry): number {
  return scanPending(trees.value[net.uuid] ?? [])
}

/* the view is gone: a scan started before follows no more (it gets here
 * after the requests that started it) */
let disposed = false

/* The muxes of a network that are still queued or being scanned in the scans
 * that are followed. The idle queue does not count, because muxes stay in it
 * for good. */
function scansLeft(net: NetworkEntry): Set<string> {
  const all = scanningNets.value.has(net.uuid)
  const uuids = scanning.get(net.uuid)
  const left = (muxRows.get(net.uuid) ?? []).filter((r) => (all || uuids?.has(r.uuid)) && scanQueued(r))
  return new Set(left.map((r) => r.uuid))
}

/* The next reload is scheduled when the previous one is done, so that requests
 * do not pile up on a slow server. A scan of a satellite can take long. It is
 * followed as long as muxes keep ending, and another scan restarts the time. */
function pollScans(net: NetworkEntry) {
  if (disposed) return
  const goOn = () => scanUntil.set(net.uuid, Date.now() + SCAN_STALL_MS)
  goOn()
  if (scanPolls.has(net.uuid)) return
  const period = () => (openNets.value.has(net.uuid) ? SCAN_POLL_MS : SCAN_POLL_CLOSED_MS)
  let before = new Set<string>()
  const tick = async () => {
    await loadMuxes(net, false)
    /* stopped meanwhile: the view is gone */
    if (!scanPolls.has(net.uuid)) return
    const left = scansLeft(net)
    if ([...before].some((u) => !left.has(u))) goOn()
    before = left
    if (!left.size || Date.now() >= (scanUntil.get(net.uuid) ?? 0)) {
      scanPolls.delete(net.uuid)
      scanUntil.delete(net.uuid)
      scanning.delete(net.uuid)
      setNetScanning(net, false)
      refreshServices(net)
      return
    }
    scanPolls.set(net.uuid, window.setTimeout(tick, period()))
  }
  scanPolls.set(net.uuid, window.setTimeout(tick, period()))
}

async function scanRow(r: FlatRow) {
  if (!r.node || !r.net) return
  await scanMuxes(new Map([[r.net, [r.node.row.uuid]]]))
}

/* Queue the scans of these muxes (by network): one request for all of
 * them (through the way given, none: by where the dish stands), then each
 * network reloads until its scans are over - after a failed request too,
 * it may have queued some */
async function scanMuxes(byNet: Map<NetworkEntry, string[]>, path?: ScanWay) {
  const uuids = [...byNet.values()].flat()
  if (!uuids.length) return
  scanStartedAt = Date.now()
  try {
    await apiCall('mpegts/mux/scan', { ...(path ? { path } : {}), uuid: JSON.stringify(uuids) })
  } catch (e) {
    toast.error(`${t('Failed to start scan')}: ${apiErrorMessage(e)}`)
  }
  for (const [net, list] of byNet) {
    const set = scanning.get(net.uuid) ?? new Set<string>()
    for (const u of list) set.add(u)
    scanning.set(net.uuid, set)
  }
  await Promise.all([...byNet.keys()].map((net) => loadMuxes(net, false)))
  for (const net of byNet.keys()) pollScans(net)
}

/* the blindscan of a DVB-S network (servers with the Neumo driver) */
const capabilities = useCapabilitiesStore()
if (!capabilities.loaded) void capabilities.load()
const blindscanNet = ref<NetworkEntry | null>(null)
const blindscanVisible = ref(false)
function openBlindscan(net: NetworkEntry) {
  blindscanNet.value = net
  blindscanVisible.value = true
}

/* the alignment of an LNB that receives a DVB-S network (offered by the same
 * servers as the blindscan) */
const alignNet = ref<NetworkEntry | null>(null)
const alignVisible = ref(false)
function openLnbAlign(net: NetworkEntry) {
  alignNet.value = net
  alignVisible.value = true
}

/* the network row: all muxes of the network (through the way given);
 * followed after a failed request too, as a scan of muxes */
/* the scan button of a network row: a network a fixed dish and the rotor
 * both reach asks for the way first (as Scan of the toolbar) */
const wayPopover = ref<InstanceType<typeof Popover> | null>(null)
const wayNet = shallowRef<NetworkEntry | null>(null)
async function onNetworkScan(net: NetworkEntry, ev: Event) {
  if (!hasBothWays(net.row)) {
    void scanNetwork(net)
    return
  }
  const button = ev.currentTarget
  /* (open for another network: at this one now, not only closed - the
   * button keeps its click from the document, which would close it) */
  if (wayNet.value && wayNet.value !== net) {
    wayPopover.value?.hide()
    await nextTick()
  }
  wayNet.value = net
  wayPopover.value?.toggle(ev, button)
}
function scanNetworkWay(path?: ScanWay) {
  const net = wayNet.value
  wayPopover.value?.hide()
  if (net) void scanNetwork(net, path)
}

async function scanNetwork(net: NetworkEntry, path?: ScanWay) {
  scanStartedAt = Date.now()
  try {
    await apiCall('mpegts/network/scan', { ...(path ? { path } : {}), uuid: net.uuid })
  } catch (e) {
    toast.error(`${t('Failed to start scan')}: ${apiErrorMessage(e)}`)
  }
  setNetScanning(net, true)
  await loadMuxes(net, false)
  pollScans(net)
}

/* why the scan button of a row does nothing, '' when it does */
function scanBlocked(r: FlatRow): string {
  if (!r.node) return ''
  if (r.net && !r.net.enabled) return t('The network is disabled: it scans no mux')
  if (!scanEnabled(r.node.row)) return t('The mux is not enabled: a scan would be ignored')
  if (scanQueued(r.node.row)) return t('Queued or scanning')
  return ''
}

onBeforeUnmount(() => {
  disposed = true
  for (const id of scanPolls.values()) window.clearTimeout(id)
  scanPolls.clear()
})

/* Live updates: the networks whose muxes or services changed are marked,
 * and a marked network loads when it is open (the muxes of all while a
 * filter looks at them) - at once if it is open now, else when it opens,
 * however it comes to be open: a click, "Expand all", a filter that finds
 * something in it or is cleared, another Hide mode. One place redeems the
 * marks (redeemStale). A scan of a satellite brings changes every second,
 * and a load of a network is a pass of the server over all its muxes or
 * all services. */
const staleMuxes = shallowRef(new Set<string>())
const staleServices = shallowRef(new Set<string>())
function markStale(set: typeof staleMuxes, uuid: string, on: boolean) {
  if (set.value.has(uuid) !== on) set.value = withKey(set.value, uuid, on)
}
const openNets = computed(() => new Set(visible.value.filter((r) => r.network && r.open).map((r) => r.key)))
function redeemStale() {
  if (!staleMuxes.value.size && !staleServices.value.size) return
  const open = openNets.value
  for (const n of networks.value) {
    /* (a network loaded without muxes has no row to open: at once) */
    if (
      staleMuxes.value.has(n.uuid) &&
      (open.has(n.uuid) || filterOn.value || muxRows.get(n.uuid)?.length === 0)
    )
      void loadMuxes(n, false)
    if (staleServices.value.has(n.uuid) && open.has(n.uuid)) void loadServices(n)
  }
}
watch([openNets, staleMuxes, staleServices, filterOn], redeemStale)
/* the muxes and services that were changed or deleted, and the new ones */
const pendingMux = new Set<string>()
const pendingSvc = new Set<string>()
const pendingNewMux = new Set<string>()
const pendingNewSvc = new Set<string>()
let pendingNetworks = false
let cometTimer: number | undefined

function onNotification(kind: 'mux' | 'service' | 'network', msg: IdnodeNotification) {
  const uuids = [...(msg.change ?? []), ...(msg.delete ?? [])]
  const created = msg.create ?? []
  if (!uuids.length && !created.length) return
  if (kind === 'network') pendingNetworks = true
  else {
    const [known, fresh] = kind === 'mux' ? [pendingMux, pendingNewMux] : [pendingSvc, pendingNewSvc]
    for (const u of uuids) known.add(u)
    for (const u of created) fresh.add(u)
    /* The number of muxes of the network has changed. The server reports a
     * change of the network only if the new mux is scanned. */
    if (kind === 'mux' && (created.length || msg.delete?.length)) pendingNetworks = true
  }
  if (cometTimer === undefined) cometTimer = window.setTimeout(applyNotifications, 1000)
}

/* What is requested for a row that is not known yet. A mux has the uuid of its
 * network; a service has its mux and the name of its network. */
interface NewRow {
  network_uuid?: string
  multiplex_uuid?: string
  network?: string
}

/* The networks of these muxes or services, by uuid. A message only names the
 * row, so the server is asked. If it does not answer, it may be any of the
 * networks. */
async function networksOfNew(uuids: Set<string>, netOfMux: Map<string, string>): Promise<string[]> {
  if (!uuids.size) return []
  let rows: NewRow[] | undefined
  try {
    const grid = await apiCall<GridResponse<NewRow>>('idnode/load', {
      uuid: JSON.stringify([...uuids]),
      grid: 1,
      list: 'network_uuid,multiplex_uuid,network',
    })
    rows = grid.entries
  } catch {
    /* (rows stays undefined) */
  }
  if (!rows) return networks.value.map((n) => n.uuid)
  const out = new Set<string>()
  for (const r of rows) {
    const uuid = r.network_uuid ?? netOfMux.get(r.multiplex_uuid ?? '')
    if (uuid) out.add(uuid)
    else for (const n of networks.value) if (n.serverName === r.network) out.add(n.uuid)
  }
  return [...out]
}

async function applyNotifications() {
  cometTimer = undefined
  /* the networks whose muxes or services are loaded again, by uuid */
  const muxNets = new Set<string>()
  const svcNets = new Set<string>()
  /* the network of a mux by the rows loaded, not by the trees: a tree
   * leaves out what Hide leaves out, and a mux enabled again elsewhere is
   * to come back */
  const netOfMux = new Map<string, string>()
  for (const [net, rows] of muxRows) for (const r of rows) netOfMux.set(r.uuid, net)
  for (const u of pendingMux) {
    const net = netOfMux.get(u)
    if (net) muxNets.add(net)
  }
  /* a service found by name only: the search runs again */
  const hit = new Set([...serviceHits.value.values()].flat().map((x) => x.uuid))
  let search = pendingNewSvc.size > 0
  const newMux = new Set(pendingNewMux)
  const newSvc = new Set(pendingNewSvc)
  /* With a Hide mode the server leaves services out, and no list here
   * knows them: a mux that changed may be enabled again - its services
   * come with it, no message of theirs says so -, and a service that is
   * not known here may be one that shows now (enabled elsewhere, verified
   * by a scan): as a new one */
  const hide = serverHide.value !== 'none'
  if (hide) for (const n of muxNets) svcNets.add(n)
  for (const u of pendingSvc) {
    const e = index.value.get(u)
    if (e?.kind === 'service') svcNets.add(e.net.uuid)
    else if (!e && hide) newSvc.add(u)
    if (hit.has(u)) search = true
  }
  const nets = pendingNetworks
  for (const set of [pendingMux, pendingSvc, pendingNewMux, pendingNewSvc]) set.clear()
  pendingNetworks = false
  if (nets) await loadNetworks()
  const [newMuxNets, newSvcNets] = await Promise.all([
    networksOfNew(newMux, netOfMux),
    networksOfNew(newSvc, netOfMux),
  ])
  for (const n of newMuxNets) muxNets.add(n)
  for (const n of newSvcNets) svcNets.add(n)
  /* (the muxes of a network whose scan is followed come with its poll,
   * pollScans: one follower of a scan) */
  for (const n of muxNets) if (hasMuxes(n) && !scanPolls.has(n)) markStale(staleMuxes, n, true)
  for (const n of svcNets) if (hasServices(n)) markStale(staleServices, n, true)
  redeemStale()
  if (search && hitsOn.value) void searchServiceNames()
}

const cometOff = [
  cometClient.on('mpegts_mux', (m) => onNotification('mux', m as IdnodeNotification)),
  cometClient.on('service', (m) => onNotification('service', m as IdnodeNotification)),
  cometClient.on('mpegts_network', (m) => onNotification('network', m as IdnodeNotification)),
]
onBeforeUnmount(() => {
  for (const off of cometOff) off()
  window.clearTimeout(cometTimer)
})
/* after a long Comet gap (tab asleep, server restarted): all again */
useStaleDataRecovery({ refetch: () => void reload() })

/* In the rows: enable. The change shows at once; when its save fails,
 * the old value is back and the network reloads. */
async function saveFields(uuid: string, fields: Record<string, unknown>): Promise<boolean> {
  try {
    await apiCall('idnode/save', { node: JSON.stringify({ uuid, ...fields }) })
    return true
  } catch (e) {
    toast.error(`${t('Failed to save')}: ${apiErrorMessage(e)}`)
    return false
  }
}

/* the muxes of the network of a row as the server has them */
function reloadNetworkOf(row: MuxRow) {
  const net = networkOf(row)
  if (net) void loadMuxes(net, false)
}

/* "On": a mux 1/0 (-1 = ignore: half set, a click enables it), a service */
function enabledState(r: FlatRow): 'on' | 'off' | 'ignore' | null {
  if (r.network) return r.network.enabled ? 'on' : 'off'
  if (r.service) return r.service.enabled === false ? 'off' : 'on'
  const row = r.node?.row
  if (!row) return null
  return row.enabled === 1 ? 'on' : row.enabled === -1 ? 'ignore' : 'off'
}

async function toggleEnabled(r: FlatRow) {
  if (r.network) {
    /* (a network: its row of the grid, and what the tree knows of it) */
    const net = r.network
    net.enabled = !net.enabled
    net.row.enabled = net.enabled
    triggerRef(networks)
    if (await saveFields(net.uuid, { enabled: net.enabled })) return
    net.enabled = !net.enabled
    net.row.enabled = net.enabled
    triggerRef(networks)
    void loadNetworks()
  } else if (r.service) {
    const svc = r.service
    const old = svc.enabled
    svc.enabled = old === false
    triggerRef(services)
    triggerRef(serviceHits)
    if (await saveFields(svc.uuid, { enabled: svc.enabled })) return
    svc.enabled = old
    triggerRef(services)
    triggerRef(serviceHits)
    if (r.net) refreshServices(r.net)
  } else if (r.node) {
    const row = r.node.row
    const old = row.enabled
    row.enabled = old === 1 ? 0 : 1
    triggerRef(trees)
    if (await saveFields(row.uuid, { enabled: row.enabled })) {
      /* (with a Hide mode its services were left out while it was off,
       * and no message of theirs comes now) */
      if (serverHide.value !== 'none' && r.net) refreshServices(r.net)
      return
    }
    row.enabled = old
    triggerRef(trees)
    reloadNetworkOf(row)
  }
}

/* the services selected: service rows, and the service of a mux that is
 * one row with it (a station, an IPTV mux with one service) - its row is
 * the mux, its service has no row of its own; with their networks */
const selectedServiceRows = computed(() =>
  selection.value.flatMap((x) => {
    if (x.kind === 'service') return [{ uuid: x.uuid, net: x.net }]
    const svc = x.kind === 'mux' && x.node ? oneRowService(x.node, x.net) : null
    return svc ? [{ uuid: svc.uuid, net: x.net }] : []
  }),
)
const selectedServices = computed(() => [...new Set(selectedServiceRows.value.map((x) => x.uuid))])
/* Map services (the services of the selection - or all, with none
 * selected - to channels, by the Service Mapper) and Maintenance (the
 * services not seen for a week are removed), as the services grid has
 * them (useServiceMaintenance); after a removal all is loaded again */
const { mapperOpen, mapperPreselect, mapperAll, onMappingStarted, serviceActions: serviceActionsFor } =
  useServiceMaintenance(() => void reload())

const serviceActions = computed<ActionDef[]>(() => {
  const n = selectedServices.value.length
  return [
    {
      /* (the services of the stations selected have no row for Edit) */
      id: 'edit-services',
      label: n ? tn('Edit {0} service', 'Edit {0} services', n) : t('Edit services'),
      tooltip: t('Open the editor of the services selected, those of stations and IPTV muxes shown as one row too'),
      disabled: n === 0,
      onClick: () =>
        openEdit(selectedServices.value, 'service', [...new Set(selectedServiceRows.value.map((x) => x.net))]),
    },
    {
      id: 'biss-key',
      label: t('Constant key (BISS)…'),
      tooltip: t('Set, replace or remove the constant key the one service selected is descrambled with'),
      disabled: n !== 1,
      onClick: () => {
        const sel = selectedServiceRows.value[0]
        const svc = sel ? serviceByUuid(sel.uuid, sel.net) : null
        if (svc && sel) askBissKey(svc, sel.net)
      },
    },
    ...serviceActionsFor(selectedServices.value),
  ]
})

/* Info: the streams of a service - of a service row, or of the service of
 * a station - as the services grid shows them */
const infoVisible = ref(false)
const infoUuid = ref<string | null>(null)

function openInfo(r: FlatRow) {
  const svc = r.service ?? stationOf(r)
  if (!svc) return
  infoUuid.value = svc.uuid
  infoVisible.value = true
}

/* the live view of the PIDs of a mux or sub-mux */
const pidsVisible = ref(false)
const pidsUuid = ref<string | null>(null)
const pidsName = ref('')
/* what the view is headed by: the carrier, and the way down to a sub-mux */
const pidsHead = ref<MuxHead | null>(null)

function openPids(r: FlatRow) {
  if (!r.node) return
  pidsUuid.value = r.node.row.uuid
  pidsName.value = r.node.row.name || r.node.label || ''
  pidsHead.value = r.net ? muxHead(trees.value[r.net.uuid] ?? [], r.node.row.uuid, r.net, pidFormat.value, stages.value) : null
  pidsVisible.value = true
}

/* The constant key (BISS) of a service: asked for by its row - where its
 * PMT names BISS or a key is kept - or, for any one service selected, by
 * the menu (a BISS feed need not name a CA system at all). The server
 * keeps the key in a CA client bound to the service and never tells it. */
const bissKeyOf = ref<{ svc: ServiceRow; net: NetworkEntry } | null>(null)
const bissKeyBusy = ref(false)
const bissKeyError = ref('')

function serviceByUuid(uuid: string, net: NetworkEntry): ServiceRow | null {
  for (const list of services.value[net.uuid]?.values() ?? []) {
    const svc = list.find((x) => x.uuid === uuid)
    if (svc) return svc
  }
  for (const list of serviceHits.value.values()) {
    const svc = list.find((x) => x.uuid === uuid)
    if (svc) return svc
  }
  return null
}

/* the service the row offers the key of: its own, or the one of a mux
 * that is one row with it */
function keyServiceOf(r: FlatRow): ServiceRow | null {
  const svc = r.service ?? stationOf(r)
  return svc && r.net && offersBissKey(svc) ? svc : null
}

function askBissKeyOf(r: FlatRow) {
  const svc = keyServiceOf(r)
  if (svc && r.net) askBissKey(svc, r.net)
}

function askBissKey(svc: ServiceRow, net: NetworkEntry) {
  bissKeyError.value = ''
  bissKeyOf.value = { svc, net }
}

function closeBissKey() {
  bissKeyOf.value = null
  bissKeyError.value = ''
}

/* `key` empty: the key goes */
async function sendBissKey(key: string) {
  const target = bissKeyOf.value
  if (!target || bissKeyBusy.value) return
  bissKeyBusy.value = true
  bissKeyError.value = ''
  const refused = (reason: string) => {
    const why = `${key ? t('Failed to set the key') : t('Failed to remove the key')}: ${reason}`
    if (bissKeyOf.value === target) bissKeyError.value = why
    else toast.error(why)
  }
  try {
    /* a key that is none is refused with the reason in "error" */
    const res = await apiCall<{ const_key?: boolean; error?: string }>('mpegts/service/biss', {
      uuid: target.svc.uuid,
      ...(key ? { key } : {}),
    })
    if (res?.error) {
      refused(res.error)
      return
    }
    /* the row tells it at once, also one a search found whose network is
     * not loaded (the rows are not reactive one by one: the sets are
     * replaced) */
    target.svc.const_key = res?.const_key ?? !!key
    services.value = { ...services.value }
    serviceHits.value = new Map(serviceHits.value)
  } catch (e) {
    refused(apiErrorMessage(e))
    return
  } finally {
    bissKeyBusy.value = false
  }
  if (bissKeyOf.value === target) closeBissKey()
  toast.success(key ? t('Key set for {0}', target.svc.svcname ?? '') : t('Key removed for {0}', target.svc.svcname ?? ''))
  refreshServices(target.net)
}

/* Add a sub-mux: the mux asked about, then the request. The stages it can
 * start with take what the mux gives its stages (`stream_kind`). The
 * dialog stays while the request is on its way, and after a refusal with
 * what was typed in and why */
const addSubMuxTo = ref<{ row: MuxRow; net: NetworkEntry } | null>(null)
const addSubMuxBusy = ref(false)
const addSubMuxError = ref('')

function canAddSubMux(r: FlatRow): boolean {
  return !!r.node && !!r.net && stagesFrom(stages.value, r.node.row.stream_kind).length > 0
}

function askAddSubMux(r: FlatRow) {
  if (!r.node || !r.net) return
  addSubMuxError.value = ''
  addSubMuxTo.value = { row: r.node.row, net: r.net }
}

function closeAddSubMux() {
  addSubMuxTo.value = null
  addSubMuxError.value = ''
}

async function addSubMux(req: { chain: string; label: string }) {
  const target = addSubMuxTo.value
  if (!target || addSubMuxBusy.value) return
  addSubMuxBusy.value = true
  addSubMuxError.value = ''
  let uuid: string | undefined
  const refused = (reason: string) => {
    const why = `${t('Failed to add the sub-mux')}: ${reason}`
    /* (closed meanwhile: said all the same) */
    if (addSubMuxTo.value === target) addSubMuxError.value = why
    else toast.error(why)
  }
  try {
    /* a refusal comes as an answer with the reason in "error" */
    const res = await apiCall<{ uuid?: string; error?: string }>('decap/submux/create', {
      uuid: target.row.uuid,
      chain: req.chain,
      ...(req.label ? { label: req.label } : {}),
    })
    if (res?.error) {
      refused(res.error)
      return
    }
    uuid = res?.uuid
  } catch (e) {
    refused(apiErrorMessage(e))
    return
  } finally {
    addSubMuxBusy.value = false
  }
  if (addSubMuxTo.value === target) closeAddSubMux()
  /* its mux open: the new sub-mux shows, below the groups it is in */
  expanded.value = withKey(expanded.value, target.row.uuid, true)
  await loadMuxes(target.net, false)
  const path = uuid ? pathTo(trees.value[target.net.uuid] ?? [], uuid) : null
  if (path && uuid) {
    const next = new Set(expanded.value)
    for (const k of path) next.add(k)
    expanded.value = next
    activeKey.value = uuid
  }
}

/* queued or scanning: in place of the result (the idle queue: next to it) */
function scanStateLabel(row: MuxRow): string {
  if (!scanQueued(row)) return ''
  return row.scan_state === SCAN_STATE_ACTIVE ? t('scanning…') : t('queued')
}

function enabledLabel(row: MuxRow): string {
  if (row.enabled === 0) return t('disabled')
  if (row.enabled === -1) return t('ignored')
  return ''
}

/* the full name, the tuning, the chain and the provider network; a
 * virtual row: what it is */
function nameTitle(r: FlatRow): string | undefined {
  if (r.network) return r.network.name
  /* a service: what its PMT lists */
  if (r.service) return r.service.streams ? t('What its PMT lists: {0}', r.service.streams) : undefined
  const v = r.virtual?.virtual
  if (v)
    return r.virtual?.children.length
      ? t('{0}: the sub-muxes below start their chains with it; no mux of its own', stageText(v))
      : t('{0}: found by the last scan, no mux of its own', stageText(v))
  const row = r.node?.row
  if (!row) return undefined
  /* the frequency in the unit of its mux class: Hz, or kHz (satellite) */
  const freq = r.wide ? formatMuxFrequency(row.frequency, row) : ''
  /* a station: what the PMT of its service lists */
  const streams = stationOf(r)?.streams
  return [
    row.name,
    freq,
    r.wide ? tuningLabel(row) : '',
    r.wide ? row.matype : '',
    row.chain,
    row.pnetwork_name,
    streams ? t('What its PMT lists: {0}', streams) : '',
  ]
    .filter(Boolean)
    .join(' — ')
}

/* the title of the Address cell: the whole chain */
function addressTitle(node: MuxTreeNode): string | undefined {
  if (node.virtual) return stageText(node.virtual)
  return node.row.chain || undefined
}

/* what a row carries, the whole of it in the title (the cell cuts it) */
function infoTitle(node: MuxTreeNode): string {
  return node.virtual || (!node.row.sub_info && node.ownInfo)
    ? t('What the last scan found in it: {0}', nodeInfo(node))
    : t('What the last scan of its parent found it to carry: {0}', nodeInfo(node))
}

/* The service a sub-mux (`parent_service`) or a find is carried in, its
 * carrier - the row stands in the place of that service and is called as
 * it, its SID stands in the SID column: a mux row or a virtual one */
function carried(r: FlatRow): MuxTreeNode | null {
  const n = r.node ?? r.virtual
  return n?.carrier ? n : null
}

/* that service, known by name once the services of its network are loaded */
function carrierOf(r: FlatRow): ServiceRow | null {
  const c = carried(r)?.carrier
  if (!c || !r.net) return null
  return services.value[r.net.uuid]?.get(c.mux)?.find((x) => x.sid === c.sid) ?? null
}

function carrierTitle(r: FlatRow): string {
  const c = carried(r)?.carrier
  if (!c) return ''
  const mux = index.value.get(c.mux)?.row?.name ?? t('its parent mux')
  const svc = carrierOf(r)
  if (!svc) return t('Carried in the service SID {0} of {1}', c.sid, mux)
  const who = svc.svcname ? t('{0} (SID {1})', svc.svcname, c.sid) : t('SID {0}', c.sid)
  return svc.encrypted
    ? t('Carried in the service {0} of {1}, encrypted: {2}', who, mux, caidList(svc.caid))
    : t('Carried in the service {0} of {1}', who, mux)
}

/* The service of a mux that is one row with it - a station, an IPTV mux
 * with one service: known once the services of its network are loaded, or
 * found by its name */
function stationOf(r: FlatRow): ServiceRow | null {
  return r.node && r.net ? oneRowService(r.node, r.net) : null
}

/* ... of a mux node of a network */
function oneRowService(node: MuxTreeNode, net: NetworkEntry): ServiceRow | null {
  if (!isOneRow(node)) return null
  const uuid = node.row.uuid
  return services.value[net.uuid]?.get(uuid)?.[0] ?? serviceHits.value.get(uuid)?.[0] ?? null
}

/* the service whose CA systems a mux row shows: the one it is carried in,
 * else its own service, when the row is one with it */
function caServiceOf(r: FlatRow): ServiceRow | null {
  return carrierOf(r) ?? stationOf(r)
}

function caTitle(r: FlatRow): string | undefined {
  const station = carried(r) ? null : stationOf(r)
  return carrierTitle(r) || (station ? serviceTitle(station) : undefined)
}

/* What a row labelled by where it is - a frequency of a radio - is called
 * itself: a station by its service, once that is known; an ensemble by its
 * own name */
function calledOf(r: FlatRow): string {
  /* (not what the label of the row says already: an IPTV mux is mostly
   * called by its programme, "m3u - 3+ Crime") */
  const name = stationOf(r)?.svcname
  if (name && !r.node?.label.toLowerCase().includes(name.toLowerCase())) return name
  return r.node?.called || ''
}

/* The type of a mux row: the stages that make it; of an IPTV mux that is
 * one row with its service what that service is - "TS" tells nothing of a
 * programme fetched from an address */
function rowType(r: FlatRow): string {
  if (!r.node) return ''
  const svc = isIptv(r.node.row) ? stationOf(r) : null
  return (svc && serviceKindName(svc)) || nodeType(r.node)
}

function rowTypeTitle(r: FlatRow): string | undefined {
  if (!r.node) return undefined
  const svc = isIptv(r.node.row) ? stationOf(r) : null
  return (svc && serviceTypeTitle(svc)) || nodeType(r.node)
}

/* The SID column of a mux or virtual row: the SID of the service it is
 * carried in; of a station that of its service */
function rowIds(r: FlatRow): string {
  const parts: string[] = []
  const c = carried(r)?.carrier
  if (c) parts.push(idText(c.sid, idFormat.value))
  const sid = stationOf(r)?.sid
  if (sid !== undefined) parts.push(idText(sid, idFormat.value))
  return parts.join(' · ')
}

/* the TSID and the ONID column of a mux: none where the stage that makes
 * its TS made the id up */
function tsidCell(row: MuxRow): string {
  return idText(muxTsid(row, stageOf(row, stages.value)), idFormat.value)
}

function onidCell(row: MuxRow): string {
  return idText(muxOnid(row, stageOf(row, stages.value)), idFormat.value)
}

function rowIdsTitle(r: FlatRow): string | undefined {
  const parts: string[] = []
  const carrier = carrierTitle(r)
  if (carrier) parts.push(carrier)
  const svc = stationOf(r)
  if (svc) parts.push(serviceTitle(svc))
  return parts.length ? parts.join(' — ') : undefined
}

/* the title of the TSID cell: what the id of a DAB ensemble is */
function tsidTitle(row: MuxRow): string | undefined {
  const eid = ensembleId(row)
  return eid ? t('Ensemble id (EId) {0}: the transport stream id of the ensemble ({1})', eid, row.tsid ?? '') : undefined
}

/* Services and Channels: a mux with sub-muxes, and a group, count all
 * levels below */
function countLabel(node: MuxTreeNode, what: 'svc' | 'chn', net?: NetworkEntry): string {
  const loaded = allServicesOf(net)
  if (!node.virtual && !countMuxes(node.children)) {
    const own = what === 'svc' ? node.row.num_svc : node.row.num_chn
    return own === undefined ? '' : String(what === 'svc' ? ownServiceCount(node, loaded) : own)
  }
  return String(subtreeCounts(node, loaded)[what])
}

/* the services that carry its sub-muxes are not its own */
function countTitle(node: MuxTreeNode, what: 'svc' | 'chn', net?: NetworkEntry): string | undefined {
  if (node.virtual || !countMuxes(node.children)) return undefined
  const loaded = allServicesOf(net)
  const own = what === 'svc' ? ownServiceCount(node, loaded) : (node.row.num_chn ?? 0)
  const rest = subtreeCounts(node, loaded)[what] - own
  return tn('{0} own + {1} in sub-muxes', '{0} own + {1} in sub-muxes', rest, own, rest)
}

function indent(depth: number): Record<string, string> {
  return { paddingLeft: `calc(${depth} * 1.25rem + var(--tvh-space-2))` }
}

onMounted(() => {
  void loadStages()
  void loadNetworks()
  for (const name of Object.values(KIND_CLASS)) void idnodeClass.ensure(name)
})
</script>

<template>
  <section class="mux-tree">
    <div class="mux-tree__toolbar">
      <Button severity="secondary" outlined size="small" :title="t('Add a mux to the network of the selection')" @click="onAdd">
        <Plus :size="14" :stroke-width="2" />
        {{ t('Add') }}
      </Button>
      <Button
        severity="secondary"
        outlined
        size="small"
        :title="t('Add a network: for a DVB-T / C / S adapter, or for an IPTV / SAT>IP / HDHomeRun input')"
        @click="netClassPickerVisible = true"
      >
        <Plus :size="14" :stroke-width="2" />
        {{ t('Add network') }}
      </Button>
      <Button severity="secondary" outlined size="small" :disabled="!canEdit" @click="onEdit">
        <Pencil :size="14" :stroke-width="2" />
        {{ t('Edit') }}
      </Button>
      <Button severity="secondary" outlined size="small" :disabled="!selection.length" @click="onDelete">
        <Trash2 :size="14" :stroke-width="2" />
        {{ t('Delete') }}
      </Button>
      <!-- Scan (any way, or one way), and what the services grid has for its
           rows: to channels, and the clearing out -->
      <ActionMenu class="mux-tree__service-actions" :actions="[...scanActions, ...serviceActions]" />
      <span class="mux-tree__sep" />
      <Button severity="secondary" outlined size="small" @click="expandAll">
        {{ t('Expand all') }}
      </Button>
      <Button severity="secondary" outlined size="small" @click="collapseAll">
        {{ t('Collapse all') }}
      </Button>
      <Button severity="secondary" outlined size="small" @click="reload">
        <RefreshCw :size="14" :stroke-width="2" />
        {{ t('Reload') }}
      </Button>
      <span class="mux-tree__count">
        <template v-if="selection.length">
          {{ tn('{0} selected', '{0} selected', selection.length) }}
          <template v-if="selectionClosed">({{ t('{0} in closed rows', selectionClosed) }})</template> ·
        </template>
        {{ tn('{0} network', '{0} networks', networks.length) }},
        {{ tn('{0} mux loaded', '{0} muxes loaded', muxTotal) }}
      </span>
      <SettingsPopover
        class="mux-tree__columns"
        :aria-label="t('Columns')"
        :tooltip-text="t('Columns')"
        :defaults-active="optionsDefault"
        @reset="resetColumns"
      >
        <!-- a view: a preset, or the user's own (what choosing a column below makes) -->
        <div class="settings-popover__section" role="radiogroup" :aria-label="t('View')">
          <div class="settings-popover__section-title">{{ t('View') }}</div>
          <button
            v-for="v in VIEWS"
            :key="v.key"
            type="button"
            class="settings-popover__option"
            :class="{ 'settings-popover__option--active': viewKey === v.key }"
            role="radio"
            :aria-checked="viewKey === v.key"
            @click="viewKey = v.key"
          >
            <span class="settings-popover__radio" aria-hidden="true">{{ viewKey === v.key ? '●' : '○' }}</span>
            {{ v.label() }}
          </button>
        </div>
        <div class="settings-popover__section">
          <div class="settings-popover__section-title">{{ t('Columns') }}</div>
          <label v-for="c in TREE_COLUMNS" :key="c" class="settings-popover__option">
            <input type="checkbox" class="settings-popover__checkbox" :checked="col[c]" @change="toggleColumn(c)" />
            {{ columnLabel(c) }}
          </label>
        </div>
        <!-- the fields of the three grids, as columns behind those of the tree -->
        <CollapsibleSection
          v-for="g in FIELD_GROUPS"
          :id="`fields-${g.kind}`"
          :key="g.kind"
          :title="g.title()"
          :is-default="!groupSummary(g.columns)"
          :summary="groupSummary(g.columns)"
        >
          <label v-for="fc in g.columns" :key="fc.field" class="settings-popover__option">
            <input
              type="checkbox"
              class="settings-popover__checkbox"
              :checked="shownView.fields.includes(fc.field)"
              @change="toggleField(fc.field)"
            />
            {{ fieldLabel(fc, kindMeta) }}
          </label>
        </CollapsibleSection>
        <!-- SID, TSID and ONID: as tvheadend writes them, or as DAB and RDS write theirs -->
        <div class="settings-popover__section" role="radiogroup" :aria-label="t('IDs as')">
          <div class="settings-popover__section-title">{{ t('IDs as') }}</div>
          <button
            v-for="f in ID_FORMATS"
            :key="f.value"
            type="button"
            class="settings-popover__option"
            :class="{ 'settings-popover__option--active': idFormat === f.value }"
            role="radio"
            :aria-checked="idFormat === f.value"
            @click="idFormat = f.value"
          >
            <span class="settings-popover__radio" aria-hidden="true">{{ idFormat === f.value ? '●' : '○' }}</span>
            {{ f.label() }}
          </button>
        </div>
        <!-- ... and the PIDs of the addresses, chosen apart -->
        <div class="settings-popover__section" role="radiogroup" :aria-label="t('PIDs as')">
          <div class="settings-popover__section-title">{{ t('PIDs as') }}</div>
          <button
            v-for="f in ID_FORMATS"
            :key="f.value"
            type="button"
            class="settings-popover__option"
            :class="{ 'settings-popover__option--active': pidFormat === f.value }"
            role="radio"
            :aria-checked="pidFormat === f.value"
            @click="pidFormat = f.value"
          >
            <span class="settings-popover__radio" aria-hidden="true">{{ pidFormat === f.value ? '●' : '○' }}</span>
            {{ f.label() }}
          </button>
        </div>
      </SettingsPopover>
      <button
        type="button"
        class="mux-tree__help"
        :title="t('Help')"
        :aria-label="t('Help')"
        :aria-pressed="help.isOpen.value"
        @click="onHelp"
      >
        <HelpCircle :size="16" :stroke-width="2" />
      </button>
    </div>
    <div class="mux-tree__toolbar mux-tree__filters">
      <SearchInput
        v-model="filterText"
        class="mux-tree__search"
        :placeholder="t('Filter: name, type, chain, provider, tuning')"
        :aria-label="t('Filter')"
      />
      <label class="mux-tree__check">
        <input v-model="searchServices" type="checkbox" />
        {{ t('Also services: name, provider') }}
      </label>
      <select v-model="stateFilter" class="mux-tree__select" :aria-label="t('State')">
        <option value="all">{{ t('All muxes') }}</option>
        <option value="failed">{{ t('Scan failed') }}</option>
        <option value="disabled">{{ t('Disabled') }}</option>
      </select>
      <select
        v-model="hideMode"
        class="mux-tree__select mux-tree__hide"
        :aria-label="t('Hide')"
        :title="t('What is left out of the tree, as the Hide mode of the lists does it')"
      >
        <option value="none">{{ t('Hide nothing') }}</option>
        <option value="ignored">{{ t('Hide ignored muxes') }}</option>
        <option value="default">{{ t('Hide disabled networks, inactive services') }}</option>
        <option value="all">{{ t('Hide all that is disabled') }}</option>
      </select>
      <select
        v-model="ageFilter"
        class="mux-tree__select mux-tree__age"
        :aria-label="t('Services by age')"
        :title="t('Only the services made lately - what a scan brought - or not seen for long, below their muxes')"
      >
        <option v-for="a in AGE_FILTERS" :key="a.value" :value="a.value">{{ a.label() }}</option>
      </select>
      <!-- "since ...": the time, picked (at first the scan started here last, else an hour ago) -->
      <input
        v-if="agePicksTime"
        v-model="ageSince"
        type="datetime-local"
        class="mux-tree__select mux-tree__since"
        :aria-label="t('Since')"
        @input="ageSinceOurs = false"
      />
      <label class="mux-tree__check">
        <input v-model="onlyWithSubMuxes" type="checkbox" />
        {{ t('Only transponders with sub-muxes') }}
      </label>
      <span v-if="searching" class="mux-tree__searching" role="status">{{ t('Searching…') }}</span>
      <span v-else-if="hitsOn && serviceHitsTotal > serviceHitsShown" class="mux-tree__hits" role="status">
        {{
          tn(
            'The first {0} of {1} service found: refine the filter',
            'The first {0} of {1} services found: refine the filter',
            serviceHitsTotal,
            serviceHitsShown,
            serviceHitsTotal,
          )
        }}
      </span>
    </div>
    <p v-if="loadError" class="mux-tree__error" role="alert">{{ t('Failed to load:') }} {{ loadError }}</p>
    <div ref="scrollEl" class="mux-tree__scroll" @scroll.passive="onScroll">
      <table
        ref="tableEl"
        class="mux-tree__table"
        role="treegrid"
        tabindex="0"
        aria-multiselectable="true"
        :aria-label="t('Muxes')"
        :aria-rowcount="visible.length + 1"
        :aria-activedescendant="activeId"
        :style="{ minWidth: tableMinWidth }"
        @keydown="onKeydown"
        @focus="onTableFocus"
        @focusin="onTableFocusin"
      >
        <colgroup>
          <col :style="px(FIXED_WIDTH.select)" />
          <col />
          <template v-for="c in TREE_COLUMNS" :key="c">
            <col v-if="col[c]" :style="px(COLUMN_WIDTH[c])" />
          </template>
          <col v-for="fc in fieldCols" :key="fc.field" :style="px(fc.width)" />
          <col :style="px(FIXED_WIDTH.on)" />
          <col :style="{ width: `calc(${ACTION_WIDTH})` }" />
        </colgroup>
        <thead>
          <tr aria-rowindex="1">
            <th class="mux-tree__select-cell">
              <input
                type="checkbox"
                :checked="allSelected"
                :disabled="!visibleSelectable.length"
                :aria-label="t('Select all shown')"
                @change="toggleAll"
              />
            </th>
            <th class="mux-tree__name">{{ t('Name') }}</th>
            <th v-if="col.address">{{ t('Address') }}</th>
            <th
              v-if="col.sid"
              class="mux-tree__num"
              :title="t('The service ID: of a service, or of the service a sub-mux is carried in')"
            >
              {{ t('SID') }}
            </th>
            <th
              v-if="col.tsid"
              class="mux-tree__num"
              :title="t('The transport stream ID of a mux; of a DAB ensemble its ensemble ID')"
            >
              {{ t('TSID') }}
            </th>
            <th v-if="col.onid" class="mux-tree__num" :title="t('The original network ID of a mux')">{{ t('ONID') }}</th>
            <th v-if="col.type">{{ t('Type') }}</th>
            <th
              v-if="col.ca"
              :title="t('The CA systems of a scrambled service, or of the service a sub-mux is carried in')"
            >
              {{ t('CA') }}
            </th>
            <th v-if="col.scan">{{ t('Scan result') }}</th>
            <th v-if="col.svc" class="mux-tree__num">{{ t('Services') }}</th>
            <th v-if="col.chn" class="mux-tree__num">{{ t('Channels') }}</th>
            <th v-for="fc in fieldCols" :key="fc.field" class="mux-tree__field" :title="fieldLabel(fc, kindMeta)">
              {{ fieldLabel(fc, kindMeta) }}
            </th>
            <th class="mux-tree__select-cell" :title="t('Enabled')">{{ t('On') }}</th>
            <th><span class="mux-tree__sr-only">{{ t('Scan') }}</span></th>
          </tr>
        </thead>
        <tbody>
          <tr v-if="padTop > 0" class="mux-tree__pad" aria-hidden="true">
            <td :style="{ height: `${padTop}px` }" />
          </tr>
          <tr
            v-for="(r, i) in windowRows"
            :id="rowId(r)"
            :key="r.key"
            class="mux-tree__row"
            :aria-rowindex="windowStart + i + 2"
            :aria-level="r.depth + 1"
            :aria-expanded="r.hasChildren ? r.open : undefined"
            :aria-selected="selectableUuid(r) ? selected.has(selectableUuid(r) as string) : undefined"
            :class="{
              'mux-tree__row--active': r.key === activeKey,
              'mux-tree__row--selected': !!selectableUuid(r) && selected.has(selectableUuid(r) as string),
              'mux-tree__row--network': !!r.network,
              'mux-tree__row--group': !!r.group,
              'mux-tree__row--off': (!!r.node && r.node.row.enabled !== 1) || r.service?.enabled === false,
              'mux-tree__row--virtual': !!r.virtual,
            }"
            @click="onRowClick(r, $event)"
            @dblclick="onRowDblclick(r)"
          >
            <td class="mux-tree__select-cell">
              <input
                v-if="selectableUuid(r)"
                type="checkbox"
                :checked="selected.has(selectableUuid(r) as string)"
                :aria-label="t('Select')"
                @click.stop="toggleRow(r)"
                @dblclick.stop
              />
            </td>
            <!-- network rows: the name uses the columns before the scan result; a row without an
                 address the address column -->
            <td
              class="mux-tree__name"
              :colspan="nameSpan(r)"
              :style="indent(r.depth)"
              :title="nameTitle(r)"
            >
              <button
                v-if="r.hasChildren"
                type="button"
                class="mux-tree__toggle"
                :aria-expanded="r.open"
                :aria-label="r.open ? t('Collapse') : t('Expand')"
                @click.stop="toggle(r)"
                @dblclick.stop
              >
                <ChevronDown v-if="r.open" :size="14" :stroke-width="2" />
                <ChevronRight v-else :size="14" :stroke-width="2" />
              </button>
              <span v-else class="mux-tree__toggle-space" />
              <template v-if="r.group">
                {{ GROUP_LABEL[r.group.id] }}
                <span class="mux-tree__muted">({{ r.group.count }})</span>
              </template>
              <template v-else-if="r.network">
                {{ r.network.name }}
                <span class="mux-tree__muted">({{ muxCount(r.network) }})</span>
              </template>
              <template v-else-if="r.loading">
                <span class="mux-tree__muted">{{ t('Loading…') }}</span>
              </template>
              <template v-else-if="r.hidden">
                <span class="mux-tree__muted">{{ tn('{0} service hidden', '{0} services hidden', r.hidden) }}</span>
              </template>
              <template v-else-if="r.service">
                <template v-if="r.service.svcname">{{ r.service.svcname }}</template>
                <!-- (no name: what its data is, when its PMT tells) -->
                <span v-else class="mux-tree__muted">{{ serviceDataName(r.service) || '–' }}</span>
                <span v-if="r.service.enabled === false" class="mux-tree__badge">{{ t('disabled') }}</span>
                <!-- (with the name while it has no column of its own) -->
                <span v-if="r.service.provider && !providerColumn" class="mux-tree__provider">
                  {{ r.service.provider }}
                </span>
              </template>
              <template v-else-if="r.virtual">
                {{ r.virtual.label }}
                <span v-if="nodeInfo(r.virtual)" class="mux-tree__tuning mux-tree__info" :title="infoTitle(r.virtual)">
                  {{ nodeInfo(r.virtual) }}
                </span>
              </template>
              <template v-else-if="r.node">
                <template v-if="r.node.label">{{ r.node.label }}</template>
                <span v-else class="mux-tree__muted">–</span>
                <!-- what is at a frequency of a radio: the station by the name of its service, an
                     ensemble by its own - behind the frequency, the label of the row -->
                <span v-if="calledOf(r)" class="mux-tree__called">{{ calledOf(r) }}</span>
                <span v-if="r.node.orphan" class="mux-tree__badge mux-tree__badge--warn">{{ t('parent mux missing') }}</span>
                <span v-if="enabledLabel(r.node.row)" class="mux-tree__badge">{{ enabledLabel(r.node.row) }}</span>
                <span v-else-if="stationOf(r)?.enabled === false" class="mux-tree__badge">{{ t('service disabled') }}</span>
                <span v-if="r.wide" class="mux-tree__tuning">{{ tuningLabel(r.node.row) }}</span>
                <!-- after the tuning of a transponder, after the name of a sub-mux -->
                <span v-if="r.node.row.pnetwork_name" class="mux-tree__provider">
                  {{ r.node.row.pnetwork_name }}
                </span>
                <!-- the C/N a satellite mux needs (its worst MODCOD), after its provider -->
                <span v-if="cnNeedText(r.node.row)" class="mux-tree__provider" :title="cnNeedTitle(r.node.row)">
                  {{ r.node.row.pnetwork_name ? '· ' : '' }}{{ cnNeedText(r.node.row) }}
                </span>
                <!-- what it carries, by the last scan of its parent (the cell cuts it, the title has it) -->
                <span v-if="nodeInfo(r.node)" class="mux-tree__tuning mux-tree__info" :title="infoTitle(r.node)">
                  {{ nodeInfo(r.node) }}
                </span>
              </template>
            </td>
            <template v-if="r.node">
              <!-- a sub-mux: where it is in its parent (PID, group), the whole chain in the title; the
                   service of its parent it is carried in, the SID of a station -->
              <td v-if="col.address && !noAddress(r)" class="mux-tree__address" :title="addressTitle(r.node)">
                {{ nodeAddress(r.node, pidFormat) }}
              </td>
              <td v-if="col.sid" class="mux-tree__sid" :title="rowIdsTitle(r)">{{ rowIds(r) }}</td>
              <!-- what its PAT and SDT call it; a DAB ensemble: its ensemble id -->
              <td v-if="col.tsid" class="mux-tree__id mux-tree__tsid" :title="tsidTitle(r.node.row)">
                {{ tsidCell(r.node.row) }}
              </td>
              <td v-if="col.onid" class="mux-tree__id mux-tree__onid">{{ onidCell(r.node.row) }}</td>
              <td v-if="col.type" class="mux-tree__type" :title="rowTypeTitle(r)">{{ rowType(r) }}</td>
              <!-- the CA systems of the service it is carried in, or of its own
                   service (one row with it), when that is scrambled -->
              <td v-if="col.ca" class="mux-tree__ca" :title="caTitle(r)">
                <template v-if="caServiceOf(r)?.encrypted">
                  <Lock class="mux-tree__lock" :size="12" :stroke-width="2" />
                  {{ caidList(caServiceOf(r)?.caid) }}
                </template>
                <KeyRound
                  v-if="caServiceOf(r)?.const_key"
                  class="mux-tree__haskey"
                  :size="12"
                  :stroke-width="2"
                  :aria-label="t('A constant key (BISS) is kept for this service')"
                />
              </td>
              <td v-if="col.scan">
                <span v-if="scanStateLabel(r.node.row)" class="mux-tree__busy">
                  {{ scanStateLabel(r.node.row) }}
                </span>
                <span v-else :title="scanResultTitle(r.node.row) || undefined">{{ scanResultText(r.node.row) }}</span>
                <span
                  v-if="r.node.row.scan_state === SCAN_STATE_IPEND"
                  class="mux-tree__muted"
                  :title="t('In the idle scan queue of the network; a scan asked for here goes first')"
                >
                  · {{ t('idle queue') }}
                </span>
              </td>
              <td v-if="col.svc" class="mux-tree__num" :title="countTitle(r.node, 'svc', r.net)">
                {{ countLabel(r.node, 'svc', r.net) }}
              </td>
              <td v-if="col.chn" class="mux-tree__num" :title="countTitle(r.node, 'chn', r.net)">
                {{ countLabel(r.node, 'chn', r.net) }}
              </td>
            </template>
            <!-- a group or a find: no mux, the sums of the sub-muxes below it -->
            <template v-else-if="r.virtual">
              <td v-if="col.address && !noAddress(r)" class="mux-tree__address" :title="addressTitle(r.virtual)">
                {{ nodeAddress(r.virtual, pidFormat) }}
              </td>
              <td v-if="col.sid" class="mux-tree__sid" :title="carrierTitle(r) || undefined">
                {{ idText(carried(r)?.carrier?.sid, idFormat) }}
              </td>
              <td v-if="col.tsid" />
              <td v-if="col.onid" />
              <td v-if="col.type" class="mux-tree__type" :title="nodeType(r.virtual)">{{ nodeType(r.virtual) }}</td>
              <td v-if="col.ca" class="mux-tree__ca" :title="carrierTitle(r) || undefined">
                <template v-if="carrierOf(r)?.encrypted">
                  <Lock class="mux-tree__lock" :size="12" :stroke-width="2" />
                  {{ caidList(carrierOf(r)?.caid) }}
                </template>
              </td>
              <td v-if="col.scan" />
              <td v-if="col.svc" class="mux-tree__num">
                {{ r.virtual.children.length ? countLabel(r.virtual, 'svc', r.net) : '' }}
              </td>
              <td v-if="col.chn" class="mux-tree__num">
                {{ r.virtual.children.length ? countLabel(r.virtual, 'chn', r.net) : '' }}
              </td>
            </template>
            <template v-else-if="r.service">
              <!-- its SID, its type by the SDT, the CA systems of a scrambled one; it has no address -->
              <td v-if="col.sid" class="mux-tree__sid" :title="serviceTitle(r.service)">
                {{ idText(r.service.sid, idFormat) }}
              </td>
              <td v-if="col.tsid" />
              <td v-if="col.onid" />
              <!-- television with video, radio with audio, else "Other": the title tells why -->
              <td v-if="col.type" class="mux-tree__type" :title="serviceTypeTitle(r.service)">
                {{ serviceKindName(r.service) }}
              </td>
              <td v-if="col.ca" class="mux-tree__ca" :title="serviceTitle(r.service)">
                <template v-if="r.service.encrypted">
                  <Lock class="mux-tree__lock" :size="12" :stroke-width="2" />
                  {{ caidList(r.service.caid) }}
                </template>
                <KeyRound
                  v-if="r.service.const_key"
                  class="mux-tree__haskey"
                  :size="12"
                  :stroke-width="2"
                  :aria-label="t('A constant key (BISS) is kept for this service')"
                />
              </td>
              <td v-if="col.scan" />
              <td v-if="col.svc" />
              <td v-if="col.chn" class="mux-tree__num">{{ r.service.channel?.length || '' }}</td>
            </template>
            <template v-else-if="r.network">
              <td v-if="col.scan">
                <span v-if="scanningNets.has(r.network.uuid)" class="mux-tree__busy">
                  {{ t('scanning…') }}<template v-if="networkScanLeft(r.network)"> · {{ networkScanLeft(r.network) }}</template>
                </span>
              </td>
              <td v-if="col.svc" class="mux-tree__num">{{ r.network.numSvc }}</td>
              <td v-if="col.chn" class="mux-tree__num">{{ r.network.numChn }}</td>
            </template>
            <td v-else-if="spanColumns" :colspan="spanColumns" />
            <!-- the fields of the grids: a row shows those its kind has, as its grid does -->
            <template v-if="!r.loading && !r.hidden && !r.group">
              <td v-for="fc in fieldCols" :key="fc.field" class="mux-tree__field" :data-field="fc.field">
                <component
                  :is="fieldCell(r, fc)?.def.cellComponent"
                  v-if="fieldCell(r, fc)?.def.cellComponent"
                  :value="fieldCell(r, fc)?.row[fc.field]"
                  :row="fieldCell(r, fc)?.row"
                  :col="fieldCell(r, fc)?.def"
                />
                <span v-else-if="fieldCell(r, fc)" :title="fieldCellText(r, fc)">{{ fieldCellText(r, fc) }}</span>
              </td>
            </template>
            <td class="mux-tree__select-cell">
              <input
                v-if="enabledState(r)"
                type="checkbox"
                :checked="enabledState(r) === 'on'"
                :indeterminate="enabledState(r) === 'ignore'"
                :title="enabledState(r) === 'ignore' ? t('Ignored: a click enables it') : t('Enabled')"
                :aria-label="t('Enabled')"
                @click.stop="toggleEnabled(r)"
                @dblclick.stop
              />
            </td>
            <td class="mux-tree__action">
              <button
                v-if="canAddSubMux(r)"
                type="button"
                class="mux-tree__addsub"
                :title="t('Add a sub-mux: a stream unpacked from this mux by stages')"
                :aria-label="t('Add a sub-mux')"
                @click.stop="askAddSubMux(r)"
                @dblclick.stop
              >
                <ListPlus :size="15" :stroke-width="2" />
              </button>
              <button
                v-if="r.service ?? stationOf(r)"
                type="button"
                class="mux-tree__info-btn"
                :title="t('The streams of this service')"
                :aria-label="t('Info')"
                @click.stop="openInfo(r)"
                @dblclick.stop
              >
                <Info :size="15" :stroke-width="2" />
              </button>
              <button
                v-if="keyServiceOf(r)"
                type="button"
                class="mux-tree__key"
                :title="keyServiceOf(r)?.const_key ? t('Replace or remove the constant key (BISS) of this service') : t('Set the constant key (BISS) of this service')"
                :aria-label="t('Constant key (BISS)')"
                @click.stop="askBissKeyOf(r)"
                @dblclick.stop
              >
                <KeyRound :size="15" :stroke-width="2" />
              </button>
              <button
                v-if="playPath(r)"
                type="button"
                class="mux-tree__play"
                :title="t('Play this stream')"
                :aria-label="t('Play this stream')"
                @click.stop="play(r)"
                @dblclick.stop
              >
                <Play :size="15" :stroke-width="2" />
              </button>
              <button
                v-if="r.node"
                type="button"
                class="mux-tree__pids"
                :disabled="r.node.row.enabled !== 1"
                :title="r.node.row.enabled === 1 ? t('What its PIDs carry, live') : t('The mux is not enabled')"
                :aria-label="t('PIDs')"
                @click.stop="openPids(r)"
                @dblclick.stop
              >
                <Activity :size="15" :stroke-width="2" />
              </button>
              <button
                v-if="r.node"
                type="button"
                class="mux-tree__scan"
                :disabled="!!scanBlocked(r)"
                :title="scanBlocked(r) || t('Scan this mux')"
                :aria-label="t('Scan')"
                @click.stop="scanRow(r)"
                @dblclick.stop
              >
                <ScanSearch :size="15" :stroke-width="2" />
              </button>
              <button
                v-else-if="r.network"
                type="button"
                class="mux-tree__scan"
                :disabled="scanningNets.has(r.network.uuid) || !r.network.enabled"
                :title="!r.network.enabled ? t('The network is disabled: it scans no mux')
                  : hasBothWays(r.network.row) ? t('Scan all muxes of this network: through the fixed dish, the rotor or both')
                  : t('Scan all muxes of this network')"
                :aria-label="t('Scan the network')"
                @click.stop="onNetworkScan(r.network, $event)"
                @dblclick.stop
              >
                <ScanSearch :size="15" :stroke-width="2" />
              </button>
              <button
                v-if="r.network && r.network.dvbs && capabilities.has('blindscan')"
                type="button"
                class="mux-tree__scan"
                :title="t('Blindscan: the spectrum of this satellite, the carriers in it, tune by click')"
                :aria-label="t('Blindscan')"
                @click.stop="openBlindscan(r.network)"
                @dblclick.stop
              >
                <Radar :size="15" :stroke-width="2" />
              </button>
              <button
                v-if="r.network && r.network.dvbs && capabilities.has('blindscan')"
                type="button"
                class="mux-tree__scan"
                :title="t('LNB alignment: measure the reference carriers of this satellite and correct the LNB accordingly')"
                :aria-label="t('LNB alignment')"
                @click.stop="openLnbAlign(r.network)"
                @dblclick.stop
              >
                <Crosshair :size="15" :stroke-width="2" />
              </button>
            </td>
          </tr>
          <tr v-if="padBottom > 0" class="mux-tree__pad" aria-hidden="true">
            <td :style="{ height: `${padBottom}px` }" />
          </tr>
        </tbody>
      </table>
      <p v-if="noMuxes" class="mux-tree__empty">
        {{
          t(
            'No muxes defined. Add one against an existing network — or trigger a network scan from the Networks page to populate them automatically.',
          )
        }}
      </p>
      <!-- a filter that leaves nothing: said, not an empty table -->
      <p v-else-if="nothingFound" class="mux-tree__empty mux-tree__nothing">{{ t('Nothing matches the filter.') }}</p>
    </div>
  </section>
  <Popover ref="wayPopover">
    <div class="mux-tree__ways" role="menu">
      <span class="mux-tree__ways-title">{{ t('Scan {0} through', wayNet?.name ?? '') }}</span>
      <button type="button" role="menuitem" @click="scanNetworkWay()">
        {{ t('Any way') }}
        <small>{{ t('the rotor when the dish stands there, else the fixed dish') }}</small>
      </button>
      <button type="button" role="menuitem" @click="scanNetworkWay('fixed')">{{ t('Fixed dish') }}</button>
      <button type="button" role="menuitem" @click="scanNetworkWay('rotor')">
        {{ t('Rotor') }} <small>{{ t('moves the dish') }}</small>
      </button>
      <button type="button" role="menuitem" @click="scanNetworkWay('both')">
        {{ t('Both ways') }} <small>{{ t('the fixed dish, then the rotor') }}</small>
      </button>
    </div>
  </Popover>
  <BlindscanDialog
    v-model:visible="blindscanVisible"
    :network-uuid="blindscanNet?.uuid ?? null"
    :network-name="blindscanNet?.name ?? ''"
    :both-ways="!!blindscanNet && hasBothWays(blindscanNet.row)"
  />
  <LnbAlignDialog
    v-model:visible="alignVisible"
    :network-uuid="alignNet?.uuid ?? null"
    :network-name="alignNet?.name ?? ''"
  />
  <IdnodePickEntityDialog
    :visible="pickerVisible"
    grid-endpoint="mpegts/network/grid"
    display-field="networkname"
    :title="t('Add Mux')"
    :label="t('Network')"
    @pick="onNetworkPicked"
    @close="pickerVisible = false"
  />
  <IdnodeEditor
    :uuid="editingUuid"
    :uuids="editingUuids"
    :create-base="creatingNet || creatingNetClass ? 'mpegts/network' : null"
    :subclass="creatingNetClass"
    :parent-scoped="createScope"
    :level="access.uilevel"
    :title="editingTitle"
    @close="onEditorClose"
    @created="onCreated"
  />
  <IdnodePickClassDialog
    :visible="netClassPickerVisible"
    builders-endpoint="mpegts/network/builders"
    :title="t('Add Network')"
    :label="t('Network type')"
    @pick="onNetClassPicked"
    @close="netClassPickerVisible = false"
  />
  <ServiceStreamsDialog v-model:visible="infoVisible" :uuid="infoUuid" />
  <MuxPidsDialog v-model:visible="pidsVisible" :uuid="pidsUuid" :name="pidsName" :head="pidsHead" />
  <ServiceMapperDialog
    v-model:visible="mapperOpen"
    :preselect="mapperPreselect"
    :map-all="mapperAll"
    :level="access.uilevel"
    @started="onMappingStarted"
  />
  <MuxAddSubMuxDialog
    :visible="!!addSubMuxTo"
    :mux-name="addSubMuxTo?.row.name ?? ''"
    :kind="addSubMuxTo?.row.stream_kind ?? ''"
    :stages="stages"
    :busy="addSubMuxBusy"
    :error="addSubMuxError"
    @add="addSubMux"
    @close="closeAddSubMux"
  />
  <BissKeyDialog
    :visible="!!bissKeyOf"
    :service-name="bissKeyOf?.svc.svcname || `SID ${bissKeyOf?.svc.sid ?? ''}`"
    :has-key="!!bissKeyOf?.svc.const_key"
    :busy="bissKeyBusy"
    :error="bissKeyError"
    @set="sendBissKey"
    @remove="sendBissKey('')"
    @close="closeBissKey"
  />
</template>

<style scoped>
.mux-tree {
  display: flex;
  flex-direction: column;
  flex: 1 1 auto;
  min-height: 0;
  gap: var(--tvh-space-2);
}

.mux-tree__toolbar {
  display: flex;
  flex-wrap: wrap;
  align-items: center;
  gap: var(--tvh-space-2);
  padding: var(--tvh-space-2) 0;
}

.mux-tree__check {
  display: inline-flex;
  align-items: center;
  gap: var(--tvh-space-1);
  font-size: var(--tvh-text-sm);
  margin-left: var(--tvh-space-2);
}

.mux-tree__hits {
  color: var(--tvh-warning);
  font-size: var(--tvh-text-sm);
}

.mux-tree__searching {
  color: var(--tvh-text-muted);
  font-size: var(--tvh-text-sm);
}

.mux-tree__count {
  margin-left: auto;
  color: var(--tvh-text-muted);
  font-size: var(--tvh-text-sm);
}

.mux-tree__help {
  display: inline-flex;
  align-items: center;
  justify-content: center;
  width: 32px;
  height: 32px;
  flex: 0 0 auto;
  background: var(--tvh-bg-page);
  color: var(--tvh-text);
  border: 1px solid var(--tvh-border);
  border-radius: var(--tvh-radius-sm);
  cursor: pointer;
}

.mux-tree__help:hover {
  background: color-mix(in srgb, var(--tvh-primary) var(--tvh-hover-strength), var(--tvh-bg-page));
}

.mux-tree__help:focus-visible {
  outline: 2px solid var(--tvh-primary);
  outline-offset: 1px;
}

.mux-tree__help[aria-pressed='true'] {
  background: color-mix(in srgb, var(--tvh-primary) 14%, transparent);
  color: var(--tvh-primary);
  border-color: var(--tvh-primary);
}

.mux-tree__empty {
  color: var(--tvh-text-muted);
  text-align: center;
  padding: var(--tvh-space-6);
}

.mux-tree__error {
  color: var(--tvh-error);
  font-size: var(--tvh-text-sm);
}

.mux-tree__scroll {
  flex: 1 1 auto;
  min-height: 0;
  overflow: auto;
  border: 1px solid var(--tvh-border);
  border-radius: var(--tvh-radius-sm);
  background: var(--tvh-bg-surface);
}

/* fixed column widths: expanding a node does not move the columns */
.mux-tree__table {
  width: 100%;
  table-layout: fixed;
  border-collapse: collapse;
  font-size: var(--tvh-text-sm);
}

/* (several CA systems are cut, the title has them) */
.mux-tree__ca {
  overflow: hidden;
  text-overflow: ellipsis;
  white-space: nowrap;
}

/* a field of a grid shown as a column: one line, the title has all of it */
.mux-tree__field {
  overflow: hidden;
  text-overflow: ellipsis;
  white-space: nowrap;
}

.mux-tree__sid,
.mux-tree__id {
  text-align: right;
  font-variant-numeric: tabular-nums;
  white-space: nowrap;
}

.mux-tree__select-cell {
  text-align: center;
  padding: 0 !important;
}

/* the active row of the keyboard: a bar across the row and at its start
 * while the table has the focus, a faint one when it has not (where the
 * keys go on from) */
.mux-tree__table:focus {
  outline: none;
}

.mux-tree__row--selected td {
  background: color-mix(in srgb, var(--tvh-primary) 14%, transparent);
}

.mux-tree__row--active td {
  background: color-mix(in srgb, var(--tvh-focus) 10%, transparent);
}

.mux-tree__table:focus .mux-tree__row--active td {
  background: color-mix(in srgb, var(--tvh-focus) 26%, transparent);
  box-shadow:
    inset 0 1px 0 var(--tvh-focus),
    inset 0 -1px 0 var(--tvh-focus);
}

.mux-tree__table:focus .mux-tree__row--active td:first-child {
  box-shadow:
    inset 4px 0 0 var(--tvh-focus),
    inset 0 1px 0 var(--tvh-focus),
    inset 0 -1px 0 var(--tvh-focus);
}

.mux-tree__sep {
  width: 1px;
  height: 1.4rem;
  background: var(--tvh-border);
  margin: 0 var(--tvh-space-1);
}

.mux-tree__filters {
  padding-top: 0;
}

.mux-tree__search {
  width: 22rem;
  max-width: 100%;
}

.mux-tree__select {
  font: inherit;
  font-size: var(--tvh-text-sm);
  padding: 2px var(--tvh-space-1);
  border: 1px solid var(--tvh-border);
  border-radius: var(--tvh-radius-sm);
  background: var(--tvh-bg-surface);
  color: var(--tvh-text);
}

.mux-tree__action {
  text-align: center;
}

/* (the buttons of the action menu: as small as the others of the toolbar) */
.mux-tree__service-actions :deep(.action-menu__btn) {
  height: 29px;
  padding: 2px 10px;
  font-size: var(--tvh-text-sm);
}

.mux-tree__scan,
.mux-tree__play,
.mux-tree__info-btn,
.mux-tree__key,
.mux-tree__pids,
.mux-tree__addsub {
  display: inline-flex;
  align-items: center;
  justify-content: center;
  width: 1.6rem;
  height: 1.6rem;
  padding: 0;
  border: none;
  border-radius: var(--tvh-radius-sm);
  background: none;
  color: var(--tvh-text-muted);
  cursor: pointer;
}

.mux-tree__scan:hover:not(:disabled),
.mux-tree__play:hover,
.mux-tree__info-btn:hover,
.mux-tree__key:hover,
.mux-tree__pids:hover:not(:disabled),
.mux-tree__addsub:hover {
  color: var(--tvh-primary);
  background: color-mix(in srgb, var(--tvh-primary) var(--tvh-hover-strength), transparent);
}

.mux-tree__scan:disabled,
.mux-tree__pids:disabled {
  opacity: 0.35;
  cursor: default;
}

/* the ways of a network's scan (its row's scan button) */
.mux-tree__ways {
  display: flex;
  flex-direction: column;
  min-width: 14rem;
}
.mux-tree__ways-title {
  padding: 2px 8px 6px;
  font-size: var(--tvh-text-sm);
  color: var(--tvh-text-muted);
}
.mux-tree__ways button {
  display: flex;
  flex-direction: column;
  align-items: flex-start;
  padding: 6px 8px;
  border: 0;
  border-radius: var(--tvh-radius-sm, 4px);
  background: none;
  color: var(--tvh-text);
  font: inherit;
  text-align: left;
  cursor: pointer;
}
.mux-tree__ways button:hover,
.mux-tree__ways button:focus-visible {
  background: color-mix(in srgb, var(--tvh-primary) var(--tvh-hover-strength), transparent);
}
.mux-tree__ways small {
  font-size: var(--tvh-text-xs, 0.6875rem);
  color: var(--tvh-text-muted);
}

.mux-tree__scan:focus-visible,
.mux-tree__play:focus-visible,
.mux-tree__info-btn:focus-visible,
.mux-tree__key:focus-visible,
.mux-tree__pids:focus-visible,
.mux-tree__addsub:focus-visible {
  outline: 2px solid var(--tvh-focus);
}

.mux-tree__busy {
  color: var(--tvh-primary);
}

.mux-tree__sr-only {
  position: absolute;
  width: 1px;
  height: 1px;
  overflow: hidden;
  clip: rect(0 0 0 0);
  white-space: nowrap;
}

.mux-tree__table th {
  position: sticky;
  top: 0;
  z-index: 1;
  background: var(--tvh-bg-surface);
  border-bottom: 1px solid var(--tvh-border);
  text-align: left;
  font-weight: 600;
  padding: 0 var(--tvh-space-2);
  height: var(--tvh-row-height);
  white-space: nowrap;
}

.mux-tree__table td {
  padding: 0 var(--tvh-space-2);
  height: var(--tvh-row-height);
  border-bottom: 1px solid color-mix(in srgb, var(--tvh-border) 50%, transparent);
  white-space: nowrap;
  overflow: hidden;
  text-overflow: ellipsis;
}

/* after the general th rule: numeric headers align with their values */
.mux-tree__table th.mux-tree__num {
  text-align: right;
}

.mux-tree__address {
  font-variant-numeric: tabular-nums;
}

.mux-tree__lock {
  vertical-align: -1px;
  margin-right: 2px;
  color: var(--tvh-warning);
}

.mux-tree__haskey {
  vertical-align: -1px;
  color: var(--tvh-primary);
}

.mux-tree__provider {
  margin-left: var(--tvh-space-2);
  color: var(--tvh-text-muted);
  font-weight: normal;
}

/* (what is at a frequency: as readable as the frequency before it) */
.mux-tree__called {
  margin-left: var(--tvh-space-3);
}

.mux-tree__tuning {
  margin-left: var(--tvh-space-3);
  color: var(--tvh-text-muted);
  font-size: var(--tvh-text-xs);
  font-weight: normal;
  font-variant-numeric: tabular-nums;
}

.mux-tree__table tbody tr {
  cursor: default;
  user-select: none;
}

.mux-tree__table tbody tr.mux-tree__row:hover {
  background: color-mix(in srgb, var(--tvh-primary) var(--tvh-hover-strength), transparent);
}

/* the spacers for the rows above and below the rendered ones */
.mux-tree__table .mux-tree__pad td {
  padding: 0;
  border: 0;
}

.mux-tree__num {
  text-align: right;
  font-variant-numeric: tabular-nums;
}

.mux-tree__row--network td {
  font-weight: 600;
}

/* a group of networks (DVB, IPTV, SDR): a heading over them */
/* (the band on the row: the cursor bar is on its cells, above it) */
.mux-tree__row--group {
  background: color-mix(in srgb, var(--tvh-text) 5%, transparent);
}

.mux-tree__row--group td {
  font-weight: 700;
  letter-spacing: 0.04em;
}

.mux-tree__row--off td {
  color: var(--tvh-text-muted);
}

/* a group or a find: no mux of its own */
.mux-tree__row--virtual .mux-tree__name {
  font-style: italic;
}

.mux-tree__info {
  font-style: normal;
}

.mux-tree__toggle,
.mux-tree__toggle-space {
  display: inline-flex;
  align-items: center;
  justify-content: center;
  width: 1.25rem;
  height: 1.25rem;
  margin-right: var(--tvh-space-1);
  vertical-align: middle;
}

.mux-tree__toggle {
  padding: 0;
  border: none;
  background: none;
  color: var(--tvh-text);
  cursor: pointer;
  border-radius: var(--tvh-radius-sm);
}

.mux-tree__toggle:focus-visible {
  outline: 2px solid var(--tvh-focus);
}

.mux-tree__muted {
  color: var(--tvh-text-muted);
  font-weight: normal;
}

.mux-tree__badge {
  margin-left: var(--tvh-space-2);
  padding: 0 var(--tvh-space-1);
  border: 1px solid var(--tvh-border);
  border-radius: var(--tvh-radius-sm);
  font-size: var(--tvh-text-xs);
  font-style: normal;
  font-weight: normal;
  color: var(--tvh-text-muted);
}

.mux-tree__badge--warn {
  border-color: var(--tvh-warning);
  color: var(--tvh-warning);
}
</style>
