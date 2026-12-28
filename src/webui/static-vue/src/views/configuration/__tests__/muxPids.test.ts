import { describe, expect, it } from 'vitest'
import {
  NULL_PID,
  catEmm,
  pidFrames,
  pidRows,
  pidText,
  pidTotals,
  pidTree,
  rateWindow,
  rawPidPath,
  rawServicePath,
  sameView,
  treeRows,
  useText,
  withoutFrames,
  type PidLive,
} from '../muxPids'
import { carrier } from './insideAnswers'

const t = (s: string, ...a: string[]) => a.reduce((x, v, i) => x.replace(`{${i}}`, v), s)

/* 10 s of a mux: 1000 packets a second, 600 of PID 257 (H.264), 300 of 258
 * (AC-3, half scrambled), 100 null packets */
function at(secs: number): PidLive {
  const n = (per: number) => per * secs
  return {
    us: secs * 1e6,
    packets: n(1000),
    nulls: n(100),
    tei: 0,
    pids: 2,
    running: true,
    list: [
      { pid: 257, packets: n(600), es: 'h264' },
      { pid: 258, packets: n(300), es: 'ac3', scrambled: n(150), cc: 2 },
    ],
    services: {
      '257': [{ service: 'One', what: 'H264' }],
      '258': [
        { service: 'One', what: 'AC3 deu' },
        { service: 'Two', what: 'AC3 deu' },
      ],
    },
  }
}

describe('pidRows', () => {
  it('takes the rates since the start without an answer before', () => {
    const r = pidRows(at(10), null, t)
    expect(r.map((x) => x.pid)).toEqual([257, 258, NULL_PID])
    expect(r[0].rate).toBeCloseTo(600 * 1504, 0)
    expect(r[0].share).toBeCloseTo(60, 5)
    expect(r[0].content).toBe('H.264 video')
    expect(r[0].services).toBe('One (H264)')
    expect(r[1].scrambled).toBeCloseTo(50, 5)
    expect(r[1].cc).toBe(2)
    expect(r[1].services).toBe('One (AC3 deu), Two (AC3 deu)')
    /* the null packets from the totals, as a PID of their own */
    expect(r[2].content).toBe('null packets')
    expect(r[2].share).toBeCloseTo(10, 5)
  })

  it('takes the rates from the answer before', () => {
    const before = at(7)
    const now = at(10)
    /* PID 257 doubled its rate in the last 3 s */
    now.list![0].packets += 3 * 600
    now.packets += 3 * 600
    const r = pidRows(now, before, t)
    expect(r[0].rate).toBeCloseTo(1200 * 1504, 0)
    expect(r[1].rate).toBeCloseTo(300 * 1504, 0)
    expect(r[0].share).toBeCloseTo((100 * 3600) / 4800, 5)
  })

  it('takes a PID the answer before had not seen as new', () => {
    const before = at(9)
    const now = at(10)
    now.list!.push({ pid: 0x12, packets: 5, tables: [0x4e] })
    const r = pidRows(now, before, t)
    const eit = r.find((x) => x.pid === 0x12)!
    expect(eit.rate).toBeCloseTo(5 * 1504, 0)
    expect(eit.content).toBe('EIT')
  })

  it('calls a scrambled PID that showed nothing else scrambled', () => {
    const now = at(1)
    now.list!.push({ pid: 3000, packets: 50, scrambled: 50 })
    const r = pidRows(now, null, t).find((x) => x.pid === 3000)!
    expect(r.content).toBe('scrambled')
    expect(r.scrambled).toBe(100)
  })

  it('names a service by its SID, and a stream of its PMT by what the PMT says of it', () => {
    expect(useText({ service: 'BBC FIRST', sid: 4403, what: 'H264' }, t)).toBe('SID 4403 BBC FIRST (H264)')
    expect(useText({ service: 'One', what: 'PMT' }, t)).toBe('One (PMT)')
    expect(
      useText({ service: '', sid: 29968, what: 'software update, Televes S.A.', type: 5 }, t)
    ).toBe('SID 29968 (software update, Televes S.A.)')
    expect(useText({ service: 'GDATA', sid: 4491, what: 'data broadcast 0x0140', type: 5 }, t)).toBe(
      'SID 4491 GDATA (data broadcast 0x0140)'
    )
    expect(useText({ service: '', sid: 1, what: '', type: 5, rcs: [0xa5, 0xb0] }, t)).toBe(
      'SID 1 (RCS: TBTP, TIM)'
    )
    expect(useText({ service: '', sid: 1, what: '', type: 5, rcs: [] }, t)).toBe('SID 1 (RCS: ?)')
    expect(useText({ service: '', sid: 2, what: '', type: 5 }, t)).toBe('SID 2 (private sections (0x05))')
    expect(useText({ service: '', sid: 3, what: '', type: 0xc0 }, t)).toBe('SID 3 (private (0xC0))')
  })

  it('names the tables of a return channel on its PIDs only', () => {
    const now = at(1)
    now.list!.push(
      { pid: 43, packets: 3, tables: [0xb0] },
      { pid: 38, packets: 1, tables: [0x41] },
      { pid: 44, packets: 1, tables: [0xa0] },
    )
    now.services!['43'] = [{ service: '', sid: 1, what: '', type: 0x0d }]
    const plain = pidRows(now, null, t)
    expect(plain.find((x) => x.pid === 43)!.content).toBe('table 0xB0')
    expect(plain.find((x) => x.pid === 38)!.content).toBe('NIT')
    expect(plain.find((x) => x.pid === 43)!.services).toBe('SID 1 (DSM-CC (0x0D))')
    now.rcs = [43, 38]
    const rcs = pidRows(now, null, t)
    expect(rcs.find((x) => x.pid === 43)!.content).toBe('TIM')
    expect(rcs.find((x) => x.pid === 38)!.content).toBe('RMT')
    expect(rcs.find((x) => x.pid === 44)!.content).toBe('table 0xA0')
  })

  it('names a PID of a fixed meaning that showed nothing else', () => {
    const now = at(1)
    now.list!.push({ pid: 0x14, packets: 1 })
    expect(pidRows(now, null, t).find((x) => x.pid === 0x14)!.content).toBe('TDT, TOT')
  })

  it('goes back to the start when the answer before is not before this one', () => {
    /* (a view started again: fewer packets than before) */
    const r = pidRows(at(2), at(9), t)
    expect(r[0].rate).toBeCloseTo(600 * 1504, 0)
  })

  it('has no rows and no totals without data', () => {
    const none: PidLive = { us: 0, packets: 0, nulls: 0, tei: 0, pids: 0, list: [] }
    expect(pidRows(none, null, t)).toEqual([])
    expect(pidTotals(none, null, t)).toBe('')
  })
})

