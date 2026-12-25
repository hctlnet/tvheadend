// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Tvheadend contributors

/*
 * BlindscanDialog — the dialog as its view mounts it: the loads and polls
 * it starts end with it, the answers it takes are those of the network
 * shown, the tunes are kept by the network they were asked for in. The API
 * answers come from a small fake server below; an answer can be held back
 * to see what comes in another order.
 */
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest'
import { flushPromises, mount } from '@vue/test-utils'
import PrimeVue from 'primevue/config'
import { isReactive } from 'vue'
import { fireComet } from '@/test/__helpers__/cometClientMock'
import { DIALOG_PASSTHROUGH_STUB } from '@/components/__tests__/__helpers__/idnodeEditorTestUtils'

const stubs = await vi.hoisted(() => import('@/test/__helpers__/gridViewTestUtils'))
vi.mock('@/api/client', () => stubs.apiClient)
vi.mock('@/api/comet', () => import('@/test/__helpers__/cometClientMock'))
vi.mock('@/composables/useToastNotify', () => stubs.toastNotify)
/* the answer to "Do you really want ...": yes, unless a test says no */
const askMock = vi.hoisted(() =>
  vi.fn<(msg: string, opts?: unknown) => Promise<boolean>>(() => Promise.resolve(true))
)
vi.mock('@/composables/useConfirmDialog', () => ({ useConfirmDialog: () => ({ ask: askMock }) }))

import BlindscanDialog from '../BlindscanDialog.vue'
import { forgetTunes, tunesByNetwork } from '../blindscan'

stubs.resetEachTest()

type Row = Record<string, unknown>

interface FakeServer {
  /* the result of `blindscan_result` by network */
  results: Record<string, Row>
  muxes: Row[]
  services: Row[]
  /* when set: an answer waits for the promise it returns */
  gate?: (ep: string, params: Row) => Promise<void> | undefined
  /* the answer of `blindscan_tune` */
  tune?: Row
}

/* a spectrum of one polarisation with one carrier at 11494 MHz */
function spectrum(state: string, carrierMhz = 11494): Row {
  return {
    state,
    time: 1764000000,
    frontend: 'DVB-S #0',
    pols: {
      H: {
        freq: [10700000, 11494000, 12750000],
        level: [0, 1500, 0],
        noise: 0,
        carriers: [{ freq: carrierMhz * 1000, bw: 27000, sr: 27500000, snr: 1500, peak: 1500 }],
      },
    },
  }
}

function server(): FakeServer {
  return {
    results: { A: spectrum('done'), B: { state: 'none' } },
    muxes: [
      {
        uuid: 'm1',
        name: '11494H',
        network_uuid: 'A',
        frequency: 11494000,
        polarisation: 'H',
        symbolrate: 27500000,
        scan_result: 1,
        enabled: 1,
        num_svc: 1,
        num_chn: 0,
      },
    ],
    services: [{ uuid: 's1', svcname: 'Das Erste HD', sid: 10301, multiplex_uuid: 'm1' }],
  }
}

function serve(s: FakeServer) {
  stubs.apiMock.mockImplementation(async (ep: string, params: Row = {}) => {
    const wait = s.gate?.(ep, params)
    if (wait) await wait
    if (ep === 'mpegts/network/blindscan_result')
      return s.results[String(params.uuid)] ?? { state: 'none' }
    if (ep === 'mpegts/mux/grid') {
      const filter = (params.filter as Array<{ value: string }> | undefined)?.[0]?.value ?? ''
      const net = filter.replace(/^\^|\$$/g, '')
      return { entries: s.muxes.filter((m) => m.network_uuid === net) }
    }
    if (ep === 'mpegts/service/grid') {
      const filter = (params.filter as Array<{ value: string }> | undefined)?.[0]?.value ?? ''
      const re = new RegExp(filter)
      return { entries: s.services.filter((x) => re.test(String(x.multiplex_uuid))) }
    }
    if (ep === 'mpegts/network/blindscan_tune') return s.tune ?? { started: true, mux: 'new1' }
    if (ep === 'mpegts/network/blindscan') return { started: true }
    return {}
  })
}

/* hold back the answers to one endpoint until released, in any order */
function hold(s: FakeServer, endpoint: string) {
  const held: Array<{ params: Row; go: () => void }> = []
  s.gate = (ep, params) =>
    ep === endpoint ? new Promise<void>((go) => held.push({ params, go })) : undefined
  return {
    held,
    release: (i = 0) => held.splice(i, 1)[0]?.go(),
    stop: () => {
      s.gate = undefined
      while (held.length) held.shift()?.go()
    },
  }
}

function calls(ep: string): Row[] {
  return stubs.apiMock.mock.calls.filter((c) => c[0] === ep).map((c) => (c[1] ?? {}) as Row)
}

async function mountDialog(s: FakeServer = server(), networkUuid = 'A', visible = true) {
  serve(s)
  const w = mount(BlindscanDialog, {
    props: { visible, networkUuid, networkName: `Net ${networkUuid}` },
    global: { plugins: [PrimeVue], stubs: { Dialog: DIALOG_PASSTHROUGH_STUB } },
  })
  await flushPromises()
  return w
}

type Wrapper = Awaited<ReturnType<typeof mountDialog>>

const status = (w: Wrapper) => w.find('.bs-status').text()

beforeEach(() => forgetTunes())
afterEach(() => {
  vi.useRealTimers()
})

