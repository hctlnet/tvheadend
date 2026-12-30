// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Tvheadend contributors

/*
 * ConfigRemoteView — what it shows of the TVs, what it sends when one is saved,
 * paired or removed, and that it stops asking when it is left.
 */
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest'
import { flushPromises, mount, type VueWrapper } from '@vue/test-utils'
import { DIALOG_PASSTHROUGH_STUB } from '@/components/__tests__/__helpers__/idnodeEditorTestUtils'

const stubs = await vi.hoisted(() => import('@/test/__helpers__/gridViewTestUtils'))
vi.mock('@/api/client', () => stubs.apiClient)
vi.mock('@/composables/useToastNotify', () => stubs.toastNotify)
const ask = vi.hoisted(() => vi.fn())
vi.mock('@/composables/useConfirmDialog', () => ({ useConfirmDialog: () => ({ ask }) }))

import ConfigRemoteView from '../ConfigRemoteView.vue'

stubs.resetEachTest()

const LIVING = {
  uuid: 'a',
  kind: 'lg',
  name: 'Living room',
  address: '192.0.2.1',
  mac: '',
  users: ['anna', 'bert, ernie'],
  tvf_port: 8080,
  tvf_username: 'kodi',
  has_password: true,
  has_key: true,
}
const BEDROOM = { ...LIVING, uuid: 'b', name: 'Bedroom', users: [], has_key: false }

let answers: Record<string, unknown>
let wrapper: VueWrapper | undefined

const calls = (path: string) => stubs.apiMock.mock.calls.filter((c) => c[0] === path).map((c) => c[1])
const button = (w: VueWrapper, text: string, nth = 0) => w.findAll('button').filter((b) => b.text() === text)[nth]

async function open() {
  wrapper = mount(ConfigRemoteView, {
    global: { stubs: { Dialog: DIALOG_PASSTHROUGH_STUB, MultiSelect: true } },
  })
  await flushPromises()
  return wrapper
}

beforeEach(() => {
  vi.useFakeTimers()
  ask.mockReset()
  answers = {
    'remote/tv/list': { entries: [LIVING, BEDROOM] },
    'remote/status': { tvs: [{ uuid: 'a', power: 'on', paired: true, tvf: true, msgSeq: 1, msg: 'pair_ok' }] },
    'access/entry/userlist': { entries: [{ key: 'anna' }, { key: '*' }] },
  }
  stubs.apiMock.mockImplementation((path: string) => Promise.resolve(answers[path] ?? {}))
})
afterEach(() => {
  wrapper?.unmount()
  wrapper = undefined
  vi.useRealTimers()
})

describe('ConfigRemoteView', () => {
  it('shows state and users of each TV', async () => {
    const rows = (await open()).findAll('tbody tr')
    expect(rows[0].text()).toContain('On, TVF is open')
    expect(rows[0].text()).toContain('anna, bert, ernie')
    expect(rows[1].text()).toContain('Not paired')
    expect(rows[1].text()).toContain('All')
  })

  it('does not repeat an old message, but shows a new one', async () => {
    await open()
    expect(stubs.toast.success).not.toHaveBeenCalled()
    answers['remote/status'] = { tvs: [{ uuid: 'a', power: 'on', msgSeq: 2, msg: 'pair_ok' }] }
    await vi.advanceTimersByTimeAsync(2100)
    expect(stubs.toast.success).toHaveBeenCalledTimes(1)
  })

  it('keeps an untouched password and drops it with the user name', async () => {
    const w = await open()
    await button(w, 'Edit').trigger('click')
    await w.find('form').trigger('submit')
    await flushPromises()
    expect(calls('remote/tv/save')[0]).toMatchObject({ uuid: 'a', users: ['anna', 'bert, ernie'], tvf_username: 'kodi' })
    expect(calls('remote/tv/save')[0].tvf_password).toBeUndefined()
    await button(w, 'Edit').trigger('click')
    await w.find('input[id$="-user"]').setValue('')
    await w.find('form').trigger('submit')
    await flushPromises()
    expect(calls('remote/tv/save')[1]).toMatchObject({ tvf_username: '', tvf_password: '' })
  })

  it.each([
    ['name', '', 'Enter a name.'],
    ['mac', '12:34', 'The MAC address has 12 digits, for example aa:bb:cc:dd:ee:ff.'],
    ['port', '70000', 'The port is a number from 1 to 65535.'],
  ])('does not send a wrong %s', async (field, value, text) => {
    const w = await open()
    await button(w, 'Edit').trigger('click')
    await w.find(`input[id$="-${field}"]`).setValue(value)
    await w.find('form').trigger('submit')
    await flushPromises()
    expect(w.text()).toContain(text)
    expect(calls('remote/tv/save')).toHaveLength(0)
  })

  it('pairs, and removes only after a yes', async () => {
    const w = await open()
    await button(w, 'Pair').trigger('click')
    expect(calls('remote/command')).toEqual([{ tv: 'b', cmd: 'pair' }])
    ask.mockResolvedValueOnce(false)
    await button(w, 'Remove').trigger('click')
    await flushPromises()
    expect(calls('remote/tv/delete')).toHaveLength(0)
    ask.mockResolvedValueOnce(true)
    await button(w, 'Remove').trigger('click')
    await flushPromises()
    expect(calls('remote/tv/delete')).toEqual([{ uuid: 'a' }])
  })

  it('knows what a Samsung and a TV with TVF only can do', async () => {
    const samsung = { ...LIVING, uuid: 'c', kind: 'samsung', has_key: false }
    const other = { ...LIVING, uuid: 'd', kind: 'tvf', has_key: false }
    answers['remote/tv/list'] = { entries: [samsung, other] }
    answers['remote/status'] = { tvs: [{ uuid: 'c', power: 'on', tvf: true }, { uuid: 'd', power: 'on', tvf: true }] }
    const rows = (await open()).findAll('tbody tr')
    expect(rows[0].text()).toContain('On, pair it to switch it on and off')
    expect(rows[1].text()).toContain('On, TVF is open')
    expect(rows[1].text()).not.toContain('Pair')
  })

  it('sends the type, and its usual port', async () => {
    const w = await open()
    await button(w, 'Add TV').trigger('click')
    await w.find('input[id$="-name"]').setValue('Office')
    await w.find('input[id$="-address"]').setValue('192.0.2.9')
    await w.find('select').setValue('samsung')
    await w.find('form').trigger('submit')
    await flushPromises()
    expect(calls('remote/tv/save')[0]).toMatchObject({ kind: 'samsung', name: 'Office', tvf_port: 8081 })
  })

  it('stops asking when it is left', async () => {
    const w = await open()
    const n = calls('remote/status').length
    w.unmount()
    wrapper = undefined
    await vi.advanceTimersByTimeAsync(10000)
    expect(calls('remote/status')).toHaveLength(n)
  })
})
