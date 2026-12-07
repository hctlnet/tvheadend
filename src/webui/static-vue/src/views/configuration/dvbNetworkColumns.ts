// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Tvheadend contributors

/*
 * The columns of the networks grid (`mpegts_network_class`).
 *
 * Taken out of the view so that the mux tree offers the same columns as
 * the grid does (muxTreeFields.ts): one definition of what a field is
 * called and how its value is shown.
 */
import BooleanCell from '@/components/BooleanCell.vue'
import type { ColumnDef } from '@/types/column'

/* Column display set — curated default-visible subset of
 * `mpegts_network_class`'s prop table. Server's PO_HIDDEN flags
 * keep the rest off by default; they remain toggleable via the
 * column-visibility menu. */
/* Polymorphic class — `mpegts_network` is abstract; subclasses
 * (DVB-T/C/S/ATSC/IPTV) carry the actually-editable fields.
 * Class metadata fetched at the abstract level only describes
 * the base props (the ones below). Subclass-specific fields
 * (DVB-T frequency tables, IPTV URL, satellite parameters, etc.)
 * aren't in our metadata so the inline-edit framework would
 * strip them anyway. The base props ARE editable inline; for
 * subclass-only edits the user opens the drawer.
 *
 * `num_mux` / `num_svc` / `num_chn` / `scanq_length` are
 * server-rdonly counters; isInlineEditable strips them at
 * runtime. */
/* Phone-card: networkname as bold headline; enabled + num_mux
 * (count of muxes — the natural "is this network alive" sign)
 * as the 2-up row. Service / channel / scan-queue counters stay
 * desktop-only — niche diagnostics rather than at-a-glance. */
export function dvbNetworkColumns(): ColumnDef[] {
  return [
    {
      field: 'enabled',
      sortable: true,
      filterType: 'boolean',
      width: 100,
      minVisible: 'phone',
      phoneOrder: 1,
      cellComponent: BooleanCell,
      editable: true,
    },
    {
      field: 'networkname',
      sortable: true,
      filterType: 'string',
      width: 250,
      minVisible: 'phone',
      phoneRole: 'primary',
      editable: true,
    },
    {
      field: 'num_mux',
      sortable: true,
      filterType: 'numeric',
      width: 100,
      minVisible: 'phone',
      phoneOrder: 2,
      editable: true,
    },
    { field: 'num_svc', sortable: true, filterType: 'numeric', width: 100, editable: true },
    { field: 'num_chn', sortable: true, filterType: 'numeric', width: 100, editable: true },
    { field: 'scanq_length', sortable: true, filterType: 'numeric', width: 110, editable: true },
    { field: 'autodiscovery', sortable: true, width: 130, editable: true },
    { field: 'bouquet', sortable: true, filterType: 'boolean', width: 100, cellComponent: BooleanCell, editable: true },
    { field: 'skipinitscan', sortable: true, filterType: 'boolean', width: 130, cellComponent: BooleanCell, editable: true },
    { field: 'idlescan', sortable: true, filterType: 'boolean', width: 110, cellComponent: BooleanCell, editable: true },
    { field: 'charset', sortable: true, filterType: 'string', width: 130, editable: true },
  ]
}
