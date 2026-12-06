// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Tvheadend contributors

/*
 * The fields of the three grids - networks, muxes, services - as columns
 * of the mux tree: what a grid shows of a row, the tree offers too. Its
 * rows are of three kinds, so a column is a field by its id: a row shows
 * it when the grid of its kind has that field ("Character set" is one
 * column for all three).
 *
 * What the tree shows of a field already has no column here (SHOWN): its
 * own columns (the SID, the scan result, the counts ...), the name of a
 * row and what stands with it, its "On" box, where the row stands in the
 * tree, a button of the row.
 *
 * The definitions are those of the grids (dvbNetworkColumns.ts,
 * dvbMuxColumns.ts, dvbServiceColumns.ts): what a field is called and how
 * its value is shown is said once. The tree only shows: a value is
 * edited in the editor of its row.
 */
import type { ColumnDef } from '@/types/column'
import type { BaseRow } from '@/types/grid'
import type { IdnodeClassMeta } from '@/types/idnode'
import { fmtDate } from '@/utils/formatTime'
import { dvbMuxColumns } from './dvbMuxColumns'
import { dvbNetworkColumns } from './dvbNetworkColumns'
import { dvbServiceColumns } from './dvbServiceColumns'
import type { TreeColumn } from './muxTreeColumns'

export type RowKind = 'network' | 'mux' | 'service'
export const ROW_KINDS: readonly RowKind[] = ['network', 'mux', 'service']

/* the class of the server the grid of a kind is of: its metadata has the
 * captions of the fields and the names of their values */
export const KIND_CLASS: Record<RowKind, string> = {
  network: 'mpegts_network',
  mux: 'mpegts_mux',
  service: 'mpegts_service',
}

/* where the tree shows a field of a grid: in a column of its own, with the
 * name of the row, in its "On" box, by the place of the row in the tree,
 * by a button of the row */
export type Shown = TreeColumn | 'name' | 'on' | 'place' | 'button'

export const SHOWN: Record<RowKind, Record<string, Shown>> = {
  network: {
    enabled: 'on',
    networkname: 'name',
    /* (the number of its muxes follows its name) */
    num_mux: 'name',
    num_svc: 'svc',
    num_chn: 'chn',
  },
  mux: {
    _play: 'button',
    enabled: 'on',
    network: 'place',
    name: 'name',
    sub_type: 'type',
    /* (an input stream is called by its number) */
    stream_id: 'name',
    scan_state: 'scan',
    scan_result: 'scan',
    num_svc: 'svc',
    num_chn: 'chn',
  },
  service: {
    _play: 'button',
    _info: 'button',
    enabled: 'on',
    svcname: 'name',
    network: 'place',
    multiplex: 'place',
    multiplex_uuid: 'place',
    sid: 'sid',
    dvb_servicetype: 'type',
    encrypted: 'ca',
    caid: 'ca',
  },
}

/* a field as a column of the tree */
export interface FieldColumn {
  field: string
  /* its definition in the grid of each kind of row that has it */
  defs: Partial<Record<RowKind, ColumnDef>>
  /* px */
  width: number
}

/* the columns of the grid of a kind (a service: its Info button is the
 * tree's own) */
export function gridColumns(kind: RowKind): ColumnDef[] {
  if (kind === 'network') return dvbNetworkColumns()
  if (kind === 'mux') return dvbMuxColumns()
  return dvbServiceColumns(() => {})
}

/* The fields the tree has a column for, on request: every field of the
 * three grids it does not show already - those of the networks first, then
 * of the muxes, of the services, each as its grid orders them; a field
 * several have once */
export function fieldColumns(): FieldColumn[] {
  const out: FieldColumn[] = []
  const byField = new Map<string, FieldColumn>()
  for (const kind of ROW_KINDS) {
    for (const def of gridColumns(kind)) {
      if (SHOWN[kind][def.field]) continue
      let c = byField.get(def.field)
      if (!c) {
        c = { field: def.field, defs: {}, width: def.width ?? 120 }
        byField.set(def.field, c)
        out.push(c)
      }
      c.defs[kind] = def
    }
  }
  return out
}

/* the kinds of rows a field column has a value for */
export function columnKinds(c: FieldColumn): RowKind[] {
  return ROW_KINDS.filter((k) => c.defs[k])
}

/* the metadata of the classes of the three kinds, as far as loaded */
export type KindMeta = Partial<Record<RowKind, IdnodeClassMeta | null | undefined>>

/* (an answer of a server without the table of the properties: none) */
const propOf = (meta: KindMeta, kind: RowKind, field: string) => meta[kind]?.props?.find((p) => p.id === field)

/* what a field column is called: as the server calls the field (the
 * caption of the first kind that has one), else as its grid does, else by
 * its id */
export function fieldLabel(c: FieldColumn, meta: KindMeta): string {
  const kinds = columnKinds(c)
  for (const k of kinds) {
    const caption = propOf(meta, k, c.field)?.caption
    if (caption) return caption
  }
  for (const k of kinds) {
    const label = c.defs[k]?.label
    if (label) return label
  }
  return c.field
}

/* The value of a field of a row as text, as the grid of its kind shows it
 * where that has no component for the cell: by the format of the column;
 * else a value of a list by its name, a time as a date (both by the
 * metadata of the class), anything else as it is */
export function fieldText(c: FieldColumn, kind: RowKind, row: Record<string, unknown>, meta: KindMeta): string {
  const def = c.defs[kind]
  if (!def) return ''
  const v = row[c.field]
  if (def.format) return def.format(v, row as BaseRow)
  if (v === null || v === undefined) return ''
  const prop = propOf(meta, kind, c.field)
  if (prop && Array.isArray(prop.enum) && !prop.list && !prop.lorder) {
    for (const o of prop.enum)
      if (o && typeof o === 'object' && 'key' in o && 'val' in o && String(o.key) === String(v)) return String(o.val)
  }
  if (prop?.type === 'time' && !prop.duration) return fmtDate(v)
  if (Array.isArray(v)) return v.map(String).join(', ')
  return String(v)
}

/* whether a list of fields (the `list` of a grid request, "a,b,c") has a
 * field the one before had not: the rows loaded lack it, they load again.
 * (By the fields, not the length: a list that loses one and gains another
 * may be as long or shorter) */
export function listAddsField(now: string, before: string): boolean {
  const had = new Set(before.split(','))
  return now.split(',').some((f) => f !== '' && !had.has(f))
}