describe('pidTotals', () => {
  it('tells the rate, the null packets, the PIDs and the time', () => {
    expect(pidTotals(at(10), at(7), t)).toBe('1.5 Mbit/s · null packets 10 % · 2 PIDs · 10 s measured')
  })

  it('tells packets with errors', () => {
    const a = at(4)
    a.tei = 3
    expect(pidTotals(a, null, t)).toContain('3 packets with errors')
  })
})

describe('rateWindow', () => {
  it('takes the rates since the answer before while packets come', () => {
    const from = at(7)
    expect(rateWindow(at(10), from)).toEqual({ base: from, us: 3e6 })
    expect(rateWindow(at(10), null)).toEqual({ base: null, us: 10e6 })
  })

  it('goes back to the start for an answer of another view, or of a view that started again', () => {
    expect(rateWindow({ ...at(10), view: 2 }, { ...at(7), view: 1 })).toEqual({
      base: null,
      us: 10e6,
    })
    expect(rateWindow({ ...at(2), view: 1 }, { ...at(9), view: 1 })).toEqual({
      base: null,
      us: 2e6,
    })
    expect(sameView({ ...at(1), view: 1 }, { ...at(1), view: 1 })).toBe(true)
    expect(sameView({ ...at(1), view: 2 }, { ...at(1), view: 1 })).toBe(false)
    /* (an answer that does not tell its view) */
    expect(sameView(at(1), { ...at(1), view: 1 })).toBe(true)
  })

  it('takes a stream that stopped as that: no packet over the time between the two answers', () => {
    /* the same counters 3 s later, by the clock of the answers */
    const from = { ...at(10), view: 1, age: 10500 }
    const cur = { ...at(10), view: 1, age: 13500 }
    expect(rateWindow(cur, from)).toEqual({ base: from, us: 3e6 })
    /* (a server that does not tell the age of the view: any time will do) */
    expect(rateWindow(at(10), at(10))).toMatchObject({ us: 10e6 })
    expect(rateWindow(at(10), at(10)).base).not.toBeNull()
    /* (no data yet is no stream that stopped) */
    const none: PidLive = { us: 0, packets: 0, nulls: 0, tei: 0, pids: 0, list: [] }
    expect(rateWindow(none, none)).toEqual({ base: null, us: 0 })
  })
})

