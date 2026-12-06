// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Tvheadend contributors

/*
 * useServiceMaintenance — what the services grid and the mux tree offer
 * for services, defined once for both:
 *
 *   - "Map services": the Service Mapper, preselected with the chosen
 *     services, or with every service when none is chosen (the server
 *     never loads a saved pick back, so an empty preselect would leave
 *     nothing to map). Mirrors Classic's `mpegts.js:295-297`
 *     `mapall: service_mapper_all, mapsel: service_mapper_sel`.
 *   - "Maintenance": POST `service/removeunseen` drops the services
 *     whose `last_seen` is more than seven days old - with
 *     `type=pat` only those registered via PAT/SDT, without it all of
 *     them. Mirrors Classic's wrench-iconned `mpegts.js:321-349` group.
 *
 * The view binds `mapperOpen` / `mapperPreselect` / `mapperAll` and
 * `onMappingStarted` to its ServiceMapperDialog and puts
 * `serviceActions(uuids)` into its ActionMenu; `onRemoved` shows the
 * effect of a removal its own way (the grid fetches its store, the tree
 * loads its networks again). Must be called from a setup context
 * (useConfirmDialog / useToastNotify).
 */
import { ref } from 'vue'
import type { ActionDef } from '@/types/action'
import { apiCall } from '@/api/client'
import { useConfirmDialog } from '@/composables/useConfirmDialog'
import { useToastNotify } from '@/composables/useToastNotify'
import { t } from '@/composables/useI18n'
import { apiErrorMessage } from '@/utils/apiErrorMessage'

export function useServiceMaintenance(onRemoved: () => void) {
  const confirm = useConfirmDialog()
  const toast = useToastNotify()

  const mapperOpen = ref(false)
  const mapperPreselect = ref<Record<string, unknown> | null>(null)
  const mapperAll = ref(false)

  function openMapper(uuids: string[]) {
    mapperPreselect.value = uuids.length > 0 ? { services: uuids } : null
    mapperAll.value = uuids.length === 0
    mapperOpen.value = true
  }

  function onMappingStarted() {
    /* Default success life is 3s (`useToastNotify.ts:57`). Bump
     * to 10s so the user has time to read + act on the
     * "Open Status → Service Mapper" hint — the call-to-action is
     * the point of the toast, not the success acknowledgement. */
    toast.success(t('Mapping started. Open Status → Service Mapper to monitor progress.'), {
      life: 10000,
    })
  }

  async function removeUnseen(type: 'pat' | 'all'): Promise<void> {
    const message =
      type === 'pat'
        ? t('Remove services not seen in PAT/SDT for at least 7 days?')
        : t('Remove ALL services not seen for at least 7 days?')
    const ok = await confirm.ask(message, { severity: 'danger' })
    if (!ok) return
    try {
      await apiCall('service/removeunseen', type === 'pat' ? { type: 'pat' } : {})
    } catch (err) {
      toast.error(t('Failed to remove unseen services: {0}', apiErrorMessage(err)))
      return
    }
    toast.info(t('Unseen services removed.'))
    onRemoved()
  }

  function mapServicesLabel(n: number): string {
    if (n === 0) return t('Map all services')
    return n === 1 ? t('Map 1 service') : t('Map {0} services', n)
  }

  /* the two entries for the chosen services (uuids; none = all) */
  function serviceActions(uuids: string[]): ActionDef[] {
    return [
      {
        id: 'map-services',
        label: mapServicesLabel(uuids.length),
        tooltip:
          uuids.length > 0
            ? t('Open the Service Mapper preselected with the chosen services')
            : t('Open the Service Mapper preselected with every service'),
        onClick: () => openMapper(uuids),
      },
      /* Grouped under a parent so the maintenance affordances don't
       * crowd the toolbar; the ActionMenu nested-submenu plumbing
       * handles inline-vs-overflow. */
      {
        id: 'maintenance',
        label: t('Maintenance'),
        tooltip: t('Maintenance operations'),
        children: [
          {
            id: 'remove-unseen-pat',
            label: t('Remove unseen services (PAT/SDT, 7+ days)'),
            tooltip: t('Drop services not seen in PAT/SDT scans for at least 7 days'),
            onClick: () => removeUnseen('pat'),
          },
          {
            id: 'remove-unseen-all',
            label: t('Remove all unseen services (7+ days)'),
            tooltip: t('Drop every service not seen for at least 7 days'),
            onClick: () => removeUnseen('all'),
          },
        ],
      },
    ]
  }

  return { mapperOpen, mapperPreselect, mapperAll, onMappingStarted, serviceActions }
}
