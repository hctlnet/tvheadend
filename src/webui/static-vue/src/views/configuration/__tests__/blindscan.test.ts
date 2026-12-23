// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Tvheadend contributors

import { describe, expect, it } from 'vitest'
import {
  aboveFloor,
  contentLines,
  esn0FromAbove,
  sweepFloor,
  rateText,
  stageFinds,
  subMuxesOf,
  tableNames,
  decimate,
  graphMuxes,
  interpolate,
  levelAt,
  levelRange,
  matypeField,
  matypeText,
  muxOfCarrier,
  muxScan,
  muxWidth,
  polSelOf,
  polSide,
  setTune,
  settleTunes,
  ticks,
  TUNES_MAX,
  triedAt,
  tuneEnded,
  tunesByNetwork,
  type TuneState,
} from '../blindscan'
import type { MuxRow } from '../muxTree'

describe('graphMuxes', () => {
  it('keeps the transponders, sorted, circular as H/V', () => {
    const rows: MuxRow[] = [
      {
        uuid: 'b',
        frequency: 12000000,
        polarisation: 'V',
        symbolrate: 27500000,
        scan_result: 1,
        enabled: 1,
        name: '12000V',
      },
      { uuid: 'a', frequency: 11000000, polarisation: 'L', symbolrate: 22000000, name: '11000L' },
      { uuid: 's', frequency: 12000000, polarisation: 'V', parent: 'b', name: 'ISI 1' },
      { uuid: 'i', name: 'IPTV' },
    ]
    const m = graphMuxes(rows)
    expect(m.map((x) => [x.uuid, x.pol])).toEqual([
      ['a', 'H'],
      ['b', 'V'],
    ])
    expect(m[0].enabled).toBe(1)
    expect(m[1].scanResult).toBe(1)
  })

  it('how the last scan went: OK in part is OK, a lock without data is no failure', () => {
    const scans = graphMuxes([
      { uuid: 'ok', frequency: 11000000, polarisation: 'H', scan_result: 1 },
      { uuid: 'part', frequency: 11100000, polarisation: 'H', scan_result: 3 },
      { uuid: 'locked', frequency: 11200000, polarisation: 'H', scan_result: 2, scan_lock: 2 },
      { uuid: 'fail', frequency: 11300000, polarisation: 'H', scan_result: 2, scan_lock: 1 },
      { uuid: 'ignore', frequency: 11400000, polarisation: 'H', scan_result: 4 },
      { uuid: 'none', frequency: 11500000, polarisation: 'H' },
    ]).map((m) => [m.uuid, muxScan(m)])
    expect(scans).toEqual([
      ['ok', 'ok'],
      ['part', 'ok'],
      ['locked', 'locked'],
      ['fail', 'fail'],
      ['ignore', 'ignore'],
      ['none', 'none'],
    ])
  })
})

