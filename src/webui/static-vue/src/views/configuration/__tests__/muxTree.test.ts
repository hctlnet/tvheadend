// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Tvheadend contributors

import { afterEach, describe, expect, it } from 'vitest'
import { clearLocale, switchLocale } from '@/test/__helpers__/switchLocale'
import {
  addressText,
  compareNetworks,
  networkGroup,
  compareText,
  orbitalOf,
  buildMuxTree,
  enabledMuxes,
  isIptv,
  isOneRow,
  serviceDataName,
  serviceKindName,
  serviceTypeTitle,
  levelText,
  MUX_FIELDS,
  headIds,
  muxHead,
  nodesTo,
  orbitalText,
  scanLockText,
  scanResultText,
  scanResultTitle,
  cnWays,
  cnNeedText,
  cnNeedTitle,
  caidList,
  containsMatch,
  countMuxes,
  exactMatch,
  expandableKeys,
  filterTree,
  muxSearchText,
  muxTypeLabel,
  nodeAddress,
  nodeInfo,
  nodeType,
  parseChain,
  parseFoundStreams,
  contentName,
  withContent,
  isCarrier,
  ownServiceCount,
  pathTo,
  radioFrequency,
  isStation,
  ensembleId,
  idText,
  muxOnid,
  muxTsid,
  stageOf,
  scanEnabled,
  scanPending,
  scanQueued,
  scanResultName,
  servicesByMux,
  serviceTypeName,
  shortName,
  stagesFrom,
  subtreeCounts,
  tuningLabel,
  type DecapStage,
  type MuxRow,
  type MuxTreeNode,
  type ServiceRow,
} from '../muxTree'

function labels(nodes: MuxTreeNode[]): string[] {
  return nodes.map((n) => n.label)
}

/* the stages of tvh-decap and its plugins, as `decap/stage/list` gives them */
const STAGES: DecapStage[] = [
  { name: 'mpe', title: 'MPE datagram sections', in: 'TS', out: 'IP' },
  { name: 'udp-ts', title: 'TS in UDP', in: 'IP', out: 'TS' },
  { name: 'bbf-ts', title: 'TS in BBFrames', in: 'GS', out: 'TS' },
  { name: 'gse', title: 'GSE', in: 'GS', out: 'IP' },
  { name: 't2mi', title: 'T2-MI', in: 'TS', out: 'GS', plugin: 't2mi' },
  { name: 'pid-ts', title: 'TS piped in a PID', in: 'TS', out: 'TS', plugin: 't2mi' },
  { name: 'dab-edi', title: 'DAB ensemble in UDP (EDI)', in: 'IP', out: 'TS', plugin: 'dab' },
  { name: 'dab-eti', title: 'DAB ensemble as ETI-NA', in: 'TS', out: 'TS', plugin: 'dab' },
  { name: 'dab-air', title: 'DAB on air', in: 'IQ', out: 'TS', plugin: 'dab-air' },
  { name: 'fm-ip', title: 'FM as datagrams', in: 'IQ', out: 'IP', plugin: 'test' },
]
const titles = new Map(STAGES.map((s) => [s.name, s.title]))
const stageTitle = (name: string) => titles.get(name)
const outs = new Map(STAGES.map((s) => [s.name, s.out]))
const stageOut = (name: string) => outs.get(name)

/* a sub-mux of `parent` by its chain; the server names it by its label,
 * else the address of its last stage, else the title of that stage */
function sub(uuid: string, parent: string, parentName: string, chain: string, label = '', extra: Partial<MuxRow> = {}): MuxRow {
  const stages = parseChain(chain)
  const last = stages[stages.length - 1]
  const subName = label || last.address || (titles.get(last.name) ?? last.name)
  return {
    uuid,
    name: `${parentName} ${subName}`,
    parent,
    chain,
    label,
    sub_name: subName,
    sub_type: titles.get(last.name) ?? last.name,
    stream_kind: 'TS',
    ...extra,
  }
}

/* 0.8W 10717V: input stream 4 is a TS of its own, input stream 171 is GSE
 * with eight DAB ensembles in it (EDI), two of them without a name */
function thor(): MuxRow[] {
  const ens = (n: number, label = '') =>
    sub(`e${n}`, 't', '10717V', `gse stream=171 / dab-edi 239.199.2.${n}:1234`, label, {
      scan_result: n === 8 ? 2 : 1,
      num_svc: 10,
      num_chn: n === 1 ? 2 : 0,
    })
  return [
    { uuid: 't', name: '10717V', frames: true, stream_kind: 'GS', delsys: 'DVB-S2', scan_result: 1 },
    sub('i4', 't', '10717V', 'bbf-ts stream=4', 'ISI 4', { scan_result: 1, num_svc: 5 }),
    ens(1, 'NRK Riks'),
    ens(2, 'NRK Reg1'),
    ens(3, 'NRK Reg2'),
    ens(4, 'NRK Reg3'),
    ens(5, 'NRK Reg4'),
    ens(6, 'NRK Reg5'),
    ens(7),
    ens(8),
  ]
}

describe('parseChain', () => {
  it('cuts a chain into stages and addresses as the server does', () => {
    expect(parseChain('bbf-ts stream=3')).toEqual([{ name: 'bbf-ts', address: 'stream=3' }])
    expect(parseChain('t2mi pid=4096 / bbf-ts stream=0')).toEqual([
      { name: 't2mi', address: 'pid=4096' },
      { name: 'bbf-ts', address: 'stream=0' },
    ])
    expect(parseChain('bbf-ts')).toEqual([{ name: 'bbf-ts', address: '' }])
    expect(parseChain(' mpe  pid=1022/udp-ts 239.1.2.3:1234 ')).toEqual([
      { name: 'mpe', address: 'pid=1022' },
      { name: 'udp-ts', address: '239.1.2.3:1234' },
    ])
    expect(parseChain('')).toEqual([])
    expect(parseChain(undefined)).toEqual([])
  })
})

describe('addressText', () => {
  it('shows a PID and a group as where a node is, without what follows them', () => {
    expect(addressText({ name: 'mpe', address: 'pid=301' })).toBe('PID 301')
    expect(addressText({ name: 'dab-eti', address: 'pid=1000;pad=0;bit=0;inv=0' })).toBe('PID 1000')
    expect(addressText({ name: 'ext', address: '239.0.10.52:5052;cmd=micrompx' })).toBe('239.0.10.52:5052')
    /* an input stream of a transponder: its number is in its name */
    expect(addressText({ name: 'bbf-ts', address: 'stream=5' })).toBe('')
    expect(addressText({ name: 'gse', address: 'stream=171' })).toBe('')
    /* a PLP of the T2 signal in a PID */
    expect(addressText({ name: 'bbf-ts', address: 'stream=5' }, { name: 't2mi', address: 'pid=4096' })).toBe('PLP 5')
    expect(addressText({ name: 'bbf-ts', address: '' })).toBe('')
  })
})

describe('muxTypeLabel', () => {
  it('names a mux at the top by what it gives, a sub-mux by its last stage', () => {
    expect(muxTypeLabel({ uuid: 'a' })).toBe('TS')
    expect(muxTypeLabel({ uuid: 'b', frames: true, stream_kind: 'GS' })).toBe('BBFrames')
    expect(muxTypeLabel({ uuid: 'c', stream_kind: 'IQ' })).toBe('IQ')
    expect(muxTypeLabel({ uuid: 'd', parent: 'a', chain: 'bbf-ts stream=3', sub_type: 'TS in BBFrames' })).toBe(
      'TS in BBFrames',
    )
    /* a server without sub_type: the name of the stage */
    expect(muxTypeLabel({ uuid: 'e', parent: 'a', chain: 't2mi pid=4096 / bbf-ts stream=0' })).toBe('bbf-ts')
  })
})

