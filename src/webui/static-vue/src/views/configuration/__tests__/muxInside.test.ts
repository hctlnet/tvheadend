import { describe, expect, it } from 'vitest'
import {
  addInside,
  captureName,
  capturePath,
  cutRows,
  findName,
  frameFinds,
  framesName,
  framesPath,
  insideFinds,
  insideRows,
  isFindKey,
  openStreams,
  streamUses,
  throughText,
  type Inside,
  type InsideFind,
  type InsideThrough,
  type InsideSections,
  type Open,
} from '../muxInside'
import { pidFrames, pidTree, withoutFrames, type Frames, type PidLive, type TreeRow } from '../muxPids'
import { parsePmt, patPrograms } from '../siTables'
import { PAT, PMT1, PMT2, SDT, carrier, inside, mux } from './insideAnswers'
import { ca, pmt } from './siSections'

const t = (s: string, ...a: string[]) => a.reduce((x, v, i) => x.replace(`{${i}}`, v), s)

const always: Open = () => true
const lines = (rows: TreeRow[]) =>
  rows.map((r) => {
    const what = r.find
      ? `${r.find.find.title} ${r.find.find.label ?? r.find.find.address}`
      : r.group
        ? r.group.name || r.group.key
        : `pid ${r.pid?.pid}`
    return `${r.level} ${what}`
  })

describe('addInside', () => {
  it('keeps the sections of a stream that is unpacked, and adds those that come', () => {
    let have: InsideSections = addInside(new Map(), inside(1, true, [PAT, SDT]))
    expect(have.get(1)?.secs.size).toBe(2)
    have = addInside(have, inside(2, true, [PMT1]))
    expect(have.get(1)).toMatchObject({ run: 1 })
    expect(have.get(1)?.secs.size).toBe(3)
    /* (an answer without new ones changes nothing) */
    const same = addInside(have, inside(3, true))
    expect(same.get(1)?.secs).toBe(have.get(1)?.secs)
  })

  it('starts a stream that was opened anew empty, and forgets one that is closed', () => {
    const have = addInside(new Map(), inside(1, true, [PAT, SDT]))
    const again = inside(2, true, [PAT])
    again.finds[1].run = 2
    expect(addInside(have, again).get(1)).toMatchObject({ run: 2 })
    expect(addInside(have, again).get(1)?.secs.size).toBe(1)
    expect(addInside(have, inside(2)).size).toBe(0)
    expect(addInside(have, undefined).size).toBe(0)
  })
})

describe('streamUses', () => {
  it('tells what the PIDs are to the programmes of the PAT, by their maps', () => {
    const uses = streamUses(patPrograms([PAT]), parsePmt([PMT1, PMT2]), (sid) => `S${sid}`)
    expect(uses['4096']).toEqual([{ service: 'S1', sid: 1, what: 'PMT' }])
    expect(uses['4097']).toEqual([{ service: 'S1', sid: 1, what: 'AAC-LATM deu' }])
    /* (a stream without a name of its own: by its stream type) */
    expect(uses['5001']).toEqual([{ service: 'S1', sid: 1, what: '', type: 0x06 }])
    expect(uses['4099']).toEqual([{ service: 'S2', sid: 2, what: 'AAC-LATM' }])
  })

  it('knows a programme whose map is not read yet by the PID of it, and tells keys and a PCR of its own', () => {
    const maps = parsePmt([
      pmt(1, 4200, [{ type: 0x1b, pid: 4097, descs: ca(0x1830, 0x501) }], [...ca(0x0d95, 0x501)]),
    ])
    const uses = streamUses(patPrograms([PAT]), maps, () => '')
    expect(uses['4098']).toEqual([{ service: '', sid: 2, what: 'PMT' }])
    expect(uses['1281']).toEqual([{ service: '', sid: 1, what: 'ECM 0D95 1830' }])
    expect(uses['4200']).toEqual([{ service: '', sid: 1, what: 'PCR' }])
  })
})