describe('muxOfCarrier', () => {
  const muxes = graphMuxes([
    { uuid: 'm1', frequency: 11461000, polarisation: 'H', symbolrate: 5780000 },
    { uuid: 'm2', frequency: 12535500, polarisation: 'H', symbolrate: 35294000 },
    { uuid: 'm3', frequency: 12535500, polarisation: 'V', symbolrate: 35294000 },
  ])
  const c = (freq: number, sr: number) => ({
    freq,
    sr,
    bw: (sr * 1.35) / 1000,
    snr: 900,
    peak: -5000,
  })

  it('finds the transponder within a quarter of the symbol rate', () => {
    expect(muxOfCarrier(c(11461063, 4315000), 'H', muxes)?.uuid).toBe('m1')
    expect(muxOfCarrier(c(12534201, 23926000), 'H', muxes)?.uuid).toBe('m2')
  })
  it('not on the other polarisation, not too far away', () => {
    expect(muxOfCarrier(c(11461063, 4315000), 'V', muxes)).toBeNull()
    expect(muxOfCarrier(c(11464963, 537000), 'H', muxes)).toBeNull()
  })
  it('a carrier in the band of a transponder is that one', () => {
    const wide = graphMuxes([
      { uuid: 'w', frequency: 11096000, polarisation: 'V', symbolrate: 29950000 },
    ])
    expect(muxOfCarrier(c(11091638, 15314815), 'V', wide)?.uuid).toBe('w')
    expect(muxOfCarrier(c(11120000, 5000000), 'V', wide)).toBeNull()
  })
  it('a narrow carrier in the band of a wide transponder is not it', () => {
    const wide = graphMuxes([
      { uuid: 'w', frequency: 11656000, polarisation: 'V', symbolrate: 22000000 },
    ])
    expect(muxOfCarrier(c(11643500, 850000), 'V', wide)).toBeNull()
    expect(muxOfCarrier(c(11655500, 21800000), 'V', wide)?.uuid).toBe('w')
  })
  it('1 MHz at least from 1 MBd on, the symbol rate in kHz below, as the server', () => {
    /* dvb_carrier_tolerance(): 900 kHz from m1 is within 1 MHz for 1 MBd,
     * not within 500 kHz for 500 kBd - the server makes a new mux there */
    expect(muxOfCarrier(c(11461900, 1000000), 'H', muxes)?.uuid).toBe('m1')
    expect(muxOfCarrier(c(11461900, 500000), 'H', muxes)).toBeNull()
    expect(muxOfCarrier(c(11461400, 500000), 'H', muxes)?.uuid).toBe('m1')
  })
  it('a circular transponder on its side of the LNB: L on H, R on V', () => {
    const circular = graphMuxes([
      { uuid: 'l', frequency: 12226000, polarisation: 'L', symbolrate: 27500000 },
      { uuid: 'r', frequency: 11766000, polarisation: 'R', symbolrate: 27500000 },
    ])
    expect(muxOfCarrier(c(12226100, 27500000), 'H', circular)?.uuid).toBe('l')
    expect(muxOfCarrier(c(12226100, 27500000), 'V', circular)).toBeNull()
    expect(muxOfCarrier(c(11766000, 27500000), 'V', circular)?.uuid).toBe('r')
  })
})

describe('decimate', () => {
  it('keeps the highest level of each bucket', () => {
    const f = [0, 1, 2, 3, 4, 5, 6, 7]
    const l = [1, 5, 2, 0, 9, 3, 3, 8]
    expect(decimate(f, l, 0, 8, 2)).toEqual([
      [1, 5],
      [4, 9],
    ])
  })
  it('only the range', () => {
    expect(decimate([0, 1, 2, 3], [4, 3, 2, 1], 1, 2, 10)).toEqual([
      [1, 3],
      [2, 2],
    ])
    expect(decimate([0, 1], [0, 0], 5, 4, 10)).toEqual([])
  })
})

describe('levelAt', () => {
  it('the nearest point', () => {
    expect(levelAt([0, 10, 20], [1, 2, 3], 6)).toBe(2)
    expect(levelAt([0, 10, 20], [1, 2, 3], 4)).toBe(1)
    expect(levelAt([0, 10, 20], [1, 2, 3], 25)).toBeNull()
  })
})

describe('ticks and ranges', () => {
  it('ticks on 1, 2, 5 steps', () => {
    expect(ticks(10700, 12750, 10)).toEqual([
      10800, 11000, 11200, 11400, 11600, 11800, 12000, 12200, 12400, 12600,
    ])
    expect(ticks(-66, -44, 6)).toEqual([-65, -60, -55, -50, -45])
    expect(ticks(5, 5, 3)).toEqual([])
  })
  it('ticks of a step below 1 have its places, no more', () => {
    const zoomed = ticks(11490, 11493, 10)
    expect(zoomed[0]).toBe(11490)
    expect(zoomed).toHaveLength(16)
    for (const v of zoomed) expect(String(v)).toMatch(/^\d+(\.\d)?$/)
    expect(ticks(0, 2, 6)).toEqual([0, 0.2, 0.4, 0.6, 0.8, 1, 1.2, 1.4, 1.6, 1.8, 2])
    expect(ticks(11490.01, 11490.4, 8)).toEqual([
      11490.05, 11490.1, 11490.15, 11490.2, 11490.25, 11490.3, 11490.35, 11490.4,
    ])
  })
  it('none for a range finer than the numbers tell apart', () => {
    expect(ticks(1e16, 1e16 + 2, 10)).toEqual([])
    expect(ticks(0, Infinity, 10)).toEqual([])
  })
  it('level range with room', () => {
    expect(levelRange([{ freq: [1, 2, 3], level: [-6500, -5000, -4600] }], 0, 10)).toEqual([
      -6600, -4500,
    ])
    expect(levelRange([], 0, 10)).toEqual([-500, 2500])
  })
  it('the width of a carrier', () => {
    expect(muxWidth(27500000)).toBeCloseTo(37125)
  })
})