describe('buildMuxTree', () => {
  it('puts the sub-muxes below their transponder, named by sub_name', () => {
    const rows: MuxRow[] = [
      { uuid: 'b', name: '12092H', frames: true },
      { uuid: 'a', name: '11727V' },
      sub('s2', 'b', '12092H', 'bbf-ts stream=2', 'ISI 2'),
      sub('s1', 'b', '12092H', 'bbf-ts stream=1', 'ISI 1'),
    ]
    const tree = buildMuxTree(rows, stageTitle)
    expect(labels(tree)).toEqual(['11727V', '12092H'])
    expect(labels(tree[1].children)).toEqual(['ISI 1', 'ISI 2'])
    expect(nodeType(tree[1].children[0])).toBe('TS in BBFrames')
    expect(nodeAddress(tree[1].children[0])).toBe('')
    expect(nodeType(tree[1])).toBe('Multistream')
    expect(countMuxes(tree)).toBe(4)
    expect(expandableKeys(tree)).toEqual(['b'])
  })

  it('names a sub-mux by the rest of its name on a server without sub_name', () => {
    const tree = buildMuxTree([
      { uuid: 't', name: '12226V' },
      { uuid: 'x', name: '12226V ISI 14', parent: 't', chain: 'bbf-ts stream=14' },
    ])
    expect(labels(tree[0].children)).toEqual(['ISI 14'])
  })

  it('sorts frequencies numerically', () => {
    const tree = buildMuxTree([
      { uuid: '1', name: '9750H' },
      { uuid: '2', name: '12092H' },
      { uuid: '3', name: '10744V' },
    ])
    expect(labels(tree)).toEqual(['9750H', '10744V', '12092H'])
  })

  it('shows the input streams by number before the other sub-muxes, those by label', () => {
    const tree = buildMuxTree(
      [
        { uuid: 't', name: '12226V', frames: true },
        sub('c', 't', '12226V', 'bbf-ts stream=20'),
        sub('a', 't', '12226V', 'bbf-ts stream=3'),
        sub('b', 't', '12226V', 'bbf-ts stream=14'),
        sub('z', 't', '12226V', 'pid-ts pid=101', 'Feed 10'),
        sub('y', 't', '12226V', 'pid-ts pid=100', 'Feed 9'),
      ],
      stageTitle,
    )
    expect(labels(tree[0].children)).toEqual(['stream=3', 'stream=14', 'stream=20', 'Feed 9', 'Feed 10'])
    expect(tree[0].children.map((n) => n.stream)).toEqual([3, 14, 20, null, null])
  })

  it('puts the DAB ensembles of a GSE stream below a level of it, as on air (0.8W 10717V)', () => {
    const tree = buildMuxTree(thor(), stageTitle)
    const t = tree[0]
    expect(labels(t.children)).toEqual(['ISI 4', 'ISI 171'])
    const gse = t.children[1]
    expect(gse.virtual).toMatchObject({ name: 'gse', address: 'stream=171', title: 'GSE' })
    expect(gse.stream).toBe(171)
    expect(nodeType(gse)).toBe('GSE')
    expect(nodeAddress(gse)).toBe('')
    /* by label, the two without one by their address */
    expect(labels(gse.children)).toEqual([
      '239.199.2.7:1234',
      '239.199.2.8:1234',
      'NRK Reg1',
      'NRK Reg2',
      'NRK Reg3',
      'NRK Reg4',
      'NRK Reg5',
      'NRK Riks',
    ])
    expect(nodeType(gse.children[0])).toBe('DAB ensemble in UDP (EDI)')
    expect(nodeAddress(gse.children[0])).toBe('239.199.2.7:1234')
    /* the group is no mux: not counted, its sums are those of its ensembles */
    expect(countMuxes(tree)).toBe(10)
    expect(subtreeCounts(gse)).toEqual({ svc: 80, chn: 2 })
    expect(subtreeCounts(t)).toEqual({ svc: 85, chn: 2 })
    expect(expandableKeys(tree)).toEqual(['t', gse.key])
    expect(pathTo(tree, 'e7')).toEqual(['t', gse.key])
    expect(pathTo(tree, gse.key)).toBeNull()
  })

  it('calls a sub-mux below a level as the server calls it there', () => {
    const rows: MuxRow[] = [
      { uuid: 't', name: '10717V', frames: true, stream_kind: 'GS', found_streams: 'gse stream=171\tISI 171\t' },
      {
        uuid: 'e',
        name: '10717V ISI 171 Riks',
        parent: 't',
        chain: 'gse stream=171 / dab-edi 239.199.2.8:1234',
        sub_name: 'Riks',
        sub_type: 'DAB ensemble in UDP (EDI)',
      },
    ]
    const gse = buildMuxTree(rows, stageTitle)[0].children[0]
    expect(gse.label).toBe('ISI 171')
    expect(labels(gse.children)).toEqual(['Riks'])
    /* where it is below the level: the group, not the stream again */
    expect(nodeAddress(gse.children[0])).toBe('239.199.2.8:1234')
    expect(nodeType(gse.children[0])).toBe('DAB ensemble in UDP (EDI)')
  })

  /* 5W 12606V: input stream 5 carries a T2 signal of one PLP in T2-MI on
   * PID 4096, in its data service 800 */
  function wrrr(): MuxRow[] {
    return [
      { uuid: 't', name: '12606V', frames: true, stream_kind: 'GS', num_svc: 0 },
      {
        uuid: 'i5',
        name: '12606V ISI 5',
        parent: 't',
        chain: 'bbf-ts stream=5',
        sub_name: 'ISI 5',
        sub_type: 'TS in BBFrames',
        stream_kind: 'TS',
        num_svc: 2,
        found_streams: 't2mi pid=4096\tT2MI 4096\t1 PLP',
      },
      {
        uuid: 'm',
        name: '12606V ISI 5 T2MI 4096',
        parent: 'i5',
        chain: 't2mi pid=4096 / bbf-ts',
        parent_service: 800,
        sub_name: 'T2MI 4096',
        sub_type: 'TS in BBFrames',
        stream_kind: 'TS',
        num_svc: 19,
        num_chn: 3,
      },
    ]
  }

  it('shows the sub-mux of a T2-MI PID in the mux it is in: the PID is where it is, no level', () => {
    const tree = buildMuxTree(wrrr(), stageTitle)
    const isi = tree[0].children[0]
    expect(isi.label).toBe('ISI 5')
    const t2mi = isi.children[0]
    expect(isi.children).toHaveLength(1)
    expect(t2mi.virtual).toBeUndefined()
    expect(t2mi.key).toBe('m')
    expect(t2mi.label).toBe('T2MI 4096')
    /* what leads to it, stage by stage, and where */
    expect(nodeType(t2mi)).toBe('T2-MI · TS in BBFrames')
    expect(nodeAddress(t2mi)).toBe('PID 4096')
    expect(nodeInfo(t2mi)).toBe('1 PLP')
    expect(pathTo(tree, 'm')).toEqual(['t', 'i5'])
    expect(countMuxes(tree)).toBe(3)
    expect(muxSearchText(t2mi)).toContain('t2-mi')
  })

  it('shows what a sub-mux carries by the last scan of its parent', () => {
    const rows = wrrr()
    /* (else what the scan found in the PID it is in) */
    expect(nodeInfo(buildMuxTree(rows, stageTitle)[0].children[0].children[0])).toBe('1 PLP')
    rows[2].sub_info = '19 services'
    const t2mi = buildMuxTree(rows, stageTitle)[0].children[0].children[0]
    expect(nodeInfo(t2mi)).toBe('19 services')
  })

  it('takes the carrier of a sub-mux from the sub-mux; the service of a find on its way is not among the services', () => {
    const rows = wrrr()
    rows[1].found_streams += '\t800'
    const t2mi = buildMuxTree(rows, stageTitle)[0].children[0].children[0]
    expect(t2mi.key).toBe('m')
    expect(t2mi.carrier).toEqual({ mux: 'i5', sid: 800 })
    delete rows[2].parent_service
    const only = buildMuxTree(rows, stageTitle)[0].children[0]
    expect(only.carriers).toEqual([800])
    expect(only.children[0].carrier).toBeUndefined()
  })

  it('shows the PLPs of a T2-MI PID side by side, each a sub-mux of the mux the PID is in', () => {
    const rows = wrrr().slice(0, 2)
    rows.push(
      { ...wrrr()[2], uuid: 'p0', chain: 't2mi pid=4096 / bbf-ts stream=0', sub_name: 'T2MI 4096 PLP 0' },
      { ...wrrr()[2], uuid: 'p1', chain: 't2mi pid=4096 / bbf-ts stream=1', sub_name: 'T2MI 4096 PLP 1' },
    )
    const isi = buildMuxTree(rows, stageTitle)[0].children[0]
    expect(labels(isi.children)).toEqual(['T2MI 4096 PLP 0', 'T2MI 4096 PLP 1'])
    expect(isi.children.every((n) => !n.virtual)).toBe(true)
    expect(isi.children.map((n) => nodeAddress(n))).toEqual(['PID 4096 · PLP 0', 'PID 4096 · PLP 1'])
    /* the input stream itself: no address, its number is its name */
    expect(nodeAddress(isi)).toBe('')
    /* no input streams of the mux they are in: of the T2 signal in its PID */
    expect(isi.children.map((n) => n.stream)).toEqual([null, null])
    expect(nodeType(isi)).toBe('TS in BBFrames')
  })

  it('makes a level of a GSE stream inside a PID, the PID in its address', () => {
    const rows: MuxRow[] = [
      {
        uuid: 't',
        name: '11034V',
        found_streams: 't2mi pid=4096\tT2MI 4096\t1 PLP\nt2mi pid=4096 / gse stream=0\tISI 0\tGSE: 100 % IPv4',
      },
      {
        uuid: 'u',
        name: '11034V ISI 0 239.1.2.3:1234',
        parent: 't',
        chain: 't2mi pid=4096 / gse stream=0 / udp-ts 239.1.2.3:1234',
        sub_name: '239.1.2.3:1234',
        sub_type: 'TS in UDP',
      },
    ]
    const kids = buildMuxTree(rows, stageTitle)[0].children
    expect(kids).toHaveLength(1)
    const level = kids[0]
    expect(level.virtual).toMatchObject({ name: 'gse', address: 'stream=0' })
    expect(level.label).toBe('ISI 0')
    expect(nodeType(level)).toBe('T2-MI · GSE')
    expect(nodeAddress(level)).toBe('PID 4096 · PLP 0')
    expect(nodeInfo(level)).toBe('GSE: 100 % IPv4')
    /* a stream of the T2 signal in the PID, not of the transponder */
    expect(level.stream).toBeNull()
    expect(nodeType(buildMuxTree(rows, stageTitle)[0])).toBe('TS')
    expect(level.children.map((n) => [n.key, n.label, nodeType(n), nodeAddress(n)])).toEqual([
      ['u', '239.1.2.3:1234', 'TS in UDP', '239.1.2.3:1234'],
    ])
  })

  it('shows two T2-MI PIDs of a transponder as two sub-muxes, their carriers not among its services (12285V)', () => {
    const t2mi = (uuid: string, pid: number, sid: number, svc: number): MuxRow => ({
      uuid,
      name: `12285V T2MI ${pid}`,
      parent: 't',
      chain: `t2mi pid=${pid} / bbf-ts`,
      parent_service: sid,
      sub_name: `T2MI ${pid}`,
      sub_type: 'TS in BBFrames',
      num_svc: svc,
    })
    const tree = buildMuxTree(
      [
        {
          uuid: 't',
          name: '12285V',
          num_svc: 3,
          found_streams: 't2mi pid=4096\tT2MI 4096\t1 PLP\nt2mi pid=4097\tT2MI 4097\t1 PLP',
        },
        t2mi('a', 4096, 800, 19),
        t2mi('b', 4097, 801, 7),
      ],
      stageTitle,
    )
    const t = tree[0]
    expect(labels(t.children)).toEqual(['T2MI 4096', 'T2MI 4097'])
    expect(t.children.map((n) => [n.key, nodeType(n), nodeAddress(n)])).toEqual([
      ['a', 'T2-MI · TS in BBFrames', 'PID 4096'],
      ['b', 'T2-MI · TS in BBFrames', 'PID 4097'],
    ])
    expect(t.carriers).toEqual([800, 801])
    expect(isCarrier(t, 800)).toBe(true)
    expect(isCarrier(t, 10)).toBe(false)
    expect(isCarrier(t.children[0], 800)).toBe(false)
    /* the services of 12285V are one of its own and those of the sub-muxes */
    expect(ownServiceCount(t)).toBe(1)
    expect(subtreeCounts(t).svc).toBe(27)
    expect(ownServiceCount(t.children[0])).toBe(19)
  })

  it('calls a transponder with input streams Multistream, one without BBFrames', () => {
    const rows: MuxRow[] = [
      { uuid: 'm', name: '12606V', frames: true, stream_kind: 'GS' },
      { uuid: 'a', name: '12606V ISI 4', parent: 'm', chain: 'bbf-ts stream=4', sub_name: 'ISI 4' },
      { uuid: 'b', name: '12606V ISI 5', parent: 'm', chain: 'bbf-ts stream=5', sub_name: 'ISI 5' },
      { uuid: 's', name: '11049V', frames: true, stream_kind: 'GS' },
      { uuid: 't', name: '11049V TS', parent: 's', chain: 'bbf-ts', sub_type: 'TS in BBFrames' },
    ]
    const tree = buildMuxTree(rows, stageTitle)
    const byName = (n: string) => tree.find((x) => x.row.name === n)!
    expect(nodeType(byName('12606V'))).toBe('Multistream')
    expect(nodeType(byName('11049V'))).toBe('BBFrames')
  })

  it('names a level by its stage without the titles of the stages', () => {
    const tree = buildMuxTree(thor())
    const gse = tree[0].children[1]
    expect(gse.label).toBe('ISI 171')
    expect(nodeType(gse)).toBe('gse')
  })

  it('makes no level of a PID: the sub-muxes of two T2-MI PIDs stand side by side, the PID in their address', () => {
    const tree = buildMuxTree(
      [
        { uuid: 'p', name: '12285V' },
        sub('x', 'p', '12285V', 't2mi pid=4096 / bbf-ts stream=0', 'PLP 0'),
        sub('w', 'p', '12285V', 't2mi pid=4097 / bbf-ts stream=1'),
        sub('v', 'p', '12285V', 't2mi pid=4097 / bbf-ts stream=0'),
      ],
      stageTitle,
    )
    expect(tree[0].children.map((n) => [n.key, n.label, nodeAddress(n)])).toEqual([
      ['x', 'PLP 0', 'PID 4096 · PLP 0'],
      ['v', 'stream=0', 'PID 4097 · PLP 0'],
      ['w', 'stream=1', 'PID 4097 · PLP 1'],
    ])
    expect(tree[0].children.every((n) => !n.virtual && n.children.length === 0)).toBe(true)
  })

  it('puts the sub-muxes of one PID that are called alike in the order of where they are, below a level of the PID', () => {
    const tree = buildMuxTree(
      [
        { uuid: 'p', name: '11460H' },
        sub('b', 'p', '11460H', 'mpe pid=301 / dab-edi 239.0.1.12:5002', '', { sub_name: 'DAB_M1_M2' }),
        sub('a', 'p', '11460H', 'mpe pid=301 / dab-edi 239.0.1.11:5001', '', { sub_name: 'DAB_M1_M2' }),
      ],
      stageTitle,
      'dec',
      stageOut,
    )
    /* two streams in one PID with IP: the PID is a level, the group and port are where they are in it */
    expect(tree[0].children.map((n) => [n.key, n.label, nodeAddress(n), nodeType(n)])).toEqual([
      ['p/mpe pid=301', 'MPE datagram sections PID 301', 'PID 301', 'MPE datagram sections'],
    ])
    expect(tree[0].children[0].children.map((n) => [n.key, nodeAddress(n), nodeType(n)])).toEqual([
      ['a', '239.0.1.11:5001', 'DAB ensemble in UDP (EDI)'],
      ['b', '239.0.1.12:5002', 'DAB ensemble in UDP (EDI)'],
    ])
    expect(countMuxes(tree)).toBe(3)
  })

  it('leaves one stream of a PID with IP in its mux: the PID is where it is, no level', () => {
    const tree = buildMuxTree(
      [{ uuid: 'p', name: '11460H' }, sub('a', 'p', '11460H', 'mpe pid=301 / dab-edi 239.0.1.11:5001')],
      stageTitle,
      'dec',
      stageOut,
    )
    expect(tree[0].children.map((n) => [n.key, nodeAddress(n)])).toEqual([['a', 'PID 301 · 239.0.1.11:5001']])
  })

  /* 13E 12207H: a DVB-NIP stream in the MPE PID 7021 of the service "DVB-NIP-01" (17702) - a service each at a
   * multicast group and port, one of them encrypted (told, no sub-mux) */
  it('puts the services of a DVB-NIP stream below the PID they are in, each called by its own name', () => {
    const nip = (uuid: string, port: number, name: string): MuxRow => ({
      uuid,
      name: `12207H DVB-NIP-01 · ${name}`,
      parent: 't',
      chain: `mpe pid=7021 / nip 225.80.232.177:${port}`,
      parent_service: 17702,
      sub_name: `DVB-NIP-01 · ${name}`,
      sub_type: 'DVB-NIP',
      stream_kind: 'TS',
      num_svc: 1,
    })
    const tree = buildMuxTree(
      [
        {
          uuid: 't',
          name: '12207H',
          num_svc: 2,
          found_streams:
            'mpe pid=7021\tDVB-NIP-01\tmulticast 20.9 Mbit/s, 13 groups (13 udp)\t17702\n' +
            'mpe pid=7021 / nip 225.80.232.177:50057\tDVB-NIP-01 · TRACE TV\tHLS 1280x720, encrypted\t17702',
        },
        nip('b', 50044, 'Al Maghribia HD'),
        nip('a', 50043, 'France 24 English'),
      ],
      (name) => (name === 'nip' ? 'DVB-NIP' : stageTitle(name)),
      'dec',
      (name) => (name === 'nip' ? 'TS' : stageOut(name)),
    )
    const t = tree[0]
    expect(t.children).toHaveLength(1)
    const level = t.children[0]
    expect(level.virtual).toMatchObject({ name: 'mpe', address: 'pid=7021', info: 'multicast 20.9 Mbit/s, 13 groups (13 udp)' })
    expect(level.label).toBe('DVB-NIP-01')
    expect(nodeAddress(level)).toBe('PID 7021')
    expect(level.carrier).toEqual({ mux: 't', sid: 17702 })
    expect(level.children.map((n) => [n.label, nodeAddress(n), nodeType(n)])).toEqual([
      ['Al Maghribia HD', '225.80.232.177:50044', 'DVB-NIP'],
      ['France 24 English', '225.80.232.177:50043', 'DVB-NIP'],
      ['TRACE TV', '225.80.232.177:50057', 'DVB-NIP'],
    ])
    /* the service the PID is in carries them all: it is not listed again */
    expect(t.carriers).toEqual([17702])
    expect(ownServiceCount(t)).toBe(1)
    expect(countMuxes(tree)).toBe(3)
    expect(subtreeCounts(level)).toEqual({ svc: 2, chn: 0 })
    expect(pathTo(tree, 'a')).toEqual(['t', level.key])
  })

  it('calls what is unpacked from IP the same, however the IP came', () => {
    const tree = buildMuxTree(
      [
        { uuid: 'p', name: '11603V' },
        sub('m', 'p', '11603V', 'mpe pid=3000 / dab-edi 228.10.2.5:10010'),
        { uuid: 'g', name: '12734H', stream_kind: 'GS' },
        sub('s', 'g', '12734H', 'gse / dab-edi 239.1.1.1:5000'),
        ...thor(),
      ],
      stageTitle,
      'dec',
      stageOut,
    )
    const type = (key: string) => {
      const find = (nodes: MuxTreeNode[]): MuxTreeNode | undefined => {
        for (const n of nodes) {
          if (n.key === key) return n
          const below = find(n.children)
          if (below) return below
        }
        return undefined
      }
      return nodeType(find(tree)!)
    }
    /* in MPE of a TS, in GSE of a single stream, in GSE of an input stream */
    expect(type('m')).toBe('DAB ensemble in UDP (EDI)')
    expect(type('s')).toBe('DAB ensemble in UDP (EDI)')
    expect(type('e1')).toBe('DAB ensemble in UDP (EDI)')
    /* a row that is the stage carrying IP keeps its title: the GSE stream
     * the ensembles are in */
    const thorTp = tree.find((n) => n.key === 't')!
    expect(thorTp.children.filter((n) => n.virtual).map((n) => nodeType(n))).toEqual(['GSE'])
  })

  it('hangs a sub-mux below the sub-mux its chain goes through', () => {
    const tree = buildMuxTree(
      [
        { uuid: 'm', name: '11494H' },
        sub('b', 'm', '11494H', 'pid-ts pid=100 / dab-eti pid=1000', 'Ensemble'),
        sub('a', 'm', '11494H', 'pid-ts pid=100', 'Feed'),
      ],
      stageTitle,
    )
    expect(labels(tree[0].children)).toEqual(['Feed'])
    const feed = tree[0].children[0]
    expect(feed.children.map((n) => [n.key, n.label, nodeAddress(n), nodeType(n)])).toEqual([
      ['b', 'Ensemble', 'PID 1000', 'DAB ensemble as ETI-NA'],
    ])
    expect(pathTo(tree, 'b')).toEqual(['m', 'a'])
  })

  it('makes one level for the sub-muxes of a GSE stream, wherever that stream is', () => {
    const tree = buildMuxTree(
      [
        { uuid: 'm', name: '11034V' },
        sub('a', 'm', '11034V', 't2mi pid=4096 / gse stream=1 / dab-edi 239.1.1.1:1000', 'One'),
        sub('b', 'm', '11034V', 't2mi pid=4096 / gse stream=1 / dab-edi 239.1.1.2:1000', 'Two'),
        sub('c', 'm', '11034V', 't2mi pid=4096 / bbf-ts stream=0', 'PLP 0'),
      ],
      stageTitle,
    )
    /* (no find names the level: it is called by its stream, a PLP of the T2-MI PID) */
    expect(labels(tree[0].children)).toEqual(['PLP 0', 'PLP 1'])
    const level = tree[0].children[1]
    expect(level.key).toBe('m/t2mi pid=4096 / gse stream=1')
    expect(nodeAddress(level)).toBe('PID 4096 · PLP 1')
    expect(muxSearchText(level)).toContain('plp 1')
    expect(labels(level.children)).toEqual(['One', 'Two'])
    expect(level.children.map((n) => nodeAddress(n))).toEqual(['239.1.1.1:1000', '239.1.1.2:1000'])
    expect(countMuxes(tree)).toBe(4)
  })

  it('makes one node of a chain found twice', () => {
    const tree = buildMuxTree(
      [{ uuid: 'm', name: '11034V', found_streams: 'mpe pid=1022\t\tIPv4: 1 group\nmpe pid=1022\t\tIPv4: 2 groups' }],
      stageTitle,
    )
    expect(tree[0].children.map((n) => n.key)).toEqual(['m/mpe pid=1022'])
    expect(nodeInfo(tree[0].children[0])).toBe('IPv4: 1 group')
  })

  it('keeps a sub-mux whose parent is missing at the top, marked', () => {
    const tree = buildMuxTree([sub('s', 'gone', '12226V', 'bbf-ts stream=14', 'ISI 14')])
    expect(labels(tree)).toEqual(['12226V ISI 14'])
    expect(tree[0].orphan).toBe(true)
  })

  it('does not loop on a parent chain that loops', () => {
    const tree = buildMuxTree([
      { uuid: 'a', name: 'A', parent: 'b' },
      { uuid: 'b', name: 'B', parent: 'a' },
    ])
    expect(labels(tree).sort()).toEqual(['A', 'B'])
    expect(countMuxes(tree)).toBe(2)
  })
})

