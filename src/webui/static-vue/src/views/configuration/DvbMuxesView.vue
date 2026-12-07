<!--
  SPDX-License-Identifier: GPL-3.0-or-later
  Copyright (C) 2026 Tvheadend contributors
-->
<script setup lang="ts">
/*
 * Configuration → DVB Inputs → Muxes.
 *
 * The Tree tab (DvbMuxTreeView.vue) shows the muxes below their
 * networks, with what is unpacked from them and their services; this is
 * the flat grid of all muxes next to it, with what the tree has not:
 * sortable and filterable tuning columns, the phone layout and the
 * `?editUuid=` deep link.
 *
 * Mirrors the legacy ExtJS Muxes grid (`static/app/mpegts.js:93-138`,
 * `tvheadend.muxes`). Backed by the `mpegts_mux` parent class
 * (`src/input/mpegts/mpegts_mux.c:521`) plus per-network mux
 * subclasses dispatched at create time via the network's
 * `mn_mux_class()` callback (DVB-T mux for DVB-T network, DVB-C
 * for DVB-C, IPTV for IPTV, etc.).
 *
 * Add flow is parent-scoped, NOT class-picked: clicking Add opens
 * `<IdnodePickEntityDialog>` over `mpegts/network/grid`. The user
 * picks an existing network; the picker emits
 * `pick(networkUuid, networkName)`. We then call
 * `useEditorMode().openCreateForParent({...})` with:
 *   - `classEndpoint: 'mpegts/network/mux_class'` (server returns
 *     the per-network mux subclass props — DVB-T mux fields if
 *     the network is DVB-T, etc.)
 *   - `createEndpoint: 'mpegts/network/mux_create'`
 *   - `params: { uuid: <networkUuid> }`
 * IdnodeEditor's CreateStrategy resolver picks up `parentScoped`
 * and routes both metadata fetch and create POST through those
 * endpoints with the network UUID merged into the payload.
 *
 * No Force Scan toolbar action — ExtJS doesn't have one on muxes;
 * scan-everything-on-this-network lives on the Networks page
 * already (see `DvbNetworksView.vue`).
 */
import { computed, ref } from 'vue'
import IdnodeGrid from '@/components/IdnodeGrid.vue'
import IdnodeEditor from '@/components/IdnodeEditor.vue'
import IdnodePickEntityDialog from '@/components/IdnodePickEntityDialog.vue'
import ActionMenu from '@/components/ActionMenu.vue'
import type { BaseRow, GlobalFilterSpec } from '@/types/grid'
import type { ActionDef } from '@/types/action'
import { useEditorMode } from '@/composables/useEditorMode'
import { useBulkAction } from '@/composables/useBulkAction'
import { useI18n } from '@/composables/useI18n'
import { dvbMuxColumns } from './dvbMuxColumns'
import { buildAddEditDeleteActions } from '../dvr/dvrToolbarHelpers'

const { t } = useI18n()

/* "Hide" filter — three-option dropdown surfaced in the
 * GridSettingsMenu (above View level). Mirrors the legacy ExtJS
 * picklist (`idnode.js:1998-2026`) and feeds the server's
 * `hidemode` param (`api/api_mpegts.c:236-252`). The keys + the
 * mapping rules are hardcoded both in ExtJS and the server's
 * `if (!strcmp(s, "all"))` branches; if a future tvheadend release
 * adds a fourth mode, both clients need a small patch alongside
 * the server change.
 *
 *   - 'default' (server `hide=1`, default fallthrough): hide muxes
 *     whose parent NETWORK is disabled. Sensible default for
 *     admins who toggled a network off and don't want to scroll
 *     past its hundreds of muxes.
 *   - 'all'     (server `hide=2`): also hide muxes that are
 *     themselves disabled, even when their network is enabled.
 *     Strictest filter.
 *   - 'none'    (server `hide=0`): show everything regardless of
 *     network or mux enabled state. Useful for debugging.
 *
 * Classic labels the default "Inactive services" on both grids.
 * Muxes are not services, so the default reads "Disabled
 * networks" here, which is what it hides. The default already
 * hides rows, so `inactiveValue` makes the Filters summary say so
 * instead of "None". */
