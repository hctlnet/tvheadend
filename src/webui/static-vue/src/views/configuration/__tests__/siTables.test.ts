import { describe, expect, it } from 'vitest'
import {
  addSections,
  clockText,
  eventText,
  muxTime,
  offsetsText,
  offsetText,
  parseEit,
  parsePmt,
  parseSdt,
  patPrograms,
  patTsid,
  runningText,
  sdtActualIds,
  sectionsOf,
  utcText,
  type Sections,
} from '../siTables'
import { parseNit } from '../nit'
import { bat, ca, eit, lang, pat, pmt, sdt, tdt, tot } from './siSections'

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

  it('tells the transport stream id of the PAT', () => {
    expect(patTsid([sdt(0x42, 7, 1, []), pat([[0, 16]])])).toBe(1101)
    expect(patTsid([])).toBeUndefined()
    expect(patTsid([sdt(0x42, 7, 1, [])])).toBeUndefined()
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

  it('takes the control characters out of a name: a line break in it is none in a play link', () => {
    const s = parseSdt([
      sdt(0x42, 1101, 1, [{ sid: 1, name: 'One\nhttp://x/a.ts\r', provider: 'P\u001b[31m\u007f' }]),
    ])
    expect(s[0].name).toBe('One http://x/a.ts')
    expect(s[0].provider).toBe('P[31m')
  })

  it('reads a section that is cut short as far as it goes', () => {
    const whole = sdt(0x42, 1101, 1, [
      { sid: 1, name: 'One', provider: 'Prov' },
      { sid: 2, name: 'Two' },
    ])
    for (let n = 0; n <= whole.length; n += 2) {
      const got = parseSdt([whole.slice(0, n)])
      expect(got.length <= 2).toBe(true)
      for (const x of got) expect(['', 'O', 'On', 'One', 'T', 'Tw', 'Two']).toContain(x.name)
    }
    /* the whole first service, the second without its descriptors */
    const cut = parseSdt([whole.slice(0, whole.length - 2 * 8)])
    expect(cut.map((x) => [x.sid, x.name])).toEqual([
      [1, 'One'],
      [2, ''],
    ])
    /* a descriptor loop that says it is longer than the section */
    const b = whole.split('')
    b.splice(2 * 14, 4, 'f', 'f', 'f', 'f')
    expect(parseSdt([b.join('')]).map((x) => x.name)).toEqual(['One'])
  })
})