describe('BlindscanDialog loads', () => {
  it('shows the spectrum of its network', async () => {
    const w = await mountDialog()
    expect(status(w)).toContain('carriers H 1, 0 without a mux')
  })

  it('keeps the curves as they came, not made reactive point by point', async () => {
    const w = await mountDialog()
    const vm = w.vm as unknown as { result: { pols: { H: { freq: number[] } } } }
    expect(vm.result.pols.H.freq).toHaveLength(3)
    expect(isReactive(vm.result.pols.H.freq)).toBe(false)
  })

  it('drops the answer for the network it showed before', async () => {
    const s = server()
    const gate = hold(s, 'mpegts/network/blindscan_result')
    serve(s)
    const w = mount(BlindscanDialog, {
      props: { visible: true, networkUuid: 'A', networkName: 'Net A' },
      global: { plugins: [PrimeVue], stubs: { Dialog: DIALOG_PASSTHROUGH_STUB } },
    })
    await flushPromises()
    await w.setProps({ networkUuid: 'B', networkName: 'Net B' })
    await flushPromises()
    expect(gate.held.map((x) => x.params.uuid)).toEqual(['A', 'B'])
    /* B first, A after it */
    gate.release(1)
    await flushPromises()
    gate.release(0)
    await flushPromises()
    expect(status(w)).toContain('No blindscan of this network yet')
    expect(w.findAll('rect.bs-found')).toHaveLength(0)
  })

  it('stops polling when it is gone, though a poll was on its way', async () => {
    const s = server()
    s.results.A = { ...spectrum('running'), slice: 1, slices: 4, run_pols: 'H' }
    vi.useFakeTimers({ toFake: ['setTimeout', 'clearTimeout'] })
    const w = await mountDialog(s)
    const gate = hold(s, 'mpegts/network/blindscan_result')
    await vi.advanceTimersByTimeAsync(1500)
    expect(gate.held).toHaveLength(1)
    w.unmount()
    gate.stop()
    await flushPromises()
    const before = calls('mpegts/network/blindscan_result').length
    await vi.advanceTimersByTimeAsync(10000)
    expect(calls('mpegts/network/blindscan_result')).toHaveLength(before)
    expect(stubs.toast.error).not.toHaveBeenCalled()
  })

  it('requests the result once more after a failure and reports the second one', async () => {
    const s = server()
    s.results.A = { ...spectrum('running'), slice: 1, slices: 4, run_pols: 'H' }
    vi.useFakeTimers({ toFake: ['setTimeout', 'clearTimeout'] })
    const w = await mountDialog(s)
    expect(status(w)).toContain('Slice 1 of 4')
    let failures = 1
    s.gate = (ep) =>
      ep === 'mpegts/network/blindscan_result' && failures-- > 0
        ? Promise.reject(new Error('connection lost'))
        : undefined
    s.results.A = spectrum('done')
    fireComet('blindscan', { uuid: 'A', state: 'done', slice: 4, slices: 4, run_pols: 'H' })
    await flushPromises()
    /* it has ended although its result is not there yet */
    expect(w.find('.bs-graph--stale').exists()).toBe(false)
    expect(status(w)).not.toContain('Slice')
    await vi.advanceTimersByTimeAsync(1500)
    expect(status(w)).toContain('carriers H 1')
    expect(stubs.toast.error).not.toHaveBeenCalled()
    /* twice in a row */
    failures = 2
    fireComet('blindscan', { uuid: 'A', state: 'done' })
    await vi.advanceTimersByTimeAsync(1500)
    expect(stubs.toast.error).toHaveBeenCalledTimes(1)
    expect(String(stubs.toast.error.mock.lastCall?.[0])).toContain('connection lost')
    expect(status(w)).toContain('carriers H 1')
  })

  it('starts no poll when it is gone before its first load came', async () => {
    const s = server()
    s.results.A = { ...spectrum('running'), slice: 1, slices: 4, run_pols: 'H' }
    const gate = hold(s, 'mpegts/network/blindscan_result')
    serve(s)
    const w = mount(BlindscanDialog, {
      props: { visible: true, networkUuid: 'A', networkName: 'Net A' },
      global: { plugins: [PrimeVue], stubs: { Dialog: DIALOG_PASSTHROUGH_STUB } },
    })
    await flushPromises()
    vi.useFakeTimers({ toFake: ['setTimeout', 'clearTimeout'] })
    w.unmount()
    gate.stop()
    await flushPromises()
    await vi.advanceTimersByTimeAsync(10000)
    expect(calls('mpegts/network/blindscan_result')).toHaveLength(1)
  })

  it('opens for another network without the services shown of the one before', async () => {
    const s = server()
    const w = await mountDialog(s)
    /* the services of the transponder shown */
    const vm = w.vm as unknown as { showMux: (u: string) => Promise<void> }
    await vm.showMux('m1')
    await flushPromises()
    expect(w.find('.bs-services').text()).toContain('Das Erste HD')
    await w.setProps({ visible: false })
    await w.setProps({ visible: true, networkUuid: 'B', networkName: 'Net B' })
    await flushPromises()
    expect(w.find('.bs-detail').exists()).toBe(false)
  })
})

