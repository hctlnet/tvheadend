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
})