describe('a mux that is one row with its service', () => {
  const node = (row: MuxRow): MuxTreeNode => buildMuxTree([row])[0]

  /* (as the grid sends an IPTV mux: iptv_respawn always, its name when it has one) */
  const iptv = (row: MuxRow): MuxRow => ({ iptv_respawn: false, iptv_muxname: row.name, ...row })

  it('is an IPTV mux with exactly one service - by their number, not by a setting', () => {
    expect(isIptv(iptv({ uuid: 'i', name: 'm3u - 3+ Crime' }))).toBe(true)
    expect(isIptv({ uuid: 't', name: '11494H' })).toBe(false)
    expect(isOneRow(node(iptv({ uuid: 'i', name: 'm3u - 3+ Crime', num_svc: 1 })))).toBe(true)
    /* an address with a TS of several services, one with none (yet) */
    expect(isOneRow(node(iptv({ uuid: 'i', name: 'MPTS', num_svc: 4 })))).toBe(false)
    expect(isOneRow(node(iptv({ uuid: 'i', name: 'new', num_svc: 0 })))).toBe(false)
  })

  it('is an IPTV mux without a name too: the server sends no name it has not got', () => {
    expect(isIptv({ uuid: 'i', name: 'http://example.org/1.ts', iptv_respawn: false })).toBe(true)
    expect(isOneRow(node({ uuid: 'i', name: 'http://example.org/1.ts', iptv_respawn: false, num_svc: 1 }))).toBe(true)
  })

  it('is no sub-mux of an IPTV mux, of the IPTV class as it is', () => {
    expect(isIptv({ uuid: 's', parent: 'i', chain: 'mpe pid=1022 / udp-ts 239.1.1.1:5000', iptv_respawn: false })).toBe(
      false,
    )
  })

  it('is no transponder, however many services it has', () => {
    expect(isOneRow(node({ uuid: 't', name: '11494H', delsys: 'DVB-S2', num_svc: 1 }))).toBe(false)
  })

  it('is no IPTV mux in which something else was found', () => {
    const n = node(iptv({ uuid: 'i', name: 'feed', num_svc: 1, found_streams: 'mpe pid=1022\t\tIPv4: 1 group' }))
    expect(n.children.length).toBe(1)
    expect(isOneRow(n)).toBe(false)
  })

  it('asks the mux grid for what an IPTV mux is known by', () => {
    expect(MUX_FIELDS.split(',')).toEqual(expect.arrayContaining(['iptv_muxname', 'iptv_respawn']))
  })
})

