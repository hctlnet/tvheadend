// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Tvheadend contributors

/*
 * The columns of the services grid (`mpegts_service_class`).
 *
 * Taken out of the view so that the mux tree offers the same columns as
 * the grid does (muxTreeFields.ts): one definition of what a field is
 * called and how its value is shown.
 */
import { t } from '@/composables/useI18n'
import BooleanCell from '@/components/BooleanCell.vue'
import DrillDownCell from '@/components/DrillDownCell.vue'
import EnumNameCell from '@/components/EnumNameCell.vue'
import InfoCell from '@/components/InfoCell.vue'
import type { ColumnDef } from '@/types/column'
import type { BaseRow } from '@/types/grid'
import { DATE_COLUMN_WIDTH } from '@/utils/formatTime'
import PlayCell from '@/components/PlayCell.vue'

/* Inline enum lists matching the C-side strtab callbacks. Used
 * by EnumNameCell to resolve raw integer cell values into the
 * server-side display labels. The grid endpoint emits the raw
 * integer (`prop_read_value` in `prop.c:318` for PT_INT) — only
 * the editor's `prop.enum` metadata carries the resolved labels.
 *
 * These are functions because the language can change while the page
 * is open (the setup wizard does that): the labels are translated
 * whenever the columns are built, not once when the file is loaded.
 *
 * Keep these in sync with the C strtabs:
 *   - `service_class_auto_list`           (`service.c:131-140`)
 *   - `service_type_auto_list`            (`service.c:142-156`)
 *   - `mpegts_service_subtitle_procesing` (`mpegts_service.c:85-95`)
 *   - `mpegts_service_eit_processing_list` (`mpegts_service.c:97-109`)
 *   - `mpegts_service_pref_capid_lock_list` (`mpegts_service.c:74-83`)
 */
const autoOptions = () => [
  { key: 0, val: t('Auto check enabled') },
  { key: 1, val: t('Auto check disabled') },
  { key: 2, val: t('Missing In PAT/SDT') },
]
const serviceTypeOptions = () => [
  { key: -1, val: t('Override disabled') },
  { key: 0, val: t('None') },
  { key: 6, val: t('Radio') },
  { key: 2, val: t('SD TV') },
  { key: 3, val: t('HD TV') },
  { key: 4, val: t('FHD TV') },
  { key: 5, val: t('UHD TV') },
]
const subtitleProcessingOptions = () => [
  { key: 0, val: t('None') },
  { key: 1, val: t('Save in Description') },
  { key: 2, val: t('Append to Description') },
  { key: 3, val: t('Prepend to Description') },
]
const eitProcessingOptions = () => [
  { key: 0, val: t('Default (use global setting)') },
  { key: 1, val: t('None') },
  { key: 2, val: t('Actual transport stream only') },
  { key: 3, val: t('Other transport stream only') },
  { key: 4, val: t('Either') },
  { key: 5, val: t('Adaptive') },
]
const prefcapidLockOptions = () => [
  { key: 0, val: t('Off') },
  { key: 1, val: t('On') },
  { key: 2, val: t('Only preferred CA PID') },
]

/* Column declaration order honours the C-side `ic_order`
 * directive on `mpegts_service_class` (`mpegts_service.c:105`):
 *
 *   .ic_order = "enabled,channel,svcname"
 *
 * Classic's `tvheadend.IdNode` reads that hint at runtime
 * (`idnode.js:547-575`) and pins those three columns to the
 * front of its auto-generated grid; everything else stays in
 * property-table order. Vue grids declare their columns
 * explicitly so there's no auto-pickup hook — we mirror the
 * effective Classic order here by hand. `mpegts_service` is
 * the only idnode class in the codebase that sets `ic_order`,
 * so this isn't a generic IdnodeGrid concern.
 *
 * After the three pinned columns the rest follow the C-side
 * property table order: remaining `service_class` (parent)
 * props, then remaining `mpegts_service_class` (child) props.
 *
 * View-level (basic / advanced / expert) filtering is server-
 * driven via the prop's metadata `advanced` / `expert` flags;
 * the per-column toggle menu starts each column visible-or-
 * hidden according to the server's `hidden` flag (`PO_HIDDEN`)
 * — IdnodeGrid threads those through automatically
 * (`IdnodeGrid.vue:295-300,435`). We only set
 * `hiddenByDefault` here when we want to override that server
 * default. */