describe('BlindscanDialog range', () => {
  const startButton = (w: Wrapper) =>
    w.findAll('button').find((b) => b.text().includes('Start blindscan'))
  const fields = (w: Wrapper) => w.findAll('.bs-bar input[type="number"]')

  it('starts only with a range of the band, From below To, and says why not', async () => {
    const w = await mountDialog()
    const [from, to] = fields(w)
    await from.setValue('12800')
    await to.setValue('1275')
    expect(startButton(w)?.attributes('disabled')).toBeDefined()
    expect(w.find('.bs-range-problem').text()).toBe(
      'From and To must be between 3000 and 13000 MHz'
    )
    await to.setValue('12750')
    expect(w.find('.bs-range-problem').text()).toBe('From must be below To')
    await from.setValue('')
    expect(w.find('.bs-range-problem').text()).toContain('between 3000 and 13000 MHz')
    await from.setValue('10700')
    expect(w.find('.bs-range-problem').exists()).toBe(false)
    await startButton(w)?.trigger('click')
    await flushPromises()
    expect(calls('mpegts/network/blindscan')[0]).toMatchObject({ start: 10700000, end: 12750000 })
  })

  it('starts with 3000 MHz of the band at most, as the server takes', async () => {
    const w = await mountDialog()
    const [from, to] = fields(w)
    await from.setValue('3400')
    await to.setValue('12750')
    expect(startButton(w)?.attributes('disabled')).toBeDefined()
    expect(w.find('.bs-range-problem').text()).toBe('From and To may be 3000 MHz apart at most')
    await from.setValue('10700')
    expect(w.find('.bs-range-problem').exists()).toBe(false)
  })

  it('draws the band of the default range while the one typed in is none', async () => {
    const s = server()
    s.results.A = { state: 'none' }
    const w = await mountDialog(s)
    const [from, to] = fields(w)
    await from.setValue('10000000000000000')
    await to.setValue('10000000000000002')
    const labels = w.findAll('.bs-axis text').map((x) => x.text())
    expect(labels).toContain('11000')
  })

  it('tunes only with a frequency of the band and the symbol rate and search range of the fields', async () => {
    const s = server()
    const w = await mountDialog(s)
    const vm = w.vm as unknown as {
      setPick: (f: number, p: string, fd: unknown, m: unknown) => void
    }
    vm.setPick(11494000, 'H', null, null)
    await flushPromises()
    const panel = () => w.find('.bs-pick-panel')
    const tuneButton = () =>
      panel()
        .findAll('button')
        .find((b) => b.text().includes('Tune and scan'))
    const [freq, sr, range] = panel().findAll('input[type="number"]')
    await range.setValue('5000')
    expect(tuneButton()?.attributes('disabled')).toBeDefined()
    expect(panel().find('.bs-tune-problem').text()).toBe(
      'The search range must be between 1 and 40 MHz'
    )
    await range.setValue('')
    await sr.setValue('0')
    expect(panel().find('.bs-tune-problem').text()).toContain('symbol rate')
    await sr.setValue('27500')
    await freq.setValue('114940')
    expect(panel().find('.bs-tune-problem').text()).toContain('frequency')
    await freq.setValue('11494')
    expect(panel().find('.bs-tune-problem').exists()).toBe(false)
    await tuneButton()?.trigger('click')
    await flushPromises()
    expect(calls('mpegts/network/blindscan_tune')[0]).toMatchObject({
      freq: 11494000,
      sr: 27500000,
      range: 0,
    })
  })
})

describe('BlindscanDialog pick', () => {
  type PickVm = { setPick: (f: number, p: string, fd: unknown, m: unknown) => void }
  const info = (w: Wrapper) => w.find('.bs-pick-info').text().replace(/\s+/g, ' ')

  it('says what is at the frequency and polarisation the panel has now', async () => {
    const w = await mountDialog()
    ;(w.vm as unknown as PickVm).setPick(11494000, 'H', null, null)
    await flushPromises()
    expect(info(w)).toContain('Carrier ~27500 kS/s')
    expect(info(w)).toContain('Mux 11494H (scan OK)')
    await w.find('.bs-pick-panel select').setValue('V')
    expect(info(w)).toContain('No carrier found here')
    expect(info(w)).toContain('no mux: a new one is kept only when it locks')
  })

  it('names the transponder the server tunes where no carrier was found', async () => {
    const w = await mountDialog()
    /* beside the carrier, within the band of the transponder */
    ;(w.vm as unknown as PickVm).setPick(11510000, 'H', null, null)
    await flushPromises()
    expect(info(w)).toContain('No carrier found here')
    expect(info(w)).toContain('Mux 11494H')
  })

  it('tunes with the symbol rate given once the carrier is not there', async () => {
    const s = server()
    const w = await mountDialog(s)
    const vm = w.vm as unknown as PickVm & { found: Array<{ mux: unknown }> }
    vm.setPick(11494000, 'H', vm.found[0], vm.found[0].mux)
    await flushPromises()
    const panel = w.find('.bs-pick-panel')
    const [freq, sr] = panel.findAll('input[type="number"]')
    expect(sr.attributes('disabled')).toBeDefined()
    await freq.setValue('11700')
    expect(sr.attributes('disabled')).toBeUndefined()
    await sr.setValue('22000')
    await panel
      .findAll('button')
      .find((b) => b.text().includes('Tune and scan'))
      ?.trigger('click')
    await flushPromises()
    expect(calls('mpegts/network/blindscan_tune')[0]).toMatchObject({
      freq: 11700000,
      sr: 22000000,
    })
  })

  it('shows the symbol rate of the carrier that is at the frequency now', async () => {
    const s = server()
    const h = (s.results.A as { pols: { H: { carriers: Row[] } } }).pols.H
    h.carriers.push({ freq: 11538500, bw: 2700, sr: 2000000, snr: 1500, peak: 1500 })
    const w = await mountDialog(s)
    const vm = w.vm as unknown as PickVm & { found: Array<{ mux: unknown }> }
    vm.setPick(11494000, 'H', vm.found[0], vm.found[0].mux)
    await flushPromises()
    const [freq, sr] = w.find('.bs-pick-panel').findAll('input[type="number"]')
    expect((sr.element as HTMLInputElement).value).toBe('27500')
    /* another carrier there: the field that is off shows its rate, the one the tune takes */
    await freq.setValue('11538.5')
    await flushPromises()
    expect(sr.attributes('disabled')).toBeDefined()
    expect((sr.element as HTMLInputElement).value).toBe('2000')
  })
})