describe('the type of a service', () => {
  it('is unknown while its streams were never read, whatever it is told to be', () => {
    expect(serviceKindName({ uuid: 's', kind: 'Unknown', dvb_servicetype: 1 })).toBe('Unknown')
    expect(serviceKindName({ uuid: 's', kind: 'Unknown' })).toBe('Unknown')
    expect(serviceTypeTitle({ uuid: 's', kind: 'Unknown', dvb_servicetype: 1 })).toBe(
      'Its streams were never read: what it is shows when it is scanned or played — By its SDT: TV',
    )
  })

  it('is DSM-CC with what its data is, whatever its SDT says, for a service of no TV or radio', () => {
    const ssu = { uuid: 's', kind: 'Other', dvb_servicetype: 0, data: 'Software update (OUI 00:02:78)' }
    expect(serviceKindName(ssu)).toBe('DSM-CC: Software update')
    expect(serviceDataName(ssu)).toBe('Software update (OUI 00:02:78)')
    expect(serviceKindName({ uuid: 's', kind: 'Other', data: 'Data carousel' })).toBe('DSM-CC: Data carousel')
    expect(serviceDataName({ uuid: 's', kind: 'Other', data: 'Data carousel' })).toBe('Data carousel')
    /* the SDT calls it data, or a mosaic (0x0b): its data still */
    expect(serviceKindName({ uuid: 's', kind: 'Other', dvb_servicetype: 0x0c, data: 'Data carousel' })).toBe(
      'DSM-CC: Data carousel',
    )
    expect(
      serviceKindName({ uuid: 's', kind: 'Other', dvb_servicetype: 0x0b, data: 'Data carousel', streams: 'DSM-CC (0x0B)' }),
    ).toBe('DSM-CC: Data carousel')
    /* DSM-CC alone that tells nothing of its data; with other streams: the type of its SDT */
    expect(serviceKindName({ uuid: 's', kind: 'Other', dvb_servicetype: 0x02, streams: 'DSM-CC (0x0D)' })).toBe('DSM-CC')
    expect(
      serviceKindName({ uuid: 's', kind: 'Other', dvb_servicetype: 0x0c, streams: 'DSM-CC (0x0B), private (0x89)' }),
    ).toBe('Data')
    /* a name stays */
    expect(serviceDataName({ uuid: 's', svcname: 'Loader', data: 'Data carousel' })).toBe('')
    expect(serviceDataName({ uuid: 's', kind: 'Other' })).toBe('')
  })

  it('is HbbTV for an application without sound and picture, with the one it starts in its title', () => {
    const app = {
      uuid: 's',
      kind: 'HbbTV',
      dvb_servicetype: 1,
      streams: 'private sections (0x05): HbbTV applications',
      data: 'HbbTV application (M.E.N., https://example.com/app)',
    }
    expect(serviceKindName(app)).toBe('HbbTV')
    expect(serviceTypeTitle(app)).toBe(
      'By its SDT: TV — its PMT lists: private sections (0x05): HbbTV applications — its application: M.E.N., https://example.com/app',
    )
    expect(serviceDataName({ ...app, svcname: undefined })).toBe('HbbTV application (M.E.N., https://example.com/app)')
    /* its AIT not read: no application */
    expect(serviceTypeTitle({ ...app, data: 'HbbTV application' })).toBe(
      'By its SDT: TV — its PMT lists: private sections (0x05): HbbTV applications',
    )
  })

  it('is television of no named size for the service type 0x01, by its picture once that was seen', () => {
    expect(serviceKindName({ uuid: 's', kind: 'TV', dvb_servicetype: 1 })).toBe('TV')
    expect(serviceKindName({ uuid: 's', kind: 'FHDTV', dvb_servicetype: 1 })).toBe('Full HD TV')
    expect(serviceKindName({ uuid: 's', kind: 'SDTV', dvb_servicetype: 1 })).toBe('SD TV')
    /* told television, its PMT holds sound alone: radio */
    expect(serviceKindName({ uuid: 's', kind: 'Radio', dvb_servicetype: 1 })).toBe('Radio')
    /* told data broadcast, its streams make it radio: radio */
    expect(serviceKindName({ uuid: 's', kind: 'Radio', dvb_servicetype: 0x0c })).toBe('Radio')
    expect(serviceKindName({ uuid: 's', kind: 'Other', dvb_servicetype: 0x0c })).toBe('Data')
    /* a type that names the size stays what the SDT says */
    expect(serviceKindName({ uuid: 's', kind: 'SDTV', dvb_servicetype: 0x16 })).toBe('SD TV')
    expect(serviceKindName({ uuid: 's', kind: 'HDTV', dvb_servicetype: 0x19 })).toBe('HD TV')
  })

  it('is missing in the PAT when only the SDT of its transponder lists it', () => {
    expect(serviceKindName({ uuid: 's', kind: 'Unknown', dvb_servicetype: 1, listed: 3 })).toBe('Missing in PAT')
    expect(serviceTypeTitle({ uuid: 's', kind: 'Unknown', dvb_servicetype: 1, listed: 3 })).toBe(
      'The SDT of its transponder lists it, the PAT does not: it has no PMT (a channel that is not on air) — By its SDT: TV',
    )
    /* (one that had a PMT before keeps what that told, and says where it stands) */
    expect(serviceKindName({ uuid: 's', kind: 'HDTV', dvb_servicetype: 0x19, listed: 3 })).toBe('HD TV')
    expect(serviceTypeTitle({ uuid: 's', kind: 'HDTV', dvb_servicetype: 0x19, streams: 'H264', listed: 3 })).toBe(
      'By its SDT: HD TV — its PMT lists: H264 — not in the PAT at the last scan',
    )
    /* (one the SDT does not describe says so) */
    expect(serviceTypeTitle({ uuid: 's', kind: 'Other', streams: 'private (0xe0)', listed: 2 })).toBe(
      'its PMT lists: private (0xe0) — the SDT does not list it',
    )
    /* (unknown stays unknown while no scan told where it stands, and for one the PAT lists) */
    expect(serviceKindName({ uuid: 's', kind: 'Unknown', listed: 0 })).toBe('Unknown')
    expect(serviceKindName({ uuid: 's', kind: 'Unknown', listed: 4 })).toBe('Unknown')
  })

  it('is what its SDT calls it, where its streams bear that out', () => {
    expect(serviceKindName({ uuid: 's', kind: 'HDTV', dvb_servicetype: 0x19 })).toBe('HD TV')
    expect(serviceKindName({ uuid: 's', kind: 'Other', dvb_servicetype: 2 })).toBe('Other')
    expect(serviceKindName({ uuid: 's', kind: 'Other', dvb_servicetype: 0x0c })).toBe('Data')
  })

  it('is what its streams make it, where no SDT told a type', () => {
    expect(serviceKindName({ uuid: 's', kind: 'HDTV', dvb_servicetype: 0 })).toBe('HD TV')
    expect(serviceKindName({ uuid: 's', kind: 'FHDTV' })).toBe('Full HD TV')
    expect(serviceKindName({ uuid: 's', kind: 'UHDTV' })).toBe('UHD TV')
    expect(serviceKindName({ uuid: 's', kind: 'SDTV' })).toBe('SD TV')
    expect(serviceKindName({ uuid: 's', kind: 'Radio' })).toBe('Radio')
    expect(serviceKindName({ uuid: 's', kind: 'Other' })).toBe('Other')
    expect(serviceKindName({ uuid: 's' })).toBe('')
  })
})

describe('how a mux was received at its last scan', () => {
  it('calls a failed scan of a mux its receiver locked on LOCKED, one without a lock FAIL', () => {
    expect(scanResultText({ uuid: 'a', scan_result: 2, scan_lock: 2 })).toBe('LOCKED')
    expect(scanResultText({ uuid: 'a', scan_result: 2, scan_lock: 1 })).toBe('FAIL')
    /* nothing told of its reception (a mux that is only unpacked): as the server says */
    expect(scanResultText({ uuid: 'a', scan_result: 2, scan_lock: 0 })).toBe('FAIL')
    expect(scanResultText({ uuid: 'a', scan_result: 2 })).toBe('FAIL')
    /* a scan that went well is not called by its lock */
    expect(scanResultText({ uuid: 'a', scan_result: 1, scan_lock: 2 })).toBe('OK')
    expect(scanResultText({ uuid: 'a', scan_result: 3, scan_lock: 2 })).toBe('OK (partial)')
    expect(scanResultText({ uuid: 'a' })).toBe('')
  })

  it('reads the C/N of each way of a satellite mux', () => {
    expect(cnWays({ cn_scan: 'f:n:762 r:l:1290' })).toEqual([
      { way: 'fixed', state: 'nofec', cn: 7.62 },
      { way: 'rotor', state: 'locked', cn: 12.9 },
    ])
    expect(cnWays({ cn_scan: 'f:c r:-' })).toEqual([
      { way: 'fixed', state: 'nocarrier' },
      { way: 'rotor', state: 'none' },
    ])
    expect(cnWays({ cn_scan: 'r:u' })).toEqual([{ way: 'rotor', state: 'nolock' }])
    expect(cnWays({ cn_scan: '' })).toEqual([])
    expect(cnWays({})).toEqual([])
    expect(cnWays({ cn_scan: 'x:l:100 f:?:1' })).toEqual([])
    /* bad data through a way: after the value, or after an empty field */
    expect(cnWays({ cn_scan: 'f:l:1138:b r:l:1230' })).toEqual([
      { way: 'fixed', state: 'locked', cn: 11.38, bad: true },
      { way: 'rotor', state: 'locked', cn: 12.3 },
    ])
    expect(cnWays({ cn_scan: 'f:-::b' })).toEqual([{ way: 'fixed', state: 'none', bad: true }])
  })

  it('shows the C/N in place of OK: the value alone through one way, each way with its mark through two', () => {
    /* one way (a fixed dish, Unicable, a rotor alone) */
    expect(scanResultText({ uuid: 'a', scan_result: 1, cn_scan: 'f:l:1140' })).toBe('11.4 dB')
    expect(scanResultText({ uuid: 'a', scan_result: 3, cn_scan: 'f:l:1140' })).toBe('11.4 dB (partial)')
    expect(scanResultText({ uuid: 'a', scan_result: 2, scan_lock: 2, cn_scan: 'f:n:722' })).toBe('LOCKED 7.2 dB ✗')
    expect(scanResultText({ uuid: 'a', scan_result: 2, scan_lock: 1, cn_scan: 'f:c' })).toBe('FAIL')
    /* none measured yet, or no way: as before */
    expect(scanResultText({ uuid: 'a', scan_result: 1, cn_scan: 'f:-' })).toBe('OK')
    expect(scanResultText({ uuid: 'a', scan_result: 4, cn_scan: 'f:l:1140' })).toBe('IGNORE')
    /* both ways: each with its mark, a way none was measured through left out */
    expect(scanResultText({ uuid: 'a', scan_result: 1, cn_scan: 'f:n:762 r:l:1290' })).toBe('▣ 7.6 ✗\u2003↻ 12.9')
    expect(scanResultText({ uuid: 'a', scan_result: 1, cn_scan: 'f:c r:l:1210' })).toBe('▣ –\u2003↻ 12.1')
    expect(scanResultText({ uuid: 'a', scan_result: 1, cn_scan: 'f:- r:l:1210' })).toBe('↻ 12.1')
    /* ... with the result when it is not OK: a lock with a good C/N is no data yet */
    expect(scanResultText({ uuid: 'a', scan_result: 2, scan_lock: 2, cn_scan: 'f:l:1140 r:l:1210' })).toBe(
      'LOCKED ▣ 11.4\u2003↻ 12.1',
    )
    expect(scanResultText({ uuid: 'a', scan_result: 3, cn_scan: 'f:l:1140 r:l:1210' })).toBe('▣ 11.4\u2003↻ 12.1 (partial)')
    /* no way gave a C/N: the result as before */
    expect(scanResultText({ uuid: 'a', scan_result: 2, scan_lock: 1, cn_scan: 'f:c r:c' })).toBe('FAIL')
    expect(scanResultText({ uuid: 'a', scan_result: 2, scan_lock: 1, cn_scan: 'f:c r:-' })).toBe('FAIL')
    /* a carrier the demodulator did not lock on: no C/N either */
    expect(scanResultText({ uuid: 'a', scan_result: 2, scan_lock: 1, cn_scan: 'f:c r:u' })).toBe('FAIL')
    expect(scanResultText({ uuid: 'a', scan_result: 2, cn_scan: 'f:n:875 r:u' })).toBe('FAIL ▣ 8.8 ✗\u2003↻ –')
    /* bad data through a way: marked behind its value */
    expect(scanResultText({ uuid: 'a', scan_result: 1, cn_scan: 'f:l:1138:b r:l:1230' })).toBe('▣ 11.4 ⚠\u2003↻ 12.3')
    expect(scanResultText({ uuid: 'a', scan_result: 1, cn_scan: 'f:l:1138:b' })).toBe('11.4 dB ⚠')
  })

  it('names the marks and the last scan in the title of the scan result', () => {
    const title = scanResultTitle({ uuid: 'a', scan_result: 2, cn_scan: 'f:n:762 r:l:1290', cn_ways: 'fixed dish …' })
    expect(title).toContain('Last scan: FAIL')
    expect(title).toContain('▣ fixed dish, ↻ rotor')
    expect(title).toContain('C/N: fixed dish …')
    const bad = scanResultTitle({ uuid: 'a', scan_result: 1, cn_scan: 'f:l:1138:b r:l:1230', q_ways: 'fixed dish bad …' })
    expect(bad).toContain('⚠ bad data: viewers take the other way')
    expect(bad).toContain('Data: fixed dish bad …')
    expect(title).not.toContain('⚠')
    expect(scanResultTitle({ uuid: 'a', scan_result: 1, cn_scan: 'f:l:1140' })).not.toContain('↻')
    expect(scanResultTitle({ uuid: 'a', scan_result: 1 })).toBe('')
  })

  it('shows the C/N a satellite mux needs, nothing where no MODCOD was seen', () => {
    expect(cnNeedText({ cn_need: 7.91 })).toBe('≥ 7.9 dB')
    expect(cnNeedText({ cn_need: 0 })).toBe('')
    expect(cnNeedText({})).toBe('')
    /* where it comes from: the MODCODs seen, else the tuning */
    expect(cnNeedTitle({ cn_need: 12.93, modcod_worst: '16APSK 4/5' })).toContain('16APSK 4/5, the worst MODCOD')
    expect(cnNeedTitle({ cn_need: 12.93, modulation: '16APSK', fec: '4/5' })).toContain('by the tuning, 16APSK 4/5')
  })

  it('says whether the receiver locked, nothing where none told', () => {
    expect(scanLockText(2)).toBe('Yes')
    expect(scanLockText(1)).toBe('No')
    expect(scanLockText(0)).toBe('')
    expect(scanLockText(undefined)).toBe('')
  })

  it('writes a level by its scale: dB to a tenth, a relative one in percent, none as nothing', () => {
    expect(levelText(12345, 2, 'dB')).toBe('12.3 dB')
    expect(levelText(-42300, 2, 'dBm')).toBe('-42.3 dBm')
    expect(levelText(0, 2, 'dB')).toBe('0.0 dB')
    expect(levelText(65535, 1, 'dB')).toBe('100 %')
    expect(levelText(43690, 1, 'dBm')).toBe('67 %')
    expect(levelText(12345, 0, 'dB')).toBe('')
    expect(levelText(12345, undefined, 'dB')).toBe('')
    expect(levelText(undefined, 2, 'dB')).toBe('')
  })

  it('asks the mux grid for what the scan result and the levels are read by', () => {
    expect(MUX_FIELDS.split(',')).toEqual(expect.arrayContaining(['scan_lock', 'scan_signal_scale', 'scan_snr_scale']))
  })
})

