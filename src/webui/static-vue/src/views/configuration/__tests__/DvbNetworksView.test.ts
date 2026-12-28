// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Tvheadend contributors

/*
 * DvbNetworksView — the Force Scan toolbar action. The grid, the
 * toolbar and the dialogs are stubs from the grid view test utils.
 */
import { describe, expect, it, vi } from 'vitest'
import { flushPromises, mount } from '@vue/test-utils'
import DvbNetworksView from '../DvbNetworksView.vue'

const stubs = await vi.hoisted(() => import('@/test/__helpers__/gridViewTestUtils'))
vi.mock('@/components/IdnodeGrid.vue', () => stubs.idnodeGridWithToolbar)
vi.mock('@/components/ActionMenu.vue', () => stubs.actionMenu)
vi.mock('@/components/IdnodeEditor.vue', () => stubs.emptyComponent)
vi.mock('@/components/IdnodePickClassDialog.vue', () => stubs.emptyComponent)
vi.mock('vue-router', () => stubs.vueRouter)
vi.mock('@/composables/useConfirmDialog', () => stubs.confirmDialog)
vi.mock('@/composables/useToastNotify', () => stubs.toastNotify)
vi.mock('@/api/client', () => stubs.apiClient)

stubs.resetEachTest()

describe('DvbNetworksView Force Scan', () => {
  stubs.runForceScanTests({
    view: DvbNetworksView,
    actionId: 'scan',
    endpoint: 'mpegts/network/scan',
    toasts: ['Scan started on 1 network.', 'Scan started on 2 networks.'],
    failPrefix: 'Failed to start scan',
  })
})

describe('DvbNetworksView, the way of a Force Scan', () => {
  const ways = (...w: string[]) => {
    stubs.captured.selection = w.map((x, i) => ({ uuid: `n${i}`, ways: x }))
    mount(DvbNetworksView)
    return stubs.toolbarAction('scan').children ?? []
  }

  it('is offered for networks that have both only', async () => {
    expect(ways('fixed rotor', 'fixed rotor').map((a) => a.disabled)).toEqual([false, false, false, false])
    /* (the server refuses a way a network does not have) */
    const one = ways('fixed rotor', 'fixed')
    expect(one.map((a) => a.disabled)).toEqual([false, true, true, true])
    expect(one[2].tooltip).toContain('both reach')
    expect(ways('').map((a) => a.disabled)).toEqual([false, true, true, true])
    expect(ways().every((a) => a.disabled)).toBe(true)
  })

  it('goes with the request', async () => {
    await ways('fixed rotor').find((a) => a.id === 'scan-rotor')!.onClick?.()
    await flushPromises()
    expect(stubs.apiMock).toHaveBeenCalledWith('mpegts/network/scan', {
      path: 'rotor',
      uuid: JSON.stringify(['n0']),
    })
  })
})