describe('a stream that stopped', () => {
  it('has no rate and no share on any PID, instead of the average since the start', () => {
    const r = pidRows(at(60), at(60), t)
    expect(r.map((x) => x.rate)).toEqual([0, 0, 0])
    expect(r.map((x) => x.rateText)).toEqual(['0 kbit/s', '0 kbit/s', '0 kbit/s'])
    expect(r.map((x) => x.share)).toEqual([0, 0, 0])
    /* (what was counted since the start stays) */
    expect(r[0].packets).toBe(600 * 60)
  })

  it('tells so in the line over the table and in the tree', () => {
    expect(pidTotals(at(60), at(60), t)).toBe(
      '0 kbit/s · null packets 0 % · 2 PIDs · 60 s measured'
    )
    const tree = pidTree(mux(60), mux(60), t)
    expect(tree.programs.map((g) => g.rateText)).toEqual(['0 kbit/s', '0 kbit/s'])
    expect(tree.programs.map((g) => g.share)).toEqual([0, 0])
    expect(tree.usage).toEqual([])
    expect(tree.max).toBe(0)
  })

  it('has no frames a second on a transponder read as BBFrames', () => {
    const f = pidFrames(carrier(10), carrier(10), t)
    expect(f?.line).toContain('BBFrames 0/s · data 0 kbit/s')
    expect(f?.streams.map((x) => `${x.isi} ${x.rateText} ${x.share}`)).toEqual([
      '12 0 kbit/s 0',
      '13 0 kbit/s 0',
      '20 0 kbit/s 0',
    ])
  })

  it('does not mix the counters of two views', () => {
    /* a view that started again and has counted more than the one before */
    const before = { ...at(1), view: 1 }
    const now = { ...at(3), view: 2 }
    expect(pidRows(now, before, t)[0].rate).toBeCloseTo(600 * 1504, 0)
    expect(pidRows(now, before, t)[0].us).toBe(3e6)
  })
})

describe('pidText', () => {
  it('shows a PID decimal and in hex', () => {
    expect(pidText(1347)).toBe('1347 (0x0543)')
  })
})

/* 10 s of a mux of two services: the PAT, service 10 (PMT, H.264, AC-3 it
 * shares with service 20, its keys), service 20 (PMT, MPEG audio), an
 * unnamed PID with sections, and null packets */
function mux(secs: number): PidLive {
  const n = (per: number) => per * secs
  return {
    us: secs * 1e6,
    packets: n(1000),
    nulls: n(100),
    tei: 0,
    pids: 8,
    running: true,
    list: [
      { pid: 0, packets: n(10), tables: [0] },
      { pid: 100, packets: n(10), tables: [2] },
      { pid: 101, packets: n(600), es: 'h264', scrambled: n(600) },
      { pid: 102, packets: n(100), es: 'ac3', cc: 3 },
      { pid: 103, packets: n(10), tables: [0x80] },
      { pid: 200, packets: n(10), tables: [2] },
      { pid: 201, packets: n(50), es: 'mpegaudio' },
      { pid: 900, packets: n(110), tables: [0x3e] },
    ],
    services: {
      '100': [{ service: 'Ten', sid: 10, what: 'PMT' }],
      '101': [{ service: 'Ten', sid: 10, what: 'H264' }],
      '102': [
        { service: 'Ten', sid: 10, what: 'AC3 deu' },
        { service: 'Twenty', sid: 20, what: 'AC3 deu' },
      ],
      '103': [{ service: 'Ten', sid: 10, what: 'ECM 0D95' }],
      '200': [{ service: 'Twenty', sid: 20, what: 'PMT' }],
      '201': [{ service: 'Twenty', sid: 20, what: 'MPEG2AUDIO eng' }],
    },
  }
}