describe('enabledMuxes', () => {
  it('leaves out a mux that is not enabled, with all that is unpacked from it', () => {
    const rows: MuxRow[] = [
      { uuid: 't1', name: '11494H', enabled: 1 },
      { uuid: 't2', name: '12226V', enabled: 0 },
      /* (enabled itself, in a disabled one) */
      sub('a', 't2', '12226V', 'bbf-ts stream=3', '', { enabled: 1 }),
      sub('b', 'a', '12226V ISI 3', 'dab-eti pid=1000', '', { enabled: 1 }),
      sub('c', 't1', '11494H', 'bbf-ts stream=1', '', { enabled: 1 }),
      sub('d', 't1', '11494H', 'bbf-ts stream=2', '', { enabled: -1 }),
      { uuid: 't3', name: '10717V' },
    ]
    expect(enabledMuxes(rows).map((r) => r.uuid)).toEqual(['t1', 'c', 't3'])
  })

  it('takes a sub-mux whose parent is not among the rows by itself, and drops a chain of parents that loops', () => {
    const rows: MuxRow[] = [
      sub('o', 'gone', '?', 'bbf-ts stream=1', '', { enabled: 1 }),
      sub('x', 'y', '?', 'bbf-ts stream=1', '', { enabled: 1 }),
      sub('y', 'x', '?', 'bbf-ts stream=2', '', { enabled: 1 }),
    ]
    expect(enabledMuxes(rows).map((r) => r.uuid)).toEqual(['o'])
  })
})

describe('carriers of a radio', () => {
  const radioTitles = new Map([
    ['fm', 'FM station'],
    ['dab-air', 'DAB (Air)'],
    ['dab-tsni', 'DAB (TS NI)'],
  ])
  const radioTitle = (name: string) => radioTitles.get(name)
  /* a carrier of a radio: a mux at its own frequency, its parent - the window the radio is tuned to
   * for it - not among the rows */
  const carrier = (uuid: string, hz: number, chain: string, extra: Partial<MuxRow> = {}): MuxRow => ({
    uuid,
    name: `${hz / 1e6}MHz`,
    frequency: hz,
    delsys: 'SDR',
    parent: 'window-not-listed',
    chain,
    stream_kind: 'TS',
    scan_result: 1,
    ...extra,
  })

  it('shows the carriers of a radio at the top, by their frequency: stations and ensembles', () => {
    const tree = buildMuxTree(
      [
        carrier('e1', 187072000, 'dab-air / dab-tsni pid=256', {
          sub_name: 'DAB+ Austria',
          sub_info: 'EId 0xA101, 16 services',
          num_svc: 16,
        }),
        carrier('f1', 104000000, 'fm khz=104000', { sub_name: '104.0 MHz', sub_info: 'stereo', num_svc: 1 }),
        carrier('f2', 105000000, 'fm khz=105000', { sub_name: '105.0 MHz', num_svc: 1 }),
        carrier('f3', 90750000, 'fm khz=90750', { sub_name: '90.75 MHz', scan_result: 2 }),
        carrier('f4', 91800000, 'fm khz=91800', { sub_name: '91.8 MHz', num_svc: 1 }),
        carrier('f5', 91550000, 'fm khz=91550', { sub_name: '91.55 MHz', num_svc: 1 }),
        /* made by hand and not found yet: a frequency alone */
        carrier('h1', 96000000, '', { scan_result: 0 }),
      ],
      radioTitle,
    )
    expect(tree.map((n) => [n.key, n.label, n.called, nodeAddress(n), nodeType(n), n.orphan])).toEqual([
      /* by its frequency, as a transponder is: a station at its own (the view puts the name of its
       * service behind it); in the order of the band */
      ['f3', '90.75 MHz', undefined, '', 'FM station', false],
      /* (by the frequency, not by how the label reads) */
      ['f5', '91.55 MHz', undefined, '', 'FM station', false],
      ['f4', '91.8 MHz', undefined, '', 'FM station', false],
      ['h1', '96.0 MHz', undefined, '', '', false],
      ['f1', '104.0 MHz', undefined, '', 'FM station', false],
      ['f2', '105.0 MHz', undefined, '', 'FM station', false],
      /* an ensemble at the middle of its block, its name behind it; the PID our stage puts it on is
       * not shown */
      ['e1', '187.072 MHz (6D)', 'DAB+ Austria', '', 'DAB (Air)', false],
    ])
    /* found by its name too */
    expect(muxSearchText(tree[6])).toContain('dab+ austria')
    expect(tree.every((n) => !n.virtual && n.children.length === 0 && n.radio)).toBe(true)
    expect(nodeInfo(tree[6])).toBe('EId 0xA101, 16 services')
    expect(countMuxes(tree)).toBe(7)
    expect(pathTo(tree, 'e1')).toEqual([])
  })

  it('names a frequency of a radio, with the DAB block it is the middle of', () => {
    expect(radioFrequency(187072000)).toBe('187.072 MHz (6D)')
    expect(radioFrequency(88300000)).toBe('88.3 MHz')
    expect(radioFrequency(104000000)).toBe('104.0 MHz')
    expect(radioFrequency(90750000)).toBe('90.75 MHz')
    expect(radioFrequency(102750000)).toBe('102.75 MHz')
    expect(radioFrequency(197648000)).toBe('197.648 MHz (8B)')
    expect(radioFrequency(9730000)).toBe('9730 kHz')
    expect(radioFrequency(undefined)).toBe('')
  })

  it('knows a station - a sub-mux that can have one service only - by the stage that makes it', () => {
    expect(isStation({ uuid: 'f', parent: 'w', chain: 'fm khz=104000' })).toBe(true)
    expect(isStation({ uuid: 'a', parent: 'w', chain: 'am khz=9730' })).toBe(true)
    expect(isStation({ uuid: 'e', parent: 'w', chain: 'dab-air / dab-tsni pid=256' })).toBe(false)
    expect(isStation({ uuid: 'r', parent: 't', chain: 'mpe pid=512 / rtp-mpa 228.5.6.7:1234' })).toBe(false)
    expect(isStation({ uuid: 't' })).toBe(false)
  })

  it('reads the ensemble id of a DAB ensemble from the transport stream id its stage gives it', () => {
    expect(ensembleId({ uuid: 'e', parent: 'w', chain: 'dab-air / dab-tsni pid=256', tsid: 41217 })).toBe('0xA101')
    expect(ensembleId({ uuid: 'e', parent: 't', chain: 'mpe pid=301 / dab-edi 239.0.1.11:5001', tsid: 0x0f43 })).toBe('0x0F43')
    expect(ensembleId({ uuid: 'e', parent: 't', chain: 'dab-eti pid=1000;pad=0;bit=0;inv=0', tsid: 20481 })).toBe('0x5001')
    /* none read yet; an ensemble without FIC has none */
    expect(ensembleId({ uuid: 'e', parent: 't', chain: 'dab-tsni pid=7031', tsid: 65536 })).toBe('')
    expect(ensembleId({ uuid: 'e', parent: 't', chain: 'dab-tsni pid=7031' })).toBe('')
    expect(ensembleId({ uuid: 'e', parent: 't', chain: 'gse / dab-edi 239.1.1.1:1', tsid: 0xffff })).toBe('')
    /* no ensemble: its transport stream id is none */
    expect(ensembleId({ uuid: 'f', parent: 'w', chain: 'fm khz=88800', tsid: 41475 })).toBe('')
    expect(ensembleId({ uuid: 't', tsid: 1101 })).toBe('')
  })

  it('gives the transport stream id and the original network id of a mux, none where none was read', () => {
    expect(muxTsid({ uuid: 't', tsid: 1101, onid: 1 })).toBe(1101)
    expect(muxOnid({ uuid: 't', tsid: 1101, onid: 1 })).toBe(1)
    expect(muxTsid({ uuid: 't', tsid: 65536, onid: 65536 })).toBeUndefined()
    expect(muxOnid({ uuid: 't', tsid: 65536, onid: 65536 })).toBeUndefined()
    expect(muxTsid({ uuid: 't' })).toBeUndefined()
  })

  it('gives none where the stage that makes the TS made the id up', () => {
    const stages: DecapStage[] = [
      { name: 'fm', title: 'FM station', in: 'IQ', out: 'TS', made_tsid: true, made_onid: true },
      { name: 'dab-tsni', title: 'DAB (TS NI)', in: 'TS', out: 'TS', made_onid: true },
      { name: 'bbf-ts', title: 'TS in BBFrames', in: 'GS', out: 'TS' },
    ]
    const fm: MuxRow = { uuid: 'f', parent: 'w', chain: 'fm khz=88800', tsid: 41475, onid: 41475 }
    expect(stageOf(fm, stages)?.name).toBe('fm')
    expect(muxTsid(fm, stageOf(fm, stages))).toBeUndefined()
    expect(muxOnid(fm, stageOf(fm, stages))).toBeUndefined()
    /* an ensemble: its transport stream id is the id of the ensemble, of the signal */
    const dab: MuxRow = { uuid: 'e', parent: 'w', chain: 'dab-air / dab-tsni pid=256', tsid: 41217, onid: 41217 }
    expect(muxTsid(dab, stageOf(dab, stages))).toBe(41217)
    expect(muxOnid(dab, stageOf(dab, stages))).toBeUndefined()
    /* a TS that is carried: both are its own */
    const isi: MuxRow = { uuid: 'i', parent: 't', chain: 'bbf-ts stream=3', tsid: 183, onid: 8572 }
    expect(muxTsid(isi, stageOf(isi, stages))).toBe(183)
    expect(muxOnid(isi, stageOf(isi, stages))).toBe(8572)
    /* a mux at the top, a stage the server does not list */
    expect(stageOf({ uuid: 't', tsid: 1101 }, stages)).toBeUndefined()
    expect(stageOf({ uuid: 'x', parent: 't', chain: 'nosuchstage 1' }, stages)).toBeUndefined()
  })

  it('writes an id in decimal or in hex', () => {
    expect(idText(41217, 'dec')).toBe('41217')
    expect(idText(41217, 'hex')).toBe('0xA101')
    expect(idText(3, 'hex')).toBe('0x0003')
    expect(idText(undefined, 'hex')).toBe('')
    expect(idText(undefined, 'dec')).toBe('')
  })

  it('keeps a mux at the top that gives a transport stream or BBFrames a row', () => {
    const tree = buildMuxTree([{ uuid: 't', name: '11494H', stream_kind: 'TS' }, { uuid: 'g', name: '10717V', stream_kind: 'GS' }])
    expect(labels(tree)).toEqual(['10717V', '11494H'])
  })
})

