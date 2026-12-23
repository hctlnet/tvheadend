/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 L-S-D
 */
import { describe, expect, it } from 'vitest'
import { dvbText, parseNit, serviceList, serviceSummary } from '../nit'

const desc = (tag: number, body: number[]) => [tag, body.length, ...body]
const text = (s: string) => [...s].map((c) => c.charCodeAt(0))

/* a section of a NIT in hex (its CRC is not checked here: four zeros;
 * crc false: without them, as the server sends it) */
function section(
  tid: number,
  nid: number,
  netDescs: number[],
  ts: { tsid: number; onid: number; descs: number[] }[],
  sec = 0,
  last = 0,
  version = 3,
  crc = true
): string {
  const loop = ts.flatMap((x) => [
    x.tsid >> 8,
    x.tsid & 255,
    x.onid >> 8,
    x.onid & 255,
    0xf0 | (x.descs.length >> 8),
    x.descs.length & 255,
    ...x.descs,
  ])
  const body = [
    nid >> 8,
    nid & 255,
    0xc1 | (version << 1),
    sec,
    last,
    0xf0 | (netDescs.length >> 8),
    netDescs.length & 255,
    ...netDescs,
    0xf0 | (loop.length >> 8),
    loop.length & 255,
    ...loop,
    0,
    0,
    0,
    0,
  ]
  const all = [tid, 0xf0 | (body.length >> 8), body.length & 255, ...body]
  return (crc ? all : all.slice(0, -4)).map((b) => b.toString(16).padStart(2, '0')).join('')
}

/* 11273.25 MHz H, 19.2°E, DVB-S2 8PSK, 22000 kS/s, FEC 2/3, roll-off 0.35 */
const SAT = desc(0x43, [0x01, 0x12, 0x73, 0x25, 0x01, 0x92, 0x86, 0x02, 0x20, 0x00, 0x02])

describe('dvbText', () => {
  it('reads ISO/IEC 6937 with its accents', () => {
    expect(dvbText(new Uint8Array([0x4f, 0x52, 0x46, 0x20, 0xc8, 0x61]))).toBe('ORF ä')
    expect(dvbText(new Uint8Array([0xa3, 0x31]))).toBe('£1')
  })
  it('drops the control codes and reads CR/LF as a space', () => {
    expect(dvbText(new Uint8Array([0x86, 0x41, 0x87, 0x8a, 0x42]))).toBe('A B')
  })
  it('takes the table the first byte names', () => {
    expect(dvbText(new Uint8Array([0x05, 0xfd]))).toBe('ı')
    expect(dvbText(new Uint8Array([0x10, 0x00, 0x02, 0xb3]))).toBe('ł')
    expect(dvbText(new Uint8Array([0x15, 0xc3, 0x96, 0x31]))).toBe('Ö1')
  })
})

