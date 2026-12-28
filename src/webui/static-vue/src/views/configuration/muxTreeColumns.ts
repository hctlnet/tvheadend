// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Tvheadend contributors

/*
 * The columns of the mux tree a user shows or hides: those between the
 * name of a row and its "On" box (the name, the boxes and the buttons
 * stay), and the fields of the grids shown as columns behind them
 * (muxTreeFields.ts).
 *
 * A view is a set of columns: a preset - for a task, fixed - or the
 * user's own ("Custom"), made by choosing columns one by one. The view
 * chosen, the user's own and how ids and PIDs are written are kept in the
 * browser (localStorage), as the layouts of the grids are.
 */
import { t } from '@/composables/useI18n'
import { readStoredJson, removeStoredKey, writeStoredJson } from '@/utils/storage'
import type { IdFormat } from './muxTree'

/* In the order of the table. The address is next to the name: a row
 * without one - a transponder, a service, what a radio found - uses its
 * room for the name; the three ids stand together */
export const TREE_COLUMNS = ['address', 'sid', 'tsid', 'onid', 'type', 'ca', 'scan', 'svc', 'chn'] as const
export type TreeColumn = (typeof TREE_COLUMNS)[number]

/* The width of a column, px. An address is long - "pid=1000;pad=0;bit=0",
 * an IP group with its port -, the titles of the stages of a type are cut
 * ("DAB ensemble in UDP (EDI)": the title of the cell has it); an id is
 * "0xA101" at most */
export const COLUMN_WIDTH: Record<TreeColumn, number> = {
  address: 210,
  sid: 72,
  tsid: 66,
  onid: 66,
  type: 150,
  ca: 100,
  scan: 128,
  svc: 78,
  chn: 78,
}

/* ... of what every row has beside its name: the box that selects it, its
 * "On" box; and of the name at least - a table narrower than all of this
 * scrolls sideways, the name is not what gives way */
export const FIXED_WIDTH = { select: 30, on: 34 }
export const NAME_MIN_WIDTH = 240

/* The width of the column with the buttons. They grow with the font size of the
 * theme, 1.6rem each (`.mux-tree__scan`), and there are at most six of them:
 * add a sub-mux, info, key, play, PIDs, scan. The pixels are the padding of the
 * cell. */
export const ACTION_WIDTH = '9.6rem + 18px'

const LABELS: Record<TreeColumn, () => string> = {
  address: () => t('Address'),
  sid: () => t('SID'),
  tsid: () => t('TSID'),
  onid: () => t('ONID'),
  type: () => t('Type'),
  ca: () => t('CA'),
  scan: () => t('Scan result'),
  svc: () => t('Services'),
  chn: () => t('Channels'),
}

export function columnLabel(c: TreeColumn): string {
  return LABELS[c]()
}

export interface ColumnPreset {
  key: string
  label: () => string
  /* the columns of the tree it shows */
  columns: readonly TreeColumn[]
  /* ... and the fields of the grids, by their ids (none: no field) */
  fields?: readonly string[]
}

/* all the columns of the tree (the default); what a scan tells; what a
 * service is, with its provider in a column of its own; how the muxes and
 * services are numbered */
export const COLUMN_PRESETS: ColumnPreset[] = [
  { key: 'default', label: () => t('Default'), columns: TREE_COLUMNS },
  { key: 'scan', label: () => t('Scan'), columns: ['address', 'type', 'scan', 'svc', 'chn'] },
  { key: 'services', label: () => t('Services'), columns: ['sid', 'type', 'ca', 'chn'], fields: ['provider'] },
  { key: 'ids', label: () => t('IDs'), columns: ['sid', 'address', 'tsid', 'onid', 'type'] },
]

/* the columns a preset hides */
export function presetHidden(p: ColumnPreset): Set<TreeColumn> {
  return new Set(TREE_COLUMNS.filter((c) => !p.columns.includes(c)))
}

/* the user's own view */
export const CUSTOM_VIEW = 'custom'

/* the columns of a view: those of the tree it hides, the fields of the
 * grids it shows (by their ids) */
export interface ViewColumns {
  hidden: Set<TreeColumn>
  fields: string[]
}

/* what the user chose for the tree: the view (the key of a preset, or
 * CUSTOM_VIEW), the columns of the user's own view, and how the ids (SID,
 * TSID, ONID) and the PIDs are written */
export interface TreeOptions {
  view: string
  custom: ViewColumns
  ids: IdFormat
  pids: IdFormat
}

const isPreset = (key: unknown) => COLUMN_PRESETS.some((p) => p.key === key)

/* the columns the view chosen shows */
export function viewColumns(o: Pick<TreeOptions, 'view' | 'custom'>): ViewColumns {
  const preset = COLUMN_PRESETS.find((p) => p.key === o.view)
  return preset ? { hidden: presetHidden(preset), fields: [...(preset.fields ?? [])] } : o.custom
}

const emptyView = (v: ViewColumns) => v.hidden.size === 0 && v.fields.length === 0

export function defaultOptions(o: TreeOptions): boolean {
  return o.view === 'default' && emptyView(o.custom) && o.ids === 'dec' && o.pids === 'dec'
}

const STORAGE_KEY = 'tvh-grid:mux-tree:columns'

function isColumn(v: unknown): v is TreeColumn {
  return typeof v === 'string' && (TREE_COLUMNS as readonly string[]).includes(v)
}

interface Stored {
  view?: unknown
  custom?: unknown
  /* (before there were views: the hidden columns, the user's own choice) */
  hidden?: unknown
  ids?: unknown
  pids?: unknown
}

function isStored(v: unknown): v is Stored {
  return typeof v === 'object' && v !== null
}

const format = (v: unknown): IdFormat => (v === 'hex' ? 'hex' : 'dec')
const strings = (v: unknown): string[] => (Array.isArray(v) ? v.filter((x): x is string => typeof x === 'string') : [])

/* (a name that is no column any more is dropped; a field no grid has any
 * more is dropped where the fields are known - `knownFields`) */
export function loadTreeOptions(knownFields?: readonly string[]): TreeOptions {
  const stored: Stored = readStoredJson(STORAGE_KEY, isStored) ?? {}
  const own: { hidden?: unknown; fields?: unknown } = isStored(stored.custom) ? stored.custom : { hidden: stored.hidden }
  const custom: ViewColumns = {
    hidden: new Set(strings(own.hidden).filter(isColumn)),
    fields: [...new Set(strings(own.fields))].filter((f) => !knownFields || knownFields.includes(f)),
  }
  const view = stored.view === CUSTOM_VIEW || isPreset(stored.view) ? String(stored.view) : emptyView(custom) ? 'default' : CUSTOM_VIEW
  return { view, custom, ids: format(stored.ids), pids: format(stored.pids) }
}

/* the defaults - the default view, no view of the user's own, decimal -
 * are not kept */
export function saveTreeOptions(o: TreeOptions): void {
  if (defaultOptions(o)) removeStoredKey(STORAGE_KEY)
  else
    writeStoredJson(STORAGE_KEY, {
      view: o.view,
      custom: { hidden: TREE_COLUMNS.filter((c) => o.custom.hidden.has(c)), fields: o.custom.fields },
      ...(o.ids === 'hex' ? { ids: 'hex' } : {}),
      ...(o.pids === 'hex' ? { pids: 'hex' } : {}),
    })
}