describe('pidTree', () => {
  it('sorts the PIDs: the tables, the programmes by SID, the PIDs of no table, the null packets', () => {
    const tree = pidTree(mux(10), null, t)
    expect(tree.tables.map((p) => [p.pid, p.what])).toEqual([[0, 'PAT']])
    expect(tree.programs.map((g) => g.key)).toEqual(['sid:10', 'sid:20'])
    expect(tree.programs.map((g) => g.type)).toEqual(['service', 'service'])
    expect(tree.programs[0]).toMatchObject({ name: 'Ten', sid: 10, pmt: 100, known: true, note: '' })
    expect(tree.other!.type).toBe('other')
    expect(tree.other!.pids.map((p) => p.pid)).toEqual([900])
    expect(tree.nulls!.pids.map((p) => p.pid)).toEqual([NULL_PID])
    expect(tree.net).toBeNull()
  })

  it('tells what a programme carries is called, where tvheadend has sub-muxes of that', () => {
    const cur = mux(10)
    cur.carried = { '10': ['RGE MURCIA', 'RGE VALENCIA'], '20': ['RGE-LA RIOJA'] }
    expect(pidTree(cur, null, t).programs.map((g) => [g.name, g.inner])).toEqual([
      ['Ten', 'RGE MURCIA, RGE VALENCIA'],
      ['Twenty', 'RGE-LA RIOJA'],
    ])
    /* (none carried, or a server that does not tell) */
    expect(pidTree(mux(10), null, t).programs.map((g) => g.inner)).toEqual(['', ''])
  })

  it('orders the PIDs of a service: PMT, picture, sound, keys', () => {
    const ten = pidTree(mux(10), null, t).programs[0]
    expect(ten.pids.map((p) => p.what)).toEqual(['PMT', 'H264', 'AC3 deu', 'ECM 0D95'])
    expect(ten.pids.map((p) => p.kind)).toEqual(['data', 'video', 'audio', 'data'])
    expect(ten.pids[1].content).toBe('H.264 video')
  })

  it('counts a PID two services name in each, and says so', () => {
    const [ten, twenty] = pidTree(mux(10), null, t).programs
    expect(ten.pids[2].shared).toBe(true)
    expect(twenty.pids.find((p) => p.pid === 102)?.shared).toBe(true)
    expect(ten.pids[1].shared).toBe(false)
    /* 10 + 600 + 100 + 10 of 1000 packets a second, and 10 + 100 + 50 */
    expect(ten.share).toBeCloseTo(72, 5)
    expect(twenty.share).toBeCloseTo(16, 5)
    expect(ten.rateText).toBe('1.1 Mbit/s')
  })

  it('tells what a group is made of by kind, and its scrambling and errors', () => {
    const tree = pidTree(mux(10), null, t)
    const [ten, twenty] = tree.programs
    expect(ten.kinds.map((k) => [k.kind, Math.round(k.share)])).toEqual([
      ['video', 60],
      ['audio', 10],
      ['data', 2],
    ])
    expect(ten.scrambled).toBe(true)
    expect(twenty.scrambled).toBe(false)
    expect(ten.cc).toBe(3)
    expect(tree.tables[0].kind).toBe('data')
    expect(tree.other!.kinds.map((k) => k.kind)).toEqual(['data'])
    expect(tree.nulls!.kinds.map((k) => k.kind)).toEqual(['null'])
  })

  it('tells the whole mux by kind, each PID once, and the largest programme for the bars', () => {
    const tree = pidTree(mux(10), null, t)
    expect(tree.usage.map((k) => [k.kind, Math.round(k.share)])).toEqual([
      ['video', 60],
      ['audio', 15],
      ['data', 15],
      ['null', 10],
    ])
    expect(tree.usage.reduce((sum, k) => sum + k.share, 0)).toBeCloseTo(100, 5)
    expect(tree.usage[0].rateText).toBe('902 kbit/s')
    expect(tree.max).toBeCloseTo(72, 5)
  })

  it('takes the kind of a PID of no service from what its packets show', () => {
    const cur: PidLive = {
      us: 1e6,
      packets: 40,
      nulls: 0,
      tei: 0,
      pids: 4,
      list: [
        { pid: 500, packets: 10, es: 'hevc' },
        { pid: 501, packets: 10, stream_id: 0xc0 },
        { pid: 502, packets: 10, stream_id: 0xe0 },
        { pid: 503, packets: 10, stream_id: 0xbd },
      ],
    }
    expect(pidTree(cur, null, t).other!.pids.map((p) => p.kind)).toEqual(['video', 'audio', 'video', 'data'])
  })

  it('takes the rates from the answer before, and is empty without data', () => {
    const tree = pidTree(mux(12), mux(10), t)
    expect(tree.programs[0].share).toBeCloseTo(72, 5)
    expect(tree.programs[0].rateText).toBe('1.1 Mbit/s')
    const none = pidTree({ us: 0, packets: 0, nulls: 0, tei: 0, pids: 0, list: [] }, null, t)
    expect(none).toEqual({ tables: [], net: null, programs: [], other: null, nulls: null, usage: [], max: 0 })
    expect(treeRows(none, () => true)).toEqual([])
  })
})

/* a CAT (without its CRC): the EMMs of 0D95 and of 0500 (with private
 * data) on PID 0x600, those of 1830 on PID 0x601 */
const CAT = '01b01dffffc10000' + '09040d95e600' + '09041830e601' + '09060500e600aabb'

describe('a PID a programme names twice', () => {
  /* the mux of above whose programme 10 lists PID 900 twice as the same
   * thing, and once more as another */
  function twice(): PidLive {
    const cur = mux(10)
    cur.services!['900'] = [
      { service: 'Ten', sid: 10, what: '', type: 0x06 },
      { service: 'Ten', sid: 10, what: '', type: 0x06 },
      { service: 'Ten', sid: 10, what: '', type: 0x05 },
    ]
    return cur
  }

  it('is one row of the programme for the same thing, and counts in it once', () => {
    const ten = pidTree(twice(), null, t).programs[0]
    expect(ten.pids.filter((p) => p.pid === 900).map((p) => p.what)).toEqual([
      'PES private data (0x06)',
      'private sections (0x05)',
    ])
    /* 10 + 600 + 100 + 10 packets a second, and the 110 of PID 900 for
     * each of the two things it is */
    expect(ten.share).toBeCloseTo(94, 5)
  })

  it('has rows with keys of their own', () => {
    const rows = treeRows(pidTree(twice(), null, t), () => true)
    expect(new Set(rows.map((r) => r.key)).size).toBe(rows.length)
  })

  it('names the same use once in the flat rows', () => {
    const row = pidRows(twice(), null, t).find((r) => r.pid === 900)!
    expect(row.services).toBe(
      'SID 10 Ten (PES private data (0x06)), SID 10 Ten (private sections (0x05))'
    )
  })
})