describe('BlindscanDialog way', () => {
  it('offers a way only where there are two, and starts another network with any', async () => {
    const w = await mountDialog()
    const way = () =>
      w.findAll('select').find((x) => x.findAll('option').some((o) => o.text() === 'Rotor'))!
    expect(way().findAll('option').map((o) => o.attributes('disabled') !== undefined)).toEqual([
      false,
      true,
      true,
    ])
    await w.setProps({ bothWays: true })
    expect(way().findAll('option').every((o) => o.attributes('disabled') === undefined)).toBe(true)
    await way().setValue('rotor')
    await w.setProps({ networkUuid: 'B', networkName: 'Net B' })
    await flushPromises()
    expect((way().element as HTMLSelectElement).value).toBe('')
  })
})

describe('BlindscanDialog mux away', () => {
  type PickVm = { setPick: (f: number, p: string, fd: unknown, m: unknown) => void }
  const button = (w: Wrapper, cls: string) => w.find(`.bs-pick-panel .${cls}`)

  it('deletes the mux at the pick once asked, and only then', async () => {
    const w = await mountDialog()
    ;(w.vm as unknown as PickVm).setPick(11494000, 'H', null, null)
    await flushPromises()
    askMock.mockResolvedValueOnce(false)
    await button(w, 'bs-mux-delete').trigger('click')
    await flushPromises()
    expect(askMock).toHaveBeenCalledTimes(1)
    expect(String(askMock.mock.calls[0][0])).toContain('11494H')
    expect(calls('idnode/delete')).toEqual([])
    await button(w, 'bs-mux-delete').trigger('click')
    await flushPromises()
    expect(calls('idnode/delete')).toEqual([{ uuid: JSON.stringify(['m1']) }])
  })

  /* the transponder in use and a twin of it that is ignored, a little
   * beside it or at the same frequency */
  function twins(freq: number) {
    const s = server()
    s.muxes[0].num_svc = 3
    s.muxes.push({
      ...s.muxes[0],
      uuid: 'twin',
      frequency: freq,
      scan_result: 4,
      enabled: -1,
      num_svc: 0,
    })
    return s
  }
  type LaneVm = PickVm & {
    laneRects: Array<{ key: string; lane: number; x: number; w: number; mux?: { uuid: string } }>
    laneY: (i: number) => number
    pickAt: (x: number, y: number) => void
    pickMux: { uuid: string } | null
  }

  it.each([11494500, 11494000, 11493500])(
    'takes the mux in use of two over each other (the twin at %i), the other one when chosen',
    async (freq) => {
      const w = await mountDialog(twins(freq))
      const vm = w.vm as unknown as LaneVm
      const r = vm.laneRects.filter((x) => x.mux)
      /* (drawn last: on top) */
      expect(r.map((x) => x.mux!.uuid)).toEqual(['twin', 'm1'])
      const px = (Math.max(r[0].x, r[1].x) + Math.min(r[0].x + r[0].w, r[1].x + r[1].w)) / 2
      vm.pickAt(px, vm.laneY(r[0].lane) + 2)
      await flushPromises()
      expect(vm.pickMux?.uuid).toBe('m1')
      const choice = w.find('.bs-pick-mux select')
      expect(choice.findAll('option').map((o) => o.attributes('value')).sort()).toEqual(['m1', 'twin'])
      askMock.mockResolvedValueOnce(false)
      await button(w, 'bs-mux-delete').trigger('click')
      await flushPromises()
      expect(String(askMock.mock.lastCall?.[0])).toContain('3 services')
      await choice.setValue('twin')
      await button(w, 'bs-mux-delete').trigger('click')
      await flushPromises()
      expect(String(askMock.mock.lastCall?.[0])).toContain('0 services')
      expect(calls('idnode/delete')).toEqual([{ uuid: JSON.stringify(['twin']) }])
    }
  )

  it('tunes the mux selected in the panel to the carrier that was found', async () => {
    /* the carrier was found closer to the ignored twin than to the active transponder */
    const s = twins(11493500)
    ;(s.results.A as { pols: { H: { carriers: Row[] } } }).pols.H.carriers[0].freq = 11493600
    const w = await mountDialog(s)
    const vm = w.vm as unknown as LaneVm & { found: Array<{ mux: unknown }> }
    vm.setPick(11493600, 'H', vm.found[0], vm.found[0].mux)
    await flushPromises()
    const panel = w.find('.bs-pick-panel')
    const freq = panel.find('input[type="number"]')
    expect(vm.pickMux?.uuid).toBe('twin')
    expect((freq.element as HTMLInputElement).value).toBe('11493.6')
    await w.find('.bs-pick-mux select').setValue('m1')
    expect(vm.pickMux?.uuid).toBe('m1')
    /* (the frequency of the mux may be outdated: the pick stays) */
    expect((freq.element as HTMLInputElement).value).toBe('11493.6')
    await panel
      .findAll('button')
      .find((b) => b.text().includes('Tune and scan'))
      ?.trigger('click')
    await flushPromises()
    /* the selected mux is named by its uuid, so the server tunes that one
     * and not the twin at nearly the same frequency; the fields go with it */
    expect(calls('mpegts/network/blindscan_tune')).toHaveLength(1)
    const tuned = calls('mpegts/network/blindscan_tune')[0]
    expect(tuned).toMatchObject({ mux: 'm1', freq: 11493600, pol: 'H', sr: 27500000 })
  })

  it('uses the symbol rate of the mux selected in the panel if there is no carrier', async () => {
    const s = twins(11495000)
    s.muxes[1].symbolrate = 2000000
    ;(s.results.A as { pols: { H: { carriers: Row[] } } }).pols.H.carriers = []
    const w = await mountDialog(s)
    const vm = w.vm as unknown as LaneVm
    vm.setPick(11494000, 'H', null, { uuid: 'm1', sr: 27500000 })
    await flushPromises()
    await w.find('.bs-pick-mux select').setValue('twin')
    expect(vm.pickMux?.uuid).toBe('twin')
    await w
      .find('.bs-pick-panel')
      .findAll('button')
      .find((b) => b.text().includes('Tune and scan'))
      ?.trigger('click')
    await flushPromises()
    expect(calls('mpegts/network/blindscan_tune')[0]).toMatchObject({
      mux: 'twin',
      freq: 11495000,
      pol: 'H',
      sr: 2000000,
    })
  })

  it('tunes the mux of a carrier where the carrier is, not where the mux has it', async () => {
    /* the transponder is outdated: its carrier was found 6 MHz above it */
    const s = server()
    ;(s.results.A as { pols: { H: { carriers: Row[] } } }).pols.H.carriers[0].freq = 11500000
    const w = await mountDialog(s)
    const vm = w.vm as unknown as LaneVm & { found: Array<{ mux: unknown }> }
    vm.setPick(11500000, 'H', vm.found[0], { uuid: 'm1', sr: 27500000 })
    await flushPromises()
    await w
      .find('.bs-pick-panel')
      .findAll('button')
      .find((b) => b.text().includes('Tune and scan'))
      ?.trigger('click')
    await flushPromises()
    expect(calls('mpegts/network/blindscan_tune')[0]).toMatchObject({
      mux: 'm1',
      freq: 11500000,
      pol: 'H',
      sr: 27500000,
    })
  })

  it('tunes a bare carrier with no transponder by the values of the fields', async () => {
    const s = server()
    const w = await mountDialog(s)
    const vm = w.vm as unknown as {
      setPick: (f: number, p: string, fd: unknown, m: unknown) => void
    }
    /* a place with no mux: the pick carries no mux, so the frequency,
     * polarisation and symbol rate typed in are sent, not a uuid */
    vm.setPick(11700000, 'H', null, null)
    await flushPromises()
    const panel = w.find('.bs-pick-panel')
    const [, sr] = panel.findAll('input[type="number"]')
    await sr.setValue('22000')
    await panel
      .findAll('button')
      .find((b) => b.text().includes('Tune and scan'))
      ?.trigger('click')
    await flushPromises()
    const tuned = calls('mpegts/network/blindscan_tune')[0]
    expect(tuned).toMatchObject({ freq: 11700000, pol: 'H', sr: 22000000 })
    expect(tuned).not.toHaveProperty('mux')
  })

  it('the mux picked is that of the place it was picked at', async () => {
    const s = twins(11494500)
    s.muxes.push({ ...s.muxes[0], uuid: 'm2', name: '11538H', frequency: 11538000 })
    const w = await mountDialog(s)
    const vm = w.vm as unknown as LaneVm
    vm.setPick(11494500, 'H', null, { uuid: 'twin', sr: 27500000 })
    await flushPromises()
    expect(vm.pickMux?.uuid).toBe('twin')
    await w.find('.bs-pick-panel input[type="number"]').setValue('11538')
    await flushPromises()
    expect(vm.pickMux?.uuid).toBe('m2')
    expect(w.find('.bs-pick-mux').exists()).toBe(false)
  })

  it('asks before it ignores a mux that has services', async () => {
    const w = await mountDialog()
    ;(w.vm as unknown as PickVm).setPick(11494000, 'H', null, null)
    await flushPromises()
    askMock.mockClear()
    askMock.mockResolvedValueOnce(false)
    await button(w, 'bs-mux-ignore').trigger('click')
    await flushPromises()
    expect(String(askMock.mock.calls[0][0])).toContain('11494H')
    expect(calls('idnode/save')).toEqual([])
    await button(w, 'bs-mux-ignore').trigger('click')
    await flushPromises()
    expect(calls('idnode/save')).toHaveLength(1)
  })

  it('ignores a mux without services at the pick without asking, and offers it no more once ignored', async () => {
    const s = server()
    s.muxes[0].num_svc = 0
    const w = await mountDialog(s)
    ;(w.vm as unknown as PickVm).setPick(11494000, 'H', null, null)
    await flushPromises()
    askMock.mockClear()
    await button(w, 'bs-mux-ignore').trigger('click')
    await flushPromises()
    expect(askMock).not.toHaveBeenCalled()
    expect(calls('idnode/save')).toEqual([{ node: JSON.stringify({ uuid: 'm1', enabled: -1 }) }])
    /* the change comes back as a message of the mux: the lanes load again */
    s.muxes[0].enabled = -1
    vi.useFakeTimers()
    fireComet('mpegts_mux', { change: ['m1'] })
    await vi.advanceTimersByTimeAsync(1500)
    await flushPromises()
    expect(button(w, 'bs-mux-ignore').exists()).toBe(false)
    expect(button(w, 'bs-mux-delete').exists()).toBe(true)
  })

  it('offers neither where no mux is', async () => {
    const w = await mountDialog()
    ;(w.vm as unknown as PickVm).setPick(12000000, 'V', null, null)
    await flushPromises()
    expect(button(w, 'bs-mux-delete').exists()).toBe(false)
    expect(button(w, 'bs-mux-ignore').exists()).toBe(false)
  })
})

