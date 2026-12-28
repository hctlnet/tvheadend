// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Tvheadend contributors

/*
 * The columns of the muxes grid (`mpegts_mux_class` and its subclasses).
 *
 * Taken out of the view so that the mux tree offers the same columns as
 * the grid does (muxTreeFields.ts): one definition of what a field is
 * called and how its value is shown.
 */
import { t } from '@/composables/useI18n'
import DrillDownCell from '@/components/DrillDownCell.vue'
import EnumNameCell from '@/components/EnumNameCell.vue'
import type { ColumnDef } from '@/types/column'
import type { BaseRow } from '@/types/grid'
import PlayCell from '@/components/PlayCell.vue'
import { formatMuxFrequency } from './muxFrequency'
import { levelText, muxTypeLabel, scanLockText, scanResultText, type MuxRow } from './muxTree'

/* `enabled` is a tri-state PT_INT enum on the C side
 * (`mpegts_mux.c:478-487 mpegts_mux_enable_list`):
 *   -1 = MM_IGNORE  ('Ignore')
 *    0 = MM_DISABLE ('Disable')
 *    1 = MM_ENABLE  ('Enable')
 * BooleanCell would render Ignore (truthy) the same as Enable.
 * EnumNameCell + an inline 3-element list resolves each value
 * to its label.
 *
 * Column display set — curated default-visible subset of
 * `mpegts_mux_class`'s prop table. Server's `network` field
 * already resolves to the network NAME (the parent's
 * `network_name` getter); the raw UUID is on `network_uuid` for
 * any future cross-reference.
 *
 * The tuning columns (frequency, symbolrate, constellation,
 * modulation, polarisation) exist only on the mux subclasses
 * (`src/input/mpegts/mpegts_mux_dvb.c`), so the `mpegts_mux`
 * metadata has no caption for them and the view labels them.
 * Each is empty on rows of a subclass without the field:
 * cable and terrestrial muxes carry constellation, DVB-S and
 * ATSC-T muxes carry modulation, only DVB-S carries
 * polarisation, and IPTV muxes carry none of them. */
/* Polymorphic class — `mpegts_mux` is abstract; subclasses
 * (DVB-T/C/S/ATSC/IPTV mux classes) carry the
 * subclass-specific fields like satellite parameters or IPTV
 * URL. Class metadata at the abstract level only describes
 * the base props; subclass-specific cells stay read-only
 * inline (the framework's isInlineEditable strips them when
 * propFor returns null). For subclass edits the user opens
 * the drawer.
 *
 * `scan_state` / `scan_result` / `num_svc` / `num_chn` are
 * server-rdonly — stripped at runtime. */
/* Phone-card: mux name as bold headline; enabled + network as
 * the 2-up identifier; scan_state as full-width trailer (the
 * "is this mux being scanned right now" cue). Tuning specifics
 * (frequency / symbol rate / modulation / polarisation) +
 * svc/chn counts stay desktop-only — diagnostic detail behind
 * a tap. */
