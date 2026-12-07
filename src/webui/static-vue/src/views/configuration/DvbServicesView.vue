<!--
  SPDX-License-Identifier: GPL-3.0-or-later
  Copyright (C) 2026 Tvheadend contributors
-->
<script setup lang="ts">
/*
 * Configuration → DVB Inputs → Services.
 *
 * Mirrors the legacy ExtJS Services grid (`static/app/mpegts.js:268-419`,
 * `tvheadend.services`). Backed by the `mpegts_service` idnode class
 * (`src/input/mpegts/mpegts_service.c:99-299`) which inherits the
 * common `service_class` (`src/service.c:159-238`). Server endpoint:
 * `api/mpegts/service/grid`.
 *
 * Services are auto-discovered by the SI/SDT scanner — there is no
 * Add path. The editor handles edit (a small set of editable fields:
 * `enabled`, `auto`, channel mapping, `priority`, plus expert
 * overrides like `dvb_eit_processing`, `charset`, `prefcapid_lock`,
 * etc.) and Delete is bulk-style.
 *
 * Toolbar actions: Edit, Map services (mode-by-selection label),
 * a Maintenance submenu grouping two POST `service/removeunseen`
 * variants — `type=pat` drops services not seen in PAT/SDT scans
 * for 7+ days, no-type drops every service whose `last_seen` is
 * more than 7 days old. The submenu mirrors Classic's wrench-
 * iconned `mpegts.js:321-349` group.
 *
 * Per-row Play + Info icons are wired via PlayCell + InfoCell at
 * column position 0 / 1 (synthetic `_play` + `_info` columns).
 */
import { computed, ref } from 'vue'
import IdnodeGrid from '@/components/IdnodeGrid.vue'
import ServiceMapperDialog from '@/components/ServiceMapperDialog.vue'
import IdnodeEditor from '@/components/IdnodeEditor.vue'
import ActionMenu from '@/components/ActionMenu.vue'
import ServiceStreamsDialog from '@/components/ServiceStreamsDialog.vue'
import type { BaseRow, GlobalFilterSpec } from '@/types/grid'
import type { ActionDef } from '@/types/action'
import { useEditorMode } from '@/composables/useEditorMode'
import { useBulkAction } from '@/composables/useBulkAction'
import { useServiceMaintenance } from '@/composables/useServiceMaintenance'
import { useI18n } from '@/composables/useI18n'
import { dvbServiceColumns } from './dvbServiceColumns'

const { t } = useI18n()

/* Service-streams Info dialog state. The `_info` ColumnDef
 * below threads `openInfoDialog` as its `onInfo` callback; the
 * dialog handles fetch + render itself once `uuid + visible`
 * are set. Hosted in the template alongside ServiceMapper +
 * IdnodeEditor. */
const infoDialogVisible = ref(false)
const infoDialogUuid = ref<string | null>(null)

function openInfoDialog(row: BaseRow): void {
  if (typeof row.uuid !== 'string' || !row.uuid) return
  infoDialogUuid.value = row.uuid
  infoDialogVisible.value = true
}

/* "Hide" filter — three-option dropdown surfaced in the
 * GridSettingsMenu (above View level). Mirrors the legacy ExtJS
 * picklist (`idnode.js:1998-2026`), including its "Inactive
 * services" label, and feeds the server's `hidemode` param
 * (`api/api_mpegts.c:258-285`). For Services:
 *   - 'default' (server `hide=1`): hides services on disabled
 *     networks or disabled muxes, and unverified services.
 *     Sensible default — admins usually want only the validated,
 *     active rows.
 *   - 'all'     (server `hide=2`): also hides services that are
 *     themselves disabled. Strictest filter.
 *   - 'none'    (server `hide=0`): show everything. Useful when
 *     debugging discovery issues.
 * The default already hides rows, so `inactiveValue` makes the
 * Filters summary say so instead of "None". */
const hideMode = ref<'default' | 'all' | 'none'>('default')

const filters = computed<GlobalFilterSpec[]>(() => [
  {
    kind: 'select',
    key: 'hidemode',
    label: t('Hide'),
    options: [
      { value: 'default', label: t('Inactive services') },
      { value: 'all', label: t('All') },
      { value: 'none', label: t('None') },
    ],
    current: hideMode.value,
    inactiveValue: 'none',
  },
])

function onFilterChange(key: string, value: string) {
  if (key === 'hidemode' && (value === 'default' || value === 'all' || value === 'none')) {
    hideMode.value = value
  }
}

const cols = dvbServiceColumns(openInfoDialog)

/* No `list` filter — IdnodeEditor surfaces the full prop table
 * filtered by the user's UI level. */
const editList = ref('')

