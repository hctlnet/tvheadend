// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Tvheadend contributors

/*
 * EpgVariantEvents — shows what the other variants have at the time of the
 * programme, and records it with the name of its variant.
 */
import { describe, expect, it, vi } from 'vitest'
import { flushPromises, mount } from '@vue/test-utils'

const stubs = await vi.hoisted(() => import('@/test/__helpers__/gridViewTestUtils'))
vi.mock('@/api/client', () => stubs.apiClient)
vi.mock('@/composables/useToastNotify', () => stubs.toastNotify)

import EpgVariantEvents from '../EpgVariantEvents.vue'

stubs.resetEachTest()

const T = Math.floor(Date.now() / 1000) + 3600
const ENTRIES = [
  { variant: 'Tirol', start: T - 120, stop: T + 1200, title: 'Südtirol Heute' },
  { variant: 'Wien', start: T, stop: T + 1800, title: 'Wien heute', subtitle: 'Nachrichten' },
  { variant: 'Wien', start: T + 7200, stop: T + 9000, title: 'Wien heute Service' },
]

async function open(over: Record<string, unknown> = {}) {
  const w = mount(EpgVariantEvents, {
    props: {
      channelUuid: 'c1',
      start: T,
      stop: T + 1800,
      canRecord: true,
      configUuid: 'p1',
      ...over,
    },
  })
  await flushPromises()
  return w
}

describe('EpgVariantEvents', () => {
  it('shows the events that overlap the programme', async () => {
    stubs.apiMock.mockResolvedValue({ entries: ENTRIES })
    const w = await open()
    expect(stubs.apiMock).toHaveBeenCalledWith('epg/variants/list', { channel: 'c1' })
    const items = w.findAll('.epg-variants__event').map((i) => i.text())
    expect(items).toEqual(['Südtirol Heute', 'Wien heute · Nachrichten'])
    /* another programme of the channel: no new request */
    await w.setProps({ start: T + 7200, stop: T + 7300 })
    expect(w.findAll('.epg-variants__event').map((i) => i.text())).toEqual(['Wien heute Service'])
    expect(stubs.apiMock).toHaveBeenCalledTimes(1)
  })

  it('shows nothing without any, nor with a server that does not know them', async () => {
    stubs.apiMock.mockResolvedValue({ entries: [] })
    expect((await open()).find('details').exists()).toBe(false)
    stubs.apiMock.mockRejectedValue(new Error('404'))
    expect((await open()).find('details').exists()).toBe(false)
  })

  it('does not take the answer for the channel before', async () => {
    let first: (v: unknown) => void = () => {}
    stubs.apiMock.mockImplementation((_ep: string, p: { channel: string }) =>
      p.channel === 'c1'
        ? new Promise((resolve) => {
            first = resolve
          })
        : Promise.resolve({ entries: [] })
    )
    const w = await open()
    await w.setProps({ channelUuid: 'c2' })
    first({ entries: ENTRIES })
    await flushPromises()
    expect(w.find('details').exists()).toBe(false)
  })

  it('records an event with its variant', async () => {
    stubs.apiMock.mockResolvedValue({ entries: ENTRIES })
    const w = await open()
    await w.findAll('.epg-variants__record')[1].trigger('click')
    await flushPromises()
    expect(stubs.apiMock).toHaveBeenLastCalledWith('dvr/entry/create', {
      conf: {
        channel: 'c1',
        variant: 'Wien',
        start: T,
        stop: T + 1800,
        disp_title: 'Wien heute',
        disp_subtitle: 'Nachrichten',
        config_name: 'p1',
      },
    })
    expect(stubs.toast.success).toHaveBeenCalledOnce()
  })

  it('offers no recording without the right to', async () => {
    stubs.apiMock.mockResolvedValue({ entries: ENTRIES })
    expect((await open({ canRecord: false })).find('.epg-variants__record').exists()).toBe(false)
  })
})