describe('catEmm', () => {
  it('takes the EMM PIDs of the CA descriptors, with the CA systems of each', () => {
    const emm = catEmm([CAT])
    expect([...emm.keys()]).toEqual([0x600, 0x601])
    expect(emm.get(0x600)).toEqual([0x0d95, 0x0500])
    expect(emm.get(0x601)).toEqual([0x1830])
  })

  it('reads a section that came with its CRC the same, and no other table', () => {
    expect([...catEmm([CAT + '11223344']).keys()]).toEqual([0x600, 0x601])
    expect(catEmm(['40' + CAT.slice(2)]).size).toBe(0)
    expect(catEmm([]).size).toBe(0)
    /* (a descriptor that runs over the end is not read) */
    expect(catEmm(['01b00bffffc10000' + '09040d95']).size).toBe(0)
  })
})

describe('the EMM PIDs of the CAT', () => {
  /* the mux of above with its CAT on PID 1, the EMMs on 0x600 and 0x601
   * (and 101, the picture of service 10, named by a CAT too) */
  function withCat(secs: number): PidLive {
    const m = mux(secs)
    m.list = [
      ...m.list!,
      { pid: 1, packets: 5 * secs, tables: [1] },
      { pid: 0x600, packets: 20 * secs, tables: [0x82] },
      { pid: 0x601, packets: 5 * secs },
    ]
    return m
  }
  const emm = catEmm([CAT])

  it('stand below the CAT, by CA system', () => {
    const tree = pidTree(withCat(10), null, t, emm)
    expect(tree.tables.map((p) => [p.pid, p.what, p.sub, p.under])).toEqual([
      [0, 'PAT', false, -1],
      [1, 'CAT', false, -1],
      [0x600, 'EMM 0D95, 0500', true, 1],
      [0x601, 'EMM 1830', true, 1],
    ])
    expect(tree.tables[2].content).toBe('EMM')
    expect(tree.tables[2].kind).toBe('data')
    /* (they are PIDs of no table no more) */
    expect(tree.other!.pids.map((p) => p.pid)).toEqual([900])
  })

  it('are PIDs of no table without the CAT', () => {
    const tree = pidTree(withCat(10), null, t)
    expect(tree.tables.map((p) => p.pid)).toEqual([0, 1])
    expect(tree.other!.pids.map((p) => p.pid)).toEqual([900, 0x600, 0x601])
  })

  it('count in a service too when it names one, and say so', () => {
    const both = new Map(emm)
    both.set(101, [0x0d95])
    const tree = pidTree(withCat(10), null, t, both)
    const under = tree.tables.find((p) => p.pid === 101)!
    expect(under.sub).toBe(true)
    expect(under.shared).toBe(true)
    expect(tree.programs[0].pids.find((p) => p.pid === 101)!.shared).toBe(true)
    expect(tree.tables.find((p) => p.pid === 0x600)!.shared).toBe(false)
  })

  it('are named by the CAT in the flat rows', () => {
    const rows = pidRows(withCat(10), null, t, emm)
    expect(rows.find((r) => r.pid === 0x600)!.services).toBe('CAT (EMM 0D95, 0500)')
    expect(rows.find((r) => r.pid === 0x600)!.content).toBe('EMM')
    expect(rows.find((r) => r.pid === 0x601)!.emm).toEqual([0x1830])
    expect(rows.find((r) => r.pid === 0)!.services).toBe('')
  })
})