describe('parseNit', () => {
  it('reads a network: its name, a linkage, a transport stream with its tuning and services', () => {
    const nets = parseNit([
      section(0x40, 0x85, [...desc(0x40, text('ASTRA')), ...desc(0x4a, [0, 1, 0, 0, 0, 2, 0x07])], [
        {
          tsid: 1101,
          onid: 1,
          descs: [
            ...SAT,
            ...desc(0x79, [0x40, 5]),
            ...desc(0x41, [0x00, 0x0a, 0x01, 0x00, 0x0b, 0x02, 0x00, 0x0c, 0x19]),
            ...desc(0x5f, [0, 0, 0, 0x28]),
            ...desc(0x83, [0x00, 0x0a, 0xfc, 0x01, 0x00, 0x0b, 0x7c, 0x02]),
          ],
        },
      ]),
    ])
    expect(nets).toHaveLength(1)
    const n = nets[0]
    expect(n).toMatchObject({ actual: true, nid: 0x85, version: 3, sections: 1, last: 0, name: 'ASTRA' })
    expect(n.descs).toEqual([
      { tag: 0x4a, name: 'linkage', text: 'RCS map (0x07): TS 1, ONID 0x0000, SID 2' },
    ])
    const ts = n.ts[0]
    expect(ts.tsid).toBe(1101)
    expect(ts.onid).toBe(1)
    expect(ts.delivery).toBe('11273.25 MHz H · DVB-S2 8PSK · 22000 kS/s · FEC 2/3 · roll-off 0.35 · ISI 5')
    expect(ts.orbit).toBe('19.2°E')
    expect(n.orbits).toEqual(['19.2°E'])
    expect(serviceSummary(ts.services)).toBe('3: TV 2, radio 1')
    expect(serviceList(ts.services)).toBe('10 (TV), 11 (radio), 12 (TV)')
    expect(ts.descs.map((d) => d.name)).toEqual([
      'private data specifier',
      'logical channel numbers (EACEM)',
    ])
    expect(ts.descs[1].text).toBe('10 → 1, 11 → 2 (hidden)')
  })

  it('reads the last descriptor of a section whole, with its CRC and without it', () => {
    /* (TS 1072 of ASTRA 1 as it came: 11856 MHz V, 19.2°E, DVB-S2 8PSK, 29700 kS/s, 2/3, 0.25) */
    const sat = [0x43, 11, 0x01, 0x18, 0x56, 0x00, 0x01, 0x92, 0xae, 0x02, 0x97, 0x00, 0x02]
    for (const crc of [true, false]) {
      const ts = parseNit([section(0x40, 1, [], [{ tsid: 1072, onid: 1, descs: sat }], 0, 0, 3, crc)])[0].ts[0]
      expect(ts.delivery).toBe('11856 MHz V · DVB-S2 8PSK · 29700 kS/s · FEC 2/3 · roll-off 0.25')
      expect(ts.orbit).toBe('19.2°E')
    }
  })

  it('reads the URI of a URI linkage', () => {
    const n = parseNit([
      section(0x40, 1, [...desc(0x7f, [0x13, 0x03, 9, ...text('dvb://1.2')])], []),
    ])[0]
    expect(n.descs).toEqual([{ tag: 0x7f, name: 'URI linkage', text: 'DVB-I (0x03): dvb://1.2' }])
  })

  it('reads what a URI of DVB-I is, and how often an online SDT may be fetched', () => {
    const uri = (type: number, u: string, after: number[]) =>
      parseNit([section(0x40, 1, [...desc(0x7f, [0x13, type, u.length, ...text(u), ...after])], [])])[0].descs[0]
        .text
    /* (as ASTRA 1 signals it on 19.2°E) */
    expect(uri(0x03, 'dvb://1.457.378.1/dvb-i_slep.xml', [0x02])).toBe(
      'DVB-I (0x03): dvb://1.457.378.1/dvb-i_slep.xml · end point: service list registry query (0x02)'
    )
    expect(uri(0x03, 'http://a/l.xml', [0x03, 2, ...text('DE'), 3, ...text('SES'), 0xaa])).toBe(
      'DVB-I (0x03): http://a/l.xml · end point: service list with its name and provider (0x03) · list DE · provider SES · + aa'
    )
    expect(uri(0x00, 'http://a/osdt', [0x00, 0x1e])).toBe(
      'online SDT (0x00): http://a/osdt · polled at most every 60 s'
    )
  })

  it('names a private descriptor by its specifier only where it knows it', () => {
    const n = parseNit([
      section(0x40, 1, [], [
        { tsid: 1, onid: 1, descs: [...desc(0x83, [0, 1, 0x80, 5]), ...desc(0x5f, [0, 0, 0, 2]), ...desc(0x83, [1])] },
      ]),
    ])[0]
    expect(n.ts[0].descs.map((d) => d.name)).toEqual([
      'private 0x83',
      'private data specifier',
      'private 0x83 (PDS 0x00000002)',
    ])
  })

  it('puts the sections of one network together and the network of the mux first', () => {
    const nets = parseNit([
      section(0x41, 2, [...desc(0x40, text('Other'))], [{ tsid: 7, onid: 2, descs: [] }]),
      section(0x40, 1, [], [{ tsid: 2, onid: 1, descs: [] }], 1, 1),
      section(0x40, 1, [...desc(0x40, text('Mine'))], [{ tsid: 1, onid: 1, descs: [] }], 0, 1),
    ])
    expect(nets.map((n) => [n.actual, n.name, n.sections, n.last])).toEqual([
      [true, 'Mine', 2, 1],
      [false, 'Other', 1, 0],
    ])
    expect(nets[0].ts.map((t) => t.tsid)).toEqual([1, 2])
  })

  it('reads cable and terrestrial tuning and leaves out what is too short', () => {
    const n = parseNit([
      section(0x40, 1, [], [
        {
          tsid: 1,
          onid: 1,
          descs: desc(0x44, [0x03, 0x46, 0x00, 0x00, 0xff, 0xf2, 0x05, 0x00, 0x69, 0x00, 0x0f]),
        },
        {
          tsid: 2,
          onid: 1,
          descs: desc(0x5a, [0x02, 0xd3, 0x44, 0x40, 0x1f, 0x81, 0x1a, 0xff, 0xff, 0xff, 0xff]),
        },
        { tsid: 3, onid: 1, descs: desc(0x43, [1, 2]) },
      ]),
    ])[0]
    expect(n.ts.map((t) => t.delivery)).toEqual([
      '346 MHz · DVB-C 256-QAM · 6900 kS/s',
      '474 MHz · 8 MHz wide · DVB-T 64-QAM · code rate 2/3 · guard 1/4 · 8k',
      '0102',
    ])
  })

  it('ignores what is no NIT', () => {
    expect(parseNit(['42f0', 'zz', ''])).toEqual([])
  })
})