const hideMode = ref<'default' | 'all' | 'none'>('default')

const filters = computed<GlobalFilterSpec[]>(() => [
  {
    kind: 'select',
    key: 'hidemode',
    label: t('Hide'),
    options: [
      { value: 'default', label: t('Disabled networks') },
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

const cols = dvbMuxColumns()

/* No `list` filter for the editor — the parent-scoped class
 * fetch (`mpegts/network/mux_class?uuid=<network>`) returns the
 * full per-network mux subclass props, which is exactly what
 * ExtJS surfaces in its create dialog. */
const editList = ref('')

const {
  editingUuid,
  editingUuids,
  creatingBase,
  creatingParentScope,
  gridRef,
  editorLevel,
  editorList,
  openEditor,
  openCreateForParent,
  closeEditor,
  flipToEdit,
} = useEditorMode({
  createBase: 'mpegts/network',
  editList,
  urlSync: true,
})

const remove = useBulkAction({
  endpoint: 'idnode/delete',
  confirmText: t('Do you really want to delete the selected muxes?'),
  confirmSeverity: 'danger',
  failPrefix: t('Failed to delete'),
})

/* Network-picker dialog state. Open when the user clicks Add.
 * Pick → openCreateForParent with the per-network mux endpoints
 * + the chosen network UUID. */
const pickerVisible = ref(false)

function onAddClick() {
  pickerVisible.value = true
}

function onNetworkPicked(networkUuid: string) {
  pickerVisible.value = false
  openCreateForParent({
    classEndpoint: 'mpegts/network/mux_class',
    createEndpoint: 'mpegts/network/mux_create',
    params: { uuid: networkUuid },
  })
}

function buildActions(selection: BaseRow[], clearSelection: () => void): ActionDef[] {
  return [
    ...buildAddEditDeleteActions({
      selection,
      clearSelection,
      remove,
      onAdd: onAddClick,
      onEdit: openEditor,
      addTooltip: t('Add a new mux'),
    }),
  ]
}
</script>

<template>
  <IdnodeGrid
    ref="gridRef"
    endpoint="mpegts/mux/grid"
    help-page="class/mpegts_mux"
    entity-class="mpegts_mux"
    notification-class="mpegts_mux"
    :columns="cols"
    store-key="config-dvb-muxes"
    :default-sort="{ key: 'name', dir: 'ASC' }"
    :filters="filters"
    :virtual-scroller-options="{ itemSize: 36, lazy: false }"
    :count-label="t('muxes')"
    edit-mode="cell"
    class="dvb-muxes__grid"
    @row-dblclick="(row) => openEditor([row])"
    @filter-change="onFilterChange"
  >
    <template #empty>
      <p class="dvb-muxes__empty">
        {{ t('No muxes defined. Add one against an existing network — or trigger a network scan from the Networks page to populate them automatically.') }}
      </p>
    </template>
    <template #toolbarActions="{ selection, clearSelection }">
      <ActionMenu :actions="buildActions(selection, clearSelection)" />
    </template>
  </IdnodeGrid>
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
    :create-base="creatingBase"
    :parent-scoped="creatingParentScope"
    :level="editorLevel"
    :list="editorList"
    :title="creatingBase ? t('Add Mux') : t('Edit Mux')"
    @close="closeEditor"
    @created="flipToEdit"
  />
</template>

<style scoped>
.dvb-muxes__grid {
  flex: 1 1 auto;
  min-height: 0;
}

.dvb-muxes__empty {
  color: var(--tvh-text-muted);
  text-align: center;
  padding: var(--tvh-space-6);
}
</style>