describe('insideFinds', () => {
  it('is empty without the streams inside', () => {
    expect(insideFinds(mux(1), null, new Map(), t)).toEqual([])
  })

  it('hangs a find below the one it was found in, and tells the PID that carries it', () => {
    const roots = insideFinds(mux(2, { inside: inside(2) }), null, new Map(), t)
    expect(roots).toHaveLength(1)
    expect(roots[0]).toMatchObject({ pid: 101, rateText: '', tree: null })
    expect(roots[0].kids.map((k) => k.find.id)).toEqual([1, 2])
    expect(roots[0].kids[0].pid).toBe(-1)
  })

  it('calls a find by its label, and as tvheadend does while that is only its address', () => {
    const cur = mux(2, { inside: inside(2) })
    const [, a, b] = (cur.inside as Inside).finds
    expect(findName(a)).toBe('Ensemble A')
    a.label = a.address
    a.name = 'Given name'
    expect(findName(a)).toBe('Given name')
    delete a.name
    expect(findName(a)).toBe('')
    /* (and puts them in the order of what they are called) */
    b.label = 'A feed'
    a.label = 'Z'
    expect(insideFinds(cur, null, new Map(), t)[0].kids.map((k) => k.find.id)).toEqual([2, 1])
  })

  it('takes the rate of a find from the answer before', () => {
    const cur = mux(4, { inside: inside(4) })
    const from = mux(2, { inside: inside(2) })
    const roots = insideFinds(cur, from, new Map(), t)
    /* 250000 bytes a second */
    expect(roots[0].rateText).toBe('2.0 Mbit/s')
    /* (not across two runs of its stage) */
    const again = mux(4, { inside: inside(4) })
    ;(again.inside as Inside).finds[0].run = 2
    expect(insideFinds(again, from, new Map(), t)[0].rateText).toBe('')
  })

  it('takes no rate of a find across two views of the server', () => {
    /* (another view numbers its finds anew) */
    const cur = mux(4, { inside: inside(4), view: 2 })
    const from = mux(2, { inside: inside(2), view: 1 })
    expect(insideFinds(cur, from, new Map(), t)[0].rateText).toBe('')
    expect(insideFinds({ ...cur, view: 1 }, from, new Map(), t)[0].rateText).toBe('2.0 Mbit/s')
  })

  it('shows a stream that stopped without a rate on its programmes, as on its own row', () => {
    const secs = addInside(new Map(), inside(10, true, [PAT, PMT1, PMT2, SDT]))
    const from = mux(10, { inside: inside(10, true) })
    const cur = mux(13, { inside: inside(13, true) })
    /* the mux went on, the stream inside got nothing: its counters are those of before */
    const [, was] = (from.inside as Inside).finds
    Object.assign((cur.inside as Inside).finds[1], {
      ts: was.ts,
      bytes: was.bytes,
      units: was.units,
    })
    const node = insideFinds(cur, from, secs, t)[0].kids[0]
    expect(node.rateText).toBe('0 kbit/s')
    expect(node.tree?.programs.map((g) => `${g.name} ${g.rateText}`)).toEqual([
      'Radio One 0 kbit/s',
      'Radio Two 0 kbit/s',
    ])
    /* (while it runs: the rates since the answer before) */
    const running = insideFinds(mux(13, { inside: inside(13, true) }), from, secs, t)[0].kids[0]
    expect(running.tree?.programs.map((g) => `${g.name} ${g.rateText}`)).toEqual([
      'Radio One 96 kbit/s',
      'Radio Two 48 kbit/s',
    ])
  })

  it('makes the tree of a stream that is unpacked of its own tables', () => {
    const secs = addInside(new Map(), inside(2, true, [PAT, PMT1, PMT2, SDT]))
    const roots = insideFinds(mux(2, { inside: inside(2, true) }), null, secs, t)
    const tree = roots[0].kids[0].tree
    expect(tree?.programs.map((g) => `${g.sid} ${g.name} ${g.pmt}`)).toEqual([
      '1 Radio One 4096',
      '2 Radio Two 4098',
    ])
    expect(tree?.programs[0].pids.map((p) => `${p.pid} ${p.what}`)).toEqual([
      '4096 PMT',
      '4097 AAC-LATM deu',
      '5001 PES private data (0x06)',
    ])
    expect(tree?.programs.every((g) => g.known && g.note === '')).toBe(true)
    /* (a find that is no stream, or not unpacked, has none) */
    expect(roots[0].tree).toBeNull()
    expect(roots[0].kids[1].tree).toBeNull()
  })

  it('calls a programme as tvheadend does where the stream has no SDT', () => {
    const secs = addInside(new Map(), inside(2, true, [PAT, PMT1]))
    const tree = insideFinds(mux(2, { inside: inside(2, true) }), null, secs, t)[0].kids[0].tree
    expect(tree?.programs.map((g) => g.name)).toEqual(['Eins', 'Zwei'])
  })

  it('takes the finds of a transponder of BBFrames to the PID they come in', () => {
    const cur: PidLive = {
      us: 1e6,
      packets: 100,
      nulls: 0,
      tei: 0,
      pids: 1,
      list: [{ pid: 270, packets: 100, bbframes: { frames: 10, hem: 0, dfl_bits: 1000 } }],
      inside: {
        us: 1,
        gen: 0,
        packets: 100,
        finds: [{ id: 0, parent: -1, stage: 'gse', title: 'GSE', address: '', out: 'IP', open: true, run: 1 }],
      },
    }
    expect(insideFinds(cur, null, new Map(), t)[0].pid).toBe(270)
  })
})