describe('the noise floor', () => {
  it('interpolates, the ends beyond', () => {
    expect(interpolate([0, 10, 20], [0, 100, 300], 5)).toBe(50)
    expect(interpolate([0, 10, 20], [0, 100, 300], 15)).toBe(200)
    expect(interpolate([0, 10, 20], [0, 100, 300], -5)).toBe(0)
    expect(interpolate([0, 10, 20], [0, 100, 300], 25)).toBe(300)
    expect(interpolate([7], [42], 3)).toBe(42)
  })
  it('levels above the floor along the band', () => {
    const p = aboveFloor({
      freq: [0, 10, 20],
      level: [-6000, -6500, -7000],
      noise: -9000,
      floor_freq: [0, 20],
      floor: [-8000, -9000],
    })
    expect(p.level).toEqual([2000, 2000, 2000])
    expect(p.freq).toEqual([0, 10, 20])
  })
  it('above the one noise level of an older result', () => {
    expect(aboveFloor({ freq: [0, 1], level: [-6000, -7000], noise: -8000 }).level).toEqual([
      2000, 1000,
    ])
    expect(aboveFloor({ freq: [0], level: [-6000] }).level).toEqual([-6000])
  })
})

describe('polSide', () => {
  it('the side of the LNB: L as H, R as V', () => {
    expect(['H', 'L', 'V', 'R', 'X', undefined].map(polSide)).toEqual([
      'H',
      'H',
      'V',
      'V',
      null,
      null,
    ])
  })
  it('a tune that ends with the polarisation of a circular mux keeps its side', () => {
    tuneEnded('n', { mux: 'r', result: 'fail', freq: 11766000, pol: 'R' })
    expect(tunesByNetwork.n.r.pol).toBe('V')
    delete tunesByNetwork.n
  })
})

describe('polSelOf', () => {
  it('H, V or both', () => {
    expect(polSelOf('HV')).toBe('HV')
    expect(polSelOf('VH')).toBe('HV')
    expect(polSelOf('H')).toBe('H')
    expect(polSelOf('V')).toBe('V')
    expect(polSelOf('')).toBeNull()
    expect(polSelOf(undefined)).toBeNull()
  })
})

describe('triedAt', () => {
  const tune = (reqFreq: number, freq: number, pol: 'H' | 'V', state: TuneState['state']) => ({
    reqFreq,
    freq,
    pol,
    state,
    text: '',
  })
  it('the last tune at a carrier, by the frequency asked for or locked', () => {
    const tunes = [
      tune(11643500, 11643500, 'V', 'fail'),
      tune(11067163, 11067214, 'H', 'nodata'),
      tune(11643400, 11643450, 'V', 'ok'),
    ]
    expect(triedAt(tunes, 'V', 11643500, 400)?.state).toBe('ok')
    expect(triedAt(tunes, 'H', 11067200, 5700)?.state).toBe('nodata')
    expect(triedAt(tunes, 'H', 11643500, 400)).toBeNull()
    expect(triedAt(tunes, 'V', 11650000, 400)).toBeNull()
  })
  it('a running tune by the frequency asked for only', () => {
    expect(triedAt([tune(12000000, 0, 'H', 'scanning')], 'H', 12000100, 100)?.state).toBe(
      'scanning'
    )
    expect(triedAt([tune(12000000, 0, 'H', 'scanning')], 'H', 0, 100)).toBeNull()
  })
})

describe('matypeField', () => {
  it('what the brackets of the field of a mux row say', () => {
    expect(matypeField('0xF2 (single stream, TS)')).toBe('single stream, TS')
    expect(matypeField('0x00 (multistream, generic packetized)')).toBe(
      'multistream, generic packetized'
    )
    expect(matypeField('')).toBe('')
    expect(matypeField(undefined)).toBe('')
  })
})

