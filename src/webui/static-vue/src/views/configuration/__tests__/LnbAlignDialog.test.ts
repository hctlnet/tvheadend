// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Tvheadend contributors

/*
 * LnbAlignDialog — the reference carriers it offers and stores, its requests to
 * the server, and how it follows an alignment. The answers come from a small
 * fake server; the tests change its state and announce that with the message
 * "lnb_align", as the real one does.
 */
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest'
import { flushPromises, mount } from '@vue/test-utils'
import PrimeVue from 'primevue/config'
import { cometListenerCount, fireComet, resetCometMock } from '@/test/__helpers__/cometClientMock'
import { DIALOG_PASSTHROUGH_STUB } from '@/components/__tests__/__helpers__/idnodeEditorTestUtils'

const stubs = await vi.hoisted(() => import('@/test/__helpers__/gridViewTestUtils'))
vi.mock('@/api/client', () => stubs.apiClient)
vi.mock('@/api/comet', () => import('@/test/__helpers__/cometClientMock'))
vi.mock('@/composables/useToastNotify', () => stubs.toastNotify)

import LnbAlignDialog from '../LnbAlignDialog.vue'
import type { AlignRun, AlignStatus } from '../lnbAlign'

stubs.resetEachTest()

const FIXED = 'lnb-fixed'
const ROTOR = 'lnb-rotor'

function status(lnb = FIXED): AlignStatus {
  return {
    lnbs: [
      {
        uuid: ROTOR,
        name: '39E',
        tuner: 'DVB-S #0',
        path: 'rotor',
        type: 'Universal',
        lo: [9750000, 10600000],
        corr: [-4426, -6309],
      },
      {
        uuid: FIXED,
        name: 'port 1',
        tuner: 'DVB-S #0',
        path: 'fixed',
        type: 'Universal',
        lo: [9750000, 10600000],
        corr: [1430, 2370],
      },
    ],
    lnb,
    carriers: [
      {
        uuid: 'hi1',
        freq: 12265000,
        pol: 'H',
        sr: 30000000,
        delsys: 'DVB-S2',
        band: 1,
        received: true,
        cn: 1500,
        ref: 12264000,
      },
      {
        uuid: 'lo2',
        freq: 11623000,
        pol: 'V',
        sr: 30000000,
        delsys: 'DVB-S',
        band: 0,
        received: false,
      },
      {
        uuid: 'lo1',
        freq: 11011000,
        pol: 'V',
        sr: 30000000,
        delsys: 'DVB-S2',
        band: 0,
        received: true,
      },
    ],
  }
}

function runOf(state: AlignRun['state'], more: Partial<AlignRun> = {}): AlignRun {
  return {
    lnb: FIXED,
    state,
    tuner: 'DVB-S #0',
    element: 'port 1',
    path: 'fixed',
    refs: [{ band: 1, mux: 'hi1', freq: 12264000, state: 'waiting' }],
    ...more,
  }
}

/* the fake server: its state for each LNB ('' if none is requested) and its
 * answer to a start */
let server: { status: Record<string, AlignStatus>; start: Record<string, unknown> }
let hold: Promise<void> | undefined

function calls(ep: string): Record<string, unknown>[] {
  return stubs.apiMock.mock.calls
    .filter((c) => c[0] === ep)
    .map((c) => (c[1] ?? {}) as Record<string, unknown>)
}

async function mountDialog(props: Record<string, unknown> = {}) {
  const w = mount(LnbAlignDialog, {
    props: { visible: true, networkUuid: 'N', networkName: '39E', ...props },
    global: { plugins: [PrimeVue], stubs: { Dialog: DIALOG_PASSTHROUGH_STUB } },
  })
  await flushPromises()
  return w
}
type Wrapper = Awaited<ReturnType<typeof mountDialog>>

const carrierSelects = (w: Wrapper) => w.findAll<HTMLSelectElement>('.la-carrier')
const freqs = (w: Wrapper) => w.findAll<HTMLInputElement>('.la-freq')

