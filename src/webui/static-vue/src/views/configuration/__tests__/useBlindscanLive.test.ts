// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Tvheadend contributors

/*
 * The live view of a blindscan: its course (useBlindscanLive) and what the
 * page makes of the sweeps (BlindscanLive.vue).
 */
import { beforeEach, describe, expect, it, vi } from 'vitest'
import { flushPromises, mount, type VueWrapper } from '@vue/test-utils'
import PrimeVue from 'primevue/config'
import { fireComet } from '@/test/__helpers__/cometClientMock'

const stubs = await vi.hoisted(() => import('@/test/__helpers__/gridViewTestUtils'))
vi.mock('@/api/client', () => stubs.apiClient)
vi.mock('@/api/comet', () => import('@/test/__helpers__/cometClientMock'))

import BlindscanLive from '../BlindscanLive.vue'
import type { BlindscanPol, Pol } from '../blindscan'

stubs.resetEachTest()

const LIVE = 'mpegts/network/blindscan_live'
const STOP = 'mpegts/network/blindscan_stop'
const calls = (ep: string) => stubs.apiMock.mock.calls.filter((c) => c[0] === ep)
const button = (w: VueWrapper, label: string) => w.findAll('button').find((b) => b.text() === label)
const click = async (w: VueWrapper, label: string) => {
  await button(w, label)!.trigger('click')
  await flushPromises()
}
const status = (w: VueWrapper) => w.find('.bsl-status').text()

/* the server: a run each time it is asked while none runs */
let run = 0
let answers: ((r: unknown) => void)[] = []
function server(o: { hold?: boolean; live?: (n: number) => unknown } = {}) {
  run = 0
  answers = []
  stubs.apiMock.mockImplementation((ep: string) => {
    if (ep !== LIVE) return Promise.resolve({})
    const r = o.live?.(calls(LIVE).length) ?? { started: true, run: run || ++run, path: 'fixed' }
    if (!o.hold) return Promise.resolve(r)
    return new Promise((resolve) => answers.push(() => resolve(r)))
  })
}

async function open(props: Record<string, unknown> = {}) {
  const w = mount(BlindscanLive, {
    props: {
      networkUuid: 'A',
      freqMhz: 11494,
      pol: 'H' as Pol,
      srHz: 4000000,
      path: '' as const,
      references: null,
      ...props,
    },
    global: { plugins: [PrimeVue] },
  })
  await w.findAll('select')[0].setValue('20')
  return w
}

/* a sweep of the window 11484 to 11504: noise at 0 dB, a carrier above it */
function sweep(o: Record<string, unknown> = {}, height = 15) {
  const freq: number[] = []
  const level: number[] = []
  for (let f = 11484000; f <= 11504000; f += 100) {
    freq.push(f)
    level.push(f > 11492000 && f < 11496000 ? height * 100 : 0)
  }
  const m = { uuid: 'A', state: 'running', center: 11494000, span: 20000, pol: 'H', run: 1 }
  fireComet('blindscan_live', { ...m, freq, level, ms: 400, frontend: 'T', ...o })
}
const end = (state: string, n: number, error?: string) =>
  fireComet('blindscan_live', { uuid: 'A', state, run: n, error })

