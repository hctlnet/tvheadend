// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Tvheadend contributors

/*
 * Answers of the live view of the PIDs of a mux with streams inside it,
 * for the tests: a mux whose PID 101 carries MPE with two multicast
 * groups - a DAB ensemble of two radios and a stream only told of.
 */
import type { Inside, InsideFind } from '../muxInside'
import type { PidLive } from '../muxPids'
import { lang, pat, pmt, sdt } from './siSections'

/* the tables of an ensemble as a DAB stage makes them: two radios, each
 * with its sound and a data stream */
export const PAT = pat([
  [1, 4096],
  [2, 4098],
])
export const PMT1 = pmt(1, 4097, [
  { type: 0x11, pid: 4097, descs: lang('deu') },
  { type: 0x06, pid: 5001 },
])
export const PMT2 = pmt(2, 4099, [{ type: 0x11, pid: 4099 }])
export const SDT = sdt(0x42, 1101, 1, [
  { sid: 1, name: 'Radio One', type: 0x02 },
  { sid: 2, name: 'Radio Two', type: 0x02 },
])

/* the PIDs of that ensemble after secs seconds */
export function ensemble(secs: number) {
  const n = (per: number) => per * secs
  return {
    us: secs * 1e6,
    packets: n(100),
    nulls: 0,
    tei: 0,
    pids: 6,
    list: [
      { pid: 0, packets: n(2), tables: [0] },
      { pid: 17, packets: n(2), tables: [0x42] },
      { pid: 4096, packets: n(2), tables: [2] },
      { pid: 4097, packets: n(60), es: 'aac-latm' },
      { pid: 4098, packets: n(2), tables: [2] },
      { pid: 4099, packets: n(30), es: 'aac-latm' },
      { pid: 5001, packets: n(2) },
    ],
  }
}

/* an MPE PID (101) with two multicast groups: an ensemble (find 1, a
 * stream) and one only told of (find 2) */
export function finds(secs: number, open: boolean, sections?: string[]): InsideFind[] {
  const out: InsideFind[] = [
    {
      id: 0,
      parent: -1,
      stage: 'mpe',
      title: 'MPE',
      address: 'pid=101',
      label: 'PID 101',
      info: 'multicast 2.0 Mbit/s, 2 groups',
      out: 'IP',
      open: true,
      run: 1,
      units: 100 * secs,
      bytes: 250000 * secs,
    },
    {
      id: 1,
      parent: 0,
      stage: 'dab-edi',
      title: 'DAB (EDI)',
      address: '239.1.1.1:5000',
      label: 'Ensemble A',
      info: 'EId 0x1001, 2 services',
      out: 'TS',
      stream: true,
      mux: 'sub1',
      name: 'Ensemble A',
    },
    {
      id: 2,
      parent: 0,
      stage: 'ext',
      title: 'External',
      address: '239.1.1.2:5000',
      label: 'MPX feed',
      out: 'TS',
      told: true,
    },
  ]
  if (open)
    Object.assign(out[1], {
      open: true,
      run: 1,
      units: 10 * secs,
      bytes: 18800 * secs,
      uuids: { '1': 'svc1' },
      names: { '1': 'Eins', '2': 'Zwei' },
      ts: ensemble(secs),
      sections,
    })
  return out
}

export function inside(secs: number, open = false, sections?: string[]): Inside {
  return { us: 5e6 + secs * 1e6, gen: sections ? sections.length : 0, packets: 1000 * secs, finds: finds(secs, open, sections) }
}

/* a mux with a carrier service (SID 7) whose one stream is PID 101, and a
 * TV service */
export function mux(secs: number, extra: Partial<PidLive> = {}): PidLive {
  const n = (per: number) => per * secs
  return {
    us: secs * 1e6,
    packets: n(1000),
    nulls: n(100),
    tei: 0,
    pids: 4,
    running: true,
    list: [
      { pid: 0, packets: n(10), tables: [0] },
      { pid: 100, packets: n(10), tables: [2] },
      { pid: 101, packets: n(500), tables: [0x3e] },
      { pid: 200, packets: n(380), es: 'h264' },
    ],
    services: {
      '100': [{ service: 'Carrier', sid: 7, what: 'PMT' }],
      '101': [{ service: 'Carrier', sid: 7, what: '', type: 0x0d }],
      '200': [{ service: 'TV', sid: 8, what: 'H264' }],
    },
    uuids: { '7': 'u7', '8': 'u8' },
    ...extra,
  }
}

/* A transponder read as BBFrames, after secs seconds: 2000 frames a second
 * in PID 270 as the driver packs them - multistream, the input streams 12
 * (TS, 60 Mbit/s), 13 (TS, 30 Mbit/s) and 20 (10 Mbit/s, nothing found in
 * it); found: the TS of 12 and 13. */
export function carrier(secs: number, withFinds = true): PidLive {
  const n = (per: number) => per * secs
  return {
    us: secs * 1e6,
    packets: n(72000),
    nulls: 0,
    tei: 0,
    pids: 1,
    running: true,
    list: [
      {
        pid: 270,
        packets: n(72000),
        bbframes: {
          frames: n(2000),
          hem: 0,
          dfl_bits: n(100e6),
          matype: 0xd0,
          isis: [12, 13, 20],
          isi_bits: [n(60e6), n(30e6), n(10e6)],
        },
      },
    ],
    services: {},
    inside: withFinds
      ? {
          us: 5e6 + secs * 1e6,
          gen: 0,
          packets: n(72000),
          finds: [
            {
              id: 0,
              parent: -1,
              stage: 'bbf-ts',
              title: 'TS',
              address: 'stream=13',
              label: 'ISI 13',
              out: 'TS',
              stream: true,
            },
            {
              id: 1,
              parent: -1,
              stage: 'bbf-ts',
              title: 'TS',
              address: 'stream=12',
              label: 'ISI 12',
              info: '8 services',
              out: 'TS',
              stream: true,
            },
          ],
        }
      : undefined,
  }
}