describe('matypeText', () => {
  it('stream type, multistream, ACM', () => {
    expect(matypeText(0xf2)).toBe('TS')
    expect(matypeText(0x72)).toBe('generic continuous')
    expect(matypeText(0xd0)).toBe('TS, multistream')
    expect(matypeText(0x02)).toBe('generic packetized, multistream, ACM/VCM')
    expect(matypeText(0xb3)).toBe('GSE-HEM')
    expect(matypeText(-1)).toBe('')
    expect(matypeText(undefined)).toBe('')
  })
})

describe('the content of a tune', () => {
  const t = (text: string, ...args: string[]) =>
    text.replace(/\{(\d+)\}/g, (_, i: string) => args[Number(i)] ?? '')
  it('names tables once, rates', () => {
    expect(tableNames([0x4e, 0x50, 0x51, 0x00, 0x99])).toEqual(['EIT', 'PAT', '0x99'])
    expect(rateText(1504 * 1000, 1e6)).toBe('1.5 Mbit/s')
    expect(rateText(1504 * 100, 1e6)).toBe('150 kbit/s')
    expect(rateText(1, 0)).toBe('')
  })
  it('a TS: the total, then the PIDs', () => {
    const l = contentLines(
      {
        us: 2e6,
        packets: 10000,
        nulls: 1000,
        tei: 0,
        pids: 3,
        list: [
          { pid: 256, packets: 6000, stream_id: 0xe0, es: 'h264' },
          { pid: 18, packets: 500, tables: [0x4e, 0x50] },
          { pid: 512, packets: 2500, scrambled: 2500, cc: 2 },
        ],
      },
      t
    )
    expect(l[0]).toBe('7.5 Mbit/s in 2.0 s, 3 PIDs, null packets 10 %')
    expect(l[1]).toBe('PID 256 (0x0100): 4.5 Mbit/s · H.264 video')
    expect(l[2]).toBe('PID 18 (0x0012): 376 kbit/s · sections EIT')
    expect(l[3]).toBe('PID 512 (0x0200): 1.9 Mbit/s · scrambled 100 % · 2 continuity errors')
  })
  it('one of a count by its own form', () => {
    const l = contentLines(
      {
        us: 1e6,
        packets: 100,
        nulls: 0,
        tei: 1,
        pids: 1,
        list: [{ pid: 18, packets: 100, tables: [0x00], cc: 1 }],
      },
      t
    )
    expect(l[0]).toBe('150 kbit/s in 1.0 s, 1 PID, null packets 0 %, 1 packet with errors')
    expect(l[1]).toBe('PID 18 (0x0012): 150 kbit/s · sections PAT · 1 continuity error')
  })
  it('the BBFrames of a transponder tuned for them', () => {
    const l = contentLines(
      {
        us: 1e6,
        packets: 4000,
        nulls: 0,
        tei: 0,
        pids: 1,
        list: [
          {
            pid: 270,
            packets: 4000,
            bbframes: { frames: 800, hem: 800, dfl_bits: 8e6, matype: 0xb3 },
          },
        ],
      },
      t
    )
    expect(l[1]).toBe(
      'PID 270 (0x010E): 6.0 Mbit/s · BBFrames of the demodulator: 800/s · data 8.0 Mbit/s · GSE-HEM · high efficiency mode'
    )
    const ms = (bb: Record<string, unknown>) =>
      contentLines(
        {
          us: 1e6,
          packets: 4000,
          nulls: 0,
          tei: 0,
          pids: 1,
          list: [
            {
              pid: 270,
              packets: 4000,
              bbframes: { frames: 800, hem: 0, dfl_bits: 8e6, matype: 0x42, ...bb },
            },
          ],
        },
        t
      )[1]
    /* input streams by MATYPE-2; one that counts the frames is none */
    expect(ms({ isis: [3, 5] })).toBe(
      'PID 270 (0x010E): 6.0 Mbit/s · BBFrames of the demodulator: 800/s · data 8.0 Mbit/s · generic continuous, multistream, ACM/VCM · ISI 3, 5'
    )
    expect(ms({ isi_counter: 128 })).toBe(
      'PID 270 (0x010E): 6.0 Mbit/s · BBFrames of the demodulator: 800/s · data 8.0 Mbit/s · generic continuous, multistream, ACM/VCM · MATYPE-2 counts the frames (128 values): one stream'
    )
    expect(contentLines({ us: 0, packets: 0, nulls: 0, tei: 0, pids: 0 }, t)).toEqual([
      'No TS packets',
    ])
  })
})