describe('BlindscanDialog zoom', () => {
  /* a pointer on the graph: the svg is as wide as its view box here */
  function at(w: Wrapper) {
    const svg = w.find('svg.bs-graph')
    const el = svg.element as SVGSVGElement
    el.getBoundingClientRect = () => ({ left: 0, top: 0, width: 1000, height: 400 }) as DOMRect
    const ev = (type: string, x: number) => svg.trigger(type, { clientX: x, clientY: 100 })
    return { svg, ev }
  }

  it('a pointer move renders the cursor and the hint, not the dialog', async () => {
    const w = await mountDialog()
    const { ev } = at(w)
    /* (the renders of its content: the slot of the Dialog, rendered by it) */
    const slotOwner = w.findComponent(DIALOG_PASSTHROUGH_STUB)
    const inst = (slotOwner.vm as unknown as { $: { render: (...a: unknown[]) => unknown } }).$
    const render = inst.render
    let renders = 0
    inst.render = function (this: unknown, ...a: unknown[]) {
      renders++
      return render.apply(this, a)
    }
    await ev('pointermove', 500)
    await ev('pointermove', 520)
    expect(w.find('.bs-hint').text()).toMatch(/MHz {2}H \d/)
    expect(w.find('line.bs-cursor').attributes('x1')).toBe('520')
    expect(renders).toBe(0)
    await ev('pointerleave', 520)
    expect(w.find('line.bs-cursor').exists()).toBe(false)
    expect(w.find('.bs-hint').text()).toContain('Drag to zoom')
    /* a drag: its rectangle follows the pointer */
    await ev('pointerdown', 300)
    await ev('pointermove', 400)
    expect(w.find('rect.bs-drag').attributes('width')).toBe('100')
  })

  it('a double click shows all and leaves the pick as it was before it', async () => {
    const w = await mountDialog()
    const { ev } = at(w)
    /* zoomed by a drag */
    await ev('pointerdown', 100)
    await ev('pointerup', 600)
    expect(w.findAll('button').some((b) => b.text().includes('Show all'))).toBe(true)
    /* a pick by a click, a while ago */
    await ev('pointerdown', 300)
    await ev('pointerup', 300)
    const picked = w.find('.bs-pick-panel input').element as HTMLInputElement
    const before = picked.value
    ;(w.vm as unknown as { lastClick: { at: number } }).lastClick.at -= 1000
    /* a double click elsewhere */
    await ev('pointerdown', 700)
    await ev('pointerup', 700)
    await ev('pointerdown', 700)
    await ev('pointerup', 700)
    await ev('dblclick', 700)
    expect(w.findAll('button').some((b) => b.text().includes('Show all'))).toBe(false)
    expect((w.find('.bs-pick-panel input').element as HTMLInputElement).value).toBe(before)
  })
})