describe('BlindscanLive, its course', () => {
  beforeEach(() => vi.useFakeTimers())

  it('asks again while it runs, and stops its run', async () => {
    server()
    const w = await open()
    await click(w, 'Start')
    await vi.advanceTimersByTimeAsync(15000)
    expect(calls(LIVE)).toHaveLength(4)
    await click(w, 'Stop')
    expect(calls(STOP)).toEqual([[STOP, { uuid: 'A', run: 1 }]])
    await vi.advanceTimersByTimeAsync(60000)
    expect(calls(LIVE)).toHaveLength(4)
    expect(status(w)).toBe('Stopped')
    w.unmount()
  })

  it('Start after Stop waits for the end of the run before, whose end is not its own', async () => {
    server({
      live: (n) =>
        n === 1
          ? { started: true, run: 1 }
          : n < 5
            ? { started: false, ending: true, error: 'not ended' }
            : { started: true, run: 2 },
    })
    const w = await open()
    await click(w, 'Start')
    await click(w, 'Stop')
    await click(w, 'Start')
    await vi.advanceTimersByTimeAsync(400)
    end('cancelled', 1)
    expect(button(w, 'Stop')).toBeTruthy()
    await vi.advanceTimersByTimeAsync(1000)
    expect(calls(LIVE)).toHaveLength(5)
    sweep({ run: 2 })
    await flushPromises()
    expect(status(w)).toContain('400 ms')
    sweep({ run: 1, ms: 700 })
    await flushPromises()
    expect(status(w)).toContain('400 ms')
    end('failed', 2, 'gone')
    await flushPromises()
    expect(status(w)).toBe('Failed: gone')
    expect(button(w, 'Start')).toBeTruthy()
    w.unmount()
  })

  it('takes a narrower window when the tuner cannot fill the one asked for', async () => {
    server({ live: () => ({ started: true, run: 1, path: 'fixed', span_max: 45000 }) })
    const w = await open()
    const width = w.findAll('select')[0]
    const widths = () => width.findAll('option').map((o) => o.text())
    expect(widths()).toEqual(['10', '20', '40', '60', '100', '200'])
    await width.setValue('100')
    await click(w, 'Start')
    await vi.advanceTimersByTimeAsync(400)
    expect(widths()).toEqual(['10', '20', '40'])
    expect(calls(LIVE).map((c) => (c[1] as { span: number }).span)).toEqual([100000, 40000])
    w.unmount()
  })

  it('a start answered after the stop: its run is stopped, nothing asks again', async () => {
    server({ hold: true })
    const w = await open()
    await click(w, 'Start')
    await click(w, 'Stop')
    expect(calls(STOP)).toHaveLength(0)
    answers[0](null)
    await flushPromises()
    expect(calls(STOP)).toEqual([[STOP, { uuid: 'A', run: 1 }]])
    await vi.advanceTimersByTimeAsync(60000)
    expect(calls(LIVE)).toHaveLength(1)
    w.unmount()
  })

  it('closed before the start is answered: the run is stopped', async () => {
    server({ hold: true })
    const w = await open()
    await click(w, 'Start')
    w.unmount()
    answers[0](null)
    await flushPromises()
    expect(calls(STOP)).toEqual([[STOP, { uuid: 'A', run: 1 }]])
  })

  it('an ask of the run before answered late does not bring that run back', async () => {
    server({ hold: true })
    const w = await open()
    await click(w, 'Start')
    answers[0](null)
    await flushPromises()
    await vi.advanceTimersByTimeAsync(5000)
    await click(w, 'Stop')
    run = 2
    await click(w, 'Start')
    answers[1](null) /* (run 1) */
    await flushPromises()
    end('cancelled', 1)
    expect(button(w, 'Stop')).toBeTruthy()
    answers[2](null)
    await flushPromises()
    sweep({ run: 2 })
    await flushPromises()
    expect(status(w)).toContain('400 ms')
    w.unmount()
  })

  it('a second tuner that does not go is told beside it, the view goes on', async () => {
    server({
      live: (n) => ({
        started: true,
        run: 1,
        ...(n === 2 ? { lock_error: 'no second tuner' } : {}),
      }),
    })
    const w = await open()
    await click(w, 'Start')
    await click(w, 'Lock on a second tuner')
    expect(w.text()).toContain('no second tuner')
    expect(button(w, 'Stop')).toBeTruthy()
    await vi.advanceTimersByTimeAsync(10000)
    expect(calls(LIVE)).toHaveLength(4)
    sweep()
    await flushPromises()
    expect(status(w)).toContain('400 ms')
    expect(w.text()).toContain('no second tuner')
    await click(w, 'Lock again').catch(() => click(w, 'Lock on a second tuner'))
    expect(w.text()).not.toContain('no second tuner')
    w.unmount()
  })

  it('a start that does not get to the server: Start again', async () => {
    stubs.apiMock.mockRejectedValue(new Error('offline'))
    const w = await open()
    await click(w, 'Start')
    expect(button(w, 'Start')).toBeTruthy()
    expect(status(w)).toContain('offline')
    w.unmount()
  })

  it('an ask that does not get there: red until the next sweep', async () => {
    server()
    const w = await open()
    await click(w, 'Start')
    stubs.apiMock.mockRejectedValueOnce(new Error('offline'))
    await vi.advanceTimersByTimeAsync(5000)
    expect(w.find('.bsl-status').classes()).toContain('bsl-status--err')
    sweep()
    await flushPromises()
    expect(w.find('.bsl-status').classes()).not.toContain('bsl-status--err')
    w.unmount()
  })
})