describe('insideRows', () => {
  const patMux = [
    { program: 7, pid: 100 },
    { program: 8, pid: 300 },
  ]
  const rowsOf = (cur: PidLive, secs: InsideSections, open: Open) =>
    insideRows(pidTree(cur, null, t, undefined, patMux), insideFinds(cur, null, secs, t), open)

  it('is the tree of the mux without finds', () => {
    const rows = rowsOf(mux(2), new Map(), always)
    expect(rows.some((r) => r.find || r.inside || r.carries)).toBe(false)
    expect(rows[0]).toMatchObject({ key: 'pat', level: 0, open: true })
  })

  it('puts the finds below the PID that carries them, and theirs below them', () => {
    const rows = rowsOf(mux(2, { inside: inside(2) }), new Map(), (_k, _n, kind) => kind !== 'stream')
    expect(lines(rows)).toEqual([
      '0 pid 0',
      '1 Carrier',
      '2 pid 100',
      '2 pid 101',
      '3 MPE PID 101',
      '4 DAB (EDI) Ensemble A',
      '4 External MPX feed',
      '1 TV',
      '2 pid 200',
      '0 null',
    ])
    const carrier = rows[3]
    expect(carrier).toMatchObject({ key: 'c:sid:7:101:DSM-CC (0x0D)', kids: 1, open: true })
    expect(rows[4]).toMatchObject({ key: 'f:0', kids: 2, open: true })
    /* a stream can be opened, one only told of cannot */
    expect(rows[5]).toMatchObject({ key: 's:1', kids: 1, open: false })
    expect(rows[6]).toMatchObject({ key: 'f:2', kids: 0, open: false })
    expect(rows[1].carries).toBe('MPE')
    expect(rows[7].carries).toBeUndefined()
    expect(openStreams(rows)).toEqual([])
  })

  it('tells of the streams in the row of the programme when its PIDs do not show', () => {
    const rows = rowsOf(mux(2, { inside: inside(2) }), new Map(), (_k, _n, kind) => kind === 'pat')
    expect(lines(rows)).toEqual(['0 pid 0', '1 Carrier', '1 TV', '0 null'])
    expect(rows[1].carries).toBe('MPE')
  })

  it('asks for a stream whose row is open, and shows its own tree below it', () => {
    const cur = mux(2, { inside: inside(2, true) })
    const secs = addInside(new Map(), inside(2, true, [PAT, PMT1, PMT2, SDT]))
    const asked: string[] = []
    const rows = rowsOf(cur, secs, (key, _n, kind, programs) => {
      asked.push(`${kind} ${key} ${programs}`)
      return true
    })
    expect(openStreams(rows)).toEqual([1])
    expect(lines(rows).slice(4, 17)).toEqual([
      '3 MPE PID 101',
      '4 DAB (EDI) Ensemble A',
      '5 pid 0',
      '6 Radio One',
      '7 pid 4096',
      '7 pid 4097',
      '7 pid 5001',
      '6 Radio Two',
      '7 pid 4098',
      '7 pid 4099',
      '5 pid 17',
      '4 External MPX feed',
      '1 TV',
    ])
    const one = rows[7]
    expect(one).toMatchObject({ key: 's:1/sid:1', level: 6 })
    expect(one.inside?.find.id).toBe(1)
    expect(one.scale).toBeGreaterThan(0)
    /* (the rows of the mux itself are of no stream) */
    expect(rows[1].inside).toBeUndefined()
    expect(asked).toContain('stream s:1 0')
    expect(asked).toContain('pat s:1/pat 2')
    expect(asked).toContain('group s:1/sid:1 2')
    /* (the programme of the mux whose PID carries the streams, and that PID) */
    expect(asked).toContain('carrier sid:7 2')
    expect(asked).toContain('group sid:8 2')
    expect(asked).toContain('carry c:sid:7:101:DSM-CC (0x0D) 0')
    expect(new Set(rows.map((r) => r.key)).size).toBe(rows.length)
  })

  it('gives every row a key of its own where a programme map lists a PID twice', () => {
    const twice = pmt(1, 4097, [
      { type: 0x11, pid: 4097 },
      { type: 0x06, pid: 5001 },
      { type: 0x06, pid: 5001 },
    ])
    const cur = mux(2, { inside: inside(2, true) })
    const secs = addInside(new Map(), inside(2, true, [PAT, twice, PMT2, SDT]))
    const rows = rowsOf(cur, secs, always)
    expect(rows.filter((r) => r.pid?.pid === 5001)).toHaveLength(1)
    expect(new Set(rows.map((r) => r.key)).size).toBe(rows.length)
  })

  it('shows a stream that is asked for and not unpacked yet without rows below it', () => {
    const rows = rowsOf(mux(2, { inside: inside(2) }), new Map(), always)
    expect(openStreams(rows)).toEqual([1])
    expect(lines(rows).slice(4, 7)).toEqual(['3 MPE PID 101', '4 DAB (EDI) Ensemble A', '4 External MPX feed'])
  })

  it('puts a find of no PID of the mux after its rows', () => {
    const cur = mux(2, { inside: inside(2) })
    ;(cur.inside as Inside).finds[0].address = 'pid=999'
    const rows = rowsOf(cur, new Map(), (_k, _n, kind) => kind !== 'stream')
    expect(lines(rows).slice(-4)).toEqual([
      '0 null',
      '0 MPE PID 101',
      '1 DAB (EDI) Ensemble A',
      '1 External MPX feed',
    ])
    expect(rows.some((r) => r.carries)).toBe(false)
  })
})