describe('BlindscanDialog without a pointer', () => {
  it('opens the pick panel to type a frequency in, and at a carrier of the list of the new ones', async () => {
    const s = server()
    s.results.A = spectrum('done', 11600)
    const w = await mountDialog(s)
    expect(w.find('.bs-pick-panel').exists()).toBe(false)
    await w
      .findAll('button')
      .find((b) => b.text().includes('Tune at a frequency'))
      ?.trigger('click')
    await flushPromises()
    const freq = () => (w.find('.bs-pick-panel input').element as HTMLInputElement).value
    expect(freq()).toBe('11725')
    const list = w.find('details.bs-new-carriers')
    expect(list.find('summary').text()).toBe('1 carrier without a mux')
    ;(list.element as HTMLDetailsElement).open = true
    await list.trigger('toggle')
    const pickIt = list.find('button.bs-link')
    expect(pickIt.text()).toContain('11600.000 MHz H')
    await pickIt.trigger('click')
    await flushPromises()
    expect(freq()).toBe('11600')
    expect(w.find('.bs-pick-info').text()).toContain('Carrier ~27500 kS/s')
  })
})

describe('BlindscanDialog detail', () => {
  it('heads a mux with its tuning and scan result as the tree writes them', async () => {
    const s = server()
    Object.assign(s.muxes[0], {
      delsys: 'DVB-S2',
      modulation: 'PSK/8',
      fec: '2/3',
      matype: '0xF2 (single stream, TS)',
      stream_id: -1,
      scan_result: 2,
      scan_lock: 2,
    })
    s.services = [
      {
        uuid: 's10',
        svcname: 'Service 10',
        sid: 10,
        multiplex_uuid: 'm1',
        kind: 'Radio',
        dvb_servicetype: 0,
      },
      {
        uuid: 's9',
        svcname: 'Service 9',
        sid: 9,
        multiplex_uuid: 'm1',
        kind: 'HDTV',
        dvb_servicetype: 0x19,
      },
    ]
    const w = await mountDialog(s)
    const vm = w.vm as unknown as { showMux: (u: string) => Promise<void> }
    await vm.showMux('m1')
    await flushPromises()
    expect(w.find('.bs-detail-head .bs-muted').text()).toBe(
      'DVB-S2 · 8PSK 2/3 · SR 27500 · single stream, TS · LOCKED · 1 service, 0 channels'
    )
    const rows = w
      .findAll('.bs-services tbody tr')
      .map((tr) => tr.findAll('td').map((td) => td.text()))
    expect(rows.map((r) => [r[0], r[1]])).toEqual([
      ['Service 9', 'HD TV'],
      ['Service 10', 'Radio'],
    ])
  })
})