describe('BlindscanLive, its readings', () => {
  const best = (w: VueWrapper) => /best ([-\d.]+|–)/.exec(w.text())?.[1]
  const floorOf = (level: number, path?: 'fixed' | 'rotor'): BlindscanPol => ({
    freq: [11484000, 11504000],
    level: [level, level],
    floor_freq: [11484000, 11504000],
    floor: [level, level],
    path,
  })

  it('a sweep of the polarisation before is not of this window', async () => {
    server()
    const w = await open()
    await click(w, 'Start')
    sweep()
    await flushPromises()
    expect(best(w)).toBe('15.0')
    await w.findAll('select')[1].setValue('V')
    sweep({ pol: 'H' })
    await flushPromises()
    expect(best(w)).toBe('–')
    sweep({ pol: 'V' }, 3)
    await flushPromises()
    expect(best(w)).toBe('3.0')
    w.unmount()
  })

  /* the best C/N shown for the second tuner, and the lock a sweep message carries */
  const bestCnr = (w: VueWrapper) => /best ([-\d.]+ dB|–) · level/.exec(w.text())?.[1]
  const second = (state: string, cnr?: number, freq = 11494000) => ({
    lock: { tuner: 'T2', state, freq, sr: 4000000, cnr },
  })

  it('ignores the second tuner readings of sweeps from the previous polarisation', async () => {
    server()
    const w = await open()
    await click(w, 'Start')
    sweep(second('locked', 1240))
    await flushPromises()
    expect(bestCnr(w)).toBe('12.4 dB')
    await w.findAll('select')[1].setValue('V')
    expect(bestCnr(w)).toBe('–')
    /* the server still sweeps H until it has picked up the new window */
    sweep({ pol: 'H', ...second('locked', 1240) })
    await flushPromises()
    expect(bestCnr(w)).toBe('–')
    sweep({ pol: 'V', ...second('searching') })
    sweep({ pol: 'V', ...second('locked', 910) })
    await flushPromises()
    expect(bestCnr(w)).toBe('9.1 dB')
    w.unmount()
  })

  it('restarts the best C/N of the second tuner when it locks to another carrier', async () => {
    server()
    const w = await open()
    await click(w, 'Start')
    sweep(second('locked', 1240))
    await flushPromises()
    expect(bestCnr(w)).toBe('12.4 dB')
    await w.findAll('.bsl-bar--lock input')[0].setValue('11500')
    await click(w, 'Lock again')
    expect(calls(LIVE)[1][1]).toMatchObject({ lock: 1, lock_freq: 11500000, lock_sr: 4000000 })
    /* a sweep that was already in flight still reports the previous carrier */
    sweep(second('locked', 1240))
    sweep(second('locked', 600, 11500000))
    await flushPromises()
    expect(bestCnr(w)).toBe('6.0 dB')
    sweep(second('locked', 550, 11500000))
    await flushPromises()
    expect(bestCnr(w)).toBe('6.0 dB')
    w.unmount()
  })

  it('the floor of the last blindscan: of the polarisation shown', async () => {
    server()
    const w = await open({ references: { H: floorOf(-200), V: floorOf(-500) } })
    await click(w, 'Start')
    sweep()
    await flushPromises()
    expect(best(w)).toBe('17.0')
    await w.findAll('select')[1].setValue('V')
    sweep({ pol: 'V' })
    await flushPromises()
    expect(best(w)).toBe('20.0')
    w.unmount()
  })

  it('... and of the way of the live view only', async () => {
    server({ live: () => ({ started: true, run: 1, path: 'rotor' }) })
    const w = await open({ references: { H: floorOf(-200, 'fixed') } })
    await click(w, 'Start')
    sweep()
    await flushPromises()
    expect(best(w)).toBe('15.0')
    expect(w.text()).toContain('floor: 10 % of the window')
    w.unmount()
  })
})