describe('a stream looked at through the descrambler of its programme', () => {
  const patMux = [
    { program: 7, pid: 100 },
    { program: 8, pid: 300 },
  ]
  const look = (extra: Partial<InsideThrough> = {}): InsideThrough => ({
    sid: 7,
    pid: 101,
    stage: 'pid-ts',
    title: 'TS in a PID',
    address: 'pid=101',
    state: 'wait',
    finds: 0,
    looks: 0,
    ...extra,
  })
  const withLook = (th: InsideThrough, finds = false): PidLive => {
    const cur = mux(2, { inside: inside(2) })
    const ins = cur.inside as Inside
    if (!finds) ins.finds = []
    ins.through = [th]
    return cur
  }
  const rowsOf = (cur: PidLive) =>
    insideRows(pidTree(cur, null, t, undefined, patMux), insideFinds(cur, null, new Map(), t), always)

  it('says what the look does while it has no find', () => {
    expect(throughText(look(), t)).toBe('waiting for the key of programme 7')
    expect(throughText(look({ state: 'nokey', why: 'No descrambler' }), t)).toBe(
      'no key for programme 7, asked again in a while (No descrambler)'
    )
    expect(throughText(look({ state: 'failed' }), t)).toBe('programme 7 does not start')
    expect(throughText(look({ state: 'open' }), t)).toBe('programme 7 is descrambled, looking what is in it')
    expect(throughText(look({ state: 'open', looks: 1 }), t)).toBe(
      'programme 7 is descrambled, no stream found in it'
    )
    /* (its finds tell the rest) */
    expect(throughText(look({ state: 'open', finds: 1, looks: 1 }), t)).toBe('')
  })

  it('says what the server says of a look in a state the page does not know', () => {
    const refused = look({ why: 'The service is in use' })
    Object.assign(refused, { state: 'refused' })
    expect(throughText(refused, t)).toBe('programme 7: The service is in use')
    delete refused.why
    expect(throughText(refused, t)).toBe('programme 7: refused')
  })

  it('is a row below the PID of the stream, and opens the programme for it', () => {
    const rows = rowsOf(withLook(look({ state: 'nokey' })))
    expect(lines(rows).slice(0, 5)).toEqual([
      '0 pid 0',
      '1 Carrier',
      '2 pid 100',
      '2 pid 101',
      '3  Through the descrambler',
    ])
    expect(rows[3]).toMatchObject({ kids: 1, open: true })
    expect(rows[4]).toMatchObject({ kids: 0, open: false })
    expect(rows[4].find?.find.info).toBe('no key for programme 7, asked again in a while')
    /* (it is no stream the programme carries: nothing to tell in its row) */
    expect(rows[1].carries).toBeUndefined()
    expect(openStreams(rows)).toEqual([])
  })

  it('gives way to the finds of the look', () => {
    const cur = withLook(look({ state: 'open', finds: 1, looks: 1 }), true)
    ;(cur.inside as Inside).finds[0].via = 7
    const rows = rowsOf(cur)
    expect(lines(rows).some((l) => l.includes('Through the descrambler'))).toBe(false)
    expect(rows.find((r) => r.find?.find.id === 0)?.find?.find.via).toBe(7)
    expect(rows[1].carries).toBe('MPE')
  })
})