describe('found_streams', () => {
  it('reads a find a line, chain, label and info by tabs', () => {
    expect(parseFoundStreams('gse stream=0\t\ttype 0x0005 100 %; GSE: 0 % IPv4\nmpe pid=1022\tData\t')).toEqual([
      {
        stages: [{ name: 'gse', address: 'stream=0' }],
        label: '',
        info: 'type 0x0005 100 %; GSE: 0 % IPv4',
      },
      { stages: [{ name: 'mpe', address: 'pid=1022' }], label: 'Data', info: '' },
    ])
    expect(parseFoundStreams('')).toEqual([])
    expect(parseFoundStreams('mpe pid=1022')).toEqual([{ stages: [{ name: 'mpe', address: 'pid=1022' }], label: '', info: '' }])
  })

  it('reads the service a find is in from a fourth field', () => {
    const [find] = parseFoundStreams('mpe pid=8130\tPID 8130\tmulticast 0.6 Mbit/s, 1 group (1 udp)\t8000')
    expect(find).toEqual({
      stages: [{ name: 'mpe', address: 'pid=8130' }],
      label: 'PID 8130',
      info: 'multicast 0.6 Mbit/s, 1 group (1 udp)',
      service: 8000,
    })
    for (const line of ['mpe pid=8130\t\t\t', 'mpe pid=8130\t\t\t0', 'mpe pid=8130\t\t\tx', 'mpe pid=8130\t\t'])
      expect(parseFoundStreams(line)[0].service, line).toBeUndefined()
  })

  it('reads what a find carries for the most part from a fifth field, after the service or none', () => {
    expect(parseFoundStreams('mpe pid=500\tdn1-sgp-BASIC\tmulticast\t1000\ttellicast')[0]).toMatchObject({
      service: 1000,
      content: 'tellicast',
    })
    const [none] = parseFoundStreams('mpe pid=500\t\tmulticast\t\ttellicast')
    expect(none.service).toBeUndefined()
    expect(none.content).toBe('tellicast')
    expect(parseFoundStreams('mpe pid=500\t\tmulticast\t1000')[0].content).toBeUndefined()
  })

  it('shows what a find or a sub-mux carries for the most part beside its type (13E 11219.1H)', () => {
    const tree = buildMuxTree(
      [
        { uuid: 't', name: '11219.1H', stream_kind: 'TS',
          found_streams: 'mpe pid=500\tdn1-sgp-BASIC\tmulticast 20.6 Mbit/s\t1000\ttellicast\nmpe pid=8001\t\tIP\t800' },
        sub('s', 't', '11219.1H', 'mpe pid=601', 'PID 601', { sub_content: 'rtp' }),
      ],
      stageTitle,
    )
    const types = Object.fromEntries(tree[0].children.map((n) => [n.key, nodeType(n)]))
    const mpe = titles.get('mpe')
    expect(types['t/mpe pid=500']).toBe(`${mpe} · TelliCast`)
    expect(types['t/mpe pid=8001']).toBe(mpe)
    expect(types['s']).toBe(`${mpe} · RTP`)
    expect(withContent('', 'tellicast')).toBe('TelliCast')
    expect(withContent('MPE', 'dvb-nip')).toBe('MPE · DVB-NIP')
    expect(contentName('other-kind')).toBe('other-kind')
  })

  it('takes the service of a find for its carrier, not for a service of its mux (5W 11478.9H)', () => {
    const tree = buildMuxTree(
      [
        {
          uuid: 'r',
          name: '11479H',
          num_svc: 28,
          found_streams: 'mpe pid=8130\tPID 8130\tmulticast 0.6 Mbit/s, 1 group (1 udp)\t8000',
        },
      ],
      stageTitle,
    )
    const r = tree[0]
    const find = r.children[0]
    expect(find.label).toBe('PID 8130')
    expect(find.carrier).toEqual({ mux: 'r', sid: 8000 })
    expect(r.carriers).toEqual([8000])
    expect(isCarrier(r, 8000)).toBe(true)
    expect(ownServiceCount(r)).toBe(27)
  })

  it('lists a stream that is told only in its mux, called as the service it is in, and makes no mux of it', () => {
    const told =
      'mpe pid=8130 / ext 233.0.0.1:52000;cmd=micrompx\tOui FM\t' +
      'FM multiplex in MicroMPX - no command "micrompx" to decode it\t8000'
    const tree = buildMuxTree(
      [
        {
          uuid: 'r',
          name: '11479H',
          num_svc: 28,
          found_streams: 'mpe pid=8130\tOui FM\tmulticast 0.6 Mbit/s, 1 group (1 udp)\t8000\n' + told,
        },
      ],
      stageTitle,
      'dec',
      stageOut,
    )
    /* the PID is no level and no node: it is where the stream is */
    expect(tree[0].children).toHaveLength(1)
    const find = tree[0].children[0]
    expect(find.virtual?.name).toBe('ext')
    expect(find.label).toBe('Oui FM')
    expect(nodeAddress(find)).toBe('PID 8130 · 233.0.0.1:52000')
    expect(nodeType(find)).toBe('ext')
    expect(nodeInfo(find)).toBe('FM multiplex in MicroMPX - no command "micrompx" to decode it')
    expect(find.carrier).toEqual({ mux: 'r', sid: 8000 })
    expect(tree[0].carriers).toEqual([8000])
    expect(countMuxes(tree)).toBe(1)
  })

  it('shows the sub-mux of a stream, not the line of it that was told before its command was there', () => {
    const tree = buildMuxTree(
      [
        {
          uuid: 'r',
          name: '11479H',
          found_streams:
            'mpe pid=8130\tPID 8130\t\t8000\nmpe pid=8130 / ext 233.0.0.1:52000;cmd=micrompx\t233.0.0.1:52000\ttold',
        },
        sub('m', 'r', '11479H', 'mpe pid=8130 / ext 233.0.0.1:52000;cmd=micrompx', 'Oui FM', { parent_service: 8000 }),
      ],
      stageTitle,
    )
    const flat: MuxTreeNode[] = []
    const walk = (ns: MuxTreeNode[]) => ns.forEach((n) => (flat.push(n), walk(n.children)))
    walk(tree)
    expect(flat.filter((n) => n.row.uuid === 'm').length).toBe(1)
    expect(flat.filter((n) => n.virtual?.name === 'ext').length).toBe(0)
  })

  it('keeps the carrier of each node, of a level and of the sub-muxes below it', () => {
    const tree = buildMuxTree(
      [
        { uuid: 't', name: '10717V', frames: true, num_svc: 3, found_streams: 'gse stream=171\tISI 171\t\t9000' },
        sub('e1', 't', '10717V', 'gse stream=171 / dab-edi 239.199.2.1:1234', 'Riks', { parent_service: 9000 }),
        sub('e2', 't', '10717V', 'gse stream=171 / dab-edi 239.199.2.2:1234', 'Reg1', { parent_service: 9000 }),
        sub('e3', 't', '10717V', 'gse stream=171 / dab-edi 239.199.2.3:1234', 'Reg2', { parent_service: 9001 }),
      ],
      stageTitle,
    )
    const t = tree[0]
    const gse = t.children[0]
    expect(gse.carrier).toEqual({ mux: 't', sid: 9000 })
    expect(gse.children.map((n) => [n.label, n.carrier?.sid])).toEqual([
      ['Reg1', 9000],
      ['Reg2', 9001],
      ['Riks', 9000],
    ])
    expect(t.carriers).toEqual([9000, 9001])
    expect(ownServiceCount(t)).toBe(1)
  })

  it('shows an empty GSE stream and a PID with nothing to unpack as nodes of their own in their mux', () => {
    const tree = buildMuxTree(
      [
        {
          uuid: 't',
          name: '11325H',
          frames: true,
          found_streams: 'gse stream=0\t\ttype 0x0005 100 %; GSE: 0 % IPv4\nmpe pid=1022\t\t',
        },
        sub('i', 't', '11325H', 'bbf-ts stream=1', 'ISI 1'),
      ],
      stageTitle,
    )
    const kids = tree[0].children
    expect(labels(kids)).toEqual(['ISI 0', 'ISI 1', 'MPE datagram sections PID 1022'])
    const gse = kids[0]
    expect(gse.virtual).toBeDefined()
    expect(gse.children).toEqual([])
    expect(nodeType(gse)).toBe('GSE')
    expect(nodeInfo(gse)).toBe('type 0x0005 100 %; GSE: 0 % IPv4')
    expect(nodeType(kids[2])).toBe('MPE datagram sections')
    expect(nodeAddress(kids[2])).toBe('PID 1022')
    /* no muxes, and nothing to open */
    expect(countMuxes(tree)).toBe(2)
    expect(expandableKeys(tree)).toEqual(['t'])
    expect(muxSearchText(gse)).toContain('type 0x0005')
  })

  it('tells what the GSE of a transponder with one input stream carries in its row, not in each sub-mux', () => {
    const rows: MuxRow[] = [
      {
        uuid: 'g',
        name: '12598V',
        frames: true,
        stream_kind: 'GS',
        found_streams:
          'gse\t\tmulticast 3.0 Mbit/s, 4 groups (2 udp, 2 ts)\n' +
          'gse / udp-ts 238.1.1.1:4000\t238.1.1.1:4000\t\n' +
          'gse / udp-ts 238.1.1.10:1234\t238.1.1.10:1234\t',
      },
      sub('a', 'g', '12598V', 'gse / udp-ts 238.1.1.1:4000'),
      sub('b', 'g', '12598V', 'gse / udp-ts 238.1.1.10:1234'),
    ]
    const tree = buildMuxTree(rows, stageTitle, 'dec', stageOut)
    const t = tree[0]
    expect(nodeType(t)).toBe('BBFrames · GSE')
    expect(nodeInfo(t)).toBe('multicast 3.0 Mbit/s, 4 groups (2 udp, 2 ts)')
    expect(labels(t.children)).toEqual(['238.1.1.1:4000', '238.1.1.10:1234'])
    for (const n of t.children) {
      expect(nodeInfo(n)).toBe('')
      expect(nodeType(n)).toBe('TS in UDP')
    }
    /* a sub-mux is still told what the scan found for it */
    rows[1].sub_info = '2 services'
    expect(nodeInfo(buildMuxTree(rows, stageTitle, 'dec', stageOut)[0].children[0])).toBe('2 services')
    /* GSE that the scan told nothing of: what it is, all the same */
    rows[0].found_streams = ''
    const bare = buildMuxTree(rows, stageTitle, 'dec', stageOut)[0]
    expect(nodeType(bare)).toBe('BBFrames · GSE')
    expect(nodeInfo(bare)).toBe('')
    /* an input stream with GSE stays a level of its own */
    expect(nodeType(buildMuxTree(thor(), stageTitle, 'dec', stageOut)[0])).toBe('Multistream')
  })

  it('names the level of its stream and tells what it carries', () => {
    const rows = thor()
    rows[0].found_streams = 'gse stream=171\tNRK DAB\tGSE: 100 % IPv4'
    const tree = buildMuxTree(rows, stageTitle)
    expect(labels(tree[0].children)).toEqual(['ISI 4', 'NRK DAB'])
    const gse = tree[0].children[1]
    expect(gse.children).toHaveLength(8)
    expect(nodeInfo(gse)).toBe('GSE: 100 % IPv4')
    /* still an input stream by its number */
    expect(gse.stream).toBe(171)
  })

  it('goes below the level of its chain, and leaves out what is a sub-mux after all', () => {
    const rows = thor()
    rows[0].found_streams = [
      'gse stream=171 / udp-ts 239.199.3.1:5000\t\tunknown',
      'bbf-ts stream=4\t\t',
      'gse stream=171\t\t',
    ].join('\n')
    const tree = buildMuxTree(rows, stageTitle)
    const kids = tree[0].children
    expect(labels(kids)).toEqual(['ISI 4', 'ISI 171'])
    expect(kids[0].virtual).toBeUndefined()
    const find = kids[1].children.find((n) => n.virtual)
    expect(find?.label).toBe('TS in UDP 239.199.3.1:5000')
    expect(nodeInfo(find as MuxTreeNode)).toBe('unknown')
    expect(kids[1].children).toHaveLength(9)
  })
})