describe('the programmes of the PAT', () => {
  /* the PAT of the mux of above: the network PID, services 10 and 20, a
   * programme tvheadend has no service for (its PMT on PID 900 carries
   * packets) and one whose PMT PID carries none */
  const pat = [
    { program: 0, pid: 16 },
    { program: 10, pid: 100 },
    { program: 20, pid: 200 },
    { program: 30, pid: 900 },
    { program: 40, pid: 950 },
  ]

  it('are the programmes of the tree, each with the PID of its PMT; the network PID is told of', () => {
    const tree = pidTree(mux(10), null, t, undefined, pat)
    expect(tree.programs.map((g) => [g.key, g.pmt, g.known, g.note])).toEqual([
      ['sid:10', 100, true, ''],
      ['sid:20', 200, true, ''],
      ['sid:30', 900, false, 'no service in tvheadend'],
      ['sid:40', 950, false, 'no service in tvheadend · no packets on the PID of its PMT'],
    ])
    expect(tree.net).toMatchObject({
      pid: 16,
      what: 'Network PID',
      ref: true,
      rateText: '',
      content: 'no packets on this PID',
    })
  })

  it('take the PMT PID of a programme without a service out of the PIDs of no table', () => {
    const tree = pidTree(mux(10), null, t, undefined, pat)
    expect(tree.programs[2].pids.map((p) => [p.pid, p.what, p.shared])).toEqual([[900, 'PMT', false]])
    expect(tree.programs[2].share).toBeCloseTo(11, 5)
    expect(tree.programs[3].pids).toEqual([])
    expect(tree.other).toBeNull()
    /* (it is no service to take raw) */
    expect(rawServicePath('abc', tree.programs[2])).toBeNull()
  })

  it('tell of a service the PAT does not list, last - and of none while no PAT is read', () => {
    const tree = pidTree(mux(10), null, t, undefined, [{ program: 20, pid: 200 }])
    expect(tree.programs.map((g) => [g.key, g.pmt, g.note])).toEqual([
      ['sid:20', 200, ''],
      ['sid:10', 100, 'not in the PAT'],
    ])
    expect(pidTree(mux(10), null, t).programs.map((g) => g.note)).toEqual(['', ''])
  })

  it('know a service none of whose PIDs carries packets by the list of the server', () => {
    const cur = mux(10)
    cur.uuids = { '50': 'u50' }
    const tree = pidTree(cur, null, t, undefined, [
      { program: 50, pid: 500 },
      { program: 10, pid: 100 },
    ])
    expect(tree.programs.map((g) => [g.key, g.known, g.note])).toEqual([
      ['sid:10', true, ''],
      ['sid:50', true, 'no packets on the PID of its PMT'],
      ['sid:20', true, 'not in the PAT'],
    ])
  })

  it('count a PMT PID two programmes share in each', () => {
    const tree = pidTree(mux(10), null, t, undefined, [
      { program: 10, pid: 100 },
      { program: 60, pid: 100 },
    ])
    const sixty = tree.programs.find((g) => g.sid === 60)!
    expect(sixty.pids.map((p) => [p.pid, p.what, p.shared])).toEqual([[100, 'PMT', true]])
    expect(tree.programs[0].pids[0].shared).toBe(true)
  })
})

describe('treeRows', () => {
  const pat = [
    { program: 0, pid: 16 },
    { program: 10, pid: 100 },
    { program: 20, pid: 200 },
  ]
  const keys = (rows: ReturnType<typeof treeRows>) =>
    rows.map((r) => `${r.level} ${r.group ? r.group.key : `pid ${r.pid!.pid}`}`)

  it('puts the programmes below the PAT and their PIDs below them', () => {
    const rows = treeRows(pidTree(mux(10), null, t, undefined, pat), () => true)
    expect(keys(rows)).toEqual([
      '0 pid 0',
      '1 pid 16',
      '1 sid:10',
      '2 pid 100',
      '2 pid 101',
      '2 pid 102',
      '2 pid 103',
      '1 sid:20',
      '2 pid 200',
      '2 pid 102',
      '2 pid 201',
      '0 other',
      '1 pid 900',
      '0 null',
    ])
    expect(rows[0]).toMatchObject({ key: 'pat', kids: 3, open: true })
    expect(rows[1]).toMatchObject({ key: 'net', kids: 0, open: false })
    expect(rows[2]).toMatchObject({ key: 'sid:10', kids: 4, open: true })
    /* (the null packets have nothing below them) */
    expect(rows[13]).toMatchObject({ key: 'null', kids: 0, open: false })
    expect(new Set(rows.map((r) => r.key)).size).toBe(rows.length)
  })

  it('shows what stands below a row only where that one is open', () => {
    const tree = pidTree(mux(10), null, t, undefined, pat)
    expect(keys(treeRows(tree, () => false))).toEqual(['0 pid 0', '0 other', '0 null'])
    const rows = treeRows(tree, (key) => key === 'pat')
    expect(keys(rows)).toEqual(['0 pid 0', '1 pid 16', '1 sid:10', '1 sid:20', '0 other', '0 null'])
    expect(rows[2]).toMatchObject({ kids: 4, open: false })
  })

  it('puts the EMM PIDs below the CAT, and the other tables after it', () => {
    const cur = mux(10)
    cur.list = [
      ...cur.list!,
      { pid: 1, packets: 50, tables: [1] },
      { pid: 0x600, packets: 50 },
      { pid: 0x11, packets: 20, tables: [0x42] },
    ]
    const tree = pidTree(cur, null, t, new Map([[0x600, [0x0d95]]]))
    const rows = treeRows(tree, (key) => !key.startsWith('sid:'))
    expect(keys(rows)).toEqual([
      '0 pid 0',
      '1 sid:10',
      '1 sid:20',
      '0 pid 1',
      '1 pid 1536',
      '0 pid 17',
      '0 other',
      '1 pid 900',
      '0 null',
    ])
    expect(rows[3]).toMatchObject({ key: 'pid:1', kids: 1, open: true })
    expect(rows[5]).toMatchObject({ key: 'pid:17', kids: 0 })
    /* (asked with the key of the row and how many it has below it) */
    const asked: [string, number][] = []
    treeRows(tree, (key, kids) => (asked.push([key, kids]), false))
    expect(asked).toEqual([
      ['pat', 2],
      ['pid:1', 1],
      ['other', 1],
    ])
  })

  it('puts the largest programme first when asked for', () => {
    const cur: PidLive = {
      us: 1e6,
      packets: 100,
      nulls: 0,
      tei: 0,
      pids: 3,
      list: [
        { pid: 0, packets: 5, tables: [0] },
        { pid: 100, packets: 10, es: 'h264' },
        { pid: 200, packets: 85, es: 'h264' },
      ],
      services: {
        '100': [{ service: 'Small', sid: 1, what: 'H264' }],
        '200': [{ service: 'Large', sid: 2, what: 'H264' }],
      },
    }
    const tree = pidTree(cur, null, t)
    expect(keys(treeRows(tree, (key) => key === 'pat'))).toEqual(['0 pid 0', '1 sid:1', '1 sid:2'])
    expect(keys(treeRows(tree, (key) => key === 'pat', true))).toEqual(['0 pid 0', '1 sid:2', '1 sid:1'])
  })

  it('lists the services after the tables on a mux without a PAT', () => {
    const cur = mux(10)
    cur.list = cur.list!.filter((p) => p.pid !== 0)
    const rows = treeRows(pidTree(cur, null, t), (key) => !key.startsWith('sid:'))
    expect(keys(rows)).toEqual(['0 sid:10', '0 sid:20', '0 other', '1 pid 900', '0 null'])
  })
})