describe('sdtActualIds', () => {
  it('tells the ids each SDT of the mux gives its transport stream, once, also of one without services', () => {
    const sections = [
      sdt(0x42, 3238, 5, [{ sid: 1, name: 'One' }], 1, 0),
      sdt(0x42, 3238, 5, [{ sid: 2, name: 'Two' }], 1, 1),
      sdt(0x42, 7, 1, []),
      sdt(0x46, 1102, 1, [{ sid: 99, name: 'Elsewhere' }]),
      pat([[0, 16]]),
    ]
    expect(sdtActualIds(sections)).toEqual([
      { tsid: 7, onid: 1 },
      { tsid: 3238, onid: 5 },
    ])
    expect(sdtActualIds([sdt(0x46, 1102, 1, [])])).toEqual([])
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

  it('takes the control characters out of a title, its text and its language', () => {
    const section = eit(10301, 1101, 1, 0, 20, 15, 90, 'Tat\nort\u0007', 'A\tcase\u007f')
    /* (the language code of the event: "d", a line break, "u") */
    const bad = section.replace('646575', '640a75')
    const e = parseEit([bad])
    expect(e[0].now).toMatchObject({ title: 'Tat ort', text: 'A case', lang: 'd u' })
  })

  it('reads a section that is cut short as far as it goes', () => {
    const whole = eit(10301, 1101, 1, 0, 20, 15, 90, 'Tatort', 'A case')
    for (let n = 0; n <= whole.length; n += 2) {
      const got = parseEit([whole.slice(0, n)])
      expect(got.length <= 1).toBe(true)
      expect('Tatort'.startsWith(got[0]?.now?.title ?? '')).toBe(true)
    }
    /* the event without the end of its descriptor: its times, its title, the text as far as it came */
    const cut = parseEit([whole.slice(0, whole.length - 2 * 3)])[0].now
    expect(cut).toMatchObject({ id: 7, duration: 5400, title: 'Tatort', text: 'A c' })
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

  it('takes the control characters out of a country code, and reads a TOT that is cut short', () => {
    expect(muxTime([tot(20, 15, 9, 'A\nT', 1)])?.offsets[0].country).toBe('A T')
    const whole = tot(20, 15, 9, 'AUT', 1)
    for (let n = 0; n <= whole.length; n += 2) {
      const m = muxTime([whole.slice(0, n)])
      expect((m?.offsets.length ?? 0) <= 1).toBe(true)
    }
    /* (its time is read without its descriptors) */
    expect(utcText(muxTime([whole.slice(0, 2 * 8)])?.utc ?? 0)).toBe('2026-12-22 20:15:09')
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

describe('parsePmt', () => {
  it('names the streams by their type, with their language', () => {
    const m = parsePmt([
      pmt(10, 101, [
        { type: 0x1b, pid: 101 },
        { type: 0x03, pid: 102, descs: lang('deu') },
        { type: 0x11, pid: 103, descs: lang('eng') },
        { type: 0x0f, pid: 104 },
        { type: 0x24, pid: 105 },
      ]),
    ])
    expect([...m.keys()]).toEqual([10])
    expect(m.get(10)).toMatchObject({ sid: 10, pcr: 101, ecm: [] })
    expect(m.get(10)?.streams).toEqual([
      { pid: 101, type: 0x1b, what: 'H264' },
      { pid: 102, type: 0x03, what: 'MPEG2AUDIO deu' },
      { pid: 103, type: 0x11, what: 'AAC-LATM eng' },
      { pid: 104, type: 0x0f, what: 'AAC' },
      { pid: 105, type: 0x24, what: 'HEVC' },
    ])
  })

  it('takes what PES private data is from its descriptors, and leaves the rest to its type', () => {
    const m = parsePmt([
      pmt(20, 0x1fff, [
        { type: 0x06, pid: 201, descs: [0x6a, 1, 0, ...lang('deu')] },
        { type: 0x06, pid: 202, descs: [0x7a, 1, 0] },
        { type: 0x06, pid: 203, descs: [0x56, 0] },
        { type: 0x06, pid: 204, descs: [0x59, 0] },
        { type: 0x06, pid: 205, descs: [0x7f, 2, 0x15, 0] },
        { type: 0x06, pid: 206 },
        { type: 0x05, pid: 207 },
        { type: 0x89, pid: 208 },
      ]),
    ])
    expect(m.get(20)?.pcr).toBe(0x1fff)
    expect(m.get(20)?.streams.map((x) => x.what)).toEqual([
      'AC3 deu',
      'EAC3',
      'TELETEXT',
      'DVBSUB',
      'AC-4',
      '',
      '',
      '',
    ])
    expect(m.get(20)?.streams[7]).toEqual({ pid: 208, type: 0x89, what: '' })
  })

  it('tells where the keys come: the CA systems of the programme and of a stream, each once', () => {
    const m = parsePmt([
      pmt(30, 301, [{ type: 0x1b, pid: 301, descs: [...ca(0x1830, 0x501), ...ca(0x0d95, 0x500)] }], ca(0x0d95, 0x500)),
    ])
    expect(m.get(30)?.ecm).toEqual([
      { caid: 0x0d95, pid: 0x500 },
      { caid: 0x1830, pid: 0x501 },
    ])
    expect(m.get(30)?.streams).toEqual([{ pid: 301, type: 0x1b, what: 'H264' }])
  })

  it('reads the programmes of several sections, and no other table', () => {
    const m = parsePmt([
      pmt(1, 11, [{ type: 0x03, pid: 11 }]),
      pmt(2, 21, [{ type: 0x03, pid: 21 }]),
      pat([[1, 100]]),
      'zz',
    ])
    expect([...m.keys()]).toEqual([1, 2])
  })

  it('stops at a stream that does not fit the section', () => {
    const whole = pmt(5, 51, [{ type: 0x1b, pid: 51 }, { type: 0x03, pid: 52, descs: lang('deu') }])
    const m = parsePmt([whole.slice(0, whole.length - 8)])
    expect(m.get(5)?.streams.map((x) => x.pid)).toEqual([51, 52])
    expect(m.get(5)?.streams[1].what).toBe('MPEG2AUDIO')
  })
})