describe('BlindscanDialog live', () => {
  it('loads its muxes again for a change of one of them or a new one, not of others', async () => {
    vi.useFakeTimers({ toFake: ['setTimeout', 'clearTimeout'] })
    await mountDialog()
    const grids = () => calls('mpegts/mux/grid').length
    const before = grids()
    fireComet('mpegts_mux', { change: ['elsewhere'] })
    await vi.advanceTimersByTimeAsync(1500)
    expect(grids()).toBe(before)
    fireComet('mpegts_mux', { change: ['m1'] })
    fireComet('mpegts_mux', { change: ['m1'] })
    await vi.advanceTimersByTimeAsync(1500)
    expect(grids()).toBe(before + 1)
    fireComet('mpegts_mux', { create: ['n9'] })
    await vi.advanceTimersByTimeAsync(1500)
    expect(grids()).toBe(before + 2)
  })

  it('asks for the services of a mux and its sub-muxes at once', async () => {
    const s = server()
    s.muxes.push({
      uuid: 'sub1',
      name: '11494H ISI 5',
      network_uuid: 'A',
      parent: 'm1',
      chain: 'bbf-ts stream=5',
    })
    s.services.push({ uuid: 's5', svcname: 'In ISI 5', sid: 5, multiplex_uuid: 'sub1' })
    const w = await mountDialog(s)
    await (w.vm as unknown as { showMux: (u: string) => Promise<void> }).showMux('m1')
    await flushPromises()
    const asked = calls('mpegts/service/grid')
    expect(asked).toHaveLength(1)
    expect(asked[0].filter).toEqual([
      { type: 'string', field: 'multiplex_uuid', value: '^(m1|sub1)$' },
    ])
    expect(w.find('.bs-services').text()).toContain('In ISI 5')
  })

  it('after a tune of its network: its muxes with the changes, then the detail, and no extra load of the tree', async () => {
    vi.useFakeTimers({ toFake: ['setTimeout', 'clearTimeout'] })
    const s = server()
    const w = await mountDialog(s)
    await (w.vm as unknown as { showMux: (u: string) => Promise<void> }).showMux('m1')
    await flushPromises()
    const services = () => calls('mpegts/service/grid').length
    const before = services()
    fireComet('blindscan', {
      uuid: 'A',
      mux: 'm1',
      result: 'ok',
      freq: 11494000,
      pol: 'H',
      sr: 27500000,
    })
    fireComet('mpegts_mux', { change: ['m1'] })
    await vi.advanceTimersByTimeAsync(1500)
    await flushPromises()
    expect(services()).toBe(before + 1)
    expect(w.emitted('changed')).toBeUndefined()
  })
})

describe('BlindscanDialog lanes', () => {
  it('draws a transponder by how its last scan went, OK in part as OK', async () => {
    const s = server()
    s.muxes = [
      {
        uuid: 'p',
        name: '11494H',
        network_uuid: 'A',
        frequency: 11494000,
        polarisation: 'H',
        symbolrate: 27500000,
        scan_result: 3,
        enabled: 1,
      },
      {
        uuid: 'l',
        name: '11600H',
        network_uuid: 'A',
        frequency: 11600000,
        polarisation: 'H',
        symbolrate: 27500000,
        scan_result: 2,
        scan_lock: 2,
        enabled: 1,
      },
      {
        uuid: 'i',
        name: '11700H',
        network_uuid: 'A',
        frequency: 11700000,
        polarisation: 'H',
        symbolrate: 27500000,
        scan_result: 4,
        enabled: 1,
      },
    ]
    const w = await mountDialog(s)
    const rects = w.findAll('rect.bs-mux')
    expect(rects.map((r) => r.classes().find((c) => c.startsWith('bs-mux--')))).toEqual([
      'bs-mux--ok',
      'bs-mux--locked',
      'bs-mux--ignore',
    ])
    expect(rects.map((r) => r.find('title').text().split(' · ').pop())).toEqual([
      'scan OK (partial)',
      'locked, but the scan got no data',
      'scan ignored',
    ])
  })
})