describe('the input streams of a carrier read as BBFrames', () => {
  const streams = (cur: PidLive) =>
    frameFinds(insideFinds(cur, null, new Map(), t), pidFrames(cur, null, t) as Frames, t)
  const rowsOf = (cur: PidLive, open: Open) =>
    insideRows(pidTree(withoutFrames(cur), null, t), streams(cur), open, false, true)

  it('are the top of the tree, by ISI: the find that unpacks one, with what the stream takes', () => {
    const roots = streams(carrier(10))
    expect(roots.map((r) => `${r.find.title} ${r.find.label} ${r.carrier?.rateText} ${r.carrier?.share}`)).toEqual([
      'TS ISI 12 60.0 Mbit/s 60',
      'TS ISI 13 30.0 Mbit/s 30',
      ' ISI 20 10.0 Mbit/s 10',
    ])
    expect(roots.every((r) => r.carrier?.max === 60)).toBe(true)
    /* (the one nothing was found in is no find of the server) */
    expect(roots[2].find).toMatchObject({ id: -1020, address: 'stream=20', told: true })
    expect(roots[0].find.id).toBe(1)
  })

  it('give their frames as a capture, each by its number; a single stream all the carrier has', () => {
    const cur = carrier(10)
    const roots = streams(cur)
    const finds = cur.inside?.finds ?? []
    expect(roots.map((r) => framesPath('m1', finds, r))).toEqual([
      'stream/mux/m1?pcap=frames%20stream%3D12&secs=10',
      'stream/mux/m1?pcap=frames%20stream%3D13&secs=10',
      'stream/mux/m1?pcap=frames%20stream%3D20&secs=10',
    ])
    expect(roots.map((r) => framesName('11606V', r))).toEqual([
      '11606V ISI 12 frames.pcap',
      '11606V ISI 13 frames.pcap',
      '11606V ISI 20 frames.pcap',
    ])
    const single = { ...roots[2], find: { ...roots[2].find, address: '' } }
    expect(framesPath('m1', finds, single, 30)).toBe('stream/mux/m1?pcap=frames&secs=30')
    expect(framesName('11606V', single)).toBe('11606V frames.pcap')
  })

  it('show without the streams inside too', () => {
    const roots = streams(carrier(10, false))
    expect(roots.map((r) => r.find.label)).toEqual(['ISI 12', 'ISI 13', 'ISI 20'])
    expect(roots.every((r) => r.find.told && r.carrier)).toBe(true)
  })

  it('are one row for a carrier of one stream, the find of the carrier when there is one', () => {
    const cur = carrier(10)
    Object.assign(cur.list?.[0].bbframes ?? {}, { matype: 0xb0, isis: undefined, isi_bits: undefined })
    ;(cur.inside as Inside).finds = [
      { id: 0, parent: -1, stage: 'gse', title: 'GSE', address: '', out: 'IP', open: true, run: 1 },
      { id: 1, parent: 0, stage: 'nip', title: 'DVB-NIP', address: '224.0.0.1:1', label: 'B1', out: 'TS', stream: true },
    ]
    const roots = streams(cur)
    expect(roots).toHaveLength(1)
    expect(roots[0]).toMatchObject({ carrier: { rateText: '100.0 Mbit/s', share: 100, max: 100 } })
    expect(roots[0].kids.map((k) => k.find.label)).toEqual(['B1'])
    cur.inside = undefined
    expect(streams(cur).map((r) => r.find.label)).toEqual(['Input stream'])
  })

  it('give the numbers of a stream once, and keep what was found in none of them', () => {
    const cur = carrier(10)
    ;(cur.inside as Inside).finds.push(
      { id: 2, parent: -1, stage: 'gse', title: 'GSE', address: 'stream=12', out: 'IP' },
      { id: 3, parent: -1, stage: 'gse', title: 'GSE', address: 'stream=99', out: 'IP' }
    )
    const roots = streams(cur)
    expect(roots.map((r) => `${r.find.id} ${r.carrier ? 'numbers' : '-'}`)).toEqual([
      '1 numbers',
      '2 -',
      '0 numbers',
      '-1020 numbers',
      '3 -',
    ])
  })

  it('are the rows of the tree: no PID of the packing, a stream opens to its own tree', () => {
    const rows = rowsOf(carrier(10), (_k, _n, kind) => kind !== 'stream')
    expect(lines(rows)).toEqual(['0 TS ISI 12', '0 TS ISI 13', '0  ISI 20'])
    expect(rows.map((r) => `${r.key} ${r.kids}`)).toEqual(['s:1 1', 's:0 1', 'f:-1020 0'])
    expect(openStreams(rowsOf(carrier(10), always))).toEqual([1, 0])
  })

  it('come before what else the view counted', () => {
    const cur = carrier(10)
    cur.list?.push({ pid: 300, packets: 100, es: 'h264' })
    cur.packets += 100
    cur.pids = 2
    expect(lines(rowsOf(cur, always)).slice(0, 5)).toEqual([
      '0 TS ISI 12',
      '0 TS ISI 13',
      '0  ISI 20',
      '0 other',
      '1 pid 300',
    ])
  })
})