const { editingUuid, editingUuids, gridRef, editorLevel, editorList, openEditor, closeEditor } = useEditorMode({
  /* No create path — services are auto-discovered. `createBase`
   * stays as a benign no-op string; the editor never invokes
   * the create flow because we don't call `openCreate*`. */
  createBase: '',
  editList,
  urlSync: true,
})

const remove = useBulkAction({
  endpoint: 'idnode/delete',
  confirmText: t('Do you really want to delete the selected services?'),
  confirmSeverity: 'danger',
  failPrefix: t('Failed to delete'),
})

/* Map services + Maintenance (remove the services not seen for a
 * week): shared with the mux tree (useServiceMaintenance). After a
 * removal the grid is fetched so the user sees the immediate effect.
 * Comet broadcasts the per-service deletes too, but a direct fetch
 * closes the visual gap between the POST resolving and the next Comet
 * tick. `useEditorMode`'s `gridRef` is typed narrowly for the editor
 * level pull-through; the runtime element exposes the full grid surface
 * including `store.fetch`. */
const { mapperOpen, mapperPreselect, mapperAll, onMappingStarted, serviceActions } =
  useServiceMaintenance(() => {
    const grid = gridRef.value as { store?: { fetch: () => void } } | null
    grid?.store?.fetch()
  })

function buildActions(selection: BaseRow[], clearSelection: () => void): ActionDef[] {
  /* No Add — services aren't manually addable. Inline list
   * instead of `buildAddEditDeleteActions` (which mandates an
   * `onAdd` handler). The Maintenance items live in the same
   * ActionMenu so the toolbar shows a single coherent overflow
   * surface; ActionMenu auto-collapses extras into a `…` menu
   * on narrow widths. */
  return [
    /* Edit — one row opens the plain editor, two or more open the
     * multi-edit drawer (useEditorMode), like Classic
     * (`idnode.js:1809-1810`). */
    {
      id: 'edit',
      label: t('Edit'),
      tooltip:
        selection.length > 1 ? t('Edit the selected services') : t('Edit the selected service'),
      disabled: selection.length === 0,
      onClick: () => openEditor(selection),
    },
    /* Info — opens the per-PID stream details dialog. Same
     * destination as the per-row `_info` Info-icon column; the
     * toolbar duplicate is the only path on phone (the card
     * layout has no per-row icon column). Gated single-select.
     * On desktop both entry points coexist; that's fine —
     * costs nothing and matches what users expect. */
    {
      id: 'info',
      label: t('Info'),
      tooltip: t('Show stream details for the selected service'),
      disabled: selection.length !== 1,
      onClick: () => openInfoDialog(selection[0]),
    },
    {
      id: 'delete',
      label: remove.inflight.value ? t('Deleting…') : t('Delete'),
      tooltip: t('Delete the selected services'),
      disabled: selection.length === 0 || remove.inflight.value,
      onClick: () => remove.run(selection, clearSelection),
    },
    ...serviceActions(
      selection.map((r) => r.uuid).filter((u): u is string => typeof u === 'string' && !!u),
    ),
  ]
}
</script>

<template>
  <IdnodeGrid
    ref="gridRef"
    endpoint="mpegts/service/grid"
    help-page="class/mpegts_service"
    entity-class="mpegts_service"
    notification-class="service"
    :columns="cols"
    store-key="config-dvb-services"
    :default-sort="{ key: 'svcname', dir: 'ASC' }"
    :filters="filters"
    :virtual-scroller-options="{ itemSize: 36, lazy: false }"
    :count-label="t('services')"
    edit-mode="cell"
    class="dvb-services__grid"
    @row-dblclick="(row) => openEditor([row])"
    @filter-change="onFilterChange"
  >
    <template #empty>
      <p class="dvb-services__empty">
        {{ t('No services discovered yet. Trigger a network scan from the Networks page or wait for the scheduled scan to populate them.') }}
      </p>
    </template>
    <template #toolbarActions="{ selection, clearSelection }">
      <ActionMenu :actions="buildActions(selection, clearSelection)" />
    </template>
  </IdnodeGrid>
  <IdnodeEditor
    :uuid="editingUuid"
    :uuids="editingUuids"
    :level="editorLevel"
    :list="editorList"
    :title="t('Edit Service')"
    @close="closeEditor"
  />
  <ServiceMapperDialog
    v-model:visible="mapperOpen"
    :preselect="mapperPreselect"
    :map-all="mapperAll"
    :level="editorLevel"
    @started="onMappingStarted"
  />
  <ServiceStreamsDialog
    v-model:visible="infoDialogVisible"
    :uuid="infoDialogUuid"
  />
</template>

<style scoped>
.dvb-services__grid {
  flex: 1 1 auto;
  min-height: 0;
}

.dvb-services__empty {
  color: var(--tvh-text-muted);
  text-align: center;
  padding: var(--tvh-space-6);
}
</style>
