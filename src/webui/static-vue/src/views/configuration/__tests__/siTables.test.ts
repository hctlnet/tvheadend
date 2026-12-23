import { describe, expect, it } from 'vitest'
import {
  addSections,
  clockText,
  eventText,
  muxTime,
  offsetsText,
  offsetText,
  parseEit,
  parseSdt,
  patPrograms,
  runningText,
  sectionsOf,
  utcText,
  type Sections,
} from '../siTables'
import { parseNit } from '../nit'
import { bat, eit, pat, sdt, tdt, tot } from './siSections'

const none: Sections = new Map()

describe('addSections', () => {
  it('keeps a section by its table, sub-table and number', () => {
    const a = sdt(0x42, 1101, 1, [{ sid: 1, name: 'One' }])
    const b = sdt(0x46, 1102, 1, [{ sid: 2, name: 'Two' }])
    const have = addSections(none, [a, b, a])
    expect(have.size).toBe(2)
    expect(sectionsOf(have, 0x42)).toEqual([a])
    expect(sectionsOf(have, 0x42, 0x46)).toEqual([a, b])
    expect(sectionsOf(have, 0x40)).toEqual([])
  })

  it('tells the SDTs of two original networks apart, and the EITs of two transport streams', () => {
    const have = addSections(none, [
      sdt(0x46, 5, 1, [{ sid: 1, name: 'A' }]),
      sdt(0x46, 5, 2, [{ sid: 1, name: 'B' }]),
      eit(10, 1101, 1, 0, 20, 15, 90, 'Here'),
      eit(10, 1102, 1, 0, 20, 15, 90, 'There'),
    ])
    expect(have.size).toBe(4)
  })

  it('drops the sections of the version before when another one comes', () => {
    const old0 = sdt(0x42, 1101, 1, [{ sid: 1, name: 'One' }], 1, 0)
    const old1 = sdt(0x42, 1101, 1, [{ sid: 2, name: 'Two' }], 1, 1)
    const other = sdt(0x46, 1102, 1, [{ sid: 9, name: 'Nine' }], 1, 0)
    const next0 = sdt(0x42, 1101, 1, [{ sid: 1, name: 'Uno' }], 2, 0)
    const have = addSections(addSections(none, [old0, old1, other]), [next0])
    expect(sectionsOf(have, 0x42)).toEqual([next0])
    expect(sectionsOf(have, 0x46)).toEqual([other])
  })

  it('keeps the last TDT and the last TOT, and what it has when nothing came', () => {
    const have = addSections(none, [tdt(20, 15, 7), tot(20, 15, 8, 'AUT', 1), tdt(20, 15, 9)])
    expect(sectionsOf(have, 0x70)).toEqual([tdt(20, 15, 9)])
    expect(have.size).toBe(2)
    expect(addSections(have, [])).toBe(have)
    expect(addSections(have, ['', '4']).size).toBe(2)
  })
})

describe('patPrograms', () => {
  it('lists the programmes with their PMT PIDs, the network PID as programme 0', () => {
    expect(
      patPrograms([
        pat([
          [0, 16],
          [10302, 5200],
          [10301, 5100],
        ]),
      ])
    ).toEqual([
      { program: 0, pid: 16 },
      { program: 10301, pid: 5100 },
      { program: 10302, pid: 5200 },
    ])
    expect(patPrograms([])).toEqual([])
    expect(patPrograms([sdt(0x42, 1, 1, [])])).toEqual([])
  })
})

describe('parseSdt', () => {
  it('tells the services of the mux first, with name, provider, kind, status and flags', () => {
    const s = parseSdt([
      sdt(0x46, 1102, 1, [{ sid: 5, name: 'Elsewhere', type: 0x02 }]),
      sdt(0x42, 1101, 1, [
        { sid: 10301, name: 'Das Erste HD', provider: 'ARD', type: 0x19, eit: 3 },
        { sid: 10302, name: 'Pay', scrambled: true, running: 1, eit: 1 },
      ]),
    ])
    expect(s.map((x) => [x.actual, x.tsid, x.sid, x.name])).toEqual([
      [true, 1101, 10301, 'Das Erste HD'],
      [true, 1101, 10302, 'Pay'],
      [false, 1102, 5, 'Elsewhere'],
    ])
    expect(s[0]).toMatchObject({
      onid: 1,
      provider: 'ARD',
      type: 0x19,
      kind: 'TV',
      running: 4,
      scrambled: false,
      eitSchedule: true,
      eitNowNext: true,
    })
    expect(s[1]).toMatchObject({ scrambled: true, running: 1, eitSchedule: false, eitNowNext: true })
    expect(s[2].kind).toBe('radio')
    expect(runningText(4)).toBe('running')
    expect(runningText(1)).toBe('not running')
    expect(runningText(0)).toBe('')
  })
})

describe('parseEit', () => {
  it('tells what runs now and next on each service', () => {
    const e = parseEit([
      eit(10302, 1101, 1, 0, 19, 0, 45, 'News'),
      eit(10301, 1101, 1, 1, 21, 45, 30, 'Later', 'What follows'),
      eit(10301, 1101, 1, 0, 20, 15, 90, 'Tatort', 'A case'),
    ])
    expect(e.map((x) => x.sid)).toEqual([10301, 10302])
    expect(e[0].now).toMatchObject({ id: 7, title: 'Tatort', text: 'A case', lang: 'deu', duration: 5400, running: 4 })
    expect(e[0].now!.start).toBe(Date.UTC(2026, 11, 22, 20, 15))
    expect(eventText(e[0].now, true)).toBe('20:15–21:45 Tatort')
    expect(eventText(e[0].next, true)).toBe('21:45–22:15 Later')
    expect(e[1].next).toBeUndefined()
    expect(eventText(e[1].next, true)).toBe('')
  })
})

describe('muxTime', () => {
  it('reads the time of a TDT, and of a TOT with its local time offsets', () => {
    expect(muxTime([])).toBeNull()
    const a = muxTime([tdt(20, 15, 7)])!
    expect(utcText(a.utc)).toBe('2026-12-22 20:15:07')
    expect(a.offsets).toEqual([])
    const b = muxTime([tdt(20, 15, 7), tot(20, 15, 9, 'AUT', 1)])!
    expect(utcText(b.utc)).toBe('2026-12-22 20:15:09')
    expect(b.offsets).toEqual([
      { country: 'AUT', region: 0, minutes: 60, change: Date.UTC(2026, 11, 22, 3, 0), next: 120 },
    ])
    expect(offsetsText(b.offsets)).toBe('AUT +01:00')
    expect(offsetText(-210)).toBe('-03:30')
    expect(clockText(Date.UTC(2026, 11, 22, 7, 5), true)).toBe('07:05')
  })
})

describe('a BAT', () => {
  it('is read as a NIT is: its bouquets with their transport streams and services', () => {
    const b = parseNit([bat(0x1001, 'Bouquet One', 1101, 1, [10301, 10302])], [0x4a])
    expect(b).toHaveLength(1)
    expect(b[0]).toMatchObject({ nid: 0x1001, name: 'Bouquet One', actual: false })
    expect(b[0].ts.map((x) => [x.tsid, x.onid, x.services.map((s) => s.sid)])).toEqual([
      [1101, 1, [10301, 10302]],
    ])
    /* (and is no NIT) */
    expect(parseNit([bat(0x1001, 'Bouquet One', 1101, 1, [10301])])).toEqual([])
  })
})