describe('the raw streams', () => {
  it('of a service: its PIDs with the tables around it, cut down to its programme', () => {
    const tree = pidTree(mux(10), null, t)
    expect(rawServicePath('abc', tree.programs[0])).toBe(
      'stream/mux/abc?pids=0,1,16,17,18,20,100,101,102,103&program=10&title=Ten%20(raw)'
    )
    /* (no service: none) */
    expect(rawServicePath('abc', tree.other!)).toBeNull()
  })

  it('of a service: also its PIDs that have carried no packet yet, as the server names them', () => {
    const cur = mux(10)
    /* subtitles that are silent now, the PID of another service, and one
     * out of the range of the PIDs */
    cur.services!['104'] = [{ service: 'Ten', sid: 10, what: 'DVBSUB deu' }]
    cur.services!['205'] = [{ service: 'Twenty', sid: 20, what: 'TELETEXT' }]
    cur.services!['8191'] = [{ service: 'Ten', sid: 10, what: 'PCR' }]
    const tree = pidTree(cur, null, t)
    expect(tree.programs[0].pids.map((p) => p.pid)).toEqual([100, 101, 102, 103])
    expect(rawServicePath('abc', tree.programs[0], cur.services)).toBe(
      'stream/mux/abc?pids=0,1,16,17,18,20,100,101,102,103,104&program=10&title=Ten%20(raw)'
    )
  })

  it('of a service: the PID of its PMT as the PAT names it, also without a packet on it', () => {
    const cur = mux(10)
    cur.list = cur.list!.filter((p) => p.pid !== 100)
    delete cur.services!['100']
    const tree = pidTree(cur, null, t, undefined, [{ program: 10, pid: 100 }])
    expect(tree.programs[0].pids.map((p) => p.pid)).toEqual([101, 102, 103])
    expect(rawServicePath('abc', tree.programs[0], cur.services)).toBe(
      'stream/mux/abc?pids=0,1,16,17,18,20,100,101,102,103&program=10&title=Ten%20(raw)'
    )
  })

  it('of a PID: that one alone', () => {
    expect(rawPidPath('abc', 257)).toBe('stream/mux/abc?pids=257&title=PID%20257')
  })

  it('takes the way of the view, so the capture joins its tune and turns no dish', () => {
    expect(rawPidPath('abc', 257, 'rotor')).toBe('stream/mux/abc?pids=257&title=PID%20257&path=rotor')
    expect(rawPidPath('abc', 257, 'fixed')).toBe('stream/mux/abc?pids=257&title=PID%20257&path=fixed')
    /* an unknown or absent way adds nothing */
    expect(rawPidPath('abc', 257, 'left')).toBe('stream/mux/abc?pids=257&title=PID%20257')
    expect(rawPidPath('abc', 257)).not.toContain('path=')
  })
})