describe('what the stages found in a mux', () => {
  const t = (text: string, ...args: string[]) =>
    text.replace(/\{(\d+)\}/g, (_, i: string) => args[Number(i)] ?? '')
  const rows: MuxRow[] = [
    {
      uuid: 'm',
      name: '12734H',
      frequency: 12734000,
      polarisation: 'H',
      found_streams: 'gse stream=3\tISI 3\tIPv4 unicast alone\nmpe pid=600\t\t\t',
    },
    { uuid: 'o', name: '11000V', frequency: 11000000, polarisation: 'V' },
    {
      uuid: 'b',
      parent: 'm',
      name: '12734H ISI 5',
      sub_name: 'ISI 5',
      sub_type: 'TS in BBFrames',
      scan_result: 1,
      num_svc: 4,
    },
    {
      uuid: 'a',
      parent: 'm',
      name: '12734H ISI 171',
      sub_name: 'ISI 171',
      sub_type: 'GSE',
      sub_info: '8 DAB ensembles',
      scan_result: 2,
      scan_lock: 2,
    },
    {
      uuid: 'e',
      parent: 'a',
      name: '12734H ISI 171 NRK',
      sub_name: 'NRK',
      sub_type: 'DAB ensemble in UDP (EDI)',
      scan_result: 1,
      num_svc: 14,
      found_streams: 'udp 239.1.1.9:5000\t\tunknown payload',
    },
    { uuid: 'x', parent: 'o', name: '11000V ISI 1', sub_name: 'ISI 1' },
  ]
  it('the sub-muxes of a mux, those below each after it', () => {
    expect(subMuxesOf(rows, 'm').map((x) => [x.row.uuid, x.depth])).toEqual([
      ['b', 1],
      ['a', 1],
      ['e', 2],
    ])
    expect(subMuxesOf(rows, 'e')).toEqual([])
    /* (a sub-mux that names itself as its parent does not go round) */
    expect(subMuxesOf([{ uuid: 'l', parent: 'l' }], 'l')).toEqual([])
  })
  it('by name on each level, numbers as numbers, whatever order the grid has', () => {
    expect(subMuxesOf([...rows].reverse(), 'm').map((x) => x.row.sub_name)).toEqual([
      'ISI 5',
      'ISI 171',
      'NRK',
    ])
  })
  it('lines: what makes no sub-mux, then the sub-muxes with theirs', () => {
    expect(stageFinds(rows, 'm', t).map((f) => [f.depth, f.text])).toEqual([
      [0, 'gse stream=3 "ISI 3": IPv4 unicast alone · no sub-mux'],
      [0, 'mpe pid=600 · no sub-mux'],
      [0, 'ISI 5 · TS in BBFrames · OK · 4 services'],
      [0, 'ISI 171 · GSE: 8 DAB ensembles · LOCKED'],
      [1, 'NRK · DAB ensemble in UDP (EDI) · OK · 14 services'],
      [2, 'udp 239.1.1.9:5000: unknown payload · no sub-mux'],
    ])
    expect(stageFinds(rows, 'o', t).map((f) => f.text)).toEqual(['ISI 1'])
    expect(stageFinds(rows, 'gone', t)).toEqual([])
  })
})

describe('setTune', () => {
  const st = (freq: number, state: TuneState['state'] = 'fail'): TuneState => ({
    reqFreq: freq,
    freq,
    pol: 'H',
    state,
    text: String(freq),
  })

  it('puts a mux tuned again last, where the newest is', () => {
    setTune('n', 'a', st(11000000))
    setTune('n', 'b', st(11100000))
    setTune('n', 'a', st(11000000, 'ok'))
    expect(Object.keys(tunesByNetwork.n)).toEqual(['b', 'a'])
    expect(triedAt(Object.values(tunesByNetwork.n), 'H', 11000000, 1000)?.state).toBe('ok')
    delete tunesByNetwork.n
  })

  it('keeps the last ones, and those still running', () => {
    setTune('n', 'running', st(10000000, 'scanning'))
    for (let i = 0; i < TUNES_MAX + 5; i++) setTune('n', `t${i}`, st(11000000 + i))
    const keys = Object.keys(tunesByNetwork.n)
    expect(keys).toHaveLength(TUNES_MAX)
    expect(keys[0]).toBe('running')
    expect(keys).not.toContain('t5')
    expect(keys).toContain('t6')
    expect(keys[keys.length - 1]).toBe(`t${TUNES_MAX + 4}`)
    delete tunesByNetwork.n
  })
})