describe('the capture of the IP datagrams of a find', () => {
  const finds = inside(1).finds

  it('is the chain of its stage on the mux in view, for some seconds', () => {
    expect(capturePath('m1', finds, finds[0])).toBe('stream/mux/m1?pcap=mpe%20pid%3D101&secs=10&only=multicast')
    expect(capturePath('m1', finds, finds[0], 60)).toBe('stream/mux/m1?pcap=mpe%20pid%3D101&secs=60&only=multicast')
  })

  it('is none of a find that gives a transport stream, or that is told only', () => {
    expect(capturePath('m1', finds, finds[1])).toBeNull()
    expect(capturePath('m1', finds, { ...finds[0], told: true })).toBeNull()
  })

  it('takes the way of the view, so the capture joins its tune and turns no dish', () => {
    expect(capturePath('m1', finds, finds[0], 10, 'rotor')).toBe(
      'stream/mux/m1?pcap=mpe%20pid%3D101&secs=10&path=rotor&only=multicast'
    )
    /* an unknown or absent way adds nothing */
    expect(capturePath('m1', finds, finds[0], 10, 'left')).not.toContain('path=')
    expect(capturePath('m1', finds, finds[0])).not.toContain('path=')
  })

  it('goes down through the stages above a find', () => {
    const ts: InsideFind = { id: 5, parent: -1, stage: 'pid-ts', title: 'TS in a PID', address: 'pid=8008', out: 'TS' }
    const gs: InsideFind = { id: 6, parent: 5, stage: 't2mi', title: 'T2-MI', address: 'pid=4096', out: 'GS' }
    const ip: InsideFind = { id: 7, parent: 6, stage: 'gse', title: 'GSE', address: '', out: 'IP' }
    expect(capturePath('m1', [ts, gs, ip], ip)).toBe(
      `stream/mux/m1?pcap=${encodeURIComponent('pid-ts pid=8008 / t2mi pid=4096 / gse')}&secs=10&only=multicast`
    )
    /* (a find whose stage above is not told: no chain) */
    expect(capturePath('m1', [ts, ip], ip)).toBeNull()
  })

  it('is none where the find, or one above it, came through the descrambler of a programme', () => {
    expect(capturePath('m1', finds, { ...finds[0], via: 7 })).toBeNull()
    const top: InsideFind = { id: 5, parent: -1, stage: 'pid-ts', title: 'TS in a PID', address: 'pid=8008', out: 'TS', via: 7 }
    const ip: InsideFind = { id: 6, parent: 5, stage: 'mpe', title: 'MPE', address: 'pid=300', out: 'IP' }
    expect(capturePath('m1', [top, ip], ip)).toBeNull()
  })

  it('is of the frames at a find that gives frames, and none of frames at another', () => {
    const node = (find: InsideFind) => ({ find, pid: -1, kids: [], rateText: '', tree: null })
    const t2: InsideFind = { id: 5, parent: -1, stage: 't2mi', title: 'T2-MI', address: 'pid=4096', out: 'GS' }
    expect(framesPath('m1', [t2], node(t2))).toBe(`stream/mux/m1?pcap=${encodeURIComponent('t2mi pid=4096 / frames')}&secs=10`)
    expect(framesName('12188H', node(t2))).toBe('12188H T2-MI pid=4096 frames.pcap')
    expect(framesPath('m1', [t2], node({ ...t2, told: true }))).toBeNull()
    expect(framesPath('m1', [t2], node({ ...t2, via: 7 }))).toBeNull()
    expect(framesPath('m1', finds, node(finds[0]))).toBeNull()
  })

  it('names its file by the mux and the find', () => {
    expect(captureName('11976.9H', finds[0])).toBe('11976.9H MPE PID 101.pcap')
    expect(captureName('12092.1H D1/x', { ...finds[0], label: undefined })).toBe('12092.1H D1-x MPE pid=101.pcap')
  })
})

