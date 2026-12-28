/*
 * MuxPidsDialog — the live view of the PIDs of a mux: the check before it,
 * the answers a second, the end when it closes.
 */
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest'
import { flushPromises, mount, type DOMWrapper, type VueWrapper } from '@vue/test-utils'
import PrimeVue from 'primevue/config'
import { DIALOG_PASSTHROUGH_STUB } from '@/components/__tests__/__helpers__/idnodeEditorTestUtils'

const stubs = await vi.hoisted(() => import('@/test/__helpers__/gridViewTestUtils'))
vi.mock('@/api/client', () => stubs.apiClient)
stubs.resetEachTest()

const playMock = vi.hoisted(() => ({ openPlay: vi.fn() }))
vi.mock('@/utils/playUrl', () => playMock)

import MuxPidsDialog from '../MuxPidsDialog.vue'
import { bat, eit, pat, sdt, tdt, tot } from './siSections'
import { PAT as ENS_PAT, PMT1, PMT2, SDT as ENS_SDT, carrier, inside, mux } from './insideAnswers'

type Row = Record<string, unknown>

/* the answer after secs seconds: PID 257 with 600 packets a second */
function answer(secs: number): Row {
  return {
    us: secs * 1e6,
    packets: 1000 * secs,
    nulls: 0,
    tei: 0,
    pids: 1,
    running: true,
    tuner: 'Tuner #1',
    list: [{ pid: 257, packets: 600 * secs, es: 'h264' }],
    services: { '257': [{ service: 'One', what: 'H264' }] },
  }
}

function serve(check: Row, polls: Row[] = []) {
  let n = 0
  stubs.apiMock.mockImplementation(async (ep: string, params: Row = {}) => {
    if (ep !== 'mpegts/mux/pids') return {}
    if (params.op === 'check') return check
    if (params.op === 'stop') return {}
    return polls[Math.min(n++, polls.length - 1)] ?? answer(n)
  })
}

const calls = (op?: string) =>
  stubs.apiMock.mock.calls.filter(
    ([ep, p]) => ep === 'mpegts/mux/pids' && (p as Row).op === op
  ).length
/* the questions of the view itself, in order */
const viewCalls = () =>
  stubs.apiMock.mock.calls.filter(([ep, p]) => ep === 'mpegts/mux/pids' && (p as Row).op === undefined)

/* the name of a row of the tree as it reads, and the rows with how far in
 * each stands */
const label = (r: DOMWrapper<Element>) =>
  r
    .find('.mux-pids__name')
    .findAll('span')
    .map((x) => x.text())
    .filter(Boolean)
    .join(' ')
const pidNames = (w: VueWrapper) => w.findAll('.mux-pids__pid').map(label)
const treeLines = (w: VueWrapper) =>
  w.findAll('.mux-pids__tree tbody tr').map((r) => `${r.attributes('data-level')} ${label(r)}`)

async function mountDialog() {
  const w = mount(MuxPidsDialog, {
    props: { visible: true, uuid: 'm1', name: '11273H' },
    global: { plugins: [PrimeVue], stubs: { Dialog: DIALOG_PASSTHROUGH_STUB } },
  })
  await flushPromises()
  return w
}

beforeEach(() => {
  vi.useFakeTimers()
  playMock.openPlay.mockClear()
})
afterEach(() => vi.useRealTimers())