/* Services is polymorphic via `mpegts_service_class`
 * extending the base `service_class`. Many fields (sid, lcn,
 * cridauth, dvb_servicetype, etc.) are read-only — discovered
 * from PSI/SI parsing — and stripped at runtime by
 * isInlineEditable. The editable surface is mostly the
 * user-overridable fields: enabled, auto, channel mapping,
 * priority, charset, prefcapid, force_caid, pts_shift. The
 * `channel` column is a multi-select (PT_STR | islist) so it
 * stays drawer-only. */
export function dvbServiceColumns(onInfo: (row: BaseRow) => void): ColumnDef[] {
  return [
    /* Per-row Play icon. Synthetic column — matches Classic's
     * leftmost Play column on Services (`mpegts.js`).
     * `hideHeaderLabel` keeps the header icon-only while the
     * column picker / screen reader / hover tooltip see "Play". */
    {
      field: '_play',
      label: t('Play'),
      hideHeaderLabel: true,
      width: 40,
      sortable: false,
      cellComponent: PlayCell,
      playPath: 'stream/service',
      playTitle: (r) => {
        const name = String(r.svcname ?? r.name ?? '')
        const provider = String(r.provider ?? '')
        return provider ? `${name} / ${provider}` : name
      },
    },
    /* Per-row Info icon → ServiceStreamsDialog with the per-PID
     * elementary-stream breakdown. Matches Classic's Details
     * affordance (`mpegts.js:351-372`). `hideHeaderLabel` keeps
     * the header icon-only while the column picker / screen
     * reader / hover tooltip see "Info". */
    {
      field: '_info',
      label: t('Info'),
      hideHeaderLabel: true,
      width: 40,
      sortable: false,
      cellComponent: InfoCell,
      onInfo,
    },
    /* ---- ic_order pinned columns: enabled, channel, svcname ---- */
    {
      field: 'enabled',
      sortable: true,
      filterType: 'boolean',
      width: 90,
      minVisible: 'phone',
      phoneOrder: 2,
      cellComponent: BooleanCell,
      editable: true,
    },
    {
      /* `channel` is `PT_STR | islist` of channel UUIDs. Server
       * emits the raw UUID array (`prop.c:307-310`); `.rend` is
       * only consulted for sort / filter, not grid serialisation.
       * EnumNameCell auto-detects the array shape and joins
       * resolved names from the deferred fetch. Multi-select →
       * isInlineEditable strips at runtime. The `channel` event
       * (as in `channel_class_get_list`) refetches the names when
       * Map services creates a channel. */
      field: 'channel',
      sortable: true,
      filterType: 'string',
      width: 220,
      cellComponent: EnumNameCell,
      enumSource: { type: 'api', uri: 'channel/list', event: 'channel', params: { all: 1 } },
      editable: true,
      /* Drill-down: 1 mapped channel → chevron opens that
       * channel's admin (the common case for mapped services);
       * 2+ channels → picker drawer listing each. Unmapped
       * (empty array) keeps the chevron hidden. */
      targetUuidField: 'channel',
      targetAccessKey: 'admin',
      pickerTitle: t('Channels'),
    },
    {
      field: 'svcname',
      sortable: true,
      filterType: 'string',
      width: 250,
      minVisible: 'phone',
      phoneRole: 'primary',
      editable: true,
    },

    /* ---- remaining service_class (parent) ---- */
    {
      field: 'auto',
      sortable: true,
      filterType: 'enum',
      width: 170,
      cellComponent: EnumNameCell,
      enumSource: autoOptions(),
      editable: true,
    },
    { field: 'priority', sortable: true, filterType: 'numeric', width: 110, editable: true },
    {
      field: 'encrypted',
      sortable: true,
      filterType: 'boolean',
      width: 110,
      minVisible: 'phone',
      phoneOrder: 4,
      cellComponent: BooleanCell,
      editable: true,
    },
    { field: 'caid', sortable: true, filterType: 'string', width: 130, editable: true },
    {
      field: 's_type_user',
      sortable: true,
      filterType: 'enum',
      width: 150,
      cellComponent: EnumNameCell,
      enumSource: serviceTypeOptions(),
      editable: true,
    },

    /* ---- remaining mpegts_service_class (child) ---- */
    {
      field: 'network',
      sortable: true,
      filterType: 'string',
      width: 180,
      minVisible: 'phone',
      phoneOrder: 1,
      editable: true,
    },
    {
      field: 'multiplex',
      sortable: true,
      filterType: 'string',
      width: 220,
      minVisible: 'phone',
      phoneOrder: 3,
      editable: true,
      /* Drill-down: chevron opens the mux config in the
       * AppShell drill-down drawer. Value is the display name;
       * the sibling `multiplex_uuid` field (already on the wire
       * via mpegts_service.c:124-130) carries the UUID. Admin-
       * gated since Configuration → DVB Inputs is admin-only. */
      cellComponent: DrillDownCell,
      targetUuidField: 'multiplex_uuid',
      targetAccessKey: 'admin',
    },
    { field: 'multiplex_uuid', sortable: true, filterType: 'string', width: 280, editable: true },
    { field: 'sid', sortable: true, filterType: 'numeric', width: 100, editable: true },
    { field: 'lcn', sortable: true, filterType: 'numeric', width: 110, editable: true },
    { field: 'lcn_minor', sortable: true, filterType: 'numeric', width: 110, editable: true },
    { field: 'lcn2', sortable: true, filterType: 'numeric', width: 110, editable: true },
    { field: 'srcid', sortable: true, filterType: 'numeric', width: 110, editable: true },
    { field: 'provider', sortable: true, filterType: 'string', width: 180, editable: true },
    { field: 'cridauth', sortable: true, filterType: 'string', width: 180, editable: true },
    { field: 'dvb_servicetype', sortable: true, filterType: 'numeric', width: 110, editable: true },
    {
      field: 'dvb_eit_processing',
      sortable: true,
      filterType: 'enum',
      width: 200,
      cellComponent: EnumNameCell,
      enumSource: eitProcessingOptions(),
      editable: true,
    },
    {
      field: 'dvb_subtitle_processing',
      sortable: true,
      filterType: 'enum',
      width: 200,
      cellComponent: EnumNameCell,
      enumSource: subtitleProcessingOptions(),
      editable: true,
    },
    {
      field: 'dvb_ignore_matching_subtitle',
      sortable: true,
      filterType: 'boolean',
      width: 160,
      cellComponent: BooleanCell,
      editable: true,
    },
    { field: 'charset', sortable: true, filterType: 'string', width: 130, editable: true },
    { field: 'prefcapid', sortable: true, filterType: 'numeric', width: 130, editable: true },
    {
      field: 'prefcapid_lock',
      sortable: true,
      filterType: 'enum',
      width: 180,
      cellComponent: EnumNameCell,
      enumSource: prefcapidLockOptions(),
      editable: true,
    },
    { field: 'force_caid', sortable: true, filterType: 'string', width: 140, editable: true },
    { field: 'pts_shift', sortable: true, filterType: 'numeric', width: 130, editable: true },
    /* `created` / `last_seen` are PT_TIME — time-typed cells
     * are not yet wired for inline edit (deferred); stripped
     * at runtime. */
    { field: 'created', sortable: true, filterType: 'numeric', width: DATE_COLUMN_WIDTH, editable: true },
    { field: 'last_seen', sortable: true, filterType: 'numeric', width: DATE_COLUMN_WIDTH, editable: true },
  ]
}