describe('tuneEnded', () => {
  it('says what a tune got, one sub-mux by its own form', () => {
    tuneEnded('n', {
      mux: 'x',
      result: 'ok',
      freq: 11494000,
      pol: 'H',
      sr: 27500000,
      delsys: 'DVB-S2',
      modulation: 'PSK/8',
      fec: '2/3',
      matype: 0xf2,
      submuxes: 1,
    })
    expect(tunesByNetwork.n.x).toMatchObject({
      state: 'ok',
      mux: 'x',
      text: '11494.000 MHz H: locked (DVB-S2 8PSK 2/3, 27500 kS/s, TS) - the mux is kept, with 1 sub-mux',
    })
    tuneEnded('n', { mux: 'y', result: 'fail', freq: 11500000, pol: 'V', deleted: true })
    expect(tunesByNetwork.n.y).toMatchObject({
      state: 'fail',
      text: '11500.000 MHz V: no lock on the carrier - the new mux is deleted again',
    })
    delete tunesByNetwork.n
  })

  it('says a tune whose scan was stopped', () => {
    tuneEnded('n', { mux: 'z', result: 'stopped', freq: 11600000, pol: 'H', deleted: true })
    expect(tunesByNetwork.n.z).toMatchObject({
      state: 'unknown',
      text: '11600.000 MHz H: the scan was stopped - the new mux is deleted again',
    })
    expect(tunesByNetwork.n.z.mux).toBeUndefined()
    tuneEnded('n', { mux: 'w', result: 'stopped', freq: 11700000, pol: 'V' })
    expect(tunesByNetwork.n.w).toMatchObject({
      state: 'unknown',
      text: '11700.000 MHz V: the scan was stopped',
    })
    delete tunesByNetwork.n
  })
})

describe('settleTunes', () => {
  const scanning = (freq: number): TuneState => ({
    reqFreq: freq,
    freq,
    pol: 'V',
    state: 'scanning',
    text: 'Scanning',
  })

  it('by the scan result of the mux once it is no longer queued', () => {
    tunesByNetwork.n = {
      ok: scanning(11000000),
      part: scanning(11100000),
      locked: scanning(11200000),
      fail: scanning(11300000),
      queued: scanning(11400000),
      idle: scanning(11500000),
    }
    settleTunes('n', [
      { uuid: 'ok', scan_result: 1, scan_state: 0 },
      { uuid: 'part', scan_result: 3, scan_state: 2 },
      { uuid: 'locked', scan_result: 2, scan_lock: 2, scan_state: 0 },
      { uuid: 'fail', scan_result: 2, scan_lock: 1, scan_state: 0 },
      { uuid: 'queued', scan_result: 1, scan_state: 3 },
      { uuid: 'idle', scan_result: 0, scan_state: 0 },
    ])
    const st = Object.fromEntries(Object.entries(tunesByNetwork.n).map(([k, v]) => [k, v.state]))
    expect(st).toEqual({
      ok: 'ok',
      part: 'ok',
      locked: 'nodata',
      fail: 'fail',
      queued: 'scanning',
      idle: 'unknown',
    })
    expect(tunesByNetwork.n.part.text).toBe('11100.000 MHz V: the scan has ended: OK (partial)')
    expect(tunesByNetwork.n.locked.text).toBe('11200.000 MHz V: the scan has ended: LOCKED')
    expect(tunesByNetwork.n.ok.mux).toBe('ok')
    expect(tunesByNetwork.n.fail.mux).toBeUndefined()
    delete tunesByNetwork.n
  })

  it('after a gap also the tunes that wait for the word of the stages', () => {
    const waiting: TuneState = {
      ...scanning(11000000),
      state: 'ok',
      text: 'locked - the stages are still looking',
      probing: true,
    }
    tunesByNetwork.n = { p: { ...waiting } }
    /* opened only: it is left to its last word */
    settleTunes('n', [{ uuid: 'p', scan_result: 1, scan_state: 0 }])
    expect(tunesByNetwork.n.p).toMatchObject({ state: 'ok', probing: true })
    /* after a gap: ended, by what its mux says */
    settleTunes('n', [{ uuid: 'p', scan_result: 1, scan_state: 0 }], true)
    expect(tunesByNetwork.n.p).toMatchObject({ state: 'ok', probing: false, mux: 'p' })
    expect(tunesByNetwork.n.p.text).toBe('11000.000 MHz V: the scan has ended: OK')
    delete tunesByNetwork.n
  })

  it('not known when the mux is gone, the others as they are', () => {
    tunesByNetwork.n = {
      gone: scanning(11000000),
      done: { ...scanning(11100000), state: 'ok', text: 'locked' },
    }
    settleTunes('n', [])
    expect(tunesByNetwork.n.gone.state).toBe('unknown')
    expect(tunesByNetwork.n.done).toMatchObject({ state: 'ok', text: 'locked' })
    delete tunesByNetwork.n
  })
})