describe('the rows by the numbers of the finds', () => {
  it('knows the keys that hold for one view of the server only', () => {
    const rows = insideRows(
      pidTree(mux(2, { inside: inside(2, true) }), null, t),
      insideFinds(
        mux(2, { inside: inside(2, true) }),
        null,
        addInside(new Map(), inside(2, true, [PAT, PMT1, PMT2, SDT])),
        t
      ),
      always
    )
    const keys = rows.filter((r) => r.kids).map((r) => r.key)
    /* the rows of the finds, and all below a stream that is unpacked */
    expect(keys.filter(isFindKey)).toEqual(['f:0', 's:1', 's:1/pat', 's:1/sid:1', 's:1/sid:2'])
    /* the rows of the mux itself hold for any view */
    expect(keys.filter((k) => !isFindKey(k))).toEqual([
      'pat',
      'sid:7',
      'c:sid:7:101:DSM-CC (0x0D)',
      'sid:8',
    ])
    expect(['f:-1020', 'f:-2000', 's:3/c:sid:1:5001:x'].every(isFindKey)).toBe(true)
    expect(['pat', 'pid:1', 'other', 'null', 'svc:One'].some(isFindKey)).toBe(false)
  })
})

describe('cutRows', () => {
  it('leaves a tree of few rows as it is, and cuts one of too many', () => {
    const rows = insideRows(pidTree(mux(2), null, t), [], always)
    expect(cutRows(rows)).toEqual({ rows, more: 0 })
    expect(cutRows(rows).rows).toBe(rows)
    const cut = cutRows(rows, 3)
    expect(cut.rows).toEqual(rows.slice(0, 3))
    expect(cut.more).toBe(rows.length - 3)
  })
})