describe('shortName', () => {
  it('drops the name of the transponder', () => {
    expect(shortName('12226V ISI 14', '12226V')).toBe('ISI 14')
    expect(shortName('12226V', '12226V')).toBe('12226V')
    expect(shortName('12226V ISI 14', undefined)).toBe('12226V ISI 14')
    expect(shortName('11727V ISI 1', '12226V')).toBe('11727V ISI 1')
  })
})

describe('ownServiceCount with the services loaded', () => {
  it('subtracts only the carriers that are among the services of the mux', () => {
    const rows: MuxRow[] = [
      { uuid: 'p', name: '12285V', num_svc: 2 },
      { uuid: 'a', name: '12285V A', parent: 'p', chain: 't2mi pid=4096 / bbf-ts', parent_service: 800, num_svc: 19 },
      { uuid: 'b', name: '12285V B', parent: 'p', chain: 't2mi pid=4097 / bbf-ts', parent_service: 801, num_svc: 7 },
    ]
    const p = buildMuxTree(rows)[0]
    /* the service of the second sub-mux was deleted; that of the first and another one are left */
    const loaded = [
      { uuid: 's8', sid: 800 },
      { uuid: 's10', sid: 10 },
    ] as ServiceRow[]
    expect(ownServiceCount(p)).toBe(0)
    expect(ownServiceCount(p, (n) => (n === p ? loaded : undefined))).toBe(1)
    expect(subtreeCounts(p, (n) => (n === p ? loaded : undefined)).svc).toBe(27)
  })
})

describe('subtreeCounts', () => {
  it('adds the services and channels of all levels below a mux', () => {
    const tree = buildMuxTree([
      { uuid: 't', name: '12226V', frames: true, num_svc: 0, num_chn: 0 },
      sub('i', 't', '12226V', 'bbf-ts stream=14', '', { num_svc: 19, num_chn: 2 }),
      sub('j', 't', '12226V', 'bbf-ts stream=15', '', { num_svc: 12, num_chn: 1 }),
    ])
    expect(subtreeCounts(tree[0])).toEqual({ svc: 31, chn: 3 })
    expect(subtreeCounts(tree[0].children[0])).toEqual({ svc: 19, chn: 2 })
  })
})

describe('tuningLabel', () => {
  it('shows the DVB-S2 tuning, PLS only when scrambled', () => {
    expect(
      tuningLabel({
        uuid: 'a', delsys: 'DVB-S2', modulation: 'PSK/8', fec: '2/3', symbolrate: 31400000,
        rolloff: '20', pilot: 'ON', pls_mode: 'GOLD', pls_code: 262140,
      }),
    ).toBe('DVB-S2 · 8PSK 2/3 · SR 31400 · PLS Gold 262140 · RO 0.20 · Pilot on')
    expect(
      tuningLabel({
        uuid: 'b', delsys: 'DVB-S2', modulation: 'PSK/8', fec: '3/4', symbolrate: 4500000,
        rolloff: 'NONE', pilot: 'AUTO', pls_mode: 'ROOT', pls_code: 1,
      }),
    ).toBe('DVB-S2 · 8PSK 3/4 · SR 4500 · Pilot auto')
  })

  it('leaves out what DVB-S and DVB-C do not have', () => {
    expect(
      tuningLabel({ uuid: 'c', delsys: 'DVB-S', modulation: 'QPSK', fec: '3/4', symbolrate: 27500000, rolloff: '35', pilot: 'AUTO' }),
    ).toBe('DVB-S · QPSK 3/4 · SR 27500')
    expect(tuningLabel({ uuid: 'd', delsys: 'DVB-C', constellation: 'QAM/256', fec: 'AUTO', symbolrate: 6900000 })).toBe(
      'DVB-C · 256QAM · SR 6900',
    )
  })
})

describe('scan state', () => {
  const row = (scan_state: number, enabled = 1) => ({ uuid: 'm', scan_state, enabled })

  it('counts a queued or running scan, not the idle queue', () => {
    expect(scanQueued(row(0))).toBe(false)
    expect(scanQueued(row(1))).toBe(true)
    expect(scanQueued(row(2))).toBe(false)
    expect(scanQueued(row(3))).toBe(true)
  })

  it('scans the enabled muxes only', () => {
    expect(scanEnabled(row(0, 1))).toBe(true)
    expect(scanEnabled(row(0, 0))).toBe(false)
    expect(scanEnabled(row(0, -1))).toBe(false)
    expect(scanEnabled({ uuid: 'm' })).toBe(true)
  })
})

describe('scanPending', () => {
  it('counts the muxes of all levels queued or being scanned, not those in the idle queue', () => {
    const tree = buildMuxTree([
      { uuid: 't', name: '12111V', frames: true, scan_state: 0 },
      sub('i1', 't', '12111V', 'bbf-ts stream=1', '', { scan_state: 1 }),
      sub('i3', 't', '12111V', 'bbf-ts stream=3', '', { scan_state: 2 }),
      sub('i4', 't', '12111V', 'gse stream=4 / dab-edi 239.1.1.1:1', '', { scan_state: 3 }),
      { uuid: 'u', name: '11727V', scan_state: 1 },
    ])
    expect(scanPending(tree)).toBe(3)
    expect(scanPending([])).toBe(0)
  })
})

describe('services', () => {
  it('names the service types and the CA systems', () => {
    expect(serviceTypeName(0x19)).toBe('HD TV')
    expect(serviceTypeName(0x02)).toBe('Radio')
    expect(serviceTypeName(0x86)).toBe('0x86')
    expect(serviceTypeName(0)).toBe('')
    expect(caidList('1883:003311,1863:003343,1883:000000')).toBe('1883, 1863')
    expect(caidList('')).toBe('')
  })

  it('puts the disabled services of a mux after the enabled ones', () => {
    const m = servicesByMux([
      { uuid: '1', svcname: 'B', sid: 2, multiplex_uuid: 'a', enabled: false },
      { uuid: '2', svcname: 'C', sid: 1, multiplex_uuid: 'a' },
      { uuid: '3', svcname: 'A', sid: 9, multiplex_uuid: 'a', enabled: false },
      { uuid: '4', svcname: 'D', sid: 4, multiplex_uuid: 'a', enabled: true },
    ])
    expect(m.get('a')?.map((s) => s.svcname)).toEqual(['C', 'D', 'A', 'B'])
  })

  it('groups the services by mux, sorted by name', () => {
    const m = servicesByMux([
      { uuid: '1', svcname: 'ORF2', sid: 2, multiplex_uuid: 'a' },
      { uuid: '2', svcname: 'ORF1', sid: 1, multiplex_uuid: 'a' },
      { uuid: '3', svcname: 'X', sid: 9, multiplex_uuid: 'b' },
    ])
    expect(m.get('a')?.map((s) => s.svcname)).toEqual(['ORF1', 'ORF2'])
    expect(m.get('b')?.length).toBe(1)
  })
})

describe('filterTree', () => {
  const tree = buildMuxTree(
    [
      { uuid: 't', name: '10717V', frames: true, pnetwork_name: 'Thor', delsys: 'DVB-S2' },
      sub('r', 't', '10717V', 'gse stream=171 / dab-edi 239.199.2.1:1234', 'Riks', {
        sub_info: 'DAB ensemble 0xE1F0, 16 services',
      }),
      sub('n', 't', '10717V', 'bbf-ts stream=172', 'ISI 172'),
      { uuid: 'o', name: '11034V' },
    ],
    stageTitle,
  )
  const text = (q: string) => (n: MuxTreeNode) => muxSearchText(n).includes(q)
  const group = tree[0].children.find((n) => n.virtual) as MuxTreeNode

  it('shows a match with the nodes above it opened, a group too', () => {
    const f = filterTree(tree, text('riks'))
    expect([...f.show].sort()).toEqual(['r', 't', group.key].sort())
    expect(f.open.has('t')).toBe(true)
    expect(f.open.has(group.key)).toBe(true)
    expect(f.self.has('r')).toBe(true)
    expect(f.show.has('o')).toBe(false)
  })

  it('finds a mux by its type, chain, what it carries and tuning; a group by its stage', () => {
    expect([...filterTree(tree, text('dab ensemble in udp')).self]).toEqual(['r'])
    expect([...filterTree(tree, text('239.199.2.1')).self]).toEqual(['r'])
    expect([...filterTree(tree, text('16 services')).self]).toEqual(['r'])
    expect([...filterTree(tree, text('dvb-s2')).self]).toEqual(['t'])
    /* the transponder by its type, the input stream by its stage */
    expect([...filterTree(tree, text('bbframes')).self]).toEqual(['n'])
    expect([...filterTree(tree, text('multistream')).self]).toEqual(['t'])
    expect([...filterTree(tree, text('isi 171')).self]).toEqual([group.key])
  })

  it('opens a mux for a match among its services', () => {
    const f = filterTree(tree, () => false, (n) => n.key === 'o')
    expect(f.show.has('o')).toBe(true)
    expect(f.open.has('o')).toBe(true)
  })
})

describe('stagesFrom', () => {
  it('offers the stages that take the stream and end in a TS', () => {
    const names = (kind: string | undefined) => stagesFrom(STAGES, kind).map((s) => s.name)
    expect(names('GS')).toEqual(['bbf-ts', 'gse'])
    expect(names('TS')).toEqual(['mpe', 't2mi', 'pid-ts', 'dab-eti'])
    expect(names('IP')).toEqual(['udp-ts', 'dab-edi'])
    expect(names('IQ')).toEqual(['dab-air', 'fm-ip'])
    expect(names('')).toEqual([])
    expect(names(undefined)).toEqual([])
    /* a stage whose stream no stage turns into a TS is no start */
    expect(stagesFrom([{ name: 'x', title: 'X', in: 'TS', out: 'IQ' }], 'TS')).toEqual([])
  })

  it('leaves out a stage that only tells names', () => {
    const sap = { name: 'sap', title: 'SAP', in: 'IP', out: 'TS', names_only: true }
    const names = (stages: DecapStage[], kind: string) => stagesFrom(stages, kind).map((s) => s.name)
    expect(names([...STAGES, sap], 'IP')).toEqual(['udp-ts', 'dab-edi'])
    /* and nothing leads to a TS through it */
    const mpe = { name: 'mpe', title: 'MPE', in: 'TS', out: 'IP' }
    expect(names([mpe, sap], 'TS')).toEqual([])
  })
})