describe('the live view', () => {
  it('finds the peak and the 10th percentile of a sweep', async () => {
    const { livePeak, liveP10 } = await import('../blindscan')
    expect(livePeak([1, 2, 3], [-700, -500, -600])).toEqual({ freq: 2, level: -500 })
    expect(livePeak([], [])).toBeNull()
    const lv = Array.from({ length: 20 }, (_, i) => -1000 + i * 10)
    expect(liveP10(lv)).toBe(-980)
    expect(liveP10([])).toBeNull()
  })

  it('holds the highest level of each bucket across sweeps that move', async () => {
    const { holdMerge } = await import('../blindscan')
    let h = holdMerge(null, [10, 20, 30, 40], [-5, -3, -9, -1], 0, 40, 4)
    expect(h).toEqual([-Infinity, -5, -3, -1])
    h = holdMerge(h, [12.5, 22.5, 32.5], [-4, -7, -2], 0, 40, 4)
    expect(h).toEqual([-Infinity, -4, -3, -1])
    /* another number of buckets starts anew */
    expect(holdMerge(h, [5], [-8], 0, 40, 2)).toEqual([-8, -Infinity])
  })
})

describe('the level of a carrier in a sweep', () => {
  it('is the mean power of the points in its band', async () => {
    const { bandMean } = await import('../blindscan')
    expect(bandMean([1, 2, 3], [-1000, -1000, -1000], 2, 5)).toBeCloseTo(-1000, 6)
    /* -10 dB and -20 dB: the mean of 0.1 and 0.01 */
    expect(bandMean([1, 2, 9], [-1000, -2000, 0], 1.5, 0.5)).toBeCloseTo(
      1000 * Math.log10(0.055),
      6
    )
    expect(bandMean([1, 2], [-1000, -1000], 10, 1)).toBeNull()
  })
})

describe('the C/N of a carrier by the spectrum', () => {
  it('takes the level above the floor as signal and noise over noise', () => {
    /* 3.01 dB above: as much signal as noise, 0 dB */
    expect(esn0FromAbove(3.0103)!).toBeCloseTo(0, 2)
    /* 6.6 dB above (11817.7V through the BigDish, 15.12.): some 5.5 dB */
    expect(esn0FromAbove(6.6)!).toBeCloseTo(5.53, 1)
    /* far above: the same within a tenth */
    expect(esn0FromAbove(20)!).toBeCloseTo(19.96, 1)
  })
  it('gives nothing for a carrier not above the floor', () => {
    expect(esn0FromAbove(0)).toBeNull()
    expect(esn0FromAbove(-1)).toBeNull()
    expect(esn0FromAbove(null)).toBeNull()
  })
})

describe('the floor of a sweep', () => {
  it('is its deepest 2 MHz, each taken as power', () => {
    const freq = [10000, 10500, 11000, 11500, 12000, 12500, 13000, 13500]
    /* 10-12 MHz: a carrier; 12-14 MHz: half gap (-56 dB), half -50 dB - as power some -52.0 dB */
    const level = [-4500, -4500, -4500, -4500, -5600, -5600, -5000, -5000]
    expect(sweepFloor(freq, level)!).toBeCloseTo(-5203, -1)
  })
  it('gives nothing for an empty sweep', () => {
    expect(sweepFloor([], [])).toBeNull()
  })
})