export function dvbMuxColumns(): ColumnDef[] {
  return [
    /* Per-row Play icon. Synthetic column — matches Classic's
     * leftmost Play column on Muxes (`mpegts.js:118-131`).
     * `hideHeaderLabel` keeps the header icon-only while the
     * column picker / screen reader / hover tooltip see "Play". */
    {
      field: '_play',
      label: t('Play'),
      hideHeaderLabel: true,
      width: 40,
      sortable: false,
      cellComponent: PlayCell,
      playPath: 'stream/mux',
      playTitle: (r) => {
        const name = String(r.name ?? '')
        const network = String(r.network ?? '')
        return network ? `${name} / ${network}` : name
      },
    },
    {
      field: 'enabled',
      sortable: true,
      filterType: 'enum',
      width: 100,
      minVisible: 'phone',
      phoneOrder: 1,
      cellComponent: EnumNameCell,
      enumSource: [
        { key: -1, val: t('Ignore') },
        { key: 0, val: t('Disable') },
        { key: 1, val: t('Enable') },
      ],
      editable: true,
    },
    {
      field: 'network',
      sortable: true,
      filterType: 'string',
      width: 220,
      minVisible: 'phone',
      /* A line of its own on a phone card. Half a line cut the name
       * to a few letters next to the drill-down chevron. */
      phoneOrder: 3,
      phoneFullWidth: true,
      editable: true,
      /* Drill-down: chevron opens the network config in the
       * AppShell drill-down drawer. Value is the display name;
       * the sibling `network_uuid` field (already on the wire
       * via mpegts_mux.c:574-581) carries the UUID. Admin-gated
       * since Configuration → DVB Inputs is admin-only. */
      cellComponent: DrillDownCell,
      targetUuidField: 'network_uuid',
      targetAccessKey: 'admin',
    },
    {
      field: 'name',
      sortable: true,
      filterType: 'string',
      width: 200,
      minVisible: 'phone',
      phoneRole: 'primary',
      editable: true,
    },
    /* The type: of a sub-mux the stage that makes it (`sub_type`, the
     * title of the last stage of its chain), of a mux at the top what it
     * gives its stages (TS, BBFrames, IQ; the tree calls a transponder with
     * input streams "Multistream"). Sorting and the filter go by
     * `sub_type` on the server, which a mux at the top has not: they sort
     * and find sub-muxes by their stage only. */
    {
      field: 'sub_type',
      label: t('Type'),
      sortable: true,
      filterType: 'string',
      width: 170,
      format: (_v: unknown, row: BaseRow) => muxTypeLabel(row as unknown as MuxRow),
    },
    /* The input stream of a DVB-S2 mux (PLP of DVB-T2); -1 = none. */
    {
      field: 'stream_id',
      label: t('ISI'),
      sortable: true,
      filterType: 'numeric',
      width: 80,
      format: (v: unknown) => (typeof v === 'number' && v >= 0 ? String(v) : ''),
    },
    /* Hz or kHz depending on the subclass, see muxFrequency.ts. */
    {
      field: 'frequency',
      label: t('Frequency'),
      sortable: true,
      filterType: 'numeric',
      width: 150,
      format: formatMuxFrequency,
      editable: true,
    },
    {
      field: 'symbolrate',
      label: t('Symbol rate (Sym/s)'),
      sortable: true,
      filterType: 'numeric',
      width: 180,
      editable: true,
    },
    {
      field: 'constellation',
      label: t('Constellation'),
      sortable: true,
      filterType: 'string',
      width: 150,
      editable: true,
    },
    {
      field: 'modulation',
      label: t('Modulation'),
      sortable: true,
      filterType: 'string',
      width: 120,
      editable: true,
    },
    {
      field: 'polarisation',
      label: t('Polarization'),
      sortable: true,
      filterType: 'string',
      width: 130,
      editable: true,
    },
    {
      field: 'scan_state',
      sortable: true,
      width: 130,
      minVisible: 'phone',
      phoneOrder: 99,
      editable: true,
    },
    /* (a failed scan of a mux its receiver locked on: "LOCKED"). On the
     * phone card too: phones are held at the Basic level, which hides
     * `scan_state` above, so this is the one sign of a failed scan there. */
    {
      field: 'scan_result',
      sortable: true,
      width: 130,
      minVisible: 'phone',
      phoneOrder: 2,
      format: (_v: unknown, row: BaseRow) => scanResultText(row as unknown as MuxRow),
    },
    { field: 'num_svc', sortable: true, filterType: 'numeric', width: 100, editable: true },
    { field: 'num_chn', sortable: true, filterType: 'numeric', width: 100, editable: true },
    { field: 'charset', sortable: true, filterType: 'string', width: 130, editable: true },
    /* When the mux was made, when it was scanned with success first and
     * last, and when it was tried last - a scan that ran to its end,
     * whatever came of it (`scan_tried`: later than `scan_last` on a mux
     * that fails now). Times of the server, shown as dates by the type of
     * the property. Off at first: the list of the muxes is wide as it is */
    { field: 'created', sortable: true, filterType: 'numeric', width: 150, hiddenByDefault: true },
    { field: 'scan_first', sortable: true, filterType: 'numeric', width: 150, hiddenByDefault: true },
    { field: 'scan_last', sortable: true, filterType: 'numeric', width: 150, hiddenByDefault: true },
    { field: 'scan_tried', sortable: true, filterType: 'numeric', width: 150, hiddenByDefault: true },
    /* How the mux was received while its last scan ran - the means over the
     * scan, of what its receiver told: a tuner, or a stage that demodulates.
     * A mux that is only unpacked from another has none. The values come
     * with their scales (`scan_snr_scale`, `scan_signal_scale`): dB, or a
     * relative level shown in percent */
    {
      field: 'scan_snr',
      sortable: true,
      filterType: 'numeric',
      width: 110,
      format: (v: unknown, row: BaseRow) => levelText(v as number | undefined, row.scan_snr_scale as number | undefined, 'dB'),
    },
    {
      field: 'scan_signal',
      sortable: true,
      filterType: 'numeric',
      width: 130,
      hiddenByDefault: true,
      format: (v: unknown, row: BaseRow) =>
        levelText(v as number | undefined, row.scan_signal_scale as number | undefined, 'dBm'),
    },
    {
      field: 'scan_lock',
      sortable: true,
      width: 110,
      hiddenByDefault: true,
      format: (v: unknown) => scanLockText(v as number | undefined),
    },
    /* DVB-S/S2: the MODCODs seen on the transponder in the last 30 days
     * (an ACM/VCM carrier: the tuner's list with the shares of the last
     * tune) and the worst of them. (The C/N it needs stands after the
     * provider in the tree, the C/N measured through each way in the scan
     * result: muxTree.ts) */
    /* (their own labels: they are properties of the DVB-S mux, the tree
     * labels its columns by the mux class all muxes have) */
    { field: 'modcods', label: t('MODCODs'), sortable: false, width: 260, hiddenByDefault: true },
    {
      field: 'modcod_worst',
      label: t('Worst MODCOD'),
      sortable: true,
      filterType: 'string',
      width: 130,
      hiddenByDefault: true,
    },
  ]
}