describe('exactMatch', () => {
  /* the server compiles it as an extended regular expression and
   * ignores case: JavaScript reads these the same way */
  const names = ['Astra 1 (19.2E)', 'HD+ (19.2E)', 'Hotbird [13E]', 'DVB-S [Dish 1', 'Kabel\\Wien', 'A|B', 'x{1,2}^$*?']

  it('finds the text itself, all of it', () => {
    expect(exactMatch('Astra 1 (19.2E)')).toBe('^Astra 1 \\(19\\.2E\\)$')
    for (const n of names) {
      const re = new RegExp(exactMatch(n), 'i')
      expect(re.test(n), n).toBe(true)
      expect(re.test(`${n} 2`), n).toBe(false)
      expect(re.test(`x${n}`), n).toBe(false)
    }
  })

  it('leaves a uuid as it is, between the anchors', () => {
    expect(exactMatch('0123456789abcdef0123456789abcdef')).toBe('^0123456789abcdef0123456789abcdef$')
  })
})

describe('containsMatch', () => {
  it('finds the text anywhere', () => {
    const re = new RegExp(containsMatch('2 (w'), 'i')
    expect(re.test('ORF 2 (W)')).toBe(true)
    expect(re.test('ORF 2 W')).toBe(false)
  })
})

describe('labels in the language of the UI', () => {
  afterEach(clearLocale)

  it('translates the mux type, the service type, the scan result and the group of an input stream', async () => {
    await switchLocale({
      BBFrames: 'Basisbandrahmen',
      Radio: 'Hörfunk',
      'OK (partial)': 'OK (teilweise)',
      'ISI {0}': 'Eingangsstrom {0}',
    })
    expect(muxTypeLabel({ uuid: 'a', frames: true })).toBe('Basisbandrahmen')
    expect(muxTypeLabel({ uuid: 'b' })).toBe('TS')
    expect(serviceTypeName(0x02)).toBe('Hörfunk')
    expect(serviceTypeName(0x0a)).toBe('Hörfunk')
    expect(scanResultName(3)).toBe('OK (teilweise)')
    expect(scanResultName(0)).toBe('')
    expect(buildMuxTree(thor(), stageTitle)[0].children[1].label).toBe('Eingangsstrom 171')
  })
})

describe('orbitalOf', () => {
  it('reads the positions the server gives', () => {
    expect(orbitalOf('19.2E')).toBe(19.2)
    expect(orbitalOf('0.8W')).toBe(-0.8)
    expect(orbitalOf('5W')).toBe(-5)
    expect(orbitalOf('180E')).toBe(180)
  })
  it('has none for an empty or other value', () => {
    expect(orbitalOf('')).toBeUndefined()
    expect(orbitalOf(undefined)).toBeUndefined()
    expect(orbitalOf('19.2')).toBeUndefined()
    expect(orbitalOf('190E')).toBeUndefined()
    expect(orbitalOf(19.2)).toBeUndefined()
  })
})

describe('compareNetworks', () => {
  const n = (name: string, pos: string) => ({ name, orbital: orbitalOf(pos) })
  it('orders by position from west to east, then by name, the ones without one last', () => {
    const list = [
      n('IPTV', ''), n('bd 39E', '39E'), n('bd 0.8W', '0.8W'), n('ng 19.2E', '19.2E'),
      n('bd 19.2E', '19.2E'), n('DVB-T', ''), n('bd 45W', '45W'), n('bd 9E', '9E'),
    ].sort(compareNetworks)
    expect(list.map((x) => x.name)).toEqual([
      'bd 45W', 'bd 0.8W', 'bd 9E', 'bd 19.2E', 'ng 19.2E', 'bd 39E', 'DVB-T', 'IPTV',
    ])
  })
  it('orders networks of one position, and those without, by the value of the numbers in their names', () => {
    const list = [n('Sat 10.75', ''), n('Sat 10.5', ''), n('x 9.5E', '9E'), n('x 9.25E', '9E')].sort(compareNetworks)
    expect(list.map((x) => x.name)).toEqual(['x 9.25E', 'x 9.5E', 'Sat 10.5', 'Sat 10.75'])
  })
})

describe('compareText', () => {
  const sorted = (l: string[]) => [...l].sort(compareText)
  it('takes a number with one dot as a decimal: frequencies, positions', () => {
    expect(sorted(['10720.7V', '10720.691H', '10720H', '10721H'])).toEqual(['10720H', '10720.691H', '10720.7V', '10721H'])
    expect(sorted(['91.8 MHz', '91.55 MHz', '102.1 MHz'])).toEqual(['91.55 MHz', '91.8 MHz', '102.1 MHz'])
    expect(sorted(['Position 30.5E', 'Position 30.25E', 'Position 30E'])).toEqual([
      'Position 30E', 'Position 30.25E', 'Position 30.5E',
    ])
  })
  it('compares a number with more dots part by part: addresses', () => {
    expect(sorted(['230.0.0.10:10010', '230.0.0.6:10006', '230.0.0.60:10060'])).toEqual([
      '230.0.0.6:10006', '230.0.0.10:10010', '230.0.0.60:10060',
    ])
  })
  it('the text as the language has it, case aside, whole numbers by value', () => {
    expect(sorted(['ISI 14', 'isi 2', 'ISI 3'])).toEqual(['isi 2', 'ISI 3', 'ISI 14'])
    expect(compareText('PID 2010', 'PID 2010')).toBe(0)
  })
  it('a hexadecimal id by its value', () => {
    expect(sorted(['SID 0x01FF', 'SID 0x0020', 'SID 0x0100'])).toEqual(['SID 0x0020', 'SID 0x0100', 'SID 0x01FF'])
  })
  it('one order of decimals and addresses side by side', () => {
    const l = ['1.9.0', '1.10', '1.9']
    expect(sorted(l)).toEqual(['1.10', '1.9', '1.9.0'])
    expect(sorted([...l].reverse())).toEqual(['1.10', '1.9', '1.9.0'])
  })
})


describe('networkGroup', () => {
  it('puts a network in its group by its class', () => {
    expect(networkGroup('dvb_network_dvbs')).toBe('dvb')
    expect(networkGroup('dvb_network_dab')).toBe('dvb')
    expect(networkGroup('iptv_network')).toBe('iptv')
    expect(networkGroup('iptv_auto_network')).toBe('iptv')
    expect(networkGroup('dvb_network_sdr')).toBe('sdr')
    /* (a server without the field: all in one) */
    expect(networkGroup(undefined)).toBe('dvb')
  })
})

describe('the head of a view of a mux', () => {
  /* 30W 12583.14V: its service 1008 carries a TS in PID 8008, and that one
   * a T2-MI PID with a TS of its own */
  const rows = (): MuxRow[] => [
    { uuid: 't', name: '12583.14V', symbolrate: 16900000, polarisation: 'V', pnetwork_name: 'ABERTIS' },
    sub('p', 't', '12583.14V', 'pid-ts pid=8008', 'PID 8008', { parent_service: 1008, symbolrate: 16900000 }),
    {
      uuid: 'm',
      name: '12583.14V PID 8008 T2MI 4096',
      parent: 'p',
      chain: 't2mi pid=4096 / bbf-ts',
      parent_service: 201,
      sub_name: 'T2MI 4096',
      sub_type: 'TS in BBFrames',
      symbolrate: 16900000,
      pnetwork_name: 'RGE2',
    },
  ]
  const net = { name: '30W', orbital: -30 }

  it('finds the nodes from the top down to a mux', () => {
    const tree = buildMuxTree(rows(), stageTitle)
    expect(nodesTo(tree, 'm')?.map((n) => n.key)).toEqual(['t', 'p', 'm'])
    expect(nodesTo(tree, 't')?.map((n) => n.key)).toEqual(['t'])
    expect(nodesTo(tree, 'gone')).toBeNull()
  })

  it('heads a transponder by its position, its place in the band, its symbol rate and its network', () => {
    expect(muxHead(buildMuxTree(rows(), stageTitle), 't', net)).toEqual({
      carrier: ['30°W', '12583.14V', 'SR 16900'],
      network: 'ABERTIS',
      ids: {},
      way: [],
    })
  })

  it('heads a sub-mux by its carrier and the way down to it, each level with its type', () => {
    expect(muxHead(buildMuxTree(rows(), stageTitle), 'm', net)).toEqual({
      carrier: ['30°W', '12583.14V', 'SR 16900'],
      network: 'ABERTIS',
      ids: {},
      way: [
        { text: 'PID 8008 (TS piped in a PID)', network: '', ids: {} },
        { text: 'T2MI 4096 (T2-MI · TS in BBFrames, PID 4096)', network: 'RGE2', ids: {} },
      ],
    })
  })

  it('tells the ids of the transport stream of the carrier and of each level below it', () => {
    const r = rows()
    Object.assign(r[0], { onid: 1, tsid: 1048 })
    Object.assign(r[1], { onid: 8916, tsid: 8 })
    /* (none read yet: tvheadend keeps 65536 then) */
    Object.assign(r[2], { onid: 65536, tsid: 65536 })
    const head = muxHead(buildMuxTree(r, stageTitle), 'm', net)
    expect(head?.ids).toEqual({ onid: 1, tsid: 1048 })
    expect(head?.way.map((w) => w.ids)).toEqual([{ onid: 8916, tsid: 8 }, {}])
  })

  it('tells an ensemble by its ensemble id, and no id a stage made up itself', () => {
    const stages = [
      { name: 'fm', title: 'FM station', in: 'IQ', out: 'TS', made_tsid: true, made_onid: true },
      { name: 'dab-tsni', title: 'DAB (TS NI)', in: 'TS', out: 'TS', made_onid: true },
    ]
    expect(headIds({ uuid: 'e', name: 'e', parent: 't', chain: 'dab-tsni pid=1062', onid: 1, tsid: 0x10c0 }, stages)).toEqual({
      eid: '0x10C0',
    })
    /* (an ensemble without FIC has none) */
    expect(headIds({ uuid: 'e', name: 'e', parent: 't', chain: 'dab-tsni pid=1062', tsid: 0xffff }, stages)).toEqual({})
    expect(headIds({ uuid: 'f', name: 'f', parent: 't', chain: 'fm freq=99900000', onid: 1, tsid: 1 }, stages)).toEqual({
      made_onid: true,
      made_tsid: true,
    })
    /* a stage the server does not list: the ids as they were read */
    expect(headIds({ uuid: 'f', name: 'f', parent: 't', chain: 'fm freq=99900000', onid: 1, tsid: 1 })).toEqual({
      onid: 1,
      tsid: 1,
    })
  })

  it('writes the address of a level as the PIDs are written', () => {
    const head = muxHead(buildMuxTree(rows(), stageTitle), 'p', net, 'hex')
    expect(head?.way).toEqual([{ text: 'PID 8008 (TS piped in a PID, PID 0x1F48)', network: '', ids: {} }])
  })

  it('heads a mux of a network without a position by the name of the network', () => {
    const tree = buildMuxTree([{ uuid: 'c', name: '306MHz', symbolrate: 6900000 }], stageTitle)
    expect(muxHead(tree, 'c', { name: 'Cable' })).toEqual({
      carrier: ['Cable', '306MHz', 'SR 6900'],
      network: '',
      ids: {},
      way: [],
    })
  })

  it('has none for a mux that is not in the tree', () => {
    expect(muxHead(buildMuxTree(rows(), stageTitle), 'gone', net)).toBeNull()
  })

  it('writes an orbital position as the NIT view does', () => {
    expect(orbitalText(19.2)).toBe('19.2°E')
    expect(orbitalText(-30)).toBe('30°W')
    expect(orbitalText(-0.8)).toBe('0.8°W')
    expect(orbitalText(undefined)).toBe('')
  })
})