describe('a transponder read as BBFrames', () => {
  it('tells of the frames in the line over the table, not of the PID they are packed in', () => {
    const f = pidFrames(carrier(10), null, t)
    expect(f?.pid).toBe(270)
    expect(f?.line).toBe('BBFrames 2000/s · data 100.0 Mbit/s · TS, multistream · 3 input streams · 10 s measured')
    /* (a mux of TS packets has none) */
    expect(pidFrames(at(10), null, t)).toBeNull()
  })

  it('has its input streams with what each takes of its data', () => {
    const f = pidFrames(carrier(10), null, t)
    expect(f?.streams).toEqual([
      { isi: 12, rateText: '60.0 Mbit/s', share: 60 },
      { isi: 13, rateText: '30.0 Mbit/s', share: 30 },
      { isi: 20, rateText: '10.0 Mbit/s', share: 10 },
    ])
    expect(f?.max).toBe(60)
  })

  it('takes the rates from the answer before, an input stream that came since from its start', () => {
    const cur = carrier(10)
    const from = carrier(5)
    const b = from.list?.[0].bbframes
    if (b) {
      b.isis = [12, 20]
      b.isi_bits = [5 * 60e6, 5 * 10e6]
    }
    const f = pidFrames(cur, from, t)
    expect(f?.line).toContain('BBFrames 2000/s · data 100.0 Mbit/s')
    expect(f?.streams.map((x) => `${x.isi} ${x.rateText} ${x.share}`)).toEqual([
      '12 60.0 Mbit/s 60',
      '13 60.0 Mbit/s 60',
      '20 10.0 Mbit/s 10',
    ])
  })

  it('is one stream where the frames name none, or their MATYPE-2 counts the frames', () => {
    const single = carrier(10)
    Object.assign(single.list?.[0].bbframes ?? {}, { matype: 0xb0, hem: 20000, isis: undefined, isi_bits: undefined })
    const f = pidFrames(single, null, t)
    expect(f?.line).toBe('BBFrames 2000/s · data 100.0 Mbit/s · GSE-HEM · high efficiency mode · 10 s measured')
    expect(f?.streams).toEqual([{ isi: -1, rateText: '100.0 Mbit/s', share: 100 }])
    const counter = carrier(10)
    Object.assign(counter.list?.[0].bbframes ?? {}, { isis: undefined, isi_bits: undefined, isi_counter: 200 })
    const c = pidFrames(counter, null, t)
    expect(c?.line).toContain('MATYPE-2 counts the frames (200 values): one stream')
    expect(c?.streams.map((x) => x.isi)).toEqual([-1])
  })

  it('has no rates of the input streams from a server that does not count them', () => {
    const old = carrier(10)
    delete old.list?.[0].bbframes?.isi_bits
    expect(pidFrames(old, null, t)?.streams.map((x) => x.share)).toEqual([0, 0, 0])
  })

  it('leaves the PID of the packing out of the tree, and names it in the list of the PIDs', () => {
    const cur = carrier(10)
    const plain = withoutFrames(cur)
    expect(plain).toMatchObject({ packets: 0, pids: 0, list: [] })
    const tree = pidTree(plain, null, t)
    expect(tree).toMatchObject({ tables: [], programs: [], other: null, nulls: null, usage: [] })
    expect(pidRows(cur, null, t)[0].content).toMatch(/^packed by the driver · BBFrames of the demodulator: 2000\/s/)
    /* (what else came stays) */
    const more = carrier(10)
    more.list?.push({ pid: 300, packets: 100, es: 'h264' })
    more.packets += 100
    more.pids = 2
    expect(withoutFrames(more)).toMatchObject({ packets: 100, pids: 1 })
    expect(pidTree(withoutFrames(more), null, t).other?.pids.map((p) => p.pid)).toEqual([300])
    expect(withoutFrames(at(10))).toEqual(at(10))
  })

  it('leaves the null packets between the frames out of the tree too, not out of the list of the PIDs', () => {
    /* 8000 null packets a second between those of the frames */
    const padded = (secs: number) => {
      const cur = carrier(secs)
      cur.nulls = 8000 * secs
      cur.packets += cur.nulls
      return cur
    }
    expect(withoutFrames(padded(10))).toMatchObject({ packets: 0, nulls: 0, list: [] })
    for (const from of [null, withoutFrames(padded(7))])
      expect(pidTree(withoutFrames(padded(10)), from, t)).toMatchObject({
        programs: [],
        other: null,
        nulls: null,
        usage: [],
      })
    /* (what else came is told of what else came alone) */
    const more = padded(10)
    more.list?.push({ pid: 300, packets: 100, es: 'h264' })
    more.packets += 100
    expect(withoutFrames(more)).toMatchObject({ packets: 100, nulls: 0 })
    expect(pidTree(withoutFrames(more), null, t)).toMatchObject({
      nulls: null,
      usage: [{ kind: 'video', share: 100 }],
    })
    /* the list of the PIDs has them as they come */
    expect(pidRows(padded(10), null, t).map((r) => `${r.pid} ${r.share.toFixed(0)}`)).toEqual([
      '270 90',
      '8191 10',
    ])
    expect(pidFrames(padded(10), padded(7), t)?.line).toBe(
      pidFrames(carrier(10), carrier(7), t)?.line
    )
  })
})