describe('MuxPidsDialog', () => {
  it('starts at once when no dish turns, asks every second and shows the PIDs by service', async () => {
    serve({ live: false, active: false, tuners: 2, still: 2, moves_dish: false })
    const w = await mountDialog()
    expect(calls('check')).toBe(1)
    expect(calls(undefined)).toBe(1)
    await vi.advanceTimersByTimeAsync(1000)
    await flushPromises()
    expect(calls(undefined)).toBe(2)
    expect(w.text()).toContain('Tuner #1')
    /* the service with its one PID (a mux of few services shows them) */
    const group = w.find('.mux-pids__group')
    expect(group.find('.mux-pids__title').text()).toBe('One')
    const pid = w.find('.mux-pids__pid')
    expect(pid.text()).toContain('H264')
    expect(pid.text()).toContain('257 (0x0101)')
    expect(pid.text()).toContain('H.264 video')
    /* the whole mux by kind: its bar and legend */
    expect(w.findAll('.mux-pids__usage-bar .mux-pids__seg')).toHaveLength(1)
    expect(w.find('.mux-pids__legend').text()).toContain('Video')
    w.unmount()
  })

  it('closes and opens a service, and all of them', async () => {
    serve({ live: false, active: true })
    const w = await mountDialog()
    expect(w.findAll('.mux-pids__pid')).toHaveLength(1)
    await w.find('.mux-pids__toggle').trigger('click')
    expect(w.findAll('.mux-pids__pid')).toHaveLength(0)
    expect(w.find('.mux-pids__toggle').attributes('aria-expanded')).toBe('false')
    /* (closed: the row of the service tells its picture and sound) */
    expect(w.find('.mux-pids__group').text()).toContain('H264')
    await w.find('.mux-pids__open-all').trigger('click')
    expect(w.findAll('.mux-pids__pid')).toHaveLength(1)
    await w.find('.mux-pids__close-all').trigger('click')
    expect(w.findAll('.mux-pids__pid')).toHaveLength(0)
    await w.find('.mux-pids__group').trigger('click')
    expect(w.findAll('.mux-pids__pid')).toHaveLength(1)
    w.unmount()
  })

  it('shows a mux of many services closed, the largest first when asked', async () => {
    const list = Array.from({ length: 10 }, (_, i) => ({ pid: 300 + i, packets: 10 * (i + 1), es: 'h264' }))
    const services = Object.fromEntries(
      list.map((p, i) => [String(p.pid), [{ service: `S${i}`, sid: 100 + i, what: 'H264' }]])
    )
    serve({ live: false, active: true }, [
      { us: 1e6, packets: 550, nulls: 0, tei: 0, pids: 10, running: true, list, services },
    ])
    const w = await mountDialog()
    expect(w.findAll('.mux-pids__group')).toHaveLength(10)
    expect(w.findAll('.mux-pids__pid')).toHaveLength(0)
    const titles = () => w.findAll('.mux-pids__title').map((x) => x.text())
    expect(titles()[0]).toBe('S0')
    await w.find('.mux-pids__select').setValue('rate')
    expect(titles()[0]).toBe('S9')
    w.unmount()
  })

  it('tells the picture and sound of a service in its row, the same ones counted', async () => {
    const what = ['H264', 'MPEG2AUDIO ger', 'MPEG2AUDIO ger', 'AC3 ger', 'TELETEXT ger']
    const list = what.map((_, i) => ({ pid: 400 + i, packets: 10 }))
    const services = Object.fromEntries(
      what.map((w, i) => [String(400 + i), [{ service: 'One', sid: 1, what: w }]])
    )
    serve({ live: false, active: true }, [
      { us: 1e6, packets: 50, nulls: 0, tei: 0, pids: 5, running: true, list, services },
    ])
    const w = await mountDialog()
    expect(w.find('.mux-pids__group').text()).toContain('H264 · MPEG2AUDIO ger ×2 · AC3 ger')
    expect(w.find('.mux-pids__group').text()).not.toContain('TELETEXT')
    w.unmount()
  })

  it('hangs the EMM PIDs of the CAT below it, and keeps them when the next answer has no CAT', async () => {
    /* the EMMs of 0D95 on PID 0x600 */
    const cat = '01b00fffffc10000' + '09040d95e600'
    const list = (secs: number) => [
      { pid: 0, packets: 10 * secs, tables: [0] },
      { pid: 1, packets: 10 * secs, tables: [1] },
      { pid: 0x600, packets: 10 * secs, tables: [0x82] },
    ]
    const at = (secs: number) => ({
      us: secs * 1e6,
      packets: 30 * secs,
      nulls: 0,
      tei: 0,
      pids: 3,
      running: true,
      list: list(secs),
    })
    serve({ live: false, active: true }, [
      { ...at(1), view: 1, gen: 1, sections: [cat] },
      { ...at(2), view: 1, gen: 1 },
    ])
    const w = await mountDialog()
    const names = () => pidNames(w)
    expect(names()).toEqual(['PAT', 'CAT (1)', 'EMM 0D95'])
    expect(treeLines(w)).toEqual(['0 PAT', '0 CAT (1)', '1 EMM 0D95'])
    expect(w.findAll('.mux-pids__pid')[2].classes()).toContain('mux-pids__pid--sub')
    expect(w.findAll('.mux-pids__pid')[1].classes()).not.toContain('mux-pids__pid--sub')
    expect(w.text()).not.toContain('sections')
    /* (its row says EMM once: what its packets show is in its name) */
    expect(w.findAll('.mux-pids__pid')[2].text().match(/EMM/g)).toHaveLength(1)
    await vi.advanceTimersByTimeAsync(1000)
    await flushPromises()
    expect(names()).toEqual(['PAT', 'CAT (1)', 'EMM 0D95'])
    /* a click on the CAT closes what stands below it */
    await w.findAll('.mux-pids__pid')[1].trigger('click')
    expect(names()).toEqual(['PAT', 'CAT (1)'])
    w.unmount()
  })

  /* a mux of two services, with its tables */
  function muxAnswer(secs: number, sections?: string[]): Row {
    return {
      us: secs * 1e6,
      packets: 100 * secs,
      nulls: 0,
      tei: 0,
      pids: 5,
      running: true,
      view: 1,
      gen: sections ? sections.length : 0,
      ...(sections ? { sections } : {}),
      list: [
        { pid: 0, packets: 10 * secs, tables: [0] },
        { pid: 100, packets: 10 * secs, tables: [2] },
        { pid: 101, packets: 50 * secs, es: 'h264' },
        { pid: 200, packets: 10 * secs, tables: [2] },
        { pid: 201, packets: 20 * secs, es: 'mpegaudio' },
      ],
      services: {
        '100': [{ service: 'Ten', sid: 10, what: 'PMT' }],
        '101': [{ service: 'Ten', sid: 10, what: 'H264' }],
        '200': [{ service: 'Twenty', sid: 20, what: 'PMT' }],
        '201': [{ service: 'Twenty', sid: 20, what: 'MPEG2AUDIO eng' }],
      },
      uuids: { '10': 'uuid-ten', '20': 'uuid-twenty' },
    }
  }
  const PAT = pat([
    [0, 16],
    [10, 100],
    [20, 200],
    [30, 300],
  ])

  it('puts the programmes below the PAT, each with the PID of its PMT and its PIDs below it', async () => {
    serve({ live: false, active: true }, [muxAnswer(1, [PAT])])
    const w = await mountDialog()
    expect(treeLines(w)).toEqual([
      '0 PAT (4)',
      '1 Network PID',
      '1 Ten SID 10 (0x000A)',
      '2 PMT',
      '2 H264',
      '1 Twenty SID 20 (0x0014)',
      '2 PMT',
      '2 MPEG2AUDIO eng',
      '1 Programme 30 (0x001E)',
    ])
    const groups = () => w.findAll('.mux-pids__group')
    expect(groups()[0].text()).toContain('PMT 100 (0x0064)')
    expect(groups()[2].text()).toContain('PMT 300 (0x012C)')
    expect(groups()[2].text()).toContain('no service in tvheadend · no packets on the PID of its PMT')
    /* (what tvheadend has no service of is not played) */
    expect(groups()[2].find('.mux-pids__act').exists()).toBe(false)
    expect(w.findAll('.mux-pids__pid')[1].text()).toContain('no packets on this PID')
    /* a click on a programme closes its PIDs, one on the PAT all below it */
    await groups()[0].trigger('click')
    expect(treeLines(w)).toHaveLength(7)
    expect(pidNames(w)).not.toContain('H264')
    await w.find('.mux-pids__pid').trigger('click')
    expect(treeLines(w)).toEqual(['0 PAT (4)'])
    w.unmount()
  })

  it('keeps the programmes in sight when all is closed', async () => {
    serve({ live: false, active: true }, [muxAnswer(1, [PAT])])
    const w = await mountDialog()
    await w.find('.mux-pids__close-all').trigger('click')
    expect(treeLines(w)).toEqual([
      '0 PAT (4)',
      '1 Network PID',
      '1 Ten SID 10 (0x000A)',
      '1 Twenty SID 20 (0x0014)',
      '1 Programme 30 (0x001E)',
    ])
    await w.find('.mux-pids__open-all').trigger('click')
    expect(treeLines(w)).toHaveLength(9)
    w.unmount()
  })

  it('tells of a service the PAT does not list', async () => {
    serve({ live: false, active: true }, [muxAnswer(1, [pat([[10, 100]])])])
    const w = await mountDialog()
    const groups = w.findAll('.mux-pids__group')
    expect(groups.map((g) => g.find('.mux-pids__title').text())).toEqual(['Ten', 'Twenty'])
    expect(groups[0].text()).not.toContain('not in the PAT')
    expect(groups[1].text()).toContain('MPEG2AUDIO eng · not in the PAT')
    w.unmount()
  })

  it('plays a service, and takes a service or a PID raw', async () => {
    serve({ live: false, active: true }, [muxAnswer(1)])
    const w = await mountDialog()
    const ten = w.findAll('.mux-pids__group')[0]
    expect(ten.find('.mux-pids__title').text()).toBe('Ten')
    await ten.find('.mux-pids__play').trigger('click')
    expect(playMock.openPlay).toHaveBeenLastCalledWith('stream/service/uuid-ten?title=Ten')
    await ten.find('.mux-pids__raw').trigger('click')
    expect(playMock.openPlay).toHaveBeenLastCalledWith(
      'stream/mux/m1?pids=0,1,16,17,18,20,100,101&program=10&title=Ten%20(raw)'
    )
    /* (the buttons do not close the service) */
    expect(pidNames(w)).toContain('H264')
    const h264 = w.findAll('.mux-pids__pid').find((r) => label(r) === 'H264')!
    await h264.find('.mux-pids__raw').trigger('click')
    expect(playMock.openPlay).toHaveBeenLastCalledWith('stream/mux/m1?pids=101&title=PID%20101')
    /* a table is no service: its PID raw, nothing to play */
    const patRow = w.find('.mux-pids__pid')
    expect(label(patRow)).toBe('PAT (2)')
    expect(patRow.find('.mux-pids__play').exists()).toBe(false)
    await patRow.find('.mux-pids__raw').trigger('click')
    expect(playMock.openPlay).toHaveBeenLastCalledWith('stream/mux/m1?pids=0&title=PID%200')
    /* (... and the button does not close the PAT) */
    expect(w.findAll('.mux-pids__group')).toHaveLength(2)
    w.unmount()
  })

  it('shows the SDT: the services of the mux, the others when asked for', async () => {
    const sections = [
      sdt(0x42, 1101, 1, [
        { sid: 10, name: 'Ten', provider: 'Prov', eit: 3 },
        { sid: 20, name: 'Twenty', scrambled: true, type: 0x02 },
      ]),
      sdt(0x46, 1102, 1, [{ sid: 99, name: 'Elsewhere' }]),
    ]
    serve({ live: false, active: true }, [muxAnswer(1, sections)])
    const w = await mountDialog()
    const button = w.findAll('button').find((b) => b.text().startsWith('SDT'))!
    expect(button.text()).toBe('SDT (2)')
    await button.trigger('click')
    const table = w.find('.mux-pids__sdt')
    expect(table.text()).toContain('Ten')
    expect(table.text()).toContain('Prov')
    expect(table.text()).toContain('now/next, schedule')
    expect(table.text()).toContain('radio')
    expect(table.text()).not.toContain('Elsewhere')
    await w.find('.mux-pids__sdt-other').setValue(true)
    expect(w.find('.mux-pids__sdt').text()).toContain('Elsewhere')
    expect(w.find('.mux-pids__sdt').text()).toContain('this one')
    w.unmount()
  })

  /* ASTRA, network 0x85: TS 1101 of the original network 1 (as ASTRA_NIT below) */
  const NIT_1101 = '40f0270085c70000f00740054153545241f013044d0001f00d430b011273250192860220000200000000'

  async function sdtHead(sections: string[]) {
    serve({ live: false, active: true }, [muxAnswer(1, sections)])
    const w = await mountDialog()
    await w
      .findAll('button')
      .find((b) => b.text().startsWith('SDT'))!
      .trigger('click')
    return w
  }

  it('tells the ids of the SDT beside those the PAT and the NIT make expected', async () => {
    const w = await sdtHead([NIT_1101, pat([[0, 16]]), sdt(0x42, 1101, 1, [{ sid: 10, name: 'Ten' }])])
    const ids = w.findAll('.mux-pids__sdt-ids')
    expect(ids).toHaveLength(1)
    expect(ids[0].text()).toContain('TSID 1101 (0x044D) · ONID 1 (0x0001)')
    const expected = ids[0].find('.mux-pids__sdt-expected')
    expect(expected.text()).toContain('expected: TSID 1101 (0x044D) by the PAT · ONID 1 (0x0001) by the NIT')
    expect(expected.classes()).toContain('mux-pids__muted')
    expect(expected.classes()).not.toContain('mux-pids__warn')
    w.unmount()
  })

  it('marks an SDT that tells another transport stream or original network than expected', async () => {
    const w = await sdtHead([NIT_1101, pat([[0, 16]]), sdt(0x42, 3238, 5, [{ sid: 10, name: 'Ten' }])])
    const ids = w.find('.mux-pids__sdt-ids')
    expect(ids.text()).toContain('TSID 3238 (0x0CA6) · ONID 5 (0x0005)')
    const expected = ids.find('.mux-pids__sdt-expected')
    expect(expected.text()).toContain('not as expected: TSID 1101 (0x044D) by the PAT · ONID 1 (0x0001) by the NIT')
    expect(expected.classes()).toContain('mux-pids__warn')
    w.unmount()
  })

  it('expects of the SDT only what has come: no original network without a NIT that lists the stream', async () => {
    /* (the SDT alone: nothing is expected of it) */
    let w = await sdtHead([sdt(0x42, 1101, 9, [{ sid: 10, name: 'Ten' }])])
    expect(w.find('.mux-pids__sdt-ids').text()).toContain('TSID 1101 (0x044D) · ONID 9 (0x0009)')
    expect(w.find('.mux-pids__sdt-expected').exists()).toBe(false)
    w.unmount()
    /* (with the PAT: its transport stream id, and no original network) */
    w = await sdtHead([pat([[0, 16]]), sdt(0x42, 1101, 9, [{ sid: 10, name: 'Ten' }])])
    const expected = w.find('.mux-pids__sdt-expected')
    expect(expected.text()).toContain('expected: TSID 1101 (0x044D) by the PAT')
    expect(expected.text()).not.toContain('ONID')
    expect(expected.classes()).toContain('mux-pids__muted')
    w.unmount()
  })

  it('shows what runs now and next, with the names of the SDT', async () => {
    const sections = [
      sdt(0x42, 1101, 1, [{ sid: 10, name: 'Ten' }]),
      eit(10, 1101, 1, 0, 20, 15, 90, 'Tatort', 'A case'),
      eit(10, 1101, 1, 1, 21, 45, 30, 'Later'),
    ]
    serve({ live: false, active: true }, [muxAnswer(1, sections)])
    const w = await mountDialog()
    const button = w.findAll('button').find((b) => b.text().startsWith('EIT'))!
    expect(button.text()).toBe('EIT (1)')
    await button.trigger('click')
    const text = w.find('.mux-pids__eit').text()
    expect(text).toContain('Ten')
    expect(text).toContain('Tatort')
    expect(text).toContain('Later')
    expect(text).toMatch(/\d\d:\d\d–\d\d:\d\d Tatort/)
    w.unmount()
  })

  it('shows the bouquets of a BAT, and the time of the mux', async () => {
    const sections = [bat(0x1001, 'Bouquet One', 1101, 1, [10, 20]), tdt(20, 15, 7), tot(20, 15, 9, 'AUT', 1)]
    serve({ live: false, active: true }, [muxAnswer(1, sections)])
    const w = await mountDialog()
    expect(w.find('.mux-pids__time').text()).toBe('Time of the mux: 2026-12-22 20:15:09 UTC · AUT +01:00')
    const button = w.findAll('button').find((b) => b.text().startsWith('BAT'))!
    expect(button.text()).toBe('BAT (1)')
    await button.trigger('click')
    expect(w.text()).toContain('Bouquet: Bouquet One')
    expect(w.text()).toContain('bouquet id 4097 (0x1001)')
    expect(w.text()).not.toContain('Tuning')
    w.unmount()
  })

  it('has no BAT button without a BAT, and drops its tables when another view answers', async () => {
    serve({ live: false, active: true }, [
      muxAnswer(1, [PAT]),
      { ...muxAnswer(2), view: 2, gen: 0 },
    ])
    const w = await mountDialog()
    expect(w.findAll('button').some((b) => b.text().startsWith('BAT'))).toBe(false)
    expect(pidNames(w)[0]).toBe('PAT (4)')
    await vi.advanceTimersByTimeAsync(1000)
    await flushPromises()
    /* (the two services tvheadend knows stay below it) */
    expect(pidNames(w)[0]).toBe('PAT (2)')
    const polls = stubs.apiMock.mock.calls.filter(
      ([ep, p]) => ep === 'mpegts/mux/pids' && (p as Row).op === undefined
    )
    expect(polls[1][1]).toMatchObject({ view: 1, gen: 1 })
    w.unmount()
  })

  it('lists the PIDs flat in its second view', async () => {
    serve({ live: false, active: true })
    const w = await mountDialog()
    await w.findAll('button').find((b) => b.text() === 'PIDs')!.trigger('click')
    expect(w.find('.mux-pids__group').exists()).toBe(false)
    expect(w.text()).toContain('257 (0x0101)')
    expect(w.text()).toContain('One (H264)')
    w.unmount()
  })

  it('ends the view when it closes, and asks no more', async () => {
    serve({ live: false, active: true })
    const w = await mountDialog()
    await w.setProps({ visible: false })
    await flushPromises()
    expect(calls('stop')).toBe(1)
    const before = calls(undefined)
    await vi.advanceTimersByTimeAsync(3000)
    expect(calls(undefined)).toBe(before)
    w.unmount()
  })

  it('waits for a click when the tune would send a dish', async () => {
    serve({ live: false, active: false, tuners: 2, still: 0, moves_dish: true })
    const w = await mountDialog()
    expect(calls(undefined)).toBe(0)
    expect(w.text()).toContain('rotor')
    await w.find('button').trigger('click')
    await flushPromises()
    expect(calls(undefined)).toBe(1)
    /* (the click is the word that a dish may be turned) */
    expect(viewCalls()[0][1]).toMatchObject({ move: 1 })
    w.unmount()
  })

  it('asks the server to hold every dish still when it starts by itself', async () => {
    serve({ live: false, active: false, tuners: 1, still: 1, moves_dish: false })
    const w = await mountDialog()
    await vi.advanceTimersByTimeAsync(1000)
    await flushPromises()
    expect(viewCalls().length).toBeGreaterThan(1)
    for (const [, p] of viewCalls()) expect(p).not.toHaveProperty('move')
    expect(w.find('.mux-pids__held').exists()).toBe(false)
    w.unmount()
  })

  it('offers to turn a dish when the mux does not come without, and tells the server on a click', async () => {
    serve({ live: false, active: false, tuners: 1, still: 1, moves_dish: false }, [
      { us: 0, packets: 0, nulls: 0, tei: 0, pids: 0, list: [], error: 'No free adapter', dish_held: true },
    ])
    const w = await mountDialog()
    const held = w.find('.mux-pids__held')
    expect(held.text()).toContain('without turning a dish')
    expect(viewCalls()[0][1]).not.toHaveProperty('move')
    await held.find('button').trigger('click')
    expect(w.find('.mux-pids__held').exists()).toBe(false)
    await vi.advanceTimersByTimeAsync(1000)
    await flushPromises()
    const asked = viewCalls()
    expect(asked[asked.length - 1][1]).toMatchObject({ move: 1 })
    w.unmount()
  })

  it('asks again before a dish is turned if the server has dropped the page meanwhile', async () => {
    const held = { us: 0, packets: 0, nulls: 0, tei: 0, pids: 0, list: [], error: 'No free adapter' }
    serve({ live: false, active: false, tuners: 1, still: 0, moves_dish: true }, [
      { ...answer(1), move: true },
      { ...answer(2), move: true },
      /* (the page was silent for too long: this is a new view) */
      { ...held, dish_held: true, move: false },
    ])
    const w = await mountDialog()
    await w.find('button').trigger('click')
    await flushPromises()
    await vi.advanceTimersByTimeAsync(1000)
    await flushPromises()
    expect(w.find('.mux-pids__held').exists()).toBe(false)
    await vi.advanceTimersByTimeAsync(1000)
    await flushPromises()
    /* the permission was sent once, with the first question after the click */
    expect(viewCalls().map(([, p]) => (p as Row).move)).toEqual([1, undefined, undefined])
    const again = w.find('.mux-pids__held')
    expect(again.text()).toContain('without turning a dish')
    await again.find('button').trigger('click')
    await vi.advanceTimersByTimeAsync(1000)
    await flushPromises()
    const asked = viewCalls()
    expect(asked[asked.length - 1][1]).toMatchObject({ move: 1 })
    w.unmount()
  })

  it('tells when no tuner takes the mux now', async () => {
    serve({ live: false, active: false, tuners: 0, still: 0, moves_dish: false }, [
      { us: 0, packets: 0, nulls: 0, tei: 0, pids: 0, list: [], error: 'No free adapter' },
    ])
    const w = await mountDialog()
    expect(w.text()).toContain('No tuner takes the mux now')
    expect(w.text()).toContain('No free adapter')
    w.unmount()
  })

  it('shows why there is no view', async () => {
    serve({ live: false, active: true }, [{ error: 'too many live views' }])
    const w = await mountDialog()
    expect(w.text()).toContain('too many live views')
    await vi.advanceTimersByTimeAsync(3000)
    expect(calls(undefined)).toBe(1)
    w.unmount()
  })

  it('shows the NIT, and asks for its sections again only when they changed', async () => {
    /* ASTRA, network 0x85: TS 1101 on 11273.25 MHz H */
    const nit = '40f0270085c70000f00740054153545241f013044d0001f00d430b011273250192860220000200000000'
    serve({ live: false, active: false, tuners: 1, still: 1, moves_dish: false }, [
      { ...answer(1), view: 3, gen: 1, sections: [nit] },
      { ...answer(2), view: 3, gen: 1 },
    ])
    const w = await mountDialog()
    await vi.advanceTimersByTimeAsync(1000)
    await flushPromises()
    const polls = stubs.apiMock.mock.calls.filter(
      ([ep, p]) => ep === 'mpegts/mux/pids' && (p as Row).op === undefined
    )
    expect(polls[0][1]).toMatchObject({ view: -1, gen: -1 })
    expect(polls[1][1]).toMatchObject({ view: 3, gen: 1 })
    const button = w.findAll('button').find((b) => b.text().startsWith('NIT'))!
    expect(button.text()).toBe('NIT (1)')
    await button.trigger('click')
    expect(w.text()).toContain('ASTRA')
    expect(w.text()).toContain('133 (0x0085)')
    expect(w.text()).toContain('11273.25 MHz H · DVB-S2 8PSK')
    expect(w.text()).toContain('19.2°E')
    expect(w.text()).not.toContain('257 (0x0101)')
    w.unmount()
  })

  it('is headed by the name of the mux where the tree told no more', async () => {
    serve({ live: false, active: true }, [answer(1)])
    const w = await mountDialog()
    expect(w.find('.dialog-stub').attributes('header')).toBe('11273H')
    expect(w.find('.mux-pids__way').exists()).toBe(false)
    w.unmount()
  })

  /* ASTRA, network 0x85: TS 1101 on 11273.25 MHz H */
  const ASTRA_NIT = '40f0270085c70000f00740054153545241f013044d0001f00d430b011273250192860220000200000000'

  it('is headed by the carrier: its position, frequency, symbol rate and the network its NIT names', async () => {
    serve({ live: false, active: true }, [answer(1), { ...answer(2), view: 3, gen: 1, sections: [ASTRA_NIT] }])
    const w = mount(MuxPidsDialog, {
      props: {
        visible: true,
        uuid: 'm1',
        name: '11273H',
        head: { carrier: ['19.2°E', '11273H', 'SR 22000'], network: 'Kept', ids: {}, way: [] },
      },
      global: { plugins: [PrimeVue], stubs: { Dialog: DIALOG_PASSTHROUGH_STUB } },
    })
    await flushPromises()
    /* the network the last scan kept, till the NIT of the mux has come */
    expect(w.find('.dialog-stub').attributes('header')).toBe('19.2°E · 11273H · SR 22000 · Kept')
    await vi.advanceTimersByTimeAsync(1000)
    await flushPromises()
    expect(w.find('.dialog-stub').attributes('header')).toBe('19.2°E · 11273H · SR 22000 · ASTRA')
    expect(w.find('.mux-pids__way').exists()).toBe(false)
    w.unmount()
  })

  it('tells the way down to a sub-mux below the carrier, the network of each level its own', async () => {
    serve({ live: false, active: true }, [answer(1), { ...answer(2), view: 3, gen: 1, sections: [ASTRA_NIT] }])
    const w = mount(MuxPidsDialog, {
      props: {
        visible: true,
        uuid: 'm1',
        name: '12583.14V PID 8008 T2MI 4096',
        head: {
          carrier: ['30°W', '12583.14V', 'SR 16900'],
          network: 'ABERTIS',
          ids: {},
          way: [
            { text: 'PID 8008 (TS in a PID)', network: '', ids: {} },
            { text: 'T2MI 4096 (T2-MI · TS in BBFrames, PID 4096)', network: 'RGE2', ids: {} },
          ],
        },
      },
      global: { plugins: [PrimeVue], stubs: { Dialog: DIALOG_PASSTHROUGH_STUB } },
    })
    await flushPromises()
    const way = () => w.findAll('.mux-pids__way li').map((x) => x.text())
    expect(w.find('.dialog-stub').attributes('header')).toBe('30°W · 12583.14V · SR 16900 · ABERTIS')
    expect(way()).toEqual(['PID 8008 (TS in a PID)', 'T2MI 4096 (T2-MI · TS in BBFrames, PID 4096) · RGE2'])
    /* the NIT in view is the one of the sub-mux: it names the last level */
    await vi.advanceTimersByTimeAsync(1000)
    await flushPromises()
    expect(w.find('.dialog-stub').attributes('header')).toBe('30°W · 12583.14V · SR 16900 · ABERTIS')
    expect(way()).toEqual(['PID 8008 (TS in a PID)', 'T2MI 4096 (T2-MI · TS in BBFrames, PID 4096) · ASTRA'])
    w.unmount()
  })

  it('tells the ids of the transport stream after the network: those of the last scan, then those in view', async () => {
    /* the PAT of TS 1101, and the SDT of this one: original network 1 */
    const tables = [pat([[0, 16]]), sdt(0x42, 1101, 1, [{ sid: 28106, name: 'Das Erste HD' }])]
    serve({ live: false, active: true }, [answer(1), { ...answer(2), view: 3, gen: 1, sections: tables }])
    const w = mount(MuxPidsDialog, {
      props: {
        visible: true,
        uuid: 'm1',
        name: '11273H',
        head: { carrier: ['19.2°E', '11273H', 'SR 22000'], network: 'ASTRA', ids: { onid: 5, tsid: 7 }, way: [] },
      },
      global: { plugins: [PrimeVue], stubs: { Dialog: DIALOG_PASSTHROUGH_STUB } },
    })
    await flushPromises()
    const header = () => w.find('.dialog-stub').attributes('header')
    expect(header()).toBe('19.2°E · 11273H · SR 22000 · ASTRA · ONID 5 (0x0005) · TSID 7 (0x0007)')
    await vi.advanceTimersByTimeAsync(1000)
    await flushPromises()
    expect(header()).toBe('19.2°E · 11273H · SR 22000 · ASTRA · ONID 1 (0x0001) · TSID 1101 (0x044D)')
    w.unmount()
  })

  it('tells the ids of each level of the way: of the carrier as kept, of an ensemble its id, none a stage made up', async () => {
    const tables = [pat([[0, 16]]), sdt(0x42, 1101, 1, [{ sid: 1, name: 'x' }])]
    serve({ live: false, active: true }, [answer(1), { ...answer(2), view: 3, gen: 1, sections: tables }])
    const w = mount(MuxPidsDialog, {
      props: {
        visible: true,
        uuid: 'm1',
        name: 'sub',
        head: {
          carrier: ['7°E', '12092.1H', 'SR 30000'],
          network: 'Kabelkiosk',
          ids: { onid: 158, tsid: 9200 },
          way: [
            { text: 'PID 1062 (DAB ensemble)', network: '', ids: { eid: '0x10C0' } },
            { text: 'made (TS)', network: '', ids: { made_onid: true, made_tsid: true } },
          ],
        },
      },
      global: { plugins: [PrimeVue], stubs: { Dialog: DIALOG_PASSTHROUGH_STUB } },
    })
    await flushPromises()
    await vi.advanceTimersByTimeAsync(1000)
    await flushPromises()
    /* the tables in view are those of the last level: the carrier keeps its own */
    expect(w.find('.dialog-stub').attributes('header')).toBe(
      '7°E · 12092.1H · SR 30000 · Kabelkiosk · ONID 158 (0x009E) · TSID 9200 (0x23F0)'
    )
    expect(w.findAll('.mux-pids__way li').map((x) => x.text())).toEqual(['PID 1062 (DAB ensemble) · EId 0x10C0', 'made (TS)'])
    w.unmount()
  })

  /* a mux whose PID 101 carries MPE with a DAB ensemble (find 1): the
   * server unpacks the ensemble while the page asks for it */
  function serveInside(names = ENS_SDT) {
    const asked: Row[] = []
    stubs.apiMock.mockImplementation(async (ep: string, params: Row = {}) => {
      if (ep !== 'mpegts/mux/pids') return {}
      if (params.op === 'check') return { live: false, active: true }
      if (params.op === 'stop') return {}
      asked.push(params)
      const n = asked.length
      const open = String(params.open ?? '')
        .split(',')
        .includes('1')
      const first = open && Number(params.igen) < 4
      return {
        ...mux(n, { inside: { ...inside(n, open, first ? [ENS_PAT, PMT1, PMT2, names] : undefined), gen: open ? 4 : 0 } }),
        view: 1,
        gen: 0,
      }
    })
    return asked
  }

  it('asks for the streams inside and shows them below the PID that carries them', async () => {
    const asked = serveInside()
    const w = await mountDialog()
    expect(asked[0]).toMatchObject({ inside: 1, open: '', igen: -1 })
    expect(treeLines(w)).toEqual([
      '0 PAT (2)',
      '1 Carrier SID 7 (0x0007)',
      '2 PMT',
      '2 DSM-CC (0x0D) (1)',
      '3 MPE PID 101 (2)',
      '4 DAB (EDI) Ensemble A',
      '4 External MPX feed',
      '1 TV SID 8 (0x0008)',
      '2 H264',
      '0 Null packets',
    ])
    /* what the probe says of a find, and why one does not open */
    expect(w.find('[data-find="0"]').text()).toContain('multicast 2.0 Mbit/s, 2 groups')
    expect(w.find('[data-find="2"]').text()).toContain('nothing here unpacks it')
    expect(w.find('[data-find="2"] .mux-pids__toggle').exists()).toBe(false)
    /* the programme that carries them says so */
    expect(w.findAll('.mux-pids__group')[0].text()).toContain('carries MPE')
    w.unmount()
  })

  it('offers the IP packets of a find that gives them as a capture file', async () => {
    serveInside()
    const w = await mountDialog()
    const link = w.find('[data-find="0"] a.mux-pids__capture')
    expect(link.attributes('href')).toContain('stream/mux/m1?pcap=mpe%20pid%3D101&secs=10&only=multicast')
    expect(link.attributes('download')).toBe('11273H MPE PID 101.pcap')
    /* (a transport stream, a find that is told only: none) */
    expect(w.find('[data-find="1"] a.mux-pids__capture').exists()).toBe(false)
    expect(w.find('[data-find="2"] a.mux-pids__capture').exists()).toBe(false)
    w.unmount()
  })

  it('tells of a stream that is looked at through the descrambler of its programme', async () => {
    let state: 'nokey' | 'open' = 'nokey'
    stubs.apiMock.mockImplementation(async (ep: string, params: Row = {}) => {
      if (ep !== 'mpegts/mux/pids') return {}
      if (params.op === 'check') return { live: false, active: true }
      if (params.op === 'stop') return {}
      const ins = inside(1)
      const look = { sid: 7, pid: 101, stage: 'mpe', title: 'MPE', address: 'pid=101', looks: 1 }
      if (state === 'nokey') {
        ins.finds = []
        ins.through = [{ ...look, state, why: 'No descrambler', finds: 0 }]
      } else {
        ins.finds[0].via = 7
        ins.through = [{ ...look, state, finds: 1 }]
        ins.through_full = true
      }
      return { ...mux(1, { inside: ins }), view: 1, gen: 0 }
    })
    const none = await mountDialog()
    /* no key: a row below the PID says so */
    expect(treeLines(none)).toContain('3 Through the descrambler')
    expect(none.find('[data-find="-2000"]').text()).toContain(
      'no key for programme 7, asked again in a while (No descrambler)'
    )
    expect(none.find('[data-find="-2000"] .mux-pids__toggle').exists()).toBe(false)
    expect(none.text()).not.toContain('More scrambled streams than the view looks into')
    none.unmount()
    /* the key came: the find stands there, and says how it was read */
    state = 'open'
    const w = await mountDialog()
    expect(treeLines(w)).not.toContain('3 Through the descrambler')
    expect(w.find('[data-find="0"]').text()).toContain('descrambled through programme 7')
    /* (the server took fewer streams than there are) */
    expect(w.text()).toContain('More scrambled streams than the view looks into')
    w.unmount()
  })

  it('calls a carrier without a name by the network of the stream in it, and tells that at the stream too', async () => {
    let told = true
    stubs.apiMock.mockImplementation(async (ep: string, params: Row = {}) => {
      if (ep !== 'mpegts/mux/pids') return {}
      if (params.op === 'check') return { live: false, active: true }
      if (params.op === 'stop') return {}
      const ins = inside(1)
      const cur = mux(1, { inside: ins })
      /* (the carrier, SID 7, has no name of its own) */
      for (const uses of Object.values(cur.services ?? {})) for (const u of uses) if (u.sid === 7) u.service = ''
      if (told) {
        ins.finds[1].network = 'RGE MURCIA'
        cur.carried = { '7': ['RGE MURCIA'] }
      }
      return { ...cur, view: 1, gen: 0 }
    })
    const w = await mountDialog()
    expect(treeLines(w)).toContain('1 RGE MURCIA SID 7 (0x0007)')
    expect(treeLines(w)).not.toContain('1 (no name) SID 7 (0x0007)')
    expect(w.find('[data-find="1"] .mux-pids__network').text()).toBe('RGE MURCIA')
    w.unmount()
    /* tvheadend has no sub-mux of it, or that one no network: no name */
    told = false
    const none = await mountDialog()
    expect(treeLines(none)).toContain('1 (no name) SID 7 (0x0007)')
    expect(none.find('[data-find="1"] .mux-pids__network').exists()).toBe(false)
    none.unmount()
  })

  it('unpacks a stream when its row is opened, and shows its programmes with their PIDs', async () => {
    const asked = serveInside()
    const w = await mountDialog()
    await w.find('[data-find="1"]').trigger('click')
    expect(w.find('[data-find="1"]').text()).toContain('unpacking…')
    await vi.advanceTimersByTimeAsync(1000)
    await flushPromises()
    expect(asked[asked.length - 1]).toMatchObject({ open: '1' })
    expect(treeLines(w).slice(5, 14)).toEqual([
      '4 DAB (EDI) Ensemble A',
      '5 PAT (2)',
      '6 Radio One SID 1 (0x0001)',
      '7 PMT',
      '7 AAC-LATM deu',
      '7 PES private data (0x06)',
      '6 Radio Two SID 2 (0x0002)',
      '7 PMT',
      '7 AAC-LATM',
    ])
    expect(w.find('[data-find="1"]').text()).not.toContain('unpacking…')
    /* the next question tells what the page has of its tables */
    await vi.advanceTimersByTimeAsync(1000)
    await flushPromises()
    expect(asked[asked.length - 1]).toMatchObject({ open: '1', igen: 4 })
    expect(treeLines(w)).toContain('6 Radio One SID 1 (0x0001)')
    /* a programme of it plays as the service of its sub-mux; nothing in
     * it is taken raw */
    const groups = w.findAll('.mux-pids__group')
    const one = groups.find((g) => g.text().includes('Radio One'))
    const two = groups.find((g) => g.text().includes('Radio Two'))
    expect(one?.find('.mux-pids__raw').exists()).toBe(false)
    expect(two?.find('.mux-pids__play').exists()).toBe(false)
    await one?.find('.mux-pids__play').trigger('click')
    expect(playMock.openPlay).toHaveBeenCalledWith('stream/service/svc1?title=Radio%20One')
    const inner = w.findAll('.mux-pids__pid').filter((r) => Number(r.attributes('data-level')) >= 5)
    expect(inner.length).toBeGreaterThan(0)
    expect(inner.some((r) => r.find('.mux-pids__raw').exists())).toBe(false)
    /* closed again, the server is asked for it no more */
    await w.find('[data-find="1"]').trigger('click')
    await vi.advanceTimersByTimeAsync(1000)
    await flushPromises()
    expect(asked[asked.length - 1]).toMatchObject({ open: '' })
    expect(treeLines(w)).not.toContain('6 Radio One SID 1 (0x0001)')
    w.unmount()
  })

  it('unpacks the streams with "Expand all", and none with "Collapse all"', async () => {
    const asked = serveInside()
    const w = await mountDialog()
    await w.find('.mux-pids__open-all').trigger('click')
    await vi.advanceTimersByTimeAsync(1000)
    await flushPromises()
    expect(asked[asked.length - 1]).toMatchObject({ open: '1' })
    await w.find('.mux-pids__close-all').trigger('click')
    expect(w.findAll('.mux-pids__find')).toHaveLength(0)
    await vi.advanceTimersByTimeAsync(1000)
    await flushPromises()
    expect(asked[asked.length - 1]).toMatchObject({ open: '' })
    w.unmount()
  })

  it('shows the programme that carries streams open on a mux of many services', async () => {
    const list = Array.from({ length: 10 }, (_, i) => ({ pid: 300 + i, packets: 10 * (i + 1), es: 'h264' }))
    const services = Object.fromEntries(
      list.map((p, i) => [String(p.pid), [{ service: `S${i}`, sid: 100 + i, what: 'H264' }]])
    )
    const base = mux(1, { inside: inside(1) })
    serve({ live: false, active: true }, [
      { ...base, list: [...(base.list ?? []), ...list], services: { ...base.services, ...services } },
    ])
    const w = await mountDialog()
    /* (12 programmes and the null packets) */
    expect(w.findAll('.mux-pids__group')).toHaveLength(13)
    expect(treeLines(w).slice(0, 8)).toEqual([
      '0 PAT (12)',
      '1 Carrier SID 7 (0x0007)',
      '2 PMT',
      '2 DSM-CC (0x0D) (1)',
      '3 MPE PID 101 (2)',
      '4 DAB (EDI) Ensemble A',
      '4 External MPX feed',
      '1 TV SID 8 (0x0008)',
    ])
    /* (the other programmes stay closed) */
    expect(w.findAll('.mux-pids__pid').filter((r) => r.attributes('data-level') === '2')).toHaveLength(2)
    w.unmount()
  })

  it('shows a transponder read as BBFrames by its input streams, not by the PID of the driver', async () => {
    serve({ live: false, active: true }, [{ ...carrier(10), view: 1, gen: 0 }])
    const w = await mountDialog()
    const head = w.find('.mux-pids__head').text()
    expect(head).toContain('BBFrames 2000/s · data 100.0 Mbit/s · TS, multistream · 3 input streams · 10 s measured')
    expect(head).not.toContain('null packets')
    expect(treeLines(w)).toEqual(['0 TS ISI 12', '0 TS ISI 13', '0 ISI 20'])
    /* what each takes of the carrier, and what is known of it */
    const one = w.find('[data-find="1"]')
    expect(one.text()).toContain('60.0 Mbit/s')
    expect(one.text()).toContain('8 services')
    expect(one.find('.mux-pids__bar').attributes('style')).toContain('width: 100.0%')
    expect(w.find('[data-find="0"] .mux-pids__bar').attributes('style')).toContain('width: 50.0%')
    const none = w.find('[data-find="-1020"]')
    expect(none.text()).toContain('10.0 Mbit/s')
    expect(none.text()).toContain('nothing here unpacks it')
    expect(none.find('.mux-pids__toggle').exists()).toBe(false)
    /* the frames of each input stream as a capture file - of one nothing unpacks too */
    expect(one.find('a.mux-pids__frames').attributes('href')).toContain('stream/mux/m1?pcap=frames%20stream%3D12&secs=10')
    expect(none.find('a.mux-pids__frames').attributes('download')).toBe('11273H ISI 20 frames.pcap')
    /* (no kinds to tell of) */
    expect(w.find('.mux-pids__usage-bar').exists()).toBe(false)
    /* the frames as the driver passes them: from the line over the table */
    expect(w.findAll('.mux-pids__tree .mux-pids__raw')).toHaveLength(0)
    await w.find('.mux-pids__raw-frames').trigger('click')
    expect(playMock.openPlay).toHaveBeenLastCalledWith('stream/mux/m1?pids=270&title=PID%20270')
    /* the list of the PIDs has the one they are packed in */
    const pids = w.findAll('.mux-pids__view').find((b) => b.text() === 'PIDs')
    await pids?.trigger('click')
    expect(w.text()).toContain('packed by the driver · BBFrames of the demodulator: 2000/s')
    w.unmount()
  })

  it('shows no null packets of a transponder read as BBFrames in the tree: the driver puts them between the frames', async () => {
    const cur = carrier(10)
    cur.nulls = 80000
    cur.packets += cur.nulls
    serve({ live: false, active: true }, [{ ...cur, view: 1, gen: 0 }])
    const w = await mountDialog()
    expect(treeLines(w)).toEqual(['0 TS ISI 12', '0 TS ISI 13', '0 ISI 20'])
    expect(w.find('.mux-pids__usage-bar').exists()).toBe(false)
    /* (the list of the PIDs has them, as it has the PID of the frames) */
    const pids = w.findAll('.mux-pids__view').find((b) => b.text() === 'PIDs')
    await pids?.trigger('click')
    expect(w.text()).toContain('null packets')
    w.unmount()
  })

  it('unpacks an input stream of BBFrames when its row is opened', async () => {
    const asked: Row[] = []
    stubs.apiMock.mockImplementation(async (ep: string, params: Row = {}) => {
      if (ep !== 'mpegts/mux/pids') return {}
      if (params.op === 'check') return { live: false, active: true }
      if (params.op === 'stop') return {}
      asked.push(params)
      return { ...carrier(asked.length), view: 1, gen: 0 }
    })
    const w = await mountDialog()
    expect(asked[0]).toMatchObject({ inside: 1, open: '' })
    await w.find('[data-find="1"]').trigger('click')
    await vi.advanceTimersByTimeAsync(1000)
    await flushPromises()
    expect(asked[asked.length - 1]).toMatchObject({ open: '1' })
    expect(w.find('[data-find="1"]').text()).toContain('unpacking…')
    w.unmount()
  })

  /* the calls of the view in order: "check", "poll", "stop" */
  const course = () =>
    stubs.apiMock.mock.calls
      .filter(([ep]) => ep === 'mpegts/mux/pids')
      .map(([, p]) => String((p as Row).op ?? 'poll'))

  it('shows nothing of the mux before while it asks whether a dish may turn for the next one', async () => {
    /* the first mux runs: its NIT, PAT and SDT come; the second only comes by turning a dish */
    const tables = [ASTRA_NIT, pat([[0, 16]]), sdt(0x42, 1101, 1, [{ sid: 1, name: 'x' }])]
    stubs.apiMock.mockImplementation(async (ep: string, params: Row = {}) => {
      if (ep !== 'mpegts/mux/pids') return {}
      if (params.op === 'check')
        return params.uuid === 'm2'
          ? { live: false, active: false, tuners: 1, still: 0, moves_dish: true }
          : { live: false, active: true }
      if (params.op === 'stop') return {}
      return { ...answer(1), view: 3, gen: 3, sections: tables }
    })
    const w = mount(MuxPidsDialog, {
      props: {
        visible: true,
        uuid: 'm1',
        name: '11273H',
        head: {
          carrier: ['19.2°E', '11273H', 'SR 22000'],
          network: 'Kept',
          ids: { onid: 5, tsid: 7 },
          way: [],
        },
      },
      global: { plugins: [PrimeVue], stubs: { Dialog: DIALOG_PASSTHROUGH_STUB } },
    })
    await flushPromises()
    const header = () => w.find('.dialog-stub').attributes('header')
    expect(header()).toBe(
      '19.2°E · 11273H · SR 22000 · ASTRA · ONID 1 (0x0001) · TSID 1101 (0x044D)'
    )
    await w.setProps({ visible: false })
    await flushPromises()
    await w.setProps({
      visible: true,
      uuid: 'm2',
      name: '10727H',
      head: {
        carrier: ['13°E', '10727H', 'SR 30000'],
        network: 'Other',
        ids: { onid: 318, tsid: 5000 },
        way: [],
      },
    })
    await flushPromises()
    /* it waits for the click, headed by what the tree knows of the second mux */
    expect(w.text()).toContain('rotor')
    expect(header()).toBe(
      '13°E · 10727H · SR 30000 · Other · ONID 318 (0x013E) · TSID 5000 (0x1388)'
    )
    expect(course()).toEqual(['check', 'poll', 'stop', 'check'])
    w.unmount()
  })

  it('stops a view after the answer to the question on its way, and opens the next one after that stop', async () => {
    let release: (a: Row) => void = () => undefined
    let polls = 0
    stubs.apiMock.mockImplementation((ep: string, params: Row = {}) => {
      if (ep !== 'mpegts/mux/pids') return Promise.resolve({})
      if (params.op === 'check') return Promise.resolve({ live: false, active: true })
      if (params.op === 'stop') return Promise.resolve({})
      polls++
      /* (the second question stays on its way) */
      if (polls === 2)
        return new Promise<Row>((resolve) => {
          release = resolve
        })
      return Promise.resolve(answer(polls))
    })
    const w = await mountDialog()
    await vi.advanceTimersByTimeAsync(1000)
    expect(course()).toEqual(['check', 'poll', 'poll'])
    /* closed and opened again while the server has not answered */
    await w.setProps({ visible: false })
    await w.setProps({ visible: true })
    await flushPromises()
    expect(course()).toEqual(['check', 'poll', 'poll'])
    expect(w.text()).toContain('Loading…')
    /* Once the answer has come the stop is sent: sent before it, it could
     * overtake the question, which would then create a view nobody stops.
     * The check and the new view follow the stop. */
    release(answer(2))
    await flushPromises()
    expect(course()).toEqual(['check', 'poll', 'poll', 'stop', 'check', 'poll'])
    expect(w.text()).toContain('257 (0x0101)')
    await w.setProps({ visible: false })
    await flushPromises()
    expect(course().slice(-1)).toEqual(['stop'])
    w.unmount()
  })

  it('gives itself a name, sends it with each question and with the stop, and shares it with no other page', async () => {
    serve({ live: false, active: true })
    const first = await mountDialog()
    const second = await mountDialog()
    await vi.advanceTimersByTimeAsync(1000)
    await flushPromises()
    await first.setProps({ visible: false })
    await flushPromises()
    const named = stubs.apiMock.mock.calls
      .filter(([ep, p]) => ep === 'mpegts/mux/pids' && (p as Row).op !== 'check')
      .map(([, p]) => p as Row)
    const names = [...new Set(named.map((p) => p.page))]
    expect(names).toHaveLength(2)
    for (const n of names) expect(String(n)).toMatch(/^[0-9a-z-]{8,31}$/)
    /* the stop names the page that left, the first one */
    expect(named.filter((p) => p.op === 'stop').map((p) => p.page)).toEqual([named[0].page])
    second.unmount()
    first.unmount()
  })

  it('does not wait for an answer that never comes: the stop goes after a while, then the next view', async () => {
    let polls = 0
    stubs.apiMock.mockImplementation((ep: string, params: Row = {}) => {
      if (ep !== 'mpegts/mux/pids') return Promise.resolve({})
      if (params.op === 'check') return Promise.resolve({ live: false, active: true })
      if (params.op === 'stop') return Promise.resolve({})
      /* (the second question is lost) */
      if (++polls === 2) return new Promise<Row>(() => undefined)
      return Promise.resolve(answer(polls))
    })
    const w = await mountDialog()
    await vi.advanceTimersByTimeAsync(1000)
    await w.setProps({ visible: false })
    await w.setProps({ visible: true })
    await vi.advanceTimersByTimeAsync(2000)
    expect(course()).toEqual(['check', 'poll', 'poll'])
    await vi.advanceTimersByTimeAsync(1000)
    await flushPromises()
    expect(course()).toEqual(['check', 'poll', 'poll', 'stop', 'check', 'poll'])
    expect(w.text()).toContain('257 (0x0101)')
    w.unmount()
  })

  it('ends the view when a question fails, asks no more, and still stops it when it closes', async () => {
    let polls = 0
    stubs.apiMock.mockImplementation(async (ep: string, params: Row = {}) => {
      if (ep !== 'mpegts/mux/pids') return {}
      if (params.op === 'check') return { live: false, active: true }
      if (params.op === 'stop') return {}
      if (++polls === 2) throw new Error('The server is gone')
      return answer(polls)
    })
    const w = await mountDialog()
    expect(w.find('.mux-pids__error').exists()).toBe(false)
    await vi.advanceTimersByTimeAsync(1000)
    await flushPromises()
    expect(w.find('.mux-pids__error').text()).toBe('The server is gone')
    await vi.advanceTimersByTimeAsync(5000)
    expect(calls(undefined)).toBe(2)
    /* (the server may still have the view) */
    await w.setProps({ visible: false })
    await flushPromises()
    expect(calls('stop')).toBe(1)
    w.unmount()
  })

  it('shows a stream that stopped without rates, not with the average since the start', async () => {
    /* the server counts no more: the same answer every second */
    serve({ live: false, active: true }, [{ ...answer(5), view: 1, gen: 0, age: 5200 }])
    const w = await mountDialog()
    expect(w.find('.mux-pids__head').text()).toContain('1.5 Mbit/s')
    expect(w.find('.mux-pids__pid').text()).toContain('902 kbit/s')
    expect(w.find('.mux-pids__usage-bar').exists()).toBe(true)
    await vi.advanceTimersByTimeAsync(1000)
    await flushPromises()
    expect(w.find('.mux-pids__head').text()).toContain('0 kbit/s')
    expect(w.find('.mux-pids__head').text()).not.toContain('1.5 Mbit/s')
    expect(w.find('.mux-pids__pid').text()).toContain('0 kbit/s')
    expect(w.find('.mux-pids__pid').text()).not.toContain('902 kbit/s')
    expect(w.find('.mux-pids__usage-bar').exists()).toBe(false)
    w.unmount()
  })

  /* a mux of so many services, each with one PID */
  function services(count: number, secs: number): Row {
    const list = Array.from({ length: count }, (_, i) => ({
      pid: 300 + i,
      packets: 10 * secs * (i + 1),
      es: 'h264',
    }))
    return {
      us: secs * 1e6,
      packets: list.reduce((sum, p) => sum + p.packets, 0),
      nulls: 0,
      tei: 0,
      pids: count,
      running: true,
      list,
      services: Object.fromEntries(
        list.map((p, i) => [String(p.pid), [{ service: `S${i}`, sid: 100 + i, what: 'H264' }]])
      ),
    }
  }

  it('keeps a row as a click set it when the rule for the others changes', async () => {
    /* eight services show their PIDs; with a ninth they are closed */
    serve({ live: false, active: true }, [services(8, 1), services(9, 2)])
    const w = await mountDialog()
    expect(w.findAll('.mux-pids__pid')).toHaveLength(8)
    /* the first is closed by a click, the second closed and opened again */
    await w.findAll('.mux-pids__group')[0].trigger('click')
    await w.findAll('.mux-pids__group')[1].trigger('click')
    await w.findAll('.mux-pids__group')[1].trigger('click')
    expect(w.findAll('.mux-pids__pid')).toHaveLength(7)
    await vi.advanceTimersByTimeAsync(1000)
    await flushPromises()
    expect(w.findAll('.mux-pids__group')).toHaveLength(9)
    /* the one closed by hand stays closed, the one opened by hand open */
    const open = w.findAll('.mux-pids__toggle').map((b) => b.attributes('aria-expanded'))
    expect(open).toEqual([
      'false',
      'true',
      'false',
      'false',
      'false',
      'false',
      'false',
      'false',
      'false',
    ])
    expect(w.findAll('.mux-pids__pid')).toHaveLength(1)
    w.unmount()
  })

  it('forgets the streams that were opened when another view of the server answers', async () => {
    const asked: Row[] = []
    let view = 1
    stubs.apiMock.mockImplementation(async (ep: string, params: Row = {}) => {
      if (ep !== 'mpegts/mux/pids') return {}
      if (params.op === 'check') return { live: false, active: true }
      if (params.op === 'stop') return {}
      asked.push(params)
      const c = carrier(asked.length)
      /* (the view after it comes upon the streams in another order: the
       * number of ISI 12 is the one ISI 13 had) */
      if (view === 2 && c.inside) {
        const [a, b] = c.inside.finds
        c.inside.finds = [
          { ...b, id: 0 },
          { ...a, id: 1 },
        ]
      }
      return { ...c, view, gen: 0 }
    })
    const w = await mountDialog()
    await w.find('[data-find="1"]').trigger('click')
    expect(w.find('[data-find="1"]').text()).toContain('ISI 12')
    await vi.advanceTimersByTimeAsync(1000)
    await flushPromises()
    expect(asked[asked.length - 1]).toMatchObject({ open: '1', view: 1 })
    view = 2
    await vi.advanceTimersByTimeAsync(1000)
    await flushPromises()
    /* number 1 is ISI 13 now: it is not unpacked in the place of ISI 12 */
    expect(w.find('[data-find="1"]').text()).toContain('ISI 13')
    expect(w.find('[data-find="1"]').text()).not.toContain('unpacking…')
    expect(w.find('[data-find="1"] .mux-pids__toggle').attributes('aria-expanded')).toBe('false')
    await vi.advanceTimersByTimeAsync(1000)
    await flushPromises()
    expect(asked[asked.length - 1]).toMatchObject({ open: '', view: 2 })
    w.unmount()
  })

  it('keeps the rows of the mux itself as they were set when another view answers', async () => {
    serve({ live: false, active: true }, [muxAnswer(1, [PAT]), { ...muxAnswer(2, [PAT]), view: 2 }])
    const w = await mountDialog()
    await w.findAll('.mux-pids__group')[0].trigger('click')
    expect(pidNames(w)).not.toContain('H264')
    await vi.advanceTimersByTimeAsync(1000)
    await flushPromises()
    expect(pidNames(w)).not.toContain('H264')
    expect(pidNames(w)).toContain('MPEG2AUDIO eng')
    w.unmount()
  })

  it('tells why it cannot look for streams inside the mux', async () => {
    serve({ live: false, active: true }, [
      { ...answer(1), inside_error: 'no thread' },
      { ...answer(2), inside: { us: 1, gen: 0, packets: 0, failed: true, finds: [] } },
      { ...answer(3), inside: { us: 2, gen: 0, packets: 10, finds: [] } },
      { ...answer(4), error: 'No free adapter', inside_error: 'No free adapter' },
    ])
    const w = await mountDialog()
    const warn = () => w.find('.mux-pids__inside-warn')
    expect(warn().text()).toBe('Cannot look for streams inside the mux: no thread')
    await vi.advanceTimersByTimeAsync(1000)
    await flushPromises()
    expect(warn().text()).toBe(
      'Cannot look for streams inside the mux: the mux did not start for it'
    )
    await vi.advanceTimersByTimeAsync(1000)
    await flushPromises()
    expect(warn().exists()).toBe(false)
    /* (where the view itself does not run, that line says why) */
    await vi.advanceTimersByTimeAsync(1000)
    await flushPromises()
    expect(warn().exists()).toBe(false)
    expect(w.text()).toContain('Not running: No free adapter')
    w.unmount()
  })

  it('takes a service raw with all its PIDs, also one that has carried no packet yet', async () => {
    const a = muxAnswer(1)
    /* subtitles of service 10 that are silent now */
    ;(a.services as Record<string, unknown>)['102'] = [
      { service: 'Ten', sid: 10, what: 'DVBSUB deu' },
    ]
    serve({ live: false, active: true }, [a])
    const w = await mountDialog()
    expect(pidNames(w)).not.toContain('DVBSUB deu')
    await w.findAll('.mux-pids__group')[0].find('.mux-pids__raw').trigger('click')
    expect(playMock.openPlay).toHaveBeenLastCalledWith(
      'stream/mux/m1?pids=0,1,16,17,18,20,100,101,102&program=10&title=Ten%20(raw)'
    )
    w.unmount()
  })

  it('plays a programme of a stream inside under its name without control characters', async () => {
    serveInside(
      sdt(0x42, 1101, 1, [
        { sid: 1, name: 'Radio\nhttp://x/a.ts', type: 0x02 },
        { sid: 2, name: 'Radio Two', type: 0x02 },
      ])
    )
    const w = await mountDialog()
    await w.find('[data-find="1"]').trigger('click')
    await vi.advanceTimersByTimeAsync(1000)
    await flushPromises()
    const one = w.findAll('.mux-pids__group').find((g) => g.text().includes('Radio http://x/a.ts'))
    await one?.find('.mux-pids__play').trigger('click')
    expect(playMock.openPlay).toHaveBeenLastCalledWith(
      `stream/service/svc1?title=${encodeURIComponent('Radio http://x/a.ts')}`
    )
    w.unmount()
  })
})