describe('BlindscanDialog tunes', () => {
  it('keeps a tune by the network it was asked for in', async () => {
    const s = server()
    const w = await mountDialog(s)
    /* pick the carrier: its rectangle in the lane of the carriers found */
    const vm = w.vm as unknown as {
      setPick: (f: number, p: string, fd: unknown, m: unknown) => void
    }
    expect(typeof vm.setPick).toBe('function')
    vm.setPick(11494000, 'H', null, null)
    await flushPromises()
    const gate = hold(s, 'mpegts/network/blindscan_tune')
    const tune = w.findAll('button').find((b) => b.text().includes('Tune and scan'))
    await tune?.trigger('click')
    await w.setProps({ networkUuid: 'B', networkName: 'Net B' })
    gate.stop()
    await flushPromises()
    expect(Object.keys(tunesByNetwork.A ?? {})).toEqual(['new1'])
    expect(tunesByNetwork.B).toBeUndefined()
    expect(w.emitted('changed')).toBeUndefined()
  })

  it('takes the services of the mux asked for last', async () => {
    const s = server()
    s.muxes.push({
      uuid: 'm2',
      name: '11523H',
      network_uuid: 'A',
      frequency: 11523000,
      polarisation: 'H',
      symbolrate: 22000000,
      scan_result: 1,
      enabled: 1,
    })
    s.services.push({ uuid: 's2', svcname: 'ZDF HD', sid: 11110, multiplex_uuid: 'm2' })
    const w = await mountDialog(s)
    const vm = w.vm as unknown as { showMux: (u: string) => Promise<void> }
    const gate = hold(s, 'mpegts/service/grid')
    void vm.showMux('m1')
    void vm.showMux('m2')
    await flushPromises()
    /* the answer for m2 first, then the one for m1 */
    gate.release(1)
    await flushPromises()
    gate.release(0)
    await flushPromises()
    expect(w.find('.bs-services').text()).toContain('ZDF HD')
    expect(w.find('.bs-services').text()).not.toContain('Das Erste HD')
  })

  it('a tune result of another network is kept, the muxes shown do not load again', async () => {
    const w = await mountDialog()
    const before = calls('mpegts/mux/grid').length
    fireComet('blindscan', {
      uuid: 'B',
      mux: 'x1',
      state: 'tuning',
      freq: 12000000,
      pol: 'V',
      sr: 27500000,
    })
    await flushPromises()
    expect(tunesByNetwork.B?.x1?.state).toBe('scanning')
    expect(calls('mpegts/mux/grid')).toHaveLength(before)
    expect(w.findAll('.bs-tunes li')).toHaveLength(0)
  })

  it('keeps what a tune got while its view was left', async () => {
    const s = server()
    let w = await mountDialog(s)
    fireComet('blindscan', {
      uuid: 'A',
      mux: 'n1',
      state: 'tuning',
      freq: 11538000,
      pol: 'H',
      sr: 22000000,
    })
    w.unmount()
    fireComet('blindscan', {
      uuid: 'A',
      mux: 'n1',
      result: 'fail',
      freq: 11538000,
      pol: 'H',
      sr: 22000000,
      deleted: true,
    })
    expect(tunesByNetwork.A?.n1?.state).toBe('fail')
    w = await mountDialog(s)
    expect(w.find('.bs-tunes').text()).toContain('11538.000 MHz H: no lock on the carrier')
    expect(w.find('.bs-tunes-head').text()).toContain('0 running')
  })

  it('settles the tunes whose last word never came by their muxes when it opens', async () => {
    const s = server()
    s.muxes.push({
      uuid: 'm3',
      name: '11600H',
      network_uuid: 'A',
      frequency: 11600000,
      polarisation: 'H',
      symbolrate: 22000000,
      scan_result: 0,
      scan_state: 1,
      enabled: 1,
    })
    const scanning = (freq: number) => ({
      reqFreq: freq,
      freq,
      pol: 'H' as const,
      state: 'scanning' as const,
      text: 'Scanning',
    })
    tunesByNetwork.A = { m1: scanning(11494000), m3: scanning(11600000), gone: scanning(11700000) }
    const w = await mountDialog(s)
    /* ended: by the scan result; still queued: running; gone: not known */
    expect(tunesByNetwork.A.m1).toMatchObject({ state: 'ok', mux: 'm1' })
    expect(tunesByNetwork.A.m1.text).toBe('11494.000 MHz H: the scan has ended: OK')
    expect(tunesByNetwork.A.m3.state).toBe('scanning')
    expect(tunesByNetwork.A.gone.state).toBe('unknown')
    expect(w.find('.bs-tunes').text()).toContain(
      '11700.000 MHz H: ended, how is not known - the mux is gone'
    )
  })

  it('leaves the tunes as they are when its muxes did not load', async () => {
    const s = server()
    s.gate = (ep) => (ep === 'mpegts/mux/grid' ? Promise.reject(new Error('gone')) : undefined)
    tunesByNetwork.A = {
      m1: { reqFreq: 11494000, freq: 11494000, pol: 'H', state: 'scanning', text: 'Scanning' },
    }
    await mountDialog(s)
    /* no rows of a load that failed: not "the mux is gone" */
    expect(tunesByNetwork.A.m1.state).toBe('scanning')
    delete tunesByNetwork.A
  })
})