beforeEach(() => {
  resetCometMock()
  hold = undefined
  server = {
    status: { '': status(), [FIXED]: status(), [ROTOR]: status(ROTOR) },
    start: { started: true },
  }
  stubs.apiMock.mockImplementation(async (ep: string, params: Record<string, unknown> = {}) => {
    const wait = hold
    const answer =
      ep === 'mpegts/network/lnb_align_status'
        ? server.status[String(params.lnb ?? '')]
        : ep === 'mpegts/network/lnb_align'
          ? server.start
          : {}
    if (wait) await wait
    return answer
  })
})
afterEach(() => vi.useRealTimers())

describe('LnbAlignDialog', () => {
  it('shows each band with its carriers and the stored reference carrier', async () => {
    const w = await mountDialog()
    const [low, high] = carrierSelects(w)
    expect(low.findAll('option').map((o) => o.element.value)).toEqual(['', 'lo1', 'lo2'])
    expect(low.findAll('option')[2].text()).toContain('not received')
    expect(low.element.value).toBe('')
    expect(high.element.value).toBe('hi1')
    expect(freqs(w).map((f) => f.element.value)).toEqual(['12264.000'])
    expect(w.findAll('.la-corr').map((c) => c.text())).toEqual(['+1430', '+2370'])
  })

  it('starts with the selected carriers and the frequencies typed in', async () => {
    const w = await mountDialog()
    await carrierSelects(w)[0].setValue('lo1')
    expect(freqs(w)[0].element.value).toBe('11011.000')
    await freqs(w)[0].setValue('11010,5')
    await w.find('.la-start').trigger('click')
    await flushPromises()
    expect(calls('mpegts/network/lnb_align')).toEqual([
      { uuid: 'N', lnb: FIXED, low: 'lo1', low_freq: 11010500, high: 'hi1', high_freq: 12264000 },
    ])
  })

  it('starts with a single band, but not without a carrier or with an invalid frequency', async () => {
    const w = await mountDialog()
    await freqs(w)[0].setValue('12264x')
    expect(w.find<HTMLButtonElement>('.la-start').element.disabled).toBe(true)
    expect(w.text()).toContain('must be a number')
    await freqs(w)[0].setValue('11264')
    expect(w.find<HTMLButtonElement>('.la-start').element.disabled).toBe(true)
    await freqs(w)[0].setValue('12264')
    await w.find('.la-start').trigger('click')
    await flushPromises()
    expect(calls('mpegts/network/lnb_align')).toEqual([
      {
        uuid: 'N',
        lnb: FIXED,
        low: undefined,
        low_freq: undefined,
        high: 'hi1',
        high_freq: 12264000,
      },
    ])
    await carrierSelects(w)[1].setValue('')
    expect(w.find<HTMLButtonElement>('.la-start').element.disabled).toBe(true)
  })

  it('shows why the server did not start', async () => {
    server.start = { started: false, error: 'all tuners for this network are busy' }
    const w = await mountDialog()
    await w.find('.la-start').trigger('click')
    await flushPromises()
    expect(stubs.toast.error).toHaveBeenCalledWith('all tuners for this network are busy')
  })

  it('follows an alignment to its result and keeps the choice made', async () => {
    const w = await mountDialog()
    await carrierSelects(w)[0].setValue('lo1')
    server.status[FIXED] = {
      ...status(),
      run: runOf('running', { refs: [{ band: 1, mux: 'hi1', freq: 12264000, state: 'running' }] }),
    }
    fireComet('lnb_align', { uuid: 'N', state: 'running' })
    await flushPromises()
    expect(w.find('.la-stop').exists()).toBe(true)
    expect(w.text()).toContain('Measuring')
    expect(carrierSelects(w)[0].element.value).toBe('lo1')

    const done = status()
    done.lnbs[1].corr = [1430, 1040]
    done.run = runOf('done', {
      time: 1798250000,
      elements: 1,
      refs: [
        {
          band: 1,
          mux: 'hi1',
          freq: 12264000,
          state: 'found',
          dev: 1330,
          corr_old: 2370,
          corr_new: 1040,
        },
      ],
    })
    server.status[FIXED] = done
    fireComet('lnb_align', { uuid: 'N', state: 'done' })
    await flushPromises()
    expect(w.find('.la-start').exists()).toBe(true)
    expect(w.findAll('.la-ref')[0].text()).toBe(
      'received +1330 kHz off its true frequency: correction +2370 → +1040 kHz'
    )
    expect(w.findAll('.la-corr')[1].text()).toBe('+1040')
    expect(w.find('.la-status').text()).toMatch(/^Aligned at /)
    expect(w.find('.la-status').text()).not.toContain('satconf')
  })

  it('shows the number of satconf elements if there are several', async () => {
    server.status[''] = {
      ...status(ROTOR),
      run: runOf('done', { lnb: ROTOR, elements: 59, time: 1798250000 }),
    }
    const w = await mountDialog()
    expect(w.find('.la-status').text()).toContain('correction set at 59 satconf elements')
  })

  it('shows why a band and the whole alignment failed', async () => {
    server.status[''] = {
      ...status(),
      run: runOf('failed', {
        error: 'no reference carrier was found',
        refs: [
          { band: 1, mux: 'hi1', freq: 12264000, state: 'failed', error: 'no lock within 8 s' },
        ],
      }),
    }
    const w = await mountDialog()
    expect(w.findAll('.la-ref')[0].text()).toBe('no lock within 8 s')
    expect(w.find('.la-status').text()).toBe('Nothing was changed: no reference carrier was found')
  })

  it('polls during an alignment and stops when it is closed', async () => {
    vi.useFakeTimers()
    server.status[''] = { ...status(), run: runOf('running') }
    server.status[FIXED] = server.status['']
    const w = await mountDialog()
    await vi.advanceTimersByTimeAsync(1600)
    expect(calls('mpegts/network/lnb_align_status').length).toBe(2)
    await w.setProps({ visible: false })
    await vi.advanceTimersByTimeAsync(10000)
    expect(calls('mpegts/network/lnb_align_status').length).toBe(2)
    w.unmount()
    expect(cometListenerCount('lnb_align')).toBe(0)
  })

  it('requests the LNB chosen, says that the dish moves and shows no result of the other LNB', async () => {
    const run = runOf('done', { elements: 1, time: 1798250000 })
    server.status[''] = { ...status(), run }
    server.status[ROTOR] = { ...status(ROTOR), run }
    const w = await mountDialog()
    expect(w.find('.la-status').text()).toContain('Aligned at')
    expect(w.text()).not.toContain('Moves the dish')
    await w.find('.la-lnb').setValue(ROTOR)
    await flushPromises()
    expect(calls('mpegts/network/lnb_align_status').slice(-1)).toEqual([{ uuid: 'N', lnb: ROTOR }])
    expect(w.text()).toContain('Moves the dish')
    expect(w.find('.la-status').text()).toBe('')
    expect(w.findAll('.la-corr').map((c) => c.text())).toEqual(['\u22124426', '\u22126309'])
  })

  it('drops an answer for the network shown before', async () => {
    let release = () => {}
    hold = new Promise<void>((r) => {
      release = r
    })
    const w = await mountDialog()
    hold = undefined
    const other = status()
    other.lnbs = [other.lnbs[0]]
    other.lnb = ROTOR
    server.status[''] = other
    await w.setProps({ networkUuid: 'M', networkName: '5W' })
    await flushPromises()
    release()
    await flushPromises()
    expect(w.findAll('.la-lnb option').length).toBe(1)
  })

  it('says so when no tuner receives the network', async () => {
    server.status[''] = { lnbs: [] }
    const w = await mountDialog()
    expect(w.find('.la-start').exists()).toBe(false)
    expect(w.text()).toContain('No tuner')
  })
})
