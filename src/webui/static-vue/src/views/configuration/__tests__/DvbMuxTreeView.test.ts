// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Tvheadend contributors

/*
 * DvbMuxTreeView — the Muxes tab as a tree. The API answers come from
 * a small fake server below: it keeps networks, muxes and services and
 * applies the grid filters the way tvheadend does (a string filter is
 * a case-insensitive extended regular expression, `api_idnode.c`). A
 * sub-mux names its parent mux and its chain of stages, as ng's server
 * has them.
 */
import { beforeEach, describe, expect, it, vi } from 'vitest'
import { flushPromises, mount } from '@vue/test-utils'
import PrimeVue from 'primevue/config'
import { fireComet } from '@/test/__helpers__/cometClientMock'
import { ApiError } from '@/api/errors'

const stubs = await vi.hoisted(() => import('@/test/__helpers__/gridViewTestUtils'))
const spies = vi.hoisted(() => ({
  helpToggle: vi.fn(() => Promise.resolve()),
  openPlay: vi.fn(),
  /* the question before deleting, always answered with yes */
  confirm: vi.fn<(question: string, options?: unknown) => Promise<boolean>>(() => Promise.resolve(true)),
}))
vi.mock('@/api/client', () => stubs.apiClient)
vi.mock('@/api/comet', () => import('@/test/__helpers__/cometClientMock'))
vi.mock('@/components/IdnodeEditor.vue', () => stubs.idnodeEditor)
vi.mock('@/components/IdnodePickEntityDialog.vue', () => stubs.emptyComponent)
vi.mock('@/components/ActionMenu.vue', () => stubs.actionMenu)
vi.mock('@/components/ServiceMapperDialog.vue', () => stubs.serviceMapperDialog)
/* the dialog that asks for the class of a network to add: a button that picks DVB-S */
vi.mock('@/components/IdnodePickClassDialog.vue', () => ({
  default: {
    name: 'IdnodePickClassDialog',
    props: { visible: { type: Boolean, default: false }, buildersEndpoint: { type: String, default: '' } },
    emits: ['pick', 'close'],
    template: `<button v-if="visible" class="pick-class-stub" @click="$emit('pick', 'dvb_network_dvbs')">{{ buildersEndpoint }}</button>`,
  },
}))
/* the dialog that asks for the chain: a button that answers "bbf-ts
 * stream=5", one that answers a chain of two stages with a label */
vi.mock('@/components/MuxAddSubMuxDialog.vue', async () => {
  const { defineComponent, h } = await import('vue')
  return {
    default: defineComponent({
      name: 'MuxAddSubMuxDialog',
      props: {
        visible: Boolean,
        muxName: { type: String, default: '' },
        kind: { type: String, default: '' },
        stages: { type: Array, default: () => [] },
        busy: Boolean,
        error: { type: String, default: '' },
      },
      emits: ['add', 'close'],
      setup(props, { emit }) {
        return () =>
          props.visible
            ? h('div', { class: 'add-sub-dialog-stub', 'data-busy': String(props.busy) }, [
                h('p', { class: 'add-sub-stub-error' }, props.error),
                h(
                  'button',
                  { class: 'add-sub-stub', onClick: () => emit('add', { chain: 'bbf-ts stream=5', label: '' }) },
                  `${props.muxName} ${props.kind} ${props.stages.length}`,
                ),
                h('button', {
                  class: 'add-sub-stub-label',
                  onClick: () => emit('add', { chain: 'gse stream=171 / dab-edi 239.1.2.3:1234', label: 'Riks' }),
                }),
              ])
            : null
      },
    }),
  }
})
/* the dialog with the streams of a service: what it is shown for */
vi.mock('@/components/ServiceStreamsDialog.vue', () => ({
  default: {
    name: 'ServiceStreamsDialog',
    props: { visible: { type: Boolean, default: false }, uuid: { type: String, default: null } },
    template: '<div v-if="visible" class="info-stub">{{ uuid }}</div>',
  },
}))
vi.mock('vue-router', () => stubs.vueRouter)
vi.mock('@/composables/useConfirmDialog', () => ({ useConfirmDialog: () => ({ ask: spies.confirm }) }))
vi.mock('@/composables/useToastNotify', () => stubs.toastNotify)
vi.mock('@/composables/useHelp', async () => {
  const { ref } = await import('vue')
  return { useHelp: () => ({ isOpen: ref(false), toggle: spies.helpToggle }) }
})
vi.mock('@/utils/playUrl', () => ({ openPlay: spies.openPlay }))

import DvbMuxTreeView from '../DvbMuxTreeView.vue'

stubs.resetEachTest()
/* (the columns hidden are kept in the browser) */
beforeEach(() => localStorage.clear())

type Row = Record<string, unknown>

interface FakeServer {
  networks: Row[]
  muxes: Row[]
  services: Row[]
  /* the stages of `decap/stage/list` */
  stages: Row[]
  /* when set: an answer waits for the promise it returns */
  gate?: (ep: string) => Promise<void> | undefined
  /* the answers of `decap/submux/create`, one per request */
  create?: Row[]
  /* the metadata of `idnode/class`, by the name of the class */
  classes?: Record<string, Row>
}

const STAGES: Row[] = [
  { name: 'mpe', title: 'MPE datagram sections', in: 'TS', out: 'IP' },
  { name: 'udp-ts', title: 'TS in UDP', in: 'IP', out: 'TS' },
  { name: 'bbf-ts', title: 'TS in BBFrames', in: 'GS', out: 'TS' },
  { name: 'gse', title: 'GSE', in: 'GS', out: 'IP' },
  { name: 'dab-edi', title: 'DAB ensemble in UDP (EDI)', in: 'IP', out: 'TS', plugin: 'dab' },
  { name: 't2mi', title: 'T2-MI', in: 'TS', out: 'GS', plugin: 't2mi' },
]

/* a DVB-S network with one transponder and its service, an IPTV
 * network with one mux */
function server(): FakeServer {
  return {
    networks: [
      { uuid: 'n1', class: 'dvb_network_dvbs', networkname: 'Astra', num_mux: 1, num_svc: 1, num_chn: 1 },
      {
        uuid: 'n2', class: 'iptv_auto_network', networkname: 'IPTV Automatic Network',
        num_mux: 1, num_svc: 0, num_chn: 0,
      },
    ],
    muxes: [
      {
        uuid: 'm1', name: '11494H', network: 'Astra', network_uuid: 'n1', parent: '', chain: '', stream_kind: 'TS',
        delsys: 'DVB-S2', modulation: 'PSK/8', fec: '2/3', symbolrate: 22000000, pnetwork_name: 'ASTRA 1',
        frequency: 11494000, polarisation: 'H', num_svc: 1, num_chn: 1, scan_state: 0, scan_result: 1, enabled: 1,
      },
      {
        uuid: 'i1', name: 'Channel One', network: 'IPTV Automatic Network', network_uuid: 'n2', stream_kind: 'TS',
        num_svc: 0, num_chn: 0, scan_state: 0, scan_result: 0, enabled: 1,
      },
    ],
    stages: STAGES,
    services: [
      {
        uuid: 's1', svcname: 'Das Erste HD', sid: 10301, network: 'Astra', multiplex_uuid: 'm1',
        dvb_servicetype: 0x19, enabled: true, channel: ['c1'],
      },
    ],
  }
}

/* a sub-mux of a mux of network n1, as the server names it: the parent's
 * name and its label, else the address of its last stage */
function subMux(uuid: string, parent: string, parentName: string, chain: string, label: string, extra: Row = {}): Row {
  const last = chain.split('/').pop()?.trim() ?? ''
  const stage = last.split(' ')[0]
  const address = last.slice(stage.length).trim()
  const subName = label || address
  return {
    uuid, name: `${parentName} ${subName}`, network: 'Astra', network_uuid: 'n1', parent, chain, label,
    sub_name: subName, sub_type: STAGES.find((x) => x.name === stage)?.title ?? stage, stream_kind: 'TS',
    num_svc: 0, num_chn: 0, scan_state: 0, scan_result: 0, enabled: 1, ...extra,
  }
}

/* a multistream transponder (tuned for its BBFrames) with two input
 * streams in network n1 */
function multistream(s: FakeServer) {
  s.muxes.push(
    {
      uuid: 't1', name: '12226V', network: 'Astra', network_uuid: 'n1', delsys: 'DVB-S2', frames: true,
      stream_kind: 'GS', num_svc: 0, num_chn: 0, scan_state: 0, scan_result: 0, enabled: 1,
    },
    subMux('t1b', 't1', '12226V', 'bbf-ts stream=14', 'ISI 14', { stream_id: 14, num_svc: 19, num_chn: 2, scan_result: 1 }),
    subMux('t1a', 't1', '12226V', 'bbf-ts stream=3', 'ISI 3', { stream_id: 3, num_svc: 12, num_chn: 1, scan_result: 2 }),
  )
  s.networks[0].num_mux = 4
}

/* 0.8W 10717V: a GSE stream with DAB ensembles in it, one without a name,
 * and an empty GSE stream the scan found */
function thor(s: FakeServer) {
  s.muxes.push(
    {
      uuid: 'g', name: '10717V', network: 'Astra', network_uuid: 'n1', delsys: 'DVB-S2', frames: true,
      stream_kind: 'GS', num_svc: 0, num_chn: 0, scan_state: 0, scan_result: 1, enabled: 1,
      found_streams: 'gse stream=0\t\ttype 0x0005 100 %; GSE: 0 % IPv4',
    },
    subMux('g1', 'g', '10717V', 'gse stream=171 / dab-edi 239.199.2.1:1234', 'NRK Riks', { num_svc: 16, scan_result: 1 }),
    subMux('g2', 'g', '10717V', 'gse stream=171 / dab-edi 239.199.2.2:1234', 'NRK Reg1', { num_svc: 9, scan_result: 1 }),
    subMux('g3', 'g', '10717V', 'gse stream=171 / dab-edi 239.199.2.7:1234', '', { num_svc: 4, scan_result: 2 }),
  )
  s.networks[0].num_mux = 5
}

/* the grid filters as the server applies them */
function filtered(rows: Row[], params: Row): Row[] {
  const filter = (params.filter ?? []) as Array<{ field: string; type: string; value: string }>
  return rows.filter((r) =>
    filter.every((f) => {
      if (f.type !== 'string') return true
      let re: RegExp
      try {
        re = new RegExp(f.value, 'i')
      } catch {
        return true /* the server drops a filter that does not compile */
      }
      return re.test(String(r[f.field] ?? ''))
    }),
  )
}

function serve(s: FakeServer) {
  stubs.apiMock.mockImplementation(async (ep: string, params: Row = {}) => {
    const wait = s.gate?.(ep)
    if (wait) await wait
    if (ep === 'mpegts/network/grid') return { entries: s.networks, total: s.networks.length }
    if (ep === 'mpegts/mux/grid' || ep === 'mpegts/service/grid') {
      const rows = filtered(ep === 'mpegts/mux/grid' ? s.muxes : s.services, params)
      const limit = typeof params.limit === 'number' ? params.limit : rows.length
      return { entries: rows.slice(0, limit), total: rows.length }
    }
    if (ep === 'decap/stage/list') return { entries: s.stages }
    if (ep === 'idnode/class') return s.classes?.[String(params.name)] ?? {}
    if (ep === 'decap/submux/create') return s.create?.shift() ?? {}
    if (ep === 'idnode/load') {
      const uuids = JSON.parse(String(params.uuid)) as string[]
      return { entries: [...s.muxes, ...s.services].filter((r) => uuids.includes(String(r.uuid))) }
    }
    return {}
  })
}

function muxOf(s: FakeServer, uuid: string): Row {
  const m = s.muxes.find((x) => x.uuid === uuid)
  if (!m) throw new Error(`no mux ${uuid}`)
  return m
}

function calls(ep: string): Row[] {
  return stubs.apiMock.mock.calls.filter((c) => c[0] === ep).map((c) => (c[1] ?? {}) as Row)
}

async function mountTree(s: FakeServer = server(), attach = false) {
  serve(s)
  const w = mount(DvbMuxTreeView, {
    global: { plugins: [PrimeVue], directives: { tooltip: {} } },
    ...(attach ? { attachTo: document.body } : {}),
  })
  await flushPromises()
  return w
}

type Wrapper = Awaited<ReturnType<typeof mountTree>>

/* what the tree keeps in the browser of its columns and views */
const stored = () => JSON.parse(localStorage.getItem('tvh-grid:mux-tree:columns') ?? 'null')

/* the text of the rows shown, one string per row */
function rowTexts(w: Wrapper): string[] {
  return w.findAll('tbody tr').map((tr) => tr.text().replace(/\s+/g, ' ').trim())
}

function shows(w: Wrapper, text: string): boolean {
  return rowTexts(w).some((r) => r.includes(text))
}

function rowOf(w: Wrapper, text: string) {
  const row = w.findAll('tbody tr').find((tr) => tr.text().includes(text))
  if (!row) throw new Error(`no row with "${text}": ${rowTexts(w).join(' | ')}`)
  return row
}

/* click the expand toggle of the row that shows `text` */
async function expand(w: Wrapper, text: string) {
  await rowOf(w, text).find('button.mux-tree__toggle').trigger('click')
  await flushPromises()
}

function button(w: Wrapper, label: string) {
  const b = w.findAll('button').find((x) => x.text().includes(label))
  if (!b) throw new Error(`no button "${label}"`)
  return b
}

/* an entry of the Scan menu of the toolbar: scan-any, -fixed, -rotor, -both */
function scanEntry(id: string) {
  const c = stubs.toolbarAction('scan').children?.find((a) => a.id === id)
  if (!c) throw new Error(`no ${id} entry`)
  return c
}

describe('DvbMuxTreeView networks', () => {
  it('lists the IPTV networks too, their muxes as a flat list', async () => {
    const w = await mountTree()
    expect(shows(w, 'Astra')).toBe(true)
    expect(shows(w, 'IPTV Automatic Network')).toBe(true)
    await expand(w, 'IPTV Automatic Network')
    expect(shows(w, 'Channel One')).toBe(true)
  })

  it('asks for the muxes of a network by its uuid, and only for the fields it shows', async () => {
    const w = await mountTree()
    await expand(w, 'Astra (1)')
    expect(shows(w, '11494H')).toBe(true)
    const call = calls('mpegts/mux/grid')[0]
    expect(call.filter).toEqual([{ type: 'string', field: 'network_uuid', value: '^n1$' }])
    expect(String(call.list).split(',')).toEqual(
      expect.arrayContaining([
        'name', 'parent', 'chain', 'parent_service', 'label', 'sub_name', 'sub_type', 'sub_info', 'stream_kind',
        'found_streams',
      ]),
    )
    /* not the fields of the typed sub-muxes of fork main */
    expect(String(call.list).split(',')).not.toEqual(expect.arrayContaining(['tstype']))
  })

  it('has no button of its own for the list: the tab of the muxes is that', async () => {
    const w = await mountTree()
    expect(w.findAll('button').some((b) => b.text().includes('List view'))).toBe(false)
  })

  it('says how to get muxes when there are none', async () => {
    const s = server()
    s.networks = []
    const w = await mountTree(s)
    expect(w.find('.mux-tree__empty').text()).toContain('No muxes defined')
  })
})

describe('DvbMuxTreeView sub-muxes', () => {
  it('shows the input streams of a multistream transponder below it, by their number', async () => {
    const s = server()
    multistream(s)
    const w = await mountTree(s)
    await expand(w, 'Astra (4)')
    const texts = rowTexts(w)
    const i = texts.findIndex((r) => r.startsWith('12226V'))
    /* a transponder with input streams: that it has several is its type */
    expect(rowOf(w, '12226V').find('.mux-tree__type').text()).toBe('Multistream')
    expect(rowOf(w, '11494H').find('.mux-tree__type').text()).toBe('TS')
    /* the label, the address of the stage, its title */
    /* (no address: the number of an input stream is its name) */
    expect(texts[i + 1]).toMatch(/^ISI 3\s*TS in BBFrames/)
    expect(texts[i + 2]).toMatch(/^ISI 14\s*TS in BBFrames/)
    /* an input stream has no address beside its name (its number is in it): the name takes the room,
     * the chain is in its title */
    expect(rowOf(w, 'ISI 14').find('.mux-tree__address').exists()).toBe(false)
    expect(rowOf(w, 'ISI 14').find('.mux-tree__name').attributes('colspan')).toBe('2')
    expect(rowOf(w, 'ISI 14').find('.mux-tree__name').attributes('title')).toContain('bbf-ts stream=14')
    /* and closes them */
    await expand(w, '12226V')
    expect(shows(w, 'ISI 3')).toBe(false)
  })

  it('marks a sub-mux whose parent is gone', async () => {
    const s = server()
    s.muxes.push(subMux('o1', 'gone', '10744H', 'bbf-ts stream=2', 'ISI 2'))
    const w = await mountTree(s)
    await expand(w, 'Astra (1)')
    expect(rowOf(w, '10744H ISI 2').text()).toContain('parent mux missing')
  })

  it('opens and closes all', async () => {
    const s = server()
    multistream(s)
    const w = await mountTree(s)
    await button(w, 'Expand all').trigger('click')
    await flushPromises()
    expect(shows(w, 'Channel One')).toBe(true)
    expect(shows(w, 'ISI 14')).toBe(true)
    expect(w.find('.mux-tree__count').text()).toContain('2 networks, 5 muxes loaded')
    await button(w, 'Collapse all').trigger('click')
    /* the groups stay open: their networks are there, closed */
    expect(rowTexts(w)).toHaveLength(4)
  })
})

describe('DvbMuxTreeView groups and finds', () => {
  it('puts the DAB ensembles of a GSE stream below a row of it, with no mux behind it', async () => {
    const s = server()
    thor(s)
    const w = await mountTree(s)
    await expand(w, 'Astra (5)')
    const texts = rowTexts(w)
    const i = texts.findIndex((r) => r.startsWith('10717V'))
    expect(texts[i + 1]).toMatch(/^ISI 0\s*type 0x0005 100 %; GSE: 0 % IPv4\s*GSE$/)
    expect(texts[i + 2]).toMatch(/^ISI 171\s*GSE\s*29\s*0$/)
    /* by label, the one without one by its address */
    expect(texts[i + 3]).toMatch(/^239\.199\.2\.7:1234\s*239\.199\.2\.7:1234/)
    expect(texts[i + 4]).toMatch(/^NRK Reg1\s*239/)
    expect(texts[i + 5]).toMatch(/^NRK Riks\s*239/)
    const group = rowOf(w, 'ISI 171')
    expect(group.classes()).toContain('mux-tree__row--virtual')
    expect(group.find('.mux-tree__type').text()).toBe('GSE')
    /* no mux: no box, no On, no buttons */
    expect(group.findAll('input')).toHaveLength(0)
    expect(group.findAll('.mux-tree__action button')).toHaveLength(0)
    expect(group.attributes('aria-selected')).toBeUndefined()
    /* the ensembles below it by their stage */
    const riks = rowOf(w, 'NRK Riks')
    expect(riks.find('.mux-tree__address').text()).toBe('239.199.2.1:1234')
    expect(riks.find('.mux-tree__address').attributes('title')).toBe('gse stream=171 / dab-edi 239.199.2.1:1234')
    expect(riks.find('.mux-tree__type').text()).toBe('DAB ensemble in UDP (EDI)')
    expect(riks.attributes('aria-level')).toBe('5')
    /* the transponder counts the ensembles, not the group */
    expect(w.find('.mux-tree__count').text()).toContain('5 muxes loaded')
  })

  it('is not selected, edited or deleted, and opens by a double click', async () => {
    const s = server()
    thor(s)
    const w = await mountTree(s)
    await expand(w, 'Astra (5)')
    await rowOf(w, 'ISI 171').trigger('click')
    expect(w.findAll('tr.mux-tree__row--selected')).toHaveLength(0)
    expect(button(w, 'Edit').attributes('disabled')).toBeDefined()
    expect(button(w, 'Delete').attributes('disabled')).toBeDefined()
    await rowOf(w, 'ISI 171').trigger('dblclick')
    expect(stubs.captured.editor.uuid).toBeNull()
    expect(shows(w, 'NRK Riks')).toBe(false)
    await rowOf(w, 'ISI 171').trigger('dblclick')
    expect(shows(w, 'NRK Riks')).toBe(true)
  })

  it('names a group by the title of its stage once the stages are there', async () => {
    const s = server()
    thor(s)
    muxOf(s, 'g').found_streams = 'mpe pid=1022\t\t'
    let release: () => void = () => {}
    const held = new Promise<void>((r) => (release = r))
    s.gate = (ep) => (ep === 'decap/stage/list' ? held : undefined)
    const w = await mountTree(s)
    await expand(w, 'Astra (5)')
    expect(rowOf(w, 'mpe PID 1022').find('.mux-tree__type').text()).toBe('mpe')
    release()
    await flushPromises()
    expect(rowOf(w, 'MPE datagram sections PID 1022').find('.mux-tree__type').text()).toBe('MPE datagram sections')
  })

  it('finds a group by its stage, and the filter by state leaves it out', async () => {
    const s = server()
    thor(s)
    muxOf(s, 'g2').enabled = 0
    const w = await mountTree(s)
    await typeFilter(w, 'isi 171')
    expect(shows(w, 'ISI 171')).toBe(true)
    expect(shows(w, 'ISI 0')).toBe(false)
    await typeFilter(w, '')
    await w.find('select.mux-tree__select').setValue('disabled')
    await flushPromises()
    expect(shows(w, 'NRK Reg1')).toBe(true)
    expect(shows(w, 'NRK Riks')).toBe(false)
    expect(shows(w, 'ISI 0')).toBe(false)
  })
})

/* 12285V: two T2-MI PIDs of one PLP each, in its services 800 (scrambled)
 * and 801 (clear, no name); its own service 10 */
function t2mi(s: FakeServer) {
  s.muxes.push(
    {
      uuid: 'p1', name: '12285V', network: 'Astra', network_uuid: 'n1', delsys: 'DVB-S2', stream_kind: 'TS',
      num_svc: 3, num_chn: 1, scan_state: 0, scan_result: 1, enabled: 1,
      found_streams: [
        't2mi pid=4096\tT2MI 4096\t1 PLP',
        't2mi pid=4097\tT2MI 4097\t1 PLP',
      ].join('\n'),
    },
    subMux('p1a', 'p1', '12285V', 't2mi pid=4096 / bbf-ts', 'T2MI 4096', { parent_service: 800, num_svc: 19, scan_result: 1 }),
    subMux('p1b', 'p1', '12285V', 't2mi pid=4097 / bbf-ts', 'T2MI 4097', { parent_service: 801, num_svc: 7, scan_result: 1 }),
  )
  s.services.push(
    {
      uuid: 's8', svcname: 'MX', sid: 800, network: 'Astra', multiplex_uuid: 'p1', enabled: true,
      encrypted: true, caid: '2600:000000',
    },
    { uuid: 's81', svcname: '', sid: 801, network: 'Astra', multiplex_uuid: 'p1', enabled: true },
    { uuid: 's10', svcname: 'Info', sid: 10, network: 'Astra', multiplex_uuid: 'p1', enabled: true },
    { uuid: 's19', svcname: 'Rai 1', sid: 1, network: 'Astra', multiplex_uuid: 'p1a', enabled: true },
  )
  s.networks[0].num_mux = 4
}

describe('DvbMuxTreeView T2-MI and carrier services', () => {
  it('shows each T2-MI PID with one PLP as one sub-mux directly below the transponder', async () => {
    const s = server()
    t2mi(s)
    const w = await mountTree(s)
    await expand(w, 'Astra (4)')
    const texts = rowTexts(w)
    const i = texts.findIndex((r) => r.startsWith('12285V'))
    /* the two sub-muxes, then its own service on the same level */
    expect(texts[i + 1]).toMatch(/^T2MI 4096/)
    expect(texts[i + 2]).toMatch(/^T2MI 4097/)
    expect(texts[i + 3]).toMatch(/^Info/)
    expect(rowOf(w, 'Info').attributes('aria-level')).toBe('4')
    const a = rowOf(w, 'T2MI 4096')
    expect(a.classes()).not.toContain('mux-tree__row--virtual')
    expect(a.attributes('aria-level')).toBe('4')
    expect(a.find('.mux-tree__type').text()).toBe('T2-MI · TS in BBFrames')
    expect(a.find('.mux-tree__address').text()).toBe('PID 4096')
    expect(a.find('.mux-tree__address').attributes('title')).toBe('t2mi pid=4096 / bbf-ts')
    expect(a.find('.mux-tree__info').text()).toBe('1 PLP')
    /* a mux of its own: selected, scanned, played */
    expect(a.findAll('td.mux-tree__select-cell input')).toHaveLength(2)
    expect(a.find('button.mux-tree__scan').exists()).toBe(true)
    /* its services directly below it */
    await expand(w, 'T2MI 4096')
    expect(texts.length + 1).toBe(rowTexts(w).length)
    expect(rowOf(w, 'Rai 1').attributes('aria-level')).toBe('5')
  })

  it('shows the SID of the carrier service in the SID column of the sub-mux, its CA systems in the CA column', async () => {
    const s = server()
    t2mi(s)
    const w = await mountTree(s)
    await expand(w, 'Astra (4)')
    /* the services of the network load for it */
    expect(calls('mpegts/service/grid')).toHaveLength(1)
    const a = rowOf(w, 'T2MI 4096').find('.mux-tree__sid')
    expect(a.text()).toBe('800')
    expect(a.attributes('title')).toBe('Carried in the service MX (SID 800) of 12285V, encrypted: 2600')
    /* scrambled: the lock and the CA systems in their own column */
    const ca = rowOf(w, 'T2MI 4096').find('.mux-tree__ca')
    expect(ca.text()).toBe('2600')
    expect(ca.find('.mux-tree__lock').exists()).toBe(true)
    const b = rowOf(w, 'T2MI 4097').find('.mux-tree__sid')
    expect(b.text()).toBe('801')
    expect(b.attributes('title')).toBe('Carried in the service SID 801 of 12285V')
    expect(rowOf(w, 'T2MI 4097').find('.mux-tree__ca').text()).toBe('')
    expect(rowOf(w, 'T2MI 4097').find('.mux-tree__lock').exists()).toBe(false)
    /* no SID in the name any more, none under Address */
    expect(rowOf(w, 'T2MI 4096').find('.mux-tree__carrier').exists()).toBe(false)
    expect(rowOf(w, 'T2MI 4096').find('.mux-tree__address').text()).toBe('PID 4096')
    /* a transponder is carried in none */
    expect(rowOf(w, '12285V').find('.mux-tree__sid').text()).toBe('')
  })

  it('shows the SID alone when the parent has no service of it', async () => {
    const s = server()
    t2mi(s)
    muxOf(s, 'p1b').parent_service = 802
    const w = await mountTree(s)
    await expand(w, 'Astra (4)')
    const b = rowOf(w, 'T2MI 4097').find('.mux-tree__sid')
    expect(b.text()).toBe('802')
    expect(b.attributes('title')).toBe('Carried in the service SID 802 of 12285V')
  })

  it('keeps the carrier services out of the services of the parent and its counts', async () => {
    const s = server()
    t2mi(s)
    const w = await mountTree(s)
    await expand(w, 'Astra (4)')
    const cells = rowOf(w, '12285V').findAll('td.mux-tree__num')
    expect(cells[0].text()).toBe('27')
    expect(cells[0].attributes('title')).toBe('1 own + 26 in sub-muxes')
    expect(shows(w, 'Info')).toBe(true)
    /* service rows: the name first (a dash without one) */
    expect(rowTexts(w).some((r) => r.startsWith('MX'))).toBe(false)
    expect(rowTexts(w).some((r) => /^–\s*SID 801/.test(r))).toBe(false)
  })

  it('shows the other services of the parent after a service that carried a sub-mux was deleted', async () => {
    const s = server()
    t2mi(s)
    s.services = s.services.filter((x) => x.uuid !== 's81')
    muxOf(s, 'p1').num_svc = 2
    const w = await mountTree(s)
    await expand(w, 'Astra (4)')
    const cells = rowOf(w, '12285V').findAll('td.mux-tree__num')
    expect(cells[0].text()).toBe('27')
    expect(cells[0].attributes('title')).toBe('1 own + 26 in sub-muxes')
    expect(shows(w, 'Info')).toBe(true)
  })

  it('does not open the parent for a carrier service the name search finds', async () => {
    const s = server()
    t2mi(s)
    const w = await mountTree(s)
    await searchServiceNames(w, 'mx')
    expect(shows(w, '12285V')).toBe(false)
    await typeFilter(w, 'info')
    expect(shows(w, '12285V')).toBe(true)
    expect(shows(w, 'Info')).toBe(true)
  })
})

/* 5W 11478.9H: a TS of radio services, one of them (8000) with IP in MPE
 * on PID 8130 - a find, no sub-mux */
function radio(s: FakeServer) {
  s.muxes.push({
    uuid: 'r1', name: '11479H', network: 'Astra', network_uuid: 'n1', delsys: 'DVB-S2', stream_kind: 'TS',
    num_svc: 4, num_chn: 0, scan_state: 0, scan_result: 1, enabled: 1,
    found_streams: 'mpe pid=8130\tPID 8130\tmulticast 0.6 Mbit/s, 1 group (1 udp)\t8000',
  })
  s.services.push(
    {
      uuid: 'o1', svcname: 'Oui FM', sid: 8000, network: 'Astra', multiplex_uuid: 'r1', enabled: true,
      encrypted: true, caid: '0500:000000', dvb_servicetype: 0x0c,
    },
    { uuid: 'o2', svcname: 'Radio Nova', sid: 8001, network: 'Astra', multiplex_uuid: 'r1', enabled: false, dvb_servicetype: 2 },
    { uuid: 'o3', svcname: 'FIP', sid: 8002, network: 'Astra', multiplex_uuid: 'r1', enabled: true, dvb_servicetype: 2 },
    { uuid: 'o4', svcname: 'Alouette', sid: 8003, network: 'Astra', multiplex_uuid: 'r1', enabled: true, dvb_servicetype: 2 },
  )
  s.networks[0].num_mux = 2
}

describe('DvbMuxTreeView a find in a service', () => {
  it('shows the find and the services of its mux on one level, its carrier on the find', async () => {
    const s = server()
    radio(s)
    const w = await mountTree(s)
    await expand(w, 'Astra (2)')
    const texts = rowTexts(w)
    const i = texts.findIndex((r) => r.startsWith('11479H'))
    /* (the name cell first: the SID follows it without a space) */
    expect(texts.slice(i + 1, i + 5).map((r) => /^(PID|Alouette|FIP|Radio)/.exec(r)?.[0])).toEqual([
      'PID',
      'Alouette',
      'FIP',
      'Radio',
    ])
    const find = rowOf(w, 'PID 8130')
    expect(find.classes()).toContain('mux-tree__row--virtual')
    expect(find.find('.mux-tree__type').text()).toBe('MPE datagram sections')
    expect(find.find('.mux-tree__address').text()).toBe('PID 8130')
    expect(find.find('.mux-tree__info').text()).toBe('multicast 0.6 Mbit/s, 1 group (1 udp)')
    const carrier = find.find('.mux-tree__sid')
    expect(carrier.text()).toBe('8000')
    expect(carrier.attributes('title')).toBe('Carried in the service Oui FM (SID 8000) of 11479H, encrypted: 0500')
    expect(find.find('.mux-tree__ca').text()).toBe('0500')
    expect(find.find('.mux-tree__ca .mux-tree__lock').exists()).toBe(true)
    /* the carrier is not one of the services of the mux */
    expect(rowTexts(w).some((r) => r.startsWith('Oui FM'))).toBe(false)
    expect(rowOf(w, '11479H').findAll('td.mux-tree__num')[0].text()).toBe('3')
  })
})

/* a network of a radio: its carriers - an FM station (its service called by
 * RDS), a second one no service was read of, a DAB ensemble. The windows the
 * radio is tuned to for them are their parents on the server, and not listed */
function sdrRadio(s: FakeServer) {
  s.networks.push({ uuid: 'n3', class: 'dvb_network_sdr', networkname: 'Radio', num_mux: 3, num_svc: 3, num_chn: 1 })
  s.stages = [
    ...STAGES,
    { name: 'fm', title: 'FM station', in: 'IQ', out: 'TS', plugin: 'air', made_tsid: true, made_onid: true },
    { name: 'dab-air', title: 'DAB (Air)', in: 'IQ', out: 'TS', plugin: 'air' },
    { name: 'dab-tsni', title: 'DAB (TS NI)', in: 'TS', out: 'TS', plugin: 'dab', made_onid: true },
  ]
  const mux = (uuid: string, name: string, extra: Row): Row => ({
    uuid, name, network: 'Radio', network_uuid: 'n3', num_svc: 0, num_chn: 0, scan_state: 0, scan_result: 1,
    enabled: 1, stream_kind: 'TS', delsys: 'SDR', ...extra,
  })
  s.muxes.push(
    mux('f1', '88.8MHz', {
      parent: 'w1', chain: 'fm khz=88800', sub_name: '88.8 MHz', sub_type: 'FM station', frequency: 88800000,
      sub_info: 'stereo', num_svc: 1, num_chn: 1, tsid: 41475, onid: 41475,
    }),
    mux('f2', '89.2MHz', {
      parent: 'w1', chain: 'fm khz=89200', sub_name: '89.2 MHz', sub_type: 'FM station', frequency: 89200000,
      scan_result: 2, tsid: 65536,
    }),
    mux('e1', '187.072MHz', {
      parent: 'w2', chain: 'dab-air / dab-tsni pid=256', sub_name: 'DAB+ Austria', sub_type: 'DAB (TS NI)',
      frequency: 187072000, sub_info: 'EId 0xA101, 2 services', num_svc: 2, tsid: 41217, onid: 41217,
    }),
  )
  s.services.push(
    {
      uuid: 'sf1', svcname: 'OE 3', sid: 41475, provider: 'FM', network: 'Radio', multiplex_uuid: 'f1',
      dvb_servicetype: 2, kind: 'Radio', streams: 'MPEG2AUDIO, RDS (0x89)', enabled: true, channel: ['c9'],
    },
    {
      uuid: 'se1', svcname: 'ENERGY', sid: 44113, provider: 'DAB+ Austria', network: 'Radio', multiplex_uuid: 'e1',
      dvb_servicetype: 2, kind: 'Radio', enabled: true, channel: [],
    },
    {
      uuid: 'se2', svcname: 'Radio Maria', sid: 41949, provider: 'DAB+ Austria', network: 'Radio',
      multiplex_uuid: 'e1', dvb_servicetype: 2, kind: 'Radio', enabled: true, channel: [],
    },
  )
}

describe('DvbMuxTreeView stations and ensembles of a radio', () => {
  it('shows a station as one row: its frequency first, then the name of its service; nothing to expand', async () => {
    const s = server()
    sdrRadio(s)
    const w = await mountTree(s)
    await expand(w, 'Radio (3)')
    /* the services of the network load for the names of its stations */
    expect(calls('mpegts/service/grid').length).toBeGreaterThan(0)
    const row = rowOf(w, 'OE 3')
    expect(row.attributes('aria-level')).toBe('3')
    expect(row.find('button.mux-tree__toggle').exists()).toBe(false)
    /* the place in the band first, as every row below a network; what is there behind it */
    expect(row.find('.mux-tree__name').text()).toMatch(/^88\.8 MHz\s*OE 3\s*stereo$/)
    expect(row.find('.mux-tree__called').text()).toBe('OE 3')
    expect(row.find('.mux-tree__sid').text()).toBe('41475')
    expect(row.find('.mux-tree__sid').attributes('title')).toBe('SID 41475')
    /* (its frequency is its label: no address beside it - the name has the room) */
    expect(row.find('.mux-tree__address').exists()).toBe(false)
    expect(row.find('.mux-tree__name').attributes('colspan')).toBe('2')
    /* the ids of its TS are the stage's own making: none shown */
    expect(row.find('.mux-tree__tsid').text()).toBe('')
    expect(row.find('.mux-tree__onid').text()).toBe('')
    expect(row.find('.mux-tree__type').text()).toBe('FM station')
    expect(row.findAll('td.mux-tree__num').map((c) => c.text())).toEqual(['1', '1'])
    expect(row.find('.mux-tree__name').attributes('title')).toContain('What its PMT lists: MPEG2AUDIO, RDS (0x89)')
    /* the service has no row of its own */
    expect(rowTexts(w).filter((r) => r.includes('OE 3'))).toHaveLength(1)
    /* the row is the mux: scanned and enabled as one; Play plays the service */
    expect(row.find('button.mux-tree__scan').exists()).toBe(true)
    spies.openPlay.mockClear()
    await row.find('button.mux-tree__play').trigger('click')
    expect(spies.openPlay).toHaveBeenLastCalledWith(`stream/service/sf1?title=${encodeURIComponent('OE 3')}`)
    await row.trigger('dblclick')
    expect(stubs.captured.editor.uuid).toBe('f1')
  })

  it('calls a station no service was read of by its frequency', async () => {
    const s = server()
    sdrRadio(s)
    const w = await mountTree(s)
    await expand(w, 'Radio (3)')
    const row = rowOf(w, '89.2 MHz')
    expect(row.find('button.mux-tree__toggle').exists()).toBe(false)
    expect(row.find('.mux-tree__name').text()).toBe('89.2 MHz')
    expect(row.find('.mux-tree__called').exists()).toBe(false)
    expect(row.find('.mux-tree__sid').text()).toBe('')
    expect(row.find('.mux-tree__address').exists()).toBe(false)
    expect(row.text()).toContain('FAIL')
    spies.openPlay.mockClear()
    await row.find('button.mux-tree__play').trigger('click')
    expect(spies.openPlay).toHaveBeenLastCalledWith(`stream/mux/f2?title=${encodeURIComponent('89.2MHz / Radio')}`)
  })

  it('shows the ensemble id of a DAB ensemble as its TSID, its services below it with their SIDs', async () => {
    const s = server()
    sdrRadio(s)
    const w = await mountTree(s)
    await expand(w, 'Radio (3)')
    const row = rowOf(w, 'DAB+ Austria')
    expect(row.find('.mux-tree__sid').text()).toBe('')
    expect(row.find('.mux-tree__tsid').text()).toBe('41217')
    expect(row.find('.mux-tree__tsid').attributes('title')).toBe(
      'Ensemble id (EId) 0xA101: the transport stream id of the ensemble (41217)',
    )
    /* (its original network id is the stage's own making) */
    expect(row.find('.mux-tree__onid').text()).toBe('')
    /* its frequency with the DAB block first, its name behind it; in the order of the band */
    expect(row.find('.mux-tree__name').text()).toMatch(/^187\.072 MHz \(6D\)\s*DAB\+ Austria/)
    expect(row.find('.mux-tree__called').text()).toBe('DAB+ Austria')
    expect(row.find('.mux-tree__address').exists()).toBe(false)
    const order = rowTexts(w).filter((r) => / MHz/.test(r)).map((r) => r.replace(/ MHz.*$/, ''))
    expect(order).toEqual(['88.8', '89.2', '187.072'])
    expect(String(calls('mpegts/mux/grid')[0].list).split(',')).toEqual(expect.arrayContaining(['tsid', 'onid']))
    await expand(w, 'DAB+ Austria')
    expect(rowOf(w, 'ENERGY').find('.mux-tree__sid').text()).toBe('44113')
    expect(rowOf(w, 'ENERGY').find('.mux-tree__tsid').exists()).toBe(false)
    expect(rowOf(w, 'ENERGY').attributes('aria-level')).toBe('4')
  })

  it('shows the SID of the service an ensemble is carried in and its ensemble id each in its column', async () => {
    const s = server()
    s.muxes.push(
      subMux('d1', 'm1', '11494H', 'mpe pid=301 / dab-edi 239.0.1.11:5001', 'Métropolitain 1', {
        parent_service: 10301, sub_name: 'Das Erste HD · Métropolitain 1', num_svc: 13, scan_result: 1,
        tsid: 0xf043, onid: 0xf043,
      }),
    )
    s.networks[0].num_mux = 2
    const w = await mountTree(s)
    /* (a transponder with a sub-mux opens with its network) */
    await expand(w, 'Astra (2)')
    const row = rowOf(w, 'Métropolitain 1')
    expect(row.find('.mux-tree__sid').text()).toBe('10301')
    expect(row.find('.mux-tree__sid').attributes('title')).toBe('Carried in the service Das Erste HD (SID 10301) of 11494H')
    expect(row.find('.mux-tree__tsid').text()).toBe('61507')
  })

  it('writes SID, TSID and ONID in hex when chosen so, and keeps the choice', async () => {
    const s = server()
    sdrRadio(s)
    Object.assign(muxOf(s, 'm1'), { tsid: 1101, onid: 1 })
    const w = await mountTree(s)
    await expand(w, 'Radio (3)')
    await expand(w, 'DAB+ Austria')
    await expand(w, 'Astra (1)')
    await expand(w, '11494H')
    await openColumns(w)
    await idsAs(w, 'IDs as', 'Hexadecimal')
    expect(rowOf(w, 'DAB+ Austria').find('.mux-tree__tsid').text()).toBe('0xA101')
    expect(rowOf(w, 'ENERGY').find('.mux-tree__sid').text()).toBe('0xAC51')
    expect(rowOf(w, 'OE 3').find('.mux-tree__sid').text()).toBe('0xA203')
    expect(rowOf(w, '11494H').find('.mux-tree__tsid').text()).toBe('0x044D')
    expect(rowOf(w, '11494H').find('.mux-tree__onid').text()).toBe('0x0001')
    expect(rowOf(w, 'Das Erste HD').find('.mux-tree__sid').text()).toBe('0x283D')
    expect(stored()).toEqual({ view: 'default', custom: { hidden: [], fields: [] }, ids: 'hex' })
    /* the reset writes them in decimal again */
    await w.find('.mux-tree__columns .settings-popover__reset').trigger('click')
    expect(rowOf(w, 'ENERGY').find('.mux-tree__sid').text()).toBe('44113')
    expect(localStorage.getItem('tvh-grid:mux-tree:columns')).toBeNull()
  })

  it('writes the PIDs of the addresses in hex when chosen so, apart from the ids', async () => {
    const s = server()
    t2mi(s)
    s.muxes.push({
      uuid: 'q1', name: '11500H', network: 'Astra', network_uuid: 'n1', stream_kind: 'TS', num_svc: 0, num_chn: 0,
      scan_state: 0, scan_result: 1, enabled: 1, found_streams: 'mpe pid=1022\t\tIPv4: 1 group',
    })
    const w = await mountTree(s)
    /* (a mux with sub-muxes or finds opens with its network) */
    await expand(w, 'Astra (4)')
    expect(rowOf(w, 'T2MI 4096').find('.mux-tree__address').text()).toBe('PID 4096')
    await openColumns(w)
    await idsAs(w, 'PIDs as', 'Hexadecimal')
    expect(rowOf(w, 'T2MI 4096').find('.mux-tree__address').text()).toBe('PID 0x1000')
    /* a row made of what a scan found: the PID in its name too */
    expect(shows(w, 'PID 0x03FE')).toBe(true)
    expect(shows(w, 'PID 1022')).toBe(false)
    /* the ids stay as they were */
    expect(rowOf(w, 'T2MI 4096').find('.mux-tree__sid').text()).toBe('800')
    expect(stored()).toEqual({ view: 'default', custom: { hidden: [], fields: [] }, pids: 'hex' })
  })

  it('writes the SID of a carrier in hex too, and starts as chosen before', async () => {
    localStorage.setItem('tvh-grid:mux-tree:columns', JSON.stringify({ hidden: [], ids: 'hex' }))
    const s = server()
    t2mi(s)
    const w = await mountTree(s)
    await expand(w, 'Astra (4)')
    expect(rowOf(w, 'T2MI 4096').find('.mux-tree__sid').text()).toBe('0x0320')
  })

  it('shows the TSID and ONID of a transponder in its row, none where none was read', async () => {
    const s = server()
    Object.assign(muxOf(s, 'm1'), { tsid: 1101, onid: 1 })
    Object.assign(muxOf(s, 'i1'), { tsid: 65536, onid: 65536 })
    const w = await mountTree(s)
    await expand(w, 'Astra (1)')
    await expand(w, 'IPTV Automatic Network (1)')
    const row = rowOf(w, '11494H')
    expect(row.find('.mux-tree__tsid').text()).toBe('1101')
    expect(row.find('.mux-tree__tsid').attributes('title')).toBeUndefined()
    expect(row.find('.mux-tree__onid').text()).toBe('1')
    /* the tuning has the room of the address column: a transponder has no address */
    expect(row.find('.mux-tree__name').attributes('colspan')).toBe('2')
    expect(row.find('.mux-tree__address').exists()).toBe(false)
    expect(rowOf(w, 'Channel One').find('.mux-tree__tsid').text()).toBe('')
    expect(rowOf(w, 'Channel One').find('.mux-tree__onid').text()).toBe('')
    /* every row has as many columns as the head */
    const span = (tr: ReturnType<typeof rowOf>) =>
      tr.findAll('td').reduce((n, td) => n + Number(td.attributes('colspan') ?? 1), 0)
    const head = w.findAll('thead th').length
    await expand(w, '11494H')
    for (const text of ['Astra (1)', '11494H', 'Das Erste HD']) expect(span(rowOf(w, text))).toBe(head)
  })
})

/* the menu of the columns: open it, the option that shows `label` */
async function openColumns(w: Wrapper) {
  await w.find('.mux-tree__columns button.settings-popover__btn').trigger('click')
}

function columnOption(w: Wrapper, label: string) {
  const o = w.findAll('.mux-tree__columns .settings-popover__option').find((x) => x.text() === label)
  if (!o) throw new Error(`no option "${label}"`)
  return o
}

/* the cells of a row, each counted as often as it spans */
function cellSpan(tr: ReturnType<typeof rowOf>): number {
  return tr.findAll('td').reduce((n, td) => n + Number(td.attributes('colspan') ?? 1), 0)
}

const heads = (w: Wrapper) => w.findAll('thead th').map((th) => th.text())


/* choose in a group of the menu ("IDs as", "PIDs as") the option that shows `label` */
async function idsAs(w: Wrapper, group: string, label: string) {
  const g = w.findAll('.mux-tree__columns [role="radiogroup"]').find((x) => x.attributes('aria-label') === group)
  const o = g?.findAll('[role="radio"]').find((x) => x.text().endsWith(label))
  if (!o) throw new Error(`no option "${label}" in "${group}"`)
  await o.trigger('click')
}

describe('DvbMuxTreeView choice of columns', () => {
  it('shows all columns at first, and lists them and the presets in the menu', async () => {
    const w = await mountTree()
    expect(heads(w)).toEqual([
      '', 'Name', 'Address', 'SID', 'TSID', 'ONID', 'Type', 'CA', 'Scan result', 'Services', 'Channels', 'On', 'Scan',
    ])
    await openColumns(w)
    const boxes = w.findAll('.mux-tree__columns input[type="checkbox"]')
    expect(boxes).toHaveLength(9)
    expect(boxes.every((b) => (b.element as HTMLInputElement).checked)).toBe(true)
    expect(w.findAll('.mux-tree__columns [role="radio"]').map((r) => r.text())).toEqual([
      '● Default', '○ Scan', '○ Services', '○ IDs', '○ Custom', '● Decimal', '○ Hexadecimal', '● Decimal', '○ Hexadecimal',
    ])
    expect(w.find('.mux-tree__columns .settings-popover__reset').attributes('disabled')).toBeDefined()
  })

  it('hides a column in the head and in every row, and gives its room to the name', async () => {
    const s = server()
    multistream(s)
    const w = await mountTree(s)
    await expand(w, 'Astra (4)')
    await expand(w, '11494H')
    await openColumns(w)
    await columnOption(w, 'Address').find('input').setValue(false)
    await columnOption(w, 'ONID').find('input').setValue(false)
    expect(heads(w)).toEqual(['', 'Name', 'SID', 'TSID', 'Type', 'CA', 'Scan result', 'Services', 'Channels', 'On', 'Scan'])
    expect(w.findAll('.mux-tree__address')).toHaveLength(0)
    expect(w.findAll('.mux-tree__onid')).toHaveLength(0)
    expect(w.findAll('colgroup col')).toHaveLength(11)
    /* a transponder: no address column to take the room of; a network: up to the scan result */
    expect(rowOf(w, '11494H').find('.mux-tree__name').attributes('colspan')).toBeUndefined()
    expect(rowOf(w, 'Astra (4)').find('.mux-tree__name').attributes('colspan')).toBe('5')
    for (const text of ['Astra (4)', '11494H', '12226V', 'ISI 14', 'Das Erste HD']) expect(cellSpan(rowOf(w, text))).toBe(11)
    /* a column chosen: the view is the user's own now */
    expect(w.findAll('.mux-tree__columns [aria-checked="true"]').map((r) => r.text())).toEqual([
      '● Custom', '● Decimal', '● Decimal',
    ])
    expect(stored()).toEqual({ view: 'custom', custom: { hidden: ['address', 'onid'], fields: [] } })
  })

  it('shows the columns of a preset, and all of them again by the reset', async () => {
    const s = server()
    multistream(s)
    Object.assign(s.services[0], { provider: 'ARD' })
    const w = await mountTree(s)
    await expand(w, 'Astra (4)')
    await expand(w, '11494H')
    await openColumns(w)
    /* (at first the provider of a service stands with its name) */
    expect(rowOf(w, 'Das Erste HD').find('.mux-tree__name .mux-tree__provider').text()).toBe('ARD')
    await columnOption(w, '○ Services').trigger('click')
    /* the columns of the tree a service has something in, and its provider in a column of its own */
    expect(heads(w)).toEqual(['', 'Name', 'SID', 'Type', 'CA', 'Channels', 'provider', 'On', 'Scan'])
    expect(columnOption(w, '● Services').attributes('aria-checked')).toBe('true')
    for (const text of ['Astra (4)', '11494H', 'ISI 14', 'Das Erste HD']) expect(cellSpan(rowOf(w, text))).toBe(9)
    expect(rowOf(w, 'Das Erste HD').find('.mux-tree__sid').text()).toBe('10301')
    expect(fieldCells(w, 'Das Erste HD')).toEqual(['ARD'])
    expect(rowOf(w, 'Das Erste HD').find('.mux-tree__name .mux-tree__provider').exists()).toBe(false)
    const reset = w.find('.mux-tree__columns .settings-popover__reset')
    expect(reset.attributes('disabled')).toBeUndefined()
    await reset.trigger('click')
    expect(heads(w)).toHaveLength(13)
    expect(localStorage.getItem('tvh-grid:mux-tree:columns')).toBeNull()
  })

  it('starts with the columns hidden before, and still has a cell for a "Loading…" row', async () => {
    localStorage.setItem('tvh-grid:mux-tree:columns', JSON.stringify({ hidden: ['tsid', 'onid', 'ca'] }))
    const s = server()
    let open: (() => void) | undefined
    s.gate = (ep) => (ep === 'mpegts/service/grid' ? new Promise<void>((r) => (open = r)) : undefined)
    const w = await mountTree(s)
    expect(heads(w)).toEqual(['', 'Name', 'Address', 'SID', 'Type', 'Scan result', 'Services', 'Channels', 'On', 'Scan'])
    await expand(w, 'Astra (1)')
    await expand(w, '11494H')
    expect(cellSpan(rowOf(w, 'Loading…'))).toBe(10)
    open?.()
    await flushPromises()
    expect(cellSpan(rowOf(w, 'Das Erste HD'))).toBe(10)
  })

  it('keeps a row whole with every column hidden', async () => {
    localStorage.setItem(
      'tvh-grid:mux-tree:columns',
      JSON.stringify({ hidden: ['sid', 'address', 'tsid', 'onid', 'type', 'ca', 'scan', 'svc', 'chn'] }),
    )
    const w = await mountTree()
    await expand(w, 'Astra (1)')
    await expand(w, '11494H')
    expect(heads(w)).toEqual(['', 'Name', 'On', 'Scan'])
    for (const text of ['Astra (1)', '11494H', 'Das Erste HD']) expect(cellSpan(rowOf(w, text))).toBe(4)
    expect(rowOf(w, '11494H').find('.mux-tree__name').attributes('colspan')).toBeUndefined()
  })
})

/* open a group of fields of the menu ("Service fields") and tick the box of a field */
async function tickField(w: Wrapper, group: string, label: string) {
  const header = w.findAll('.mux-tree__columns button').find((b) => b.text().startsWith(group))
  if (!header) throw new Error(`no group "${group}"`)
  if (header.attributes('aria-expanded') !== 'true') await header.trigger('click')
  const box = columnOption(w, label).find('input')
  await box.setValue(!(box.element as HTMLInputElement).checked)
  await flushPromises()
}

const fieldCells = (w: Wrapper, text: string) => rowOf(w, text).findAll('td.mux-tree__field').map((c) => c.text())

/* the classes of the server for the three kinds of rows, with a caption and a list of values */
const CLASSES: Record<string, Row> = {
  mpegts_network: {
    class: 'mpegts_network',
    props: [
      { id: 'charset', caption: 'Character set' },
      { id: 'autodiscovery', caption: 'Network discovery', enum: [{ key: 0, val: 'Disable' }, { key: 1, val: 'New muxes only' }] },
    ],
  },
  mpegts_mux: { class: 'mpegts_mux', props: [{ id: 'charset', caption: 'Character set' }] },
  mpegts_service: { class: 'mpegts_service', props: [{ id: 'lcn', caption: 'Local channel number' }] },
}

describe('DvbMuxTreeView fields of the grids as columns', () => {
  it('offers the fields of the three grids in groups, none shown at first', async () => {
    const s = server()
    s.classes = CLASSES
    const w = await mountTree(s)
    expect(calls('idnode/class').map((c) => c.name).sort()).toEqual(['mpegts_mux', 'mpegts_network', 'mpegts_service'])
    expect(w.findAll('th.mux-tree__field')).toHaveLength(0)
    await openColumns(w)
    const groups = w.findAll('.mux-tree__columns button').map((b) => b.text()).filter((x) => / fields/.test(x))
    expect(groups).toEqual(['Network fields', 'Mux fields', 'Service fields'])
    /* the grid is not asked for a field that is not shown */
    await expand(w, 'Astra (1)')
    expect(String(calls('mpegts/mux/grid')[0].list).split(',')).not.toContain('charset')
  })

  it('shows a field of the services as a column: the services have its value, the grid is asked for it', async () => {
    const s = server()
    s.classes = CLASSES
    Object.assign(s.services[0], { lcn: 1 })
    const w = await mountTree(s)
    await expand(w, 'Astra (1)')
    await expand(w, '11494H')
    const before = calls('mpegts/service/grid').length
    await openColumns(w)
    await tickField(w, 'Service fields', 'Local channel number')
    expect(heads(w)).toEqual([
      '', 'Name', 'Address', 'SID', 'TSID', 'ONID', 'Type', 'CA', 'Scan result', 'Services', 'Channels',
      'Local channel number', 'On', 'Scan',
    ])
    /* the services load again, with the field */
    const asked = calls('mpegts/service/grid')
    expect(asked.length).toBeGreaterThan(before)
    expect(String(asked[asked.length - 1].list).split(',')).toContain('lcn')
    expect(fieldCells(w, 'Das Erste HD')).toEqual(['1'])
    /* a mux and a network have no such field */
    expect(fieldCells(w, '11494H')).toEqual([''])
    expect(fieldCells(w, 'Astra (1)')).toEqual([''])
    for (const text of ['Astra (1)', '11494H', 'Das Erste HD']) expect(cellSpan(rowOf(w, text))).toBe(14)
    /* the view is the user's own now, and kept */
    expect(stored()).toEqual({ view: 'custom', custom: { hidden: [], fields: ['lcn'] } })
  })

  it('shows a field of the muxes and one of the networks, each as its grid does', async () => {
    const s = server()
    s.classes = CLASSES
    Object.assign(s.networks[0], { autodiscovery: 1, bouquet: true })
    const w = await mountTree(s)
    await expand(w, 'Astra (1)')
    const before = calls('mpegts/mux/grid').length
    await openColumns(w)
    await tickField(w, 'Mux fields', 'Frequency')
    await tickField(w, 'Network fields', 'Network discovery')
    await tickField(w, 'Network fields', 'bouquet')
    /* nothing loads again: the tree has the frequency of a mux anyway, and the networks come with all
     * their fields */
    expect(calls('mpegts/mux/grid')).toHaveLength(before)
    expect(String(calls('mpegts/mux/grid')[0].list).split(',').filter((f) => f === 'frequency')).toHaveLength(1)
    /* in the order of the grids: networks, muxes, services */
    expect(w.findAll('th.mux-tree__field').map((th) => th.text())).toEqual(['Network discovery', 'bouquet', 'Frequency'])
    const net = rowOf(w, 'Astra (1)').findAll('td.mux-tree__field')
    expect(net[0].text()).toBe('New muxes only')
    /* (a box of a grid: its component) */
    expect(net[1].find('svg').exists()).toBe(true)
    expect(net[2].text()).toBe('')
    const mux = rowOf(w, '11494H').findAll('td.mux-tree__field')
    expect(mux.map((c) => c.text()).slice(0, 2)).toEqual(['', ''])
    expect(mux[2].text()).toMatch(/11[.,]?494/)
  })

  it('makes one column of a field all three kinds of rows have', async () => {
    const s = server()
    s.classes = CLASSES
    Object.assign(s.networks[0], { charset: 'AUTO' })
    Object.assign(muxOf(s, 'm1'), { charset: 'ISO-6937' })
    Object.assign(s.services[0], { charset: 'UTF-8' })
    const w = await mountTree(s)
    await expand(w, 'Astra (1)')
    await expand(w, '11494H')
    await openColumns(w)
    const before = calls('mpegts/mux/grid').length
    await tickField(w, 'Mux fields', 'Character set')
    expect(w.findAll('th.mux-tree__field').map((th) => th.text())).toEqual(['Character set'])
    /* the muxes and the services load again, with the field */
    const asked = calls('mpegts/mux/grid')
    expect(asked.length).toBeGreaterThan(before)
    expect(String(asked[asked.length - 1].list).split(',')).toContain('charset')
    expect(String(calls('mpegts/service/grid').pop()?.list).split(',')).toContain('charset')
    expect(fieldCells(w, 'Astra (1)')).toEqual(['AUTO'])
    expect(fieldCells(w, '11494H')).toEqual(['ISO-6937'])
    expect(fieldCells(w, 'Das Erste HD')).toEqual(['UTF-8'])
    /* the same box in the groups of the other kinds */
    const header = w.findAll('.mux-tree__columns button').find((b) => b.text().startsWith('Service fields'))
    await header?.trigger('click')
    const boxes = w.findAll('.mux-tree__columns .settings-popover__option').filter((o) => o.text() === 'Character set')
    expect(boxes.length).toBeGreaterThan(0)
    expect(boxes.every((o) => (o.find('input').element as HTMLInputElement).checked)).toBe(true)
  })

  it('shows the columns of a preset without the fields, and the own view again as it was made', async () => {
    const s = server()
    s.classes = CLASSES
    const w = await mountTree(s)
    await expand(w, 'Astra (1)')
    await openColumns(w)
    await tickField(w, 'Service fields', 'Local channel number')
    await columnOption(w, 'CA').find('input').setValue(false)
    expect(heads(w)).toEqual([
      '', 'Name', 'Address', 'SID', 'TSID', 'ONID', 'Type', 'Scan result', 'Services', 'Channels', 'Local channel number', 'On', 'Scan',
    ])
    await columnOption(w, '○ Scan').trigger('click')
    expect(heads(w)).toEqual(['', 'Name', 'Address', 'Type', 'Scan result', 'Services', 'Channels', 'On', 'Scan'])
    expect(stored()).toEqual({ view: 'scan', custom: { hidden: ['ca'], fields: ['lcn'] } })
    await columnOption(w, '○ Custom').trigger('click')
    expect(heads(w)).toHaveLength(13)
    expect(heads(w)).toContain('Local channel number')
    /* a column chosen in a preset: the own view goes on from what the preset shows */
    await columnOption(w, '○ IDs').trigger('click')
    await columnOption(w, 'Type').find('input').setValue(false)
    expect(heads(w)).toEqual(['', 'Name', 'Address', 'SID', 'TSID', 'ONID', 'On', 'Scan'])
    expect(columnOption(w, '● Custom').attributes('aria-checked')).toBe('true')
    expect(stored()).toEqual({ view: 'custom', custom: { hidden: ['type', 'ca', 'scan', 'svc', 'chn'], fields: [] } })
  })

  it('starts with the own view kept before, and asks the grids for its fields at once', async () => {
    localStorage.setItem(
      'tvh-grid:mux-tree:columns',
      JSON.stringify({ view: 'custom', custom: { hidden: ['onid'], fields: ['frequency', 'lcn', 'gone'] } }),
    )
    const s = server()
    s.classes = CLASSES
    const w = await mountTree(s)
    expect(w.findAll('th.mux-tree__field').map((th) => th.text())).toEqual(['Frequency', 'Local channel number'])
    await expand(w, 'Astra (1)')
    await expand(w, '11494H')
    expect(String(calls('mpegts/mux/grid')[0].list).split(',')).toContain('frequency')
    expect(String(calls('mpegts/service/grid')[0].list).split(',')).toContain('lcn')
    expect(calls('mpegts/mux/grid')).toHaveLength(1)
  })
})

describe('DvbMuxTreeView networks as rows to act on', () => {
  it('selects a network by a click, and edits it', async () => {
    const w = await mountTree()
    await rowOf(w, 'Astra (1)').trigger('click')
    expect(rowOf(w, 'Astra (1)').classes()).toContain('mux-tree__row--selected')
    expect(w.find('.mux-tree__count').text()).toContain('1 selected')
    await button(w, 'Edit').trigger('click')
    expect(stubs.captured.editor.uuid).toBe('n1')
    expect(editor(w).attrs.title).toBe('Edit Network')
  })

  it('leaves the networks out of "select all" and of a range', async () => {
    const s = server()
    multistream(s)
    const w = await mountTree(s)
    await expand(w, 'Astra (4)')
    await w.find('thead input[type="checkbox"]').setValue(true)
    expect(rowOf(w, 'Astra (4)').classes()).not.toContain('mux-tree__row--selected')
    expect(rowOf(w, '11494H').classes()).toContain('mux-tree__row--selected')
    await w.find('thead input[type="checkbox"]').setValue(false)
    /* from a mux of one network to the mux of the next: the network row between them is not taken */
    await expand(w, 'IPTV Automatic Network (1)')
    await rowOf(w, 'ISI 3').trigger('click')
    await rowOf(w, 'Channel One').trigger('click', { shiftKey: true })
    expect(rowOf(w, 'Channel One').classes()).toContain('mux-tree__row--selected')
    expect(rowOf(w, 'IPTV Automatic Network (1)').classes()).not.toContain('mux-tree__row--selected')
  })

  it('deletes a network after saying that its muxes and services go with it, and loads all again', async () => {
    const s = server()
    const w = await mountTree(s)
    await rowOf(w, 'IPTV Automatic Network (1)').trigger('click')
    const before = calls('mpegts/network/grid').length
    s.networks = s.networks.filter((n) => n.uuid !== 'n2')
    await button(w, 'Delete').trigger('click')
    await flushPromises()
    expect(calls('idnode/delete')).toEqual([{ class: 'mpegts_network', uuid: '["n2"]' }])
    expect(calls('mpegts/network/grid').length).toBeGreaterThan(before)
    expect(shows(w, 'IPTV Automatic Network')).toBe(false)
    expect(w.find('.mux-tree__count').text()).not.toContain('selected')
  })

  it('scans a selected network as a whole by the Scan of the toolbar', async () => {
    const w = await mountTree()
    expect(stubs.toolbarAction('scan').disabled).toBe(true)
    await rowOf(w, 'Astra (1)').trigger('click')
    expect(stubs.toolbarAction('scan').disabled).toBe(false)
    await scanEntry('scan-any').onClick?.()
    await flushPromises()
    expect(calls('mpegts/network/scan').map((c) => c.uuid)).toEqual(['n1'])
    /* (any way: the server goes by where the dish stands) */
    expect(calls('mpegts/network/scan')[0].path).toBeUndefined()
  })

  it('scans a network a fixed dish and the rotor both reach through the way chosen', async () => {
    const s = server()
    s.networks[0].ways = 'fixed rotor'
    const w = await mountTree(s)
    await rowOf(w, 'Astra (1)').trigger('click')
    expect(scanEntry('scan-rotor').disabled).toBe(false)
    await scanEntry('scan-rotor').onClick?.()
    await flushPromises()
    expect(calls('mpegts/network/scan').map((c) => [c.uuid, c.path])).toEqual([['n1', 'rotor']])
  })

  it('offers no way for a network with one', async () => {
    const s = server()
    s.networks[0].ways = 'fixed'
    const w = await mountTree(s)
    await rowOf(w, 'Astra (1)').trigger('click')
    for (const id of ['scan-fixed', 'scan-rotor', 'scan-both']) {
      expect(scanEntry(id).disabled).toBe(true)
      expect(scanEntry(id).tooltip).toContain('both reach')
    }
    expect(scanEntry('scan-any').disabled).toBe(false)
  })

  it('adds a network: its class is picked, then the editor makes it and goes on with it', async () => {
    const w = await mountTree()
    expect(w.find('.pick-class-stub').exists()).toBe(false)
    await button(w, 'Add network').trigger('click')
    expect(w.find('.pick-class-stub').text()).toBe('mpegts/network/builders')
    await w.find('.pick-class-stub').trigger('click')
    expect(w.find('.pick-class-stub').exists()).toBe(false)
    expect(editor(w).attrs.title).toBe('Add Network')
    expect(editor(w).attrs['create-base'] ?? editor(w).attrs.createBase).toBe('mpegts/network')
    expect(editor(w).attrs.subclass).toBe('dvb_network_dvbs')
    const before = calls('mpegts/network/grid').length
    editor(w).emit('created', 'n9')
    await flushPromises()
    expect(stubs.captured.editor.uuid).toBe('n9')
    expect(editor(w).attrs.title).toBe('Edit Network')
    editor(w).emit('close')
    await flushPromises()
    expect(calls('mpegts/network/grid').length).toBeGreaterThan(before)
  })
})

describe('DvbMuxTreeView services to channels, and the clearing out', () => {
  it('opens the Service Mapper for all services with none selected, for the selected ones else', async () => {
    const w = await mountTree()
    expect(stubs.toolbarAction('map-services').label).toBe('Map all services')
    await stubs.toolbarAction('map-services').onClick?.()
    await flushPromises()
    expect(stubs.captured.mapper).toMatchObject({ visible: true, mapAll: true, preselect: null })
    await expand(w, 'Astra (1)')
    await expand(w, '11494H')
    await rowOf(w, 'Das Erste HD').trigger('click')
    expect(stubs.toolbarAction('map-services').label).toBe('Map 1 service')
    await stubs.toolbarAction('map-services').onClick?.()
    await flushPromises()
    expect(stubs.captured.mapper).toMatchObject({ visible: true, mapAll: false, preselect: { services: ['s1'] } })
  })

  it('counts the services of a selection only: a mux selected with them is not mapped', async () => {
    const w = await mountTree()
    await expand(w, 'Astra (1)')
    await expand(w, '11494H')
    await rowOf(w, '11494H').trigger('click')
    await rowOf(w, 'Das Erste HD').trigger('click', { ctrlKey: true })
    expect(stubs.toolbarAction('map-services').label).toBe('Map 1 service')
  })

  it('removes the services not seen for a week after asking, and loads all again', async () => {
    const w = await mountTree()
    const maintenance = stubs.toolbarAction('maintenance')
    expect(maintenance.children?.map((c) => c.id)).toEqual(['remove-unseen-pat', 'remove-unseen-all'])
    const before = calls('mpegts/network/grid').length
    await maintenance.children?.[0].onClick?.()
    await flushPromises()
    await maintenance.children?.[1].onClick?.()
    await flushPromises()
    expect(calls('service/removeunseen')).toEqual([{ type: 'pat' }, {}])
    expect(calls('mpegts/network/grid').length).toBeGreaterThan(before)
    expect(w.exists()).toBe(true)
  })
})

/* choose the Hide mode of the tree */
async function hide(w: Wrapper, mode: 'none' | 'ignored' | 'default' | 'all') {
  await w.find('select.mux-tree__hide').setValue(mode)
  await flushPromises()
}

describe('DvbMuxTreeView Hide', () => {
  it('hides the ignored muxes at first, and asks the grids for all', async () => {
    const s = server()
    s.networks[1].enabled = false
    const w = await mountTree(s)
    expect((w.find('select.mux-tree__hide').element as HTMLSelectElement).value).toBe('ignored')
    expect(w.findAll('select.mux-tree__hide option').map((o) => o.text())).toEqual([
      'Hide nothing', 'Hide ignored muxes', 'Hide disabled networks, inactive services', 'Hide all that is disabled',
    ])
    expect(shows(w, 'IPTV Automatic Network')).toBe(true)
    await expand(w, 'Astra (1)')
    await expand(w, '11494H')
    expect(calls('mpegts/mux/grid')[0].hidemode).toBe('none')
    expect(calls('mpegts/service/grid')[0].hidemode).toBe('none')
  })

  it('hides the disabled networks, and asks for the services without the inactive ones', async () => {
    const s = server()
    multistream(s)
    s.networks[1].enabled = false
    muxOf(s, 't1a').enabled = 0
    const w = await mountTree(s)
    await expand(w, 'Astra (4)')
    await expand(w, '11494H')
    const before = calls('mpegts/service/grid').length
    await hide(w, 'default')
    expect(shows(w, 'IPTV Automatic Network')).toBe(false)
    expect(shows(w, 'Astra (4)')).toBe(true)
    /* a disabled mux of an enabled network stays */
    expect(shows(w, 'ISI 3')).toBe(true)
    /* the services come again, as the server leaves them */
    const asked = calls('mpegts/service/grid')
    expect(asked.length).toBeGreaterThan(before)
    expect(asked[asked.length - 1].hidemode).toBe('default')
    /* the muxes are all here already: not asked for again */
    expect(calls('mpegts/mux/grid').every((c) => c.hidemode === 'none')).toBe(true)
  })

  it('hides all that is disabled: a mux that is not enabled with what is unpacked from it', async () => {
    const s = server()
    multistream(s)
    thor(s)
    s.networks[0].num_mux = 8
    muxOf(s, 't1a').enabled = 0
    muxOf(s, 'g').enabled = -1
    const w = await mountTree(s)
    await hide(w, 'none')
    await expand(w, 'Astra (8)')
    expect(shows(w, 'ISI 3')).toBe(true)
    expect(shows(w, 'NRK Riks')).toBe(true)
    await hide(w, 'all')
    expect(shows(w, 'ISI 3')).toBe(false)
    expect(shows(w, 'ISI 14')).toBe(true)
    /* an ignored transponder goes with its ensembles, which are enabled themselves */
    expect(shows(w, '10717V')).toBe(false)
    expect(shows(w, 'NRK Riks')).toBe(false)
    /* nothing hidden again: all back */
    await hide(w, 'none')
    expect(shows(w, 'ISI 3')).toBe(true)
    expect(shows(w, 'NRK Riks')).toBe(true)
  })

  it('hides the ignored muxes with what is unpacked from them, and only those', async () => {
    const s = server()
    multistream(s)
    thor(s)
    s.networks[0].num_mux = 8
    s.networks[1].enabled = false
    muxOf(s, 't1a').enabled = 0
    muxOf(s, 'g').enabled = -1
    const w = await mountTree(s)
    await hide(w, 'ignored')
    await expand(w, 'Astra (8)')
    /* the ignored transponder goes with its ensembles; a disabled mux and network stay */
    expect(shows(w, '10717V')).toBe(false)
    expect(shows(w, 'NRK Riks')).toBe(false)
    expect(shows(w, 'ISI 3')).toBe(true)
    expect(shows(w, 'IPTV Automatic Network')).toBe(true)
    /* the services are asked for as with nothing hidden */
    await expand(w, '11494H')
    const asked = calls('mpegts/service/grid')
    expect(asked[asked.length - 1].hidemode).toBe('none')
    await hide(w, 'none')
    expect(shows(w, '10717V')).toBe(true)
  })

  it('shows the number of services if the Hide mode leaves out all of them', async () => {
    const s = server()
    s.services[0].enabled = false
    const w = await mountTree(s)
    await hide(w, 'all')
    /* (the server leaves the disabled service out) */
    const services = s.services
    s.services = []
    await expand(w, 'Astra (1)')
    await expand(w, '11494H')
    expect(rowTexts(w)).toContain('1 service hidden')
    /* the row offers no actions */
    const row = rowOf(w, '1 service hidden')
    expect(row.findAll('input, button')).toHaveLength(0)
    s.services = services
    await hide(w, 'none')
    expect(shows(w, 'service hidden')).toBe(false)
    expect(shows(w, 'Das Erste HD')).toBe(true)
  })

  it('asks the search in the service names by the Hide mode too', async () => {
    const w = await mountTree()
    await hide(w, 'all')
    await searchServiceNames(w, 'erste')
    const asked = calls('mpegts/service/grid').filter((c) => JSON.stringify(c.filter).includes('svcname'))
    expect(asked.length).toBeGreaterThan(0)
    expect(asked[asked.length - 1].hidemode).toBe('all')
  })

  it('asks the search without the services of ignored muxes while they are hidden', async () => {
    const w = await mountTree()
    await hide(w, 'ignored')
    await searchServiceNames(w, 'erste')
    const asked = calls('mpegts/service/grid').filter((c) => JSON.stringify(c.filter).includes('svcname'))
    expect(asked.length).toBeGreaterThan(0)
    expect(asked[asked.length - 1].hidemode).toBe('ignored')
  })
})

/* choose which services the tree shows by their age */
async function age(w: Wrapper, value: string) {
  await w.find('select.mux-tree__age').setValue(value)
  await flushPromises()
}

type GridFilter = { type: string; field: string; comparison?: string; value: unknown }
const lastServiceFilter = () => (calls('mpegts/service/grid').pop()?.filter ?? []) as GridFilter[]

describe('DvbMuxTreeView services by their age', () => {
  it('offers the new services of an hour, a day and a week, and those not seen for a week or a month', async () => {
    const w = await mountTree()
    expect(w.findAll('select.mux-tree__age option').map((o) => o.text())).toEqual([
      'All services', 'New services: last hour', 'New services: last 24 hours', 'New services: last 7 days',
      'New services since …', 'Services not seen for 7 days', 'Services not seen for 30 days',
      'Services not seen since …',
    ])
    /* a time is picked for the two "since" only */
    expect(w.find('input.mux-tree__since').exists()).toBe(false)
    expect((w.find('select.mux-tree__age').element as HTMLSelectElement).value).toBe('all')
  })

  it('asks the server for the services made in the last day, and shows them below their muxes - nothing else', async () => {
    const s = server()
    multistream(s)
    const w = await mountTree(s)
    const now = Math.floor(Date.now() / 1000)
    await age(w, 'new-24h')
    const asked = calls('mpegts/service/grid').pop()
    expect(asked?.limit).toBe(5000)
    const f = lastServiceFilter()
    expect(f).toHaveLength(1)
    expect(f[0]).toMatchObject({ type: 'numeric', field: 'created', comparison: 'gt' })
    expect(Math.abs(Number(f[0].value) - (now - 86400))).toBeLessThan(5)
    /* the networks open by themselves: the service found, its mux and network */
    expect(shows(w, 'Das Erste HD')).toBe(true)
    expect(shows(w, '11494H')).toBe(true)
    /* a mux without such a service, a network without one: not shown */
    expect(shows(w, '12226V')).toBe(false)
    expect(shows(w, 'IPTV Automatic Network')).toBe(false)
    /* all again */
    await age(w, 'all')
    await expand(w, 'Astra (4)')
    expect(shows(w, '12226V')).toBe(true)
    expect(shows(w, 'IPTV Automatic Network')).toBe(true)
  })

  it('says so when no service is of the age asked for', async () => {
    const s = server()
    const w = await mountTree(s)
    expect(w.find('.mux-tree__nothing').exists()).toBe(false)
    s.services = []
    await age(w, 'new-1h')
    expect(w.findAll('tbody tr.mux-tree__row')).toHaveLength(0)
    expect(w.find('.mux-tree__nothing').text()).toBe('Nothing matches the filter.')
    await age(w, 'all')
    expect(w.find('.mux-tree__nothing').exists()).toBe(false)
  })

  it('asks for the services not seen for a week by the time they were seen last', async () => {
    const w = await mountTree()
    const now = Math.floor(Date.now() / 1000)
    await age(w, 'old-7d')
    const f = lastServiceFilter()
    expect(f[0]).toMatchObject({ type: 'numeric', field: 'last_seen', comparison: 'lt' })
    expect(Math.abs(Number(f[0].value) - (now - 7 * 86400))).toBeLessThan(5)
  })

  it('asks for the services made since a time picked, at first an hour ago', async () => {
    const w = await mountTree()
    const now = Date.now()
    await age(w, 'new-since')
    const input = w.find('input.mux-tree__since')
    expect(input.attributes('type')).toBe('datetime-local')
    /* (to the minute, local) */
    const picked = Date.parse((input.element as HTMLInputElement).value)
    expect(Math.abs(picked - (now - 3600_000))).toBeLessThan(61_000)
    let f = lastServiceFilter()
    expect(f[0]).toMatchObject({ type: 'numeric', field: 'created', comparison: 'gt', value: Math.floor(picked / 1000) })
    /* another time picked: asked again, with it */
    await input.setValue('2026-11-26T22:15')
    await flushPromises()
    f = lastServiceFilter()
    expect(f[0]).toMatchObject({ field: 'created', comparison: 'gt', value: Math.floor(Date.parse('2026-11-26T22:15') / 1000) })
    /* the time picked stays when the other "since" is chosen */
    await age(w, 'old-since')
    expect((w.find('input.mux-tree__since').element as HTMLInputElement).value).toBe('2026-11-26T22:15')
    expect(lastServiceFilter()[0]).toMatchObject({
      field: 'last_seen', comparison: 'lt', value: Math.floor(Date.parse('2026-11-26T22:15') / 1000),
    })
  })

  it('starts "since" with the time a scan was started here last', async () => {
    const w = await mountTree()
    await expand(w, 'Astra (1)')
    const before = Date.now()
    await rowOf(w, '11494H').find('button.mux-tree__scan').trigger('click')
    await flushPromises()
    await age(w, 'new-since')
    const picked = Date.parse((w.find('input.mux-tree__since').element as HTMLInputElement).value)
    /* (the minute the scan began in) */
    expect(picked).toBeGreaterThan(before - 61_000)
    expect(picked).toBeLessThanOrEqual(Date.now())
  })

  it('shows all while no time is picked', async () => {
    const w = await mountTree()
    await age(w, 'new-since')
    const asked = calls('mpegts/service/grid').length
    await w.find('input.mux-tree__since').setValue('')
    await flushPromises()
    /* no search without a time, and the tree as without the filter */
    expect(shows(w, 'IPTV Automatic Network')).toBe(true)
    expect(w.find('.mux-tree__nothing').exists()).toBe(false)
    expect(calls('mpegts/service/grid').slice(asked).every((c) => !JSON.stringify(c.filter ?? []).includes('created'))).toBe(true)
  })

  it('narrows the services of an age by the text of the filter, in their names', async () => {
    const w = await mountTree()
    await age(w, 'new-7d')
    await typeFilter(w, 'erste')
    /* in the name and in the provider, each with the age */
    const asked = calls('mpegts/service/grid').slice(-2).map((c) => (c.filter as GridFilter[]).map((x) => x.field))
    expect(asked).toEqual([['svcname', 'created'], ['provider', 'created']])
    expect(shows(w, 'Das Erste HD')).toBe(true)
    /* a mux whose name has the text is not shown for that: the filter is one of services now */
    await typeFilter(w, '11494')
    expect(shows(w, '11494H')).toBe(false)
  })
})

/* the IPTV network n2 with what a playlist makes: muxes called by their programme, a service each -
 * and one address with a TS of two services */
function iptv(s: FakeServer) {
  s.networks[1].num_mux = 3
  s.networks[1].num_svc = 4
  s.muxes = s.muxes.filter((m) => m.uuid !== 'i1')
  const mux = (uuid: string, name: string, n: number): Row => ({
    uuid, name, network: 'IPTV Automatic Network', network_uuid: 'n2', stream_kind: 'TS', iptv_muxname: name,
    iptv_respawn: false, num_svc: n, num_chn: 0, scan_state: 0, scan_result: 1, enabled: 1,
  })
  s.muxes.push(mux('i1', 'm3u - 3+ Crime', 1), mux('i2', 'm3u - Radio 1', 1), mux('i3', 'Feed', 2))
  const svc = (uuid: string, name: string, m: string, extra: Row = {}): Row => ({
    uuid, svcname: name, sid: 1, network: 'IPTV Automatic Network', multiplex_uuid: m, enabled: true, channel: [], ...extra,
  })
  s.services.push(
    svc('p1', '3+ Crime', 'i1', { kind: 'Unknown', dvb_servicetype: 0 }),
    svc('p2', 'Radio Eins', 'i2', { kind: 'Radio', dvb_servicetype: 2, streams: 'AAC' }),
    svc('p3', 'Feed A', 'i3', { sid: 101, kind: 'HDTV', dvb_servicetype: 0x19 }),
    svc('p4', 'Feed B', 'i3', { sid: 102, kind: 'SDTV', dvb_servicetype: 1 }),
  )
}

describe('DvbMuxTreeView IPTV muxes', () => {
  it('shows an IPTV mux with one service as one row: the type and the SID of the service, nothing to expand', async () => {
    const s = server()
    iptv(s)
    const w = await mountTree(s)
    await expand(w, 'IPTV Automatic Network (3)')
    /* the services of the network load for it */
    expect(calls('mpegts/service/grid').length).toBeGreaterThan(0)
    const row = rowOf(w, 'm3u - 3+ Crime')
    expect(row.find('button.mux-tree__toggle').exists()).toBe(false)
    /* (the mux is called by its programme: the name of the service is not said again) */
    expect(row.find('.mux-tree__name').text()).toBe('m3u - 3+ Crime')
    expect(row.find('.mux-tree__called').exists()).toBe(false)
    expect(row.find('.mux-tree__sid').text()).toBe('1')
    /* never played: what it is is not known */
    expect(row.find('.mux-tree__type').text()).toBe('Unknown')
    expect(row.find('.mux-tree__type').attributes('title')).toContain('Its streams were never read')
    expect(rowTexts(w).filter((r) => r.includes('3+ Crime'))).toHaveLength(1)
    /* the row is the mux, Play plays the service, Info shows its streams */
    spies.openPlay.mockClear()
    await row.find('button.mux-tree__play').trigger('click')
    expect(spies.openPlay).toHaveBeenLastCalledWith(`stream/service/p1?title=${encodeURIComponent('3+ Crime')}`)
    expect(row.find('button.mux-tree__info-btn').exists()).toBe(true)
    expect(row.find('button.mux-tree__scan').exists()).toBe(true)
  })

  it('maps and edits the service of a mux shown as one row with it', async () => {
    const s = server()
    iptv(s)
    const w = await mountTree(s)
    await expand(w, 'IPTV Automatic Network (3)')
    expect(stubs.toolbarAction('edit-services').disabled).toBe(true)
    await rowOf(w, 'm3u - 3+ Crime').trigger('click')
    await rowOf(w, 'm3u - Radio 1').trigger('click', { ctrlKey: true })
    expect(stubs.toolbarAction('map-services').label).toBe('Map 2 services')
    await stubs.toolbarAction('map-services').onClick?.()
    await flushPromises()
    expect(stubs.captured.mapper).toMatchObject({ mapAll: false, preselect: { services: ['p1', 'p2'] } })
    const edit = stubs.toolbarAction('edit-services')
    expect(edit.label).toBe('Edit 2 services')
    await edit.onClick?.()
    await flushPromises()
    expect(stubs.captured.editor.uuids).toEqual(['p1', 'p2'])
    expect(editor(w).attrs.title).toBe('Edit 2 services')
  })

  it('shows the CA systems of the service of a mux shown as one row with it', async () => {
    const s = server()
    iptv(s)
    Object.assign(s.services.find((x) => x.uuid === 'p1') as Row, { encrypted: true, caid: '1830:000000' })
    const w = await mountTree(s)
    await expand(w, 'IPTV Automatic Network (3)')
    const ca = rowOf(w, 'm3u - 3+ Crime').find('.mux-tree__ca')
    expect(ca.text()).toBe('1830')
    expect(ca.find('.mux-tree__lock').exists()).toBe(true)
    expect(ca.attributes('title')).toBe('SID 1 — encrypted: 1830:000000')
  })

  it('says the name of the service where the mux is called otherwise, and what the service is', async () => {
    const s = server()
    iptv(s)
    const w = await mountTree(s)
    await expand(w, 'IPTV Automatic Network (3)')
    const row = rowOf(w, 'm3u - Radio 1')
    expect(row.find('.mux-tree__called').text()).toBe('Radio Eins')
    expect(row.find('.mux-tree__type').text()).toBe('Radio')
  })

  it('shows the services of an address with several below it, as of any mux', async () => {
    const s = server()
    iptv(s)
    const w = await mountTree(s)
    await expand(w, 'IPTV Automatic Network (3)')
    const row = rowOf(w, 'Feed')
    expect(row.find('button.mux-tree__toggle').exists()).toBe(true)
    expect(row.find('.mux-tree__type').text()).toBe('TS')
    expect(row.find('.mux-tree__sid').text()).toBe('')
    await expand(w, 'Feed')
    expect(rowOf(w, 'Feed A').attributes('aria-level')).toBe('4')
    expect(rowOf(w, 'Feed B').find('.mux-tree__sid').text()).toBe('102')
  })
})

describe('DvbMuxTreeView scan result of a carrier', () => {
  it('tells a carrier that was locked on but not read from one that was not found, and from one that is fine', async () => {
    const s = server()
    multistream(s)
    /* locked, the scan failed; no lock; scanned with success */
    Object.assign(muxOf(s, 't1a'), { scan_result: 2, scan_lock: 2 })
    Object.assign(muxOf(s, 't1'), { scan_result: 2, scan_lock: 1 })
    Object.assign(muxOf(s, 'm1'), { scan_result: 1, scan_lock: 2 })
    const w = await mountTree(s)
    await expand(w, 'Astra (4)')
    expect(rowOf(w, 'ISI 3').text()).toContain('LOCKED')
    expect(rowOf(w, 'ISI 3').text()).not.toContain('FAIL')
    expect(rowOf(w, '12226V').text()).toContain('FAIL')
    expect(rowOf(w, '12226V').text()).not.toContain('LOCKED')
    expect(rowOf(w, '11494H').text()).toContain('OK')
    expect(rowOf(w, '11494H').text()).not.toContain('LOCKED')
    expect(String(calls('mpegts/mux/grid')[0].list).split(',')).toContain('scan_lock')
    /* "Scan failed" of the filter has both */
    await w.find('select.mux-tree__select').setValue('failed')
    await flushPromises()
    expect(shows(w, 'ISI 3')).toBe(true)
    expect(shows(w, '12226V')).toBe(true)
    expect(shows(w, '11494H')).toBe(false)
  })

  it('shows the SNR, the signal strength and the lock of the last scan as columns of the muxes', async () => {
    const s = server()
    Object.assign(muxOf(s, 'm1'), {
      scan_lock: 2, scan_snr: 12345, scan_snr_scale: 2, scan_signal: -42300, scan_signal_scale: 2,
    })
    localStorage.setItem(
      'tvh-grid:mux-tree:columns',
      JSON.stringify({ view: 'custom', custom: { hidden: [], fields: ['scan_snr', 'scan_signal', 'scan_lock'] } }),
    )
    const w = await mountTree(s)
    await expand(w, 'Astra (1)')
    expect(fieldCells(w, '11494H')).toEqual(['12.3 dB', '-42.3 dBm', 'Yes'])
    /* the values come with their scales */
    expect(String(calls('mpegts/mux/grid')[0].list).split(',')).toEqual(
      expect.arrayContaining(['scan_snr', 'scan_snr_scale', 'scan_signal', 'scan_signal_scale', 'scan_lock']),
    )
  })
})

describe('DvbMuxTreeView what a grid had for a row', () => {
  it('enables and disables a network by its "On" box', async () => {
    const s = server()
    const w = await mountTree(s)
    const box = () => rowOf(w, 'Astra (1)').find('td.mux-tree__select-cell:not(:first-child) input')
    expect((box().element as HTMLInputElement).checked).toBe(true)
    await box().trigger('click')
    await flushPromises()
    expect(calls('idnode/save').map((c) => JSON.parse(String(c.node)))).toEqual([{ uuid: 'n1', enabled: false }])
    expect((box().element as HTMLInputElement).checked).toBe(false)
    /* a disabled network scans nothing: its scan button says so */
    expect(rowOf(w, 'Astra (1)').find('button.mux-tree__scan').attributes('disabled')).toBeDefined()
  })

  it('shows the streams of a service by the Info button of its row', async () => {
    const w = await mountTree()
    await expand(w, 'Astra (1)')
    await expand(w, '11494H')
    expect(w.find('.info-stub').exists()).toBe(false)
    expect(rowOf(w, '11494H').find('button.mux-tree__info-btn').exists()).toBe(false)
    await rowOf(w, 'Das Erste HD').find('button.mux-tree__info-btn').trigger('click')
    expect(w.find('.info-stub').text()).toBe('s1')
    /* a click on it selects nothing */
    expect(w.findAll('tr.mux-tree__row--selected')).toHaveLength(0)
  })

  it('shows the streams of the service of a station by the Info button of its row', async () => {
    const s = server()
    sdrRadio(s)
    const w = await mountTree(s)
    await expand(w, 'Radio (3)')
    await rowOf(w, 'OE 3').find('button.mux-tree__info-btn').trigger('click')
    expect(w.find('.info-stub').text()).toBe('sf1')
    /* a station no service was read of has nothing to show */
    expect(rowOf(w, '89.2 MHz').find('button.mux-tree__info-btn').exists()).toBe(false)
  })
})

describe('DvbMuxTreeView columns', () => {
  it('shows the tuning and the provider network of a transponder in its row', async () => {
    const w = await mountTree()
    await expand(w, 'Astra (1)')
    const row = rowOf(w, '11494H')
    expect(row.find('.mux-tree__tuning').text()).toBe('DVB-S2 · 8PSK 2/3 · SR 22000')
    expect(row.find('.mux-tree__provider').text()).toBe('ASTRA 1')
    expect(row.text()).toContain('OK')
    expect(String(calls('mpegts/mux/grid')[0].list).split(',')).toEqual(
      expect.arrayContaining(['delsys', 'symbolrate', 'scan_state', 'scan_result', 'num_svc', 'enabled']),
    )
  })

  it('adds the services and channels of the input streams to those of their transponder', async () => {
    const s = server()
    multistream(s)
    const w = await mountTree(s)
    await expand(w, 'Astra (4)')
    const cells = rowOf(w, '12226V').findAll('td.mux-tree__num')
    expect(cells.map((c) => c.text())).toEqual(['31', '3'])
    expect(cells[0].attributes('title')).toBe('0 own + 31 in sub-muxes')
    /* one of the two input streams scanned with success */
    /* (the results of its sub-muxes are in their rows, not counted in its own) */
    expect(rowOf(w, '12226V').text()).not.toContain('1/2')
    expect(rowOf(w, 'ISI 3').text()).toContain('FAIL')
  })

  it('says what is queued, scanning, in the idle scan queue or not enabled', async () => {
    const s = server()
    multistream(s)
    s.muxes[0].scan_state = 2
    s.muxes[2].scan_state = 1
    s.muxes[3].scan_state = 3
    s.muxes[4].enabled = 0
    const w = await mountTree(s)
    await expand(w, 'Astra (4)')
    expect(rowOf(w, '11494H').text()).toContain('idle queue')
    expect(rowOf(w, '12226V').text()).toContain('queued')
    expect(rowOf(w, 'ISI 14').text()).toContain('scanning…')
    expect(rowOf(w, 'ISI 3').text()).toContain('disabled')
    expect(rowOf(w, 'ISI 3').classes()).toContain('mux-tree__row--off')
  })
})

/* rename network n1 (in its mux and service rows too) */
function renameAstra(s: FakeServer, name: string | undefined) {
  if (name === undefined) delete s.networks[0].networkname
  else s.networks[0].networkname = name
  const shown = name || 'unknown'
  for (const m of s.muxes) if (m.network_uuid === 'n1') m.network = shown
  for (const x of s.services) if (x.multiplex_uuid === 'm1') x.network = shown
}

describe('DvbMuxTreeView services', () => {
  it('shows the services of a mux below it, with type, SID, CA systems and what the PMT lists', async () => {
    const s = server()
    s.services[0].encrypted = true
    s.services[0].caid = '1830:000000,1843:000000'
    s.services[0].streams = 'H264, AC3 ger, TELETEXT'
    s.services.push({ uuid: 's2', svcname: 'Free HD', sid: 11110, network: 'Astra', multiplex_uuid: 'm1', enabled: true })
    const w = await mountTree(s)
    await expand(w, 'Astra (1)')
    await expand(w, '11494H')
    const row = rowOf(w, 'Das Erste HD')
    expect(row.text()).toContain('HD TV')
    /* the SID and the CA systems in columns of their own, nothing under Address */
    expect(row.find('.mux-tree__sid').text()).toBe('10301')
    expect(row.find('.mux-tree__ca').text()).toBe('1830, 1843')
    expect(row.find('.mux-tree__ca .mux-tree__lock').exists()).toBe(true)
    /* a service has no address: its name and provider have the room of that column */
    expect(row.find('.mux-tree__address').exists()).toBe(false)
    expect(row.find('.mux-tree__name').attributes('colspan')).toBe('2')
    /* what its PMT lists: not in the row, in the titles of its name and its type */
    expect(row.find('.mux-tree__info').exists()).toBe(false)
    expect(row.text()).not.toContain('AC3')
    expect(row.find('.mux-tree__name').attributes('title')).toBe('What its PMT lists: H264, AC3 ger, TELETEXT')
    expect(row.find('.mux-tree__type').text()).toBe('HD TV')
    expect(row.find('.mux-tree__type').attributes('title')).toBe(
      'By its SDT: HD TV — its PMT lists: H264, AC3 ger, TELETEXT',
    )
    const free = rowOf(w, 'Free HD')
    expect(free.find('.mux-tree__sid').text()).toBe('11110')
    expect(free.find('.mux-tree__ca').text()).toBe('')
    expect(free.find('.mux-tree__lock').exists()).toBe(false)
    expect(free.find('.mux-tree__name').attributes('title')).toBeUndefined()
  })

  it('calls a service television only with video and radio only with audio, as the server takes it', async () => {
    const s = server()
    /* its SDT says radio, its PMT lists data only: the server takes it as Other */
    s.services.push(
      { uuid: 's2', svcname: 'DATA RDS', sid: 48, network: 'Astra', multiplex_uuid: 'm1', enabled: true,
        dvb_servicetype: 0x02, kind: 'Other', streams: 'PES private data (0x06)' },
      { uuid: 's3', svcname: 'NRJ', sid: 21, network: 'Astra', multiplex_uuid: 'm1', enabled: true,
        dvb_servicetype: 0x02, kind: 'Radio', streams: 'MPEG2AUDIO fre' },
      /* a type that claims neither stays what it is */
      { uuid: 's4', svcname: 'Carousel', sid: 90, network: 'Astra', multiplex_uuid: 'm1', enabled: true,
        dvb_servicetype: 0x0c, kind: 'Other', streams: 'DSM-CC (0x0B)' },
    )
    const w = await mountTree(s)
    await expand(w, 'Astra (1)')
    await expand(w, '11494H')
    const data = rowOf(w, 'DATA RDS').find('.mux-tree__type')
    expect(data.text()).toBe('Other')
    expect(data.attributes('title')).toBe('By its SDT: Radio — its PMT lists: PES private data (0x06)')
    expect(rowOf(w, 'NRJ').find('.mux-tree__type').text()).toBe('Radio')
    expect(rowOf(w, 'Carousel').find('.mux-tree__type').text()).toBe('DSM-CC')
    const svcList = String(calls('mpegts/service/grid')[0].list).split(',')
    expect(svcList).toEqual(expect.arrayContaining(['svcname', 'sid', 'multiplex_uuid', 'network', 'streams']))
    /* a field of fork main that ng's services do not have */
    expect(svcList).not.toContain('source')
  })

  it('shows the services of a mux with sub-muxes after them, on the same level', async () => {
    const s = server()
    multistream(s)
    s.muxes[2].num_svc = 1
    s.services.push({ uuid: 's2', svcname: 'Stray', sid: 7, network: 'Astra', multiplex_uuid: 't1', enabled: true })
    const w = await mountTree(s)
    await expand(w, 'Astra (4)')
    const texts = rowTexts(w)
    const i = texts.findIndex((r) => r.startsWith('12226V'))
    expect(texts.slice(i + 1, i + 4).map((r) => /^(ISI|Stray)/.exec(r)?.[0])).toEqual(['ISI', 'ISI', 'Stray'])
    expect(rowOf(w, 'Stray').attributes('aria-level')).toBe(rowOf(w, 'ISI 14').attributes('aria-level'))
    expect(shows(w, 'Services (')).toBe(false)
    /* and closes with its mux */
    await expand(w, '12226V')
    expect(shows(w, 'Stray')).toBe(false)
  })

  it('shows the disabled services after the enabled ones, marked', async () => {
    const s = server()
    s.services.push(
      { uuid: 'sa', svcname: 'Arte', sid: 2, network: 'Astra', multiplex_uuid: 'm1', enabled: false },
      { uuid: 'sz', svcname: 'ZDF', sid: 3, network: 'Astra', multiplex_uuid: 'm1', enabled: true },
    )
    s.muxes[0].num_svc = 3
    const w = await mountTree(s)
    await expand(w, 'Astra (1)')
    await expand(w, '11494H')
    const texts = rowTexts(w)
    const i = texts.findIndex((r) => r.startsWith('11494H'))
    expect(texts[i + 1]).toMatch(/^Das Erste HD/)
    expect(texts[i + 2]).toMatch(/^ZDF/)
    expect(texts[i + 3]).toMatch(/^Arte/)
    expect(rowOf(w, 'Arte').classes()).toContain('mux-tree__row--off')
    expect(rowOf(w, 'Arte').text()).toContain('disabled')
  })

  it('opens a mux with sub-muxes for a service the name search finds, the service right below it', async () => {
    const s = server()
    multistream(s)
    s.muxes[2].num_svc = 1
    s.services.push({ uuid: 's2', svcname: 'Stray', sid: 7, network: 'Astra', multiplex_uuid: 't1', enabled: true })
    const w = await mountTree(s)
    await searchServiceNames(w, 'stray')
    const texts = rowTexts(w)
    expect(texts).toHaveLength(4)
    expect(texts[0]).toMatch(/^DVB/)
    expect(texts[1]).toMatch(/^Astra/)
    expect(texts[2]).toMatch(/^12226V/)
    expect(texts[3]).toMatch(/^Stray/)
    expect(rowOf(w, 'Stray').attributes('aria-level')).toBe('4')
  })

  it('finds the services of a network with ( ) in its name', async () => {
    const s = server()
    renameAstra(s, 'Astra 1 (19.2E)')
    const w = await mountTree(s)
    await expand(w, 'Astra 1 (19.2E)')
    await expand(w, '11494H')
    expect(shows(w, 'Das Erste HD')).toBe(true)
    expect(calls('mpegts/service/grid')[0].filter).toEqual([
      { type: 'string', field: 'network', value: '^Astra 1 \\(19\\.2E\\)$' },
    ])
  })

  it('loads a network without a name, its services by the name the server gives it', async () => {
    const s = server()
    renameAstra(s, undefined)
    const w = await mountTree(s)
    await expand(w, 'n1')
    await expand(w, '11494H')
    expect(shows(w, 'Das Erste HD')).toBe(true)
    expect(calls('mpegts/service/grid')[0].filter).toEqual([{ type: 'string', field: 'network', value: '^unknown$' }])
  })

  it('keeps out the services of another network the name filter finds', async () => {
    const s = server()
    s.networks.push({ uuid: 'n3', networkname: 'ASTRA', num_mux: 1, num_svc: 1, num_chn: 0 })
    s.muxes.push({
      uuid: 'm3', name: '10744H', network: 'ASTRA', network_uuid: 'n3',
      num_svc: 1, num_chn: 0, scan_state: 0, enabled: 1,
    })
    s.services.push({ uuid: 's3', svcname: 'Other', sid: 1, network: 'ASTRA', multiplex_uuid: 'm3', enabled: true })
    s.muxes[0].num_svc = 2
    const w = await mountTree(s)
    await expand(w, 'ASTRA (1)')
    await expand(w, 'Astra (1)')
    await expand(w, '11494H')
    expect(shows(w, 'Das Erste HD')).toBe(true)
    expect(shows(w, 'Other')).toBe(false)
  })
})

/* the answers of the mux grid wait until released, one by one */
function holdMuxGrid(s: FakeServer) {
  const held: Array<() => void> = []
  s.gate = (ep) => (ep === 'mpegts/mux/grid' ? new Promise<void>((r) => held.push(r)) : undefined)
  return {
    release: () => held.shift()?.(),
    stop: () => {
      s.gate = undefined
      while (held.length) held.shift()?.()
    },
  }
}

describe('DvbMuxTreeView Reload', () => {
  it('keeps the open rows and loads their muxes again', async () => {
    const s = server()
    const w = await mountTree(s)
    await expand(w, 'Astra (1)')
    const before = calls('mpegts/mux/grid').length
    s.muxes[0].name = '11495H'
    await button(w, 'Reload').trigger('click')
    await flushPromises()
    expect(calls('mpegts/mux/grid')).toHaveLength(before + 1)
    expect(shows(w, '11495H')).toBe(true)
  })

  it('loads a network once at a time, the later state wins', async () => {
    const s = server()
    const w = await mountTree(s)
    await expand(w, 'Astra (1)')
    const before = calls('mpegts/mux/grid').length
    const gate = holdMuxGrid(s)
    await button(w, 'Reload').trigger('click')
    await flushPromises()
    await button(w, 'Reload').trigger('click')
    await flushPromises()
    /* the second load waits for the first */
    expect(calls('mpegts/mux/grid')).toHaveLength(before + 1)
    s.muxes[0].name = '11495H'
    gate.release()
    await flushPromises()
    expect(calls('mpegts/mux/grid')).toHaveLength(before + 2)
    gate.stop()
    await flushPromises()
    expect(shows(w, '11495H')).toBe(true)
  })

  it('keeps the services of an open mux and loads them again', async () => {
    const w = await mountTree()
    await expand(w, 'Astra (1)')
    await expand(w, '11494H')
    expect(shows(w, 'Das Erste HD')).toBe(true)
    const before = calls('mpegts/service/grid').length
    await button(w, 'Reload').trigger('click')
    await flushPromises()
    expect(calls('mpegts/service/grid')).toHaveLength(before + 1)
    expect(shows(w, 'Das Erste HD')).toBe(true)
    expect(w.text()).not.toContain('Loading…')
  })

  it('loads the services again that failed to load', async () => {
    const s = server()
    const w = await mountTree(s)
    await expand(w, 'Astra (1)')
    s.gate = (ep) => (ep === 'mpegts/service/grid' ? Promise.reject(new Error('busy')) : undefined)
    await expand(w, '11494H')
    expect(w.text()).toContain('Loading…')
    s.gate = undefined
    await button(w, 'Reload').trigger('click')
    await flushPromises()
    expect(shows(w, 'Das Erste HD')).toBe(true)
  })
})

describe('DvbMuxTreeView services load once', () => {
  it('loads the services of a network once when a mux of it opens', async () => {
    const s = server()
    const w = await mountTree(s)
    await expand(w, 'Astra (1)')
    const before = calls('mpegts/service/grid').length
    await expand(w, '11494H')
    expect(calls('mpegts/service/grid')).toHaveLength(before + 1)
    expect(shows(w, 'Das Erste HD')).toBe(true)
  })

  it('loads them once though a second mux of it opens while they load', async () => {
    const s = server()
    multistream(s)
    s.muxes.push({ ...server().muxes[0], uuid: 'm2', name: '11523H', network_uuid: 'n1', frequency: 11523000 })
    s.networks[0].num_mux = 5
    const w = await mountTree(s)
    await expand(w, 'Astra (5)')
    let release: () => void = () => {}
    const held = new Promise<void>((r) => (release = r))
    s.gate = (ep) => (ep === 'mpegts/service/grid' ? held : undefined)
    const before = calls('mpegts/service/grid').length
    await expand(w, '11494H')
    await expand(w, '11523H')
    release()
    await flushPromises()
    expect(calls('mpegts/service/grid')).toHaveLength(before + 1)
  })
})

describe('DvbMuxTreeView windowing', () => {
  /* a network of 300 transponders, a view 360 px high of rows 36 px high */
  async function mountTall() {
    const s = server()
    s.muxes = s.muxes.filter((m) => m.network_uuid !== 'n1')
    for (let i = 0; i < 300; i++)
      s.muxes.push({
        ...server().muxes[0], uuid: `t${i}`, name: `${10700 + i}H`, frequency: (10700 + i) * 1000, num_svc: 0,
      })
    s.networks[0].num_mux = 300
    const w = await mountTree(s)
    const el = w.find('.mux-tree__scroll').element as HTMLElement
    Object.defineProperty(el, 'clientHeight', { value: 360, configurable: true })
    await expand(w, 'Astra (300)')
    return { w, el }
  }

  it('renders the rows in view and some around them only', async () => {
    const { w, el } = await mountTall()
    const rows = () => w.findAll('tbody tr.mux-tree__row')
    expect(rows().length).toBeLessThan(40)
    el.scrollTop = 36 * 200
    await w.find('.mux-tree__scroll').trigger('scroll')
    expect(rows().some((r) => r.text().includes('10900H'))).toBe(true)
    expect(rows().some((r) => r.text().includes('10710H'))).toBe(false)
  })

  it('renders nothing again for a scroll within a row', async () => {
    const { w, el } = await mountTall()
    /* (within row 100 at the top, row 110 at the bottom) */
    el.scrollTop = 36 * 100 + 1
    await w.find('.mux-tree__scroll').trigger('scroll')
    /* (every update of the view measures the rows again) */
    const measured = vi.spyOn(el, 'querySelector')
    el.scrollTop = 36 * 100 + 20
    await w.find('.mux-tree__scroll').trigger('scroll')
    await flushPromises()
    expect(measured).not.toHaveBeenCalled()
    el.scrollTop = 36 * 102
    await w.find('.mux-tree__scroll').trigger('scroll')
    await flushPromises()
    expect(measured).toHaveBeenCalled()
  })
})

describe('DvbMuxTreeView networks that go', () => {
  it('drops what was loaded of a network deleted in another window', async () => {
    const s = server()
    const w = await mountTree(s)
    await button(w, 'Expand all').trigger('click')
    await flushPromises()
    expect(w.find('.mux-tree__count').text()).toContain('2 networks, 2 muxes loaded')
    s.networks = s.networks.filter((n) => n.uuid !== 'n1')
    s.muxes = s.muxes.filter((m) => m.network_uuid !== 'n1')
    await notify('mpegts_network', { delete: ['n1'] })
    expect(shows(w, 'Astra')).toBe(false)
    expect(w.find('.mux-tree__count').text()).toContain('1 network, 1 mux loaded')
  })

  it('does not put back the muxes of a network that went while they loaded', async () => {
    const s = server()
    const w = await mountTree(s)
    const gate = holdMuxGrid(s)
    await rowOf(w, 'Astra (1)').find('button.mux-tree__toggle').trigger('click')
    await flushPromises()
    s.networks = s.networks.filter((n) => n.uuid !== 'n1')
    await notify('mpegts_network', { delete: ['n1'] })
    gate.stop()
    await flushPromises()
    expect(w.find('.mux-tree__count').text()).toContain('0 muxes loaded')
  })

  it('no longer says the failed load of a network closed since, after Reload', async () => {
    const s = server()
    const w = await mountTree(s)
    s.gate = (ep) => (ep === 'mpegts/mux/grid' ? Promise.reject(new Error('busy')) : undefined)
    await expand(w, 'Astra (1)')
    expect(w.find('.mux-tree__error').text()).toBe('Failed to load: busy')
    await expand(w, 'Astra (1)')
    s.gate = undefined
    await button(w, 'Reload').trigger('click')
    await flushPromises()
    expect(w.find('.mux-tree__error').exists()).toBe(false)
  })
})

describe('DvbMuxTreeView load errors', () => {
  it('shows a failed load until that load succeeds', async () => {
    const s = server()
    const w = await mountTree(s)
    s.gate = (ep) => (ep === 'mpegts/mux/grid' ? Promise.reject(new Error('busy')) : undefined)
    await expand(w, 'Astra (1)')
    expect(w.find('.mux-tree__error').text()).toBe('Failed to load: busy')
    /* the networks load fine: the error of the muxes stays */
    vi.useFakeTimers({ toFake: ['setTimeout', 'clearTimeout'] })
    try {
      fireComet('mpegts_network', { change: ['n1'] })
      await vi.advanceTimersByTimeAsync(1500)
    } finally {
      vi.useRealTimers()
    }
    await flushPromises()
    expect(w.find('.mux-tree__error').exists()).toBe(true)
    s.gate = undefined
    await button(w, 'Reload').trigger('click')
    await flushPromises()
    expect(w.find('.mux-tree__error').exists()).toBe(false)
    expect(shows(w, '11494H')).toBe(true)
  })
})

async function typeFilter(w: Wrapper, text: string) {
  await w.find('.mux-tree__search input').setValue(text)
  /* the filter waits 250 ms for the typing to end */
  await new Promise((r) => setTimeout(r, 300))
  await flushPromises()
}

describe('DvbMuxTreeView filter', () => {
  it('finds a mux in a network that was not open, and shows only what matches', async () => {
    const s = server()
    multistream(s)
    const w = await mountTree(s)
    await typeFilter(w, 'isi 14')
    expect(shows(w, 'ISI 14')).toBe(true)
    expect(shows(w, '12226V')).toBe(true)
    expect(shows(w, 'ISI 3')).toBe(false)
    expect(shows(w, '11494H')).toBe(false)
    expect(shows(w, 'IPTV Automatic Network')).toBe(false)
  })

  it('closes a row the filter opened', async () => {
    const w = await mountTree()
    await typeFilter(w, '11494')
    expect(shows(w, '11494H')).toBe(true)
    await expand(w, 'Astra (1)')
    expect(shows(w, '11494H')).toBe(false)
    await expand(w, 'Astra (1)')
    expect(shows(w, '11494H')).toBe(true)
  })

  it('shows the muxes whose scan failed, or the disabled ones', async () => {
    const s = server()
    multistream(s)
    s.muxes[1].enabled = 0
    const w = await mountTree(s)
    await w.find('select.mux-tree__select').setValue('failed')
    await flushPromises()
    expect(shows(w, 'ISI 3')).toBe(true)
    expect(shows(w, 'ISI 14')).toBe(false)
    expect(shows(w, 'Channel One')).toBe(false)
    await w.find('select.mux-tree__select').setValue('disabled')
    await flushPromises()
    expect(shows(w, 'Channel One')).toBe(true)
    expect(shows(w, 'ISI 3')).toBe(false)
  })

  it('searches the networks that load after the filter was set', async () => {
    const s = server()
    let answer = () => {}
    s.gate = (ep) => (ep === 'mpegts/network/grid' ? new Promise<void>((r) => (answer = r)) : undefined)
    const w = await mountTree(s)
    await typeFilter(w, '11494')
    s.gate = undefined
    answer()
    await flushPromises()
    expect(shows(w, '11494H')).toBe(true)
    expect(w.find('.mux-tree__nothing').exists()).toBe(false)
  })

  it('also searches a network that gets its first mux while the filter is set', async () => {
    const s = server()
    const first = s.muxes.shift() as Row
    s.networks[0].num_mux = 0
    const w = await mountTree(s)
    await typeFilter(w, '11494')
    expect(w.find('.mux-tree__nothing').exists()).toBe(true)
    s.muxes.push(first)
    s.networks[0].num_mux = 1
    await notify('mpegts_network', { change: ['n1'] })
    expect(shows(w, '11494H')).toBe(true)
  })

  it('does not try a network that failed to load again before Reload', async () => {
    const s = server()
    const w = await mountTree(s)
    s.gate = (ep) => (ep === 'mpegts/mux/grid' ? Promise.reject(new Error('timeout')) : undefined)
    await typeFilter(w, '11494')
    const before = calls('mpegts/mux/grid').length
    await notify('mpegts_network', { change: ['n1'] })
    expect(calls('mpegts/mux/grid')).toHaveLength(before)
    s.gate = undefined
    await button(w, 'Reload').trigger('click')
    await flushPromises()
    expect(shows(w, '11494H')).toBe(true)
  })

  it('shows only the transponders with sub-muxes', async () => {
    const s = server()
    multistream(s)
    const w = await mountTree(s)
    await expand(w, 'Astra (4)')
    expect(shows(w, '11494H')).toBe(true)
    const boxes = w.findAll('label.mux-tree__check input')
    await boxes[boxes.length - 1].setValue(true)
    expect(shows(w, '11494H')).toBe(false)
    expect(shows(w, '12226V')).toBe(true)
  })
})

/* n more transponders in network n1, one service each */
function manyMuxes(s: FakeServer, n: number) {
  for (let j = 0; j < n; j++) {
    s.muxes.push({
      uuid: `x${j}`, name: `${10700 + j}V`, network: 'Astra', network_uuid: 'n1',
      num_svc: 1, num_chn: 0, scan_state: 0, scan_result: 1, enabled: 1,
    })
    s.services.push({ uuid: `y${j}`, svcname: `Radio ${j}`, sid: j + 1, network: 'Astra', multiplex_uuid: `x${j}` })
  }
  s.networks[0].num_mux = n + 1
}

async function searchServiceNames(w: Wrapper, text: string) {
  await w.find('label.mux-tree__check input').setValue(true)
  await typeFilter(w, text)
}

describe('DvbMuxTreeView search in the service names', () => {
  it('searches the names and the providers of the services on the server, and shows the first matches', async () => {
    const s = server()
    manyMuxes(s, 600)
    const w = await mountTree(s)
    await searchServiceNames(w, 'radio')
    /* one request for the text in the name, one for it in the provider - no services of whole
     * networks for it */
    const search = calls('mpegts/service/grid')
    expect(search.map((c) => c.filter)).toEqual([
      [{ type: 'string', field: 'svcname', value: 'radio' }],
      [{ type: 'string', field: 'provider', value: 'radio' }],
    ])
    expect(search.map((c) => c.limit)).toEqual([500, 500])
    expect(w.find('.mux-tree__hits').text()).toContain('500')
    expect(w.find('.mux-tree__hits').text()).toContain('600')
    expect(shows(w, 'Radio 0')).toBe(true)
  })

  it('finds a service by its provider, and shows one found by name and provider once', async () => {
    const s = server()
    s.services[0].provider = 'ARD'
    s.services.push(
      { uuid: 's8', svcname: 'ARD alpha', sid: 8, provider: 'ARD', network: 'Astra', multiplex_uuid: 'm1' },
      { uuid: 's9', svcname: 'ZDF HD', sid: 9, provider: 'ZDFvision', network: 'Astra', multiplex_uuid: 'm1' },
    )
    s.muxes[0].num_svc = 3
    const w = await mountTree(s)
    await searchServiceNames(w, 'ard')
    /* by its provider alone; by both */
    expect(shows(w, 'Das Erste HD')).toBe(true)
    expect(rowTexts(w).filter((r) => r.includes('ARD alpha'))).toHaveLength(1)
    expect(shows(w, 'ZDF HD')).toBe(false)
    expect(w.find('.mux-tree__hits').exists()).toBe(false)
  })

  it('sends the text as it was typed and compares it in lower case locally', async () => {
    const s = server()
    s.muxes[0].pnetwork_name = 'ÖRF-Netz'
    s.services.push({ uuid: 's9', svcname: 'Österreich 1', sid: 9, network: 'Astra', multiplex_uuid: 'm1' })
    s.muxes[0].num_svc = 2
    const w = await mountTree(s)
    await searchServiceNames(w, 'Österr')
    expect(calls('mpegts/service/grid').map((c) => (c.filter as Array<{ value: string }>)[0].value)).toEqual([
      'Österr',
      'Österr',
    ])
    expect(shows(w, 'Österreich 1')).toBe(true)
    await typeFilter(w, 'öRF')
    expect(shows(w, '11494H')).toBe(true)
  })

  /* the requests for services wait until release() */
  function holdServices(s: FakeServer) {
    const held: Array<() => void> = []
    s.gate = (ep) => (ep === 'mpegts/service/grid' ? new Promise<void>((r) => held.push(r)) : undefined)
    return async () => {
      s.gate = undefined
      while (held.length) held.shift()?.()
      await flushPromises()
    }
  }

  it('hides the services of the previous search while another one is running', async () => {
    const s = server()
    manyMuxes(s, 3)
    const w = await mountTree(s)
    await searchServiceNames(w, 'radio 1')
    expect(shows(w, 'Radio 1')).toBe(true)
    expect(w.find('.mux-tree__searching').exists()).toBe(false)
    const release = holdServices(s)
    await typeFilter(w, 'radio 2')
    expect(shows(w, 'Radio 1')).toBe(false)
    /* it does not claim that nothing matches before this is known */
    expect(w.find('.mux-tree__searching').text()).toBe('Searching…')
    expect(w.find('.mux-tree__nothing').exists()).toBe(false)
    await release()
    expect(shows(w, 'Radio 2')).toBe(true)
    expect(w.find('.mux-tree__searching').exists()).toBe(false)
  })

  it('hides the services of the previous search after a failed one', async () => {
    const s = server()
    manyMuxes(s, 3)
    const w = await mountTree(s)
    await searchServiceNames(w, 'radio 1')
    s.gate = (ep) => (ep === 'mpegts/service/grid' ? Promise.reject(new Error('timeout')) : undefined)
    await typeFilter(w, 'radio 2')
    expect(shows(w, 'Radio 1')).toBe(false)
    expect(w.find('.mux-tree__searching').exists()).toBe(false)
    expect(w.find('.mux-tree__error').text()).toContain('timeout')
  })

  it('keeps found services selected while they are searched for again', async () => {
    const s = server()
    manyMuxes(s, 3)
    const w = await mountTree(s)
    await searchServiceNames(w, 'radio')
    await rowOf(w, 'Radio 1').find('td.mux-tree__select-cell input').trigger('click')
    const release = holdServices(s)
    await typeFilter(w, 'radi')
    await release()
    expect(shows(w, 'Radio 1')).toBe(true)
    expect(w.find('.mux-tree__count').text()).toContain('1 selected')
  })

  it('finds only services of muxes in the selected state', async () => {
    const s = server()
    manyMuxes(s, 3)
    muxOf(s, 'x1').scan_result = 2
    const w = await mountTree(s)
    await searchServiceNames(w, 'radio')
    await w.find('select.mux-tree__select').setValue('failed')
    await flushPromises()
    expect(shows(w, 'Radio 1')).toBe(true)
    expect(shows(w, 'Radio 0')).toBe(false)
    expect(shows(w, 'Radio 2')).toBe(false)
  })

  it('escapes the search text for the server', async () => {
    const s = server()
    s.services.push({ uuid: 's9', svcname: 'ORF 2 (W)', sid: 9, network: 'Astra', multiplex_uuid: 'm1' })
    s.muxes[0].num_svc = 2
    const w = await mountTree(s)
    await searchServiceNames(w, '2 (w')
    expect(shows(w, 'ORF 2 (W)')).toBe(true)
    expect(shows(w, 'Das Erste HD')).toBe(false)
  })
})

/* the editor the view rendered: what it was opened with */
function editor(w: Wrapper) {
  const c = w.findComponent({ name: 'IdnodeEditor' })
  return { attrs: c.vm.$attrs as Record<string, unknown>, emit: (ev: string, ...a: unknown[]) => c.vm.$emit(ev, ...a) }
}

describe('DvbMuxTreeView editor', () => {
  it('opens the editor of a mux, a service and a network by a double click', async () => {
    const w = await mountTree()
    await expand(w, 'Astra (1)')
    await expand(w, '11494H')
    await rowOf(w, '11494H').trigger('dblclick')
    expect(stubs.captured.editor.uuid).toBe('m1')
    expect(editor(w).attrs.title).toBe('Edit Mux')
    await rowOf(w, 'Das Erste HD').trigger('dblclick')
    expect(stubs.captured.editor.uuid).toBe('s1')
    await rowOf(w, 'Astra (1)').trigger('dblclick')
    expect(stubs.captured.editor.uuid).toBe('n1')
  })

  it('loads the network of an edited mux again when the editor closes', async () => {
    const w = await mountTree()
    await expand(w, 'Astra (1)')
    await rowOf(w, '11494H').trigger('dblclick')
    const before = calls('mpegts/mux/grid').length
    editor(w).emit('close')
    await flushPromises()
    expect(stubs.captured.editor.uuid).toBeNull()
    expect(calls('mpegts/mux/grid')).toHaveLength(before + 1)
  })

  it('adds a mux to the network of the row clicked last, and goes on with its editor', async () => {
    const w = await mountTree()
    await rowOf(w, 'Astra (1)').trigger('click')
    await button(w, 'Add').trigger('click')
    expect(editor(w).attrs['create-base']).toBe('mpegts/network')
    expect(editor(w).attrs['parent-scoped']).toMatchObject({
      createEndpoint: 'mpegts/network/mux_create',
      params: { uuid: 'n1' },
    })
    editor(w).emit('created', 'm9')
    await flushPromises()
    expect(stubs.captured.editor.uuid).toBe('m9')
    expect(editor(w).attrs['create-base']).toBeNull()
  })

  it('asks for the network when the row clicked last is of a network deleted since', async () => {
    const s = server()
    const w = await mountTree(s)
    await rowOf(w, 'Astra (1)').trigger('click')
    /* (deleted: the reload after it no longer has it) */
    s.networks.splice(0, 1)
    await button(w, 'Delete').trigger('click')
    await flushPromises()
    expect(calls('idnode/delete')).toHaveLength(1)
    expect(shows(w, 'Astra')).toBe(false)
    const picker = w.findComponent({ name: 'EmptyStub' })
    await button(w, 'Add').trigger('click')
    expect(picker.vm.$attrs.visible).toBe(true)
    expect(editor(w).attrs['parent-scoped']).toBeUndefined()
  })

  it('opens a network whose first mux was made here, though its number of muxes is old', async () => {
    const s = server()
    /* a disabled network: no message of it comes for a new mux */
    s.networks[0] = { ...s.networks[0], enabled: false, num_mux: 0 }
    s.muxes = s.muxes.filter((m) => m.network_uuid !== 'n1')
    const w = await mountTree(s)
    expect(rowOf(w, 'Astra').find('button.mux-tree__toggle').exists()).toBe(false)
    await rowOf(w, 'Astra (0)').trigger('click')
    await button(w, 'Add').trigger('click')
    s.muxes.push({ ...server().muxes[0] })
    editor(w).emit('created', 'm1')
    editor(w).emit('close')
    await flushPromises()
    expect(rowOf(w, 'Astra (1)').find('button.mux-tree__toggle').exists()).toBe(true)
    await expand(w, 'Astra (1)')
    expect(shows(w, '11494H')).toBe(true)
  })

  it('asks for the network when no row was clicked', async () => {
    const w = await mountTree()
    const picker = w.findComponent({ name: 'EmptyStub' })
    expect(picker.vm.$attrs.visible).toBe(false)
    await button(w, 'Add').trigger('click')
    expect(picker.vm.$attrs.visible).toBe(true)
    picker.vm.$emit('pick', 'n2', 'IPTV Automatic Network')
    await flushPromises()
    expect(editor(w).attrs['parent-scoped']).toMatchObject({ params: { uuid: 'n2' } })
  })
})

describe('DvbMuxTreeView selection', () => {
  const pick = (w: Wrapper, text: string, opts: Record<string, boolean> = {}) =>
    rowOf(w, text).trigger('click', opts)
  const selectedTexts = (w: Wrapper) =>
    w.findAll('tr.mux-tree__row--selected').map((tr) => tr.text().replace(/\s+/g, ' ').trim())

  async function mountBothOpen(s: FakeServer = server()) {
    const w = await mountTree(s)
    await expand(w, 'Astra (1)')
    await expand(w, 'IPTV Automatic Network')
    return w
  }

  it('selects one row by a click, more with Ctrl, all shown with the box in the header', async () => {
    const w = await mountBothOpen()
    await pick(w, '11494H')
    await pick(w, 'Channel One')
    expect(selectedTexts(w)).toHaveLength(1)
    await pick(w, '11494H', { ctrlKey: true })
    expect(selectedTexts(w)).toHaveLength(2)
    expect(w.find('.mux-tree__count').text()).toContain('2 selected')
    await w.find('thead input[type="checkbox"]').trigger('change')
    expect(selectedTexts(w)).toHaveLength(0)
  })

  it('selects a Shift range from the row clicked, after rows above it opened', async () => {
    const w = await mountTree()
    await expand(w, 'IPTV Automatic Network')
    await pick(w, 'Channel One')
    /* opening Astra moves the rows below it */
    await expand(w, 'Astra (1)')
    await pick(w, '11494H', { shiftKey: true })
    const sel = selectedTexts(w)
    expect(sel.some((r) => r.includes('Channel One'))).toBe(true)
    expect(sel.some((r) => r.includes('11494H'))).toBe(true)
  })

  it('uses the row whose checkbox was clicked for a Shift range and for Add', async () => {
    const s = server()
    manyMuxes(s, 3)
    const w = await mountTree(s)
    await expand(w, 'IPTV Automatic Network')
    await expand(w, 'Astra (4)')
    await pick(w, 'Channel One')
    await rowOf(w, '10700V').find('td.mux-tree__select-cell input').trigger('click')
    await pick(w, '10702V', { shiftKey: true })
    expect(selectedTexts(w).map((x) => x.slice(0, 6))).toEqual(['10700V', '10701V', '10702V'])
    await pick(w, 'Channel One')
    await rowOf(w, '10700V').find('td.mux-tree__select-cell input').trigger('click')
    await button(w, 'Add').trigger('click')
    await flushPromises()
    expect(editor(w).attrs['parent-scoped']).toMatchObject({ params: { uuid: 'n1' } })
  })

  it('disables "select all" while no selectable row is shown', async () => {
    const w = await mountTree()
    const all = () => w.find('thead input[type="checkbox"]')
    expect(all().attributes('disabled')).toBeDefined()
    await expand(w, 'Astra (1)')
    expect(all().attributes('disabled')).toBeUndefined()
  })

  it('edits several of a kind at once, not a mux and a service together', async () => {
    const w = await mountBothOpen()
    await expand(w, '11494H')
    await pick(w, '11494H')
    await pick(w, 'Channel One', { ctrlKey: true })
    await button(w, 'Edit').trigger('click')
    expect(stubs.captured.editor.uuids).toEqual(['m1', 'i1'])
    await pick(w, 'Das Erste HD', { ctrlKey: true })
    expect(button(w, 'Edit').attributes('disabled')).toBeDefined()
  })

  it('deletes the selection and loads its networks again', async () => {
    const w = await mountBothOpen()
    await pick(w, '11494H')
    const before = calls('mpegts/mux/grid').length
    await button(w, 'Delete').trigger('click')
    await flushPromises()
    expect(calls('idnode/delete')).toEqual([{ class: 'mpegts_mux', uuid: '["m1"]' }])
    expect(calls('mpegts/mux/grid')).toHaveLength(before + 1)
    expect(selectedTexts(w)).toHaveLength(0)
  })

  it('says when a delete fails', async () => {
    const s = server()
    const w = await mountBothOpen(s)
    await pick(w, '11494H')
    s.gate = (ep) => (ep === 'idnode/delete' ? Promise.reject(new Error('in use')) : undefined)
    await button(w, 'Delete').trigger('click')
    await flushPromises()
    expect(stubs.toast.error).toHaveBeenCalledWith('Failed to delete: in use')
    /* it can be tried again */
    expect(selectedTexts(w)).toHaveLength(1)
    s.gate = undefined
    await button(w, 'Delete').trigger('click')
    await flushPromises()
    expect(calls('idnode/delete')).toHaveLength(2)
    expect(selectedTexts(w)).toHaveLength(0)
  })

  it('shows how many sub-muxes are deleted together with the muxes', async () => {
    const s = server()
    multistream(s)
    const w = await mountTree(s)
    const asked = () => spies.confirm.mock.calls[spies.confirm.mock.calls.length - 1][0]
    await expand(w, 'Astra (4)')
    await pick(w, '12226V')
    await button(w, 'Delete').trigger('click')
    await flushPromises()
    expect(asked()).toContain('The 2 sub-muxes unpacked from the selection are deleted as well')
    /* one of them is selected itself, the other one is ignored and hidden */
    muxOf(s, 't1a').enabled = -1
    await button(w, 'Reload').trigger('click')
    await flushPromises()
    await pick(w, '12226V')
    await pick(w, 'ISI 14', { ctrlKey: true })
    expect(shows(w, 'ISI 3')).toBe(false)
    await button(w, 'Delete').trigger('click')
    await flushPromises()
    expect(asked()).toContain('The 1 sub-mux unpacked from the selection is deleted as well')
    await pick(w, '11494H')
    await button(w, 'Delete').trigger('click')
    await flushPromises()
    expect(asked()).not.toContain('sub-mux')
  })
})

describe('DvbMuxTreeView selection and visible rows', () => {
  const allShown = async (w: Wrapper) => {
    await w.find('thead input[type="checkbox"]').trigger('change')
    await flushPromises()
  }
  const tick = async (w: Wrapper, text: string) => {
    await rowOf(w, text).find('td.mux-tree__select-cell input').trigger('click')
    await flushPromises()
  }
  const state = async (w: Wrapper, value: string) => {
    await w.find('select.mux-tree__select').setValue(value)
    await flushPromises()
  }
  const count = (w: Wrapper) => w.find('.mux-tree__count').text().replace(/\s+/g, ' ')
  /* clicks Delete and returns the uuids it sends; asked() is the question before that */
  async function deleted(w: Wrapper): Promise<string[]> {
    await button(w, 'Delete').trigger('click')
    await flushPromises()
    const sent = calls('idnode/delete').pop()
    return sent ? (JSON.parse(String(sent.uuid)) as string[]) : []
  }
  const asked = () => spies.confirm.mock.calls[spies.confirm.mock.calls.length - 1]?.[0]

  /* adds three muxes with a failed scan to the network of 11494H */
  function failing(s: FakeServer) {
    for (const [i, name] of ['10700V', '10701V', '10702V'].entries())
      s.muxes.push({
        uuid: `x${i}`, name, network: 'Astra', network_uuid: 'n1', num_svc: 0, num_chn: 0, scan_state: 0,
        scan_result: 2, enabled: 1,
      })
    s.networks[0].num_mux = 4
  }

  it('deletes only what is selected now, not what was selected under another filter', async () => {
    const s = server()
    failing(s)
    const w = await mountTree(s)
    await state(w, 'failed')
    await allShown(w)
    expect(count(w)).toContain('3 selected')
    await state(w, 'all')
    await typeFilter(w, '11494')
    expect(count(w)).not.toContain('selected')
    await tick(w, '11494H')
    expect(count(w)).toContain('1 selected')
    expect(await deleted(w)).toEqual(['m1'])
  })

  it('deselects a mux that a scan has removed from the filter, also when it is shown again', async () => {
    const s = server()
    failing(s)
    const w = await mountTree(s)
    await state(w, 'failed')
    await allShown(w)
    /* two of the three have a signal after all */
    muxOf(s, 'x0').scan_result = muxOf(s, 'x2').scan_result = 1
    await notify('mpegts_network', { change: ['n1'] })
    expect(count(w)).toContain('1 selected')
    await state(w, 'all')
    await expand(w, 'Astra (4)')
    expect(count(w)).toContain('1 selected')
    expect(await deleted(w)).toEqual(['x1'])
  })

  it('deselects a network that the Hide mode hides', async () => {
    const s = server()
    const w = await mountTree(s)
    await tick(w, 'Astra')
    s.networks[0].enabled = false
    await notify('mpegts_network', { change: ['n1'] })
    expect(count(w)).toContain('1 selected')
    await hide(w, 'default')
    expect(shows(w, 'Astra')).toBe(false)
    expect(count(w)).not.toContain('selected')
    expect(button(w, 'Delete').attributes('disabled')).toBeDefined()
  })

  it('deselects services that a new search does not find', async () => {
    const s = server()
    s.services.push({ ...s.services[0], uuid: 's2', svcname: 'ZDF HD', sid: 11110 })
    const w = await mountTree(s)
    await searchServiceNames(w, 'das erste')
    await allShown(w)
    expect(count(w)).toContain('1 selected')
    s.services.shift()
    await typeFilter(w, 'zdf')
    expect(shows(w, 'ZDF HD')).toBe(true)
    expect(count(w)).not.toContain('selected')
  })

  it('keeps rows selected when their parent is closed, and says so before deleting them', async () => {
    const s = server()
    failing(s)
    const w = await mountTree(s)
    await typeFilter(w, '1070')
    await allShown(w)
    expect(count(w)).toContain('3 selected ·')
    /* without the filter, the network that it had opened is closed again */
    await typeFilter(w, '')
    expect(shows(w, '10700V')).toBe(false)
    expect(count(w)).toContain('3 selected (3 in closed rows) ·')
    await expand(w, 'IPTV Automatic Network')
    await tick(w, 'Channel One')
    expect(await deleted(w)).toEqual(['x0', 'x1', 'x2', 'i1'])
    expect(asked()).toBe('Do you really want to delete 4 muxes? 3 of them are in closed rows.')
  })

  it('leaves the transponder above a failed sub-mux out of "select all"', async () => {
    const s = server()
    multistream(s)
    muxOf(s, 't1a').scan_result = 2
    const w = await mountTree(s)
    await state(w, 'failed')
    expect(shows(w, '12226V')).toBe(true)
    await allShown(w)
    expect(count(w)).toContain('1 selected')
    expect((w.find('thead input[type="checkbox"]').element as HTMLInputElement).checked).toBe(true)
    expect(await deleted(w)).toEqual(['t1a'])
    expect(asked()).toBe('Do you really want to delete 1 mux?')
  })

  it('includes the services of the chosen age in "select all", but not their muxes', async () => {
    const w = await mountTree()
    await age(w, 'old-30d')
    expect(shows(w, '11494H')).toBe(true)
    await allShown(w)
    expect(await deleted(w)).toEqual(['s1'])
  })

  it('includes everything below a mux that matches itself in "select all"', async () => {
    const s = server()
    muxOf(s, 'm1').scan_result = 2
    const w = await mountTree(s)
    await state(w, 'failed')
    await expand(w, '11494H')
    await allShown(w)
    expect(count(w)).toContain('2 selected')
    /* (Delete takes the service first, see below) */
    expect(await deleted(w)).toEqual(['s1'])
    expect(asked()).toBe('Do you really want to delete 1 service? Also selected, but not deleted: 1 mux.')
  })

  it('deletes only the services selected, never a network or mux that was clicked before', async () => {
    const w = await mountTree()
    /* a click on their rows selects the network and the mux, the checkbox of the service adds to that */
    await rowOf(w, 'Astra (1)').trigger('click')
    await expand(w, 'Astra (1)')
    await tick(w, '11494H')
    await expand(w, '11494H')
    await tick(w, 'Das Erste HD')
    expect(count(w)).toContain('3 selected')
    expect(await deleted(w)).toEqual(['s1'])
    expect(calls('idnode/delete').pop()?.class).toBe('service')
    expect(asked()).toBe('Do you really want to delete 1 service? Also selected, but not deleted: 1 mux, 1 network.')
    /* nothing is left for another click on Delete */
    expect(count(w)).not.toContain('selected')
    expect(button(w, 'Delete').attributes('disabled')).toBeDefined()
  })

  it('deletes the muxes selected, but not the network, when no service is selected', async () => {
    const w = await mountTree()
    await rowOf(w, 'Astra (1)').trigger('click')
    await expand(w, 'Astra (1)')
    await tick(w, '11494H')
    expect(await deleted(w)).toEqual(['m1'])
    expect(calls('idnode/delete').pop()?.class).toBe('mpegts_mux')
    expect(asked()).toBe('Do you really want to delete 1 mux? Also selected, but not deleted: 1 network.')
    expect(count(w)).not.toContain('selected')
  })

  it('counts only the rows to delete among those in closed rows', async () => {
    const w = await mountTree()
    await expand(w, 'Astra (1)')
    await expand(w, '11494H')
    await tick(w, '11494H')
    await tick(w, 'Das Erste HD')
    /* the service is hidden by closing its mux, the mux itself stays visible */
    await expand(w, '11494H')
    expect(await deleted(w)).toEqual(['s1'])
    expect(asked()).toBe(
      'Do you really want to delete 1 service? 1 of them is in a closed row. Also selected, but not deleted: 1 mux.',
    )
  })

  it('selects a mux that is only shown for a match below it when it is clicked, also at either end of a range', async () => {
    const w = await mountTree()
    await age(w, 'old-30d')
    await tick(w, '11494H')
    expect(count(w)).toContain('1 selected')
    await rowOf(w, '11494H').trigger('click')
    await rowOf(w, 'Das Erste HD').trigger('click', { shiftKey: true })
    expect(count(w)).toContain('2 selected')
    await rowOf(w, 'Das Erste HD').trigger('click')
    await rowOf(w, '11494H').trigger('click', { shiftKey: true })
    expect(count(w)).toContain('2 selected')
  })
})

/* the saves fail */
function failSaves(s: FakeServer) {
  s.gate = (ep) => (ep === 'idnode/save' ? Promise.reject(new Error('session expired')) : undefined)
}

describe('DvbMuxTreeView "On" box', () => {
  const onBox = (w: Wrapper, text: string) => rowOf(w, text).findAll('td.mux-tree__select-cell input')[1]

  it('disables a mux and a service at once', async () => {
    const w = await mountTree()
    await expand(w, 'Astra (1)')
    await expand(w, '11494H')
    await onBox(w, '11494H').trigger('click')
    await flushPromises()
    expect(JSON.parse(String(calls('idnode/save')[0].node))).toEqual({ uuid: 'm1', enabled: 0 })
    expect(rowOf(w, '11494H').classes()).toContain('mux-tree__row--off')
    await onBox(w, 'Das Erste HD').trigger('click')
    await flushPromises()
    expect(JSON.parse(String(calls('idnode/save')[1].node))).toEqual({ uuid: 's1', enabled: false })
  })

  it('enables an ignored mux by a click', async () => {
    const s = server()
    s.muxes[0].enabled = -1
    const w = await mountTree(s)
    await hide(w, 'none')
    await expand(w, 'Astra (1)')
    expect((onBox(w, '11494H').element as HTMLInputElement).indeterminate).toBe(true)
    await onBox(w, '11494H').trigger('click')
    await flushPromises()
    expect(JSON.parse(String(calls('idnode/save')[0].node))).toEqual({ uuid: 'm1', enabled: 1 })
  })

  it('takes back a click whose save fails, and says so', async () => {
    const s = server()
    const w = await mountTree(s)
    await expand(w, 'Astra (1)')
    await expand(w, '11494H')
    failSaves(s)
    const before = calls('mpegts/mux/grid').length
    await onBox(w, '11494H').trigger('click')
    await flushPromises()
    expect((onBox(w, '11494H').element as HTMLInputElement).checked).toBe(true)
    expect(rowOf(w, '11494H').classes()).not.toContain('mux-tree__row--off')
    expect(stubs.toast.error).toHaveBeenCalledWith('Failed to save: session expired')
    /* and the network as the server has it */
    expect(calls('mpegts/mux/grid').length).toBeGreaterThan(before)
    await onBox(w, 'Das Erste HD').trigger('click')
    await flushPromises()
    expect((onBox(w, 'Das Erste HD').element as HTMLInputElement).checked).toBe(true)
  })
})

describe('DvbMuxTreeView what a sub-mux carries', () => {
  it('shows it after its name, the whole of it in the title', async () => {
    const s = server()
    thor(s)
    muxOf(s, 'g1').sub_info = 'DAB ensemble 0xE1F0 NRK Riks: 16 services; unicast 2.8 Mbit/s'
    const w = await mountTree(s)
    await expand(w, 'Astra (5)')
    const info = rowOf(w, 'NRK Riks').find('.mux-tree__info')
    expect(info.text()).toContain('16 services')
    expect(info.attributes('title')).toContain('unicast 2.8 Mbit/s')
    expect(String(calls('mpegts/mux/grid')[0].list).split(',')).toContain('sub_info')
  })

  it('shows nothing for a mux without it', async () => {
    const w = await mountTree()
    await expand(w, 'Astra (1)')
    expect(rowOf(w, '11494H').find('.mux-tree__info').exists()).toBe(false)
  })
})

describe('DvbMuxTreeView scan button', () => {
  const scanButton = (w: Wrapper, text: string) => rowOf(w, text).find('button.mux-tree__scan')

  it('queues a scan of the mux, by any way', async () => {
    const w = await mountTree()
    await expand(w, 'Astra (1)')
    await scanButton(w, '11494H').trigger('click')
    await flushPromises()
    const scans = calls('mpegts/mux/scan')
    expect(scans.map((c) => JSON.parse(String(c.uuid)))).toEqual([['m1']])
    expect(scans[0].path).toBeUndefined()
  })

  it('scans a mux in the idle scan queue', async () => {
    const s = server()
    s.muxes[0].scan_state = 2
    const w = await mountTree(s)
    await expand(w, 'Astra (1)')
    expect(scanButton(w, '11494H').attributes('disabled')).toBeUndefined()
  })

  it('is off for a disabled mux and in a disabled network, and says why', async () => {
    const s = server()
    s.muxes[0].enabled = 0
    s.networks[1].enabled = false
    const w = await mountTree(s)
    await expand(w, 'Astra (1)')
    expect(scanButton(w, '11494H').attributes('disabled')).toBeDefined()
    expect(scanButton(w, '11494H').attributes('title')).toContain('not enabled')
    await expand(w, 'IPTV Automatic Network')
    expect(scanButton(w, 'Channel One').attributes('disabled')).toBeDefined()
    expect(scanButton(w, 'Channel One').attributes('title')).toContain('network is disabled')
  })

  it('times the next reload when the last one is done', async () => {
    const s = server()
    const w = await mountTree(s)
    await expand(w, 'Astra (1)')
    vi.useFakeTimers({ toFake: ['setTimeout', 'clearTimeout', 'setInterval', 'clearInterval'] })
    try {
      /* queued: the poll goes on */
      s.muxes[0].scan_state = 1
      await scanButton(w, '11494H').trigger('click')
      await flushPromises()
      const before = calls('mpegts/mux/grid').length
      const gate = holdMuxGrid(s)
      await vi.advanceTimersByTimeAsync(2000)
      expect(calls('mpegts/mux/grid')).toHaveLength(before + 1)
      /* a slow server: no more reloads meanwhile */
      await vi.advanceTimersByTimeAsync(6000)
      expect(calls('mpegts/mux/grid')).toHaveLength(before + 1)
      gate.stop()
      await flushPromises()
      expect(calls('mpegts/mux/grid')).toHaveLength(before + 1)
      await vi.advanceTimersByTimeAsync(2000)
      expect(calls('mpegts/mux/grid')).toHaveLength(before + 2)
    } finally {
      vi.useRealTimers()
    }
  })

  it('restarts the time for another scan in the same network', async () => {
    const s = server()
    manyMuxes(s, 1)
    const w = await mountTree(s)
    await expand(w, 'Astra (2)')
    vi.useFakeTimers({ toFake: ['setTimeout', 'clearTimeout', 'setInterval', 'clearInterval', 'Date'] })
    try {
      const minutes = (n: number) => vi.advanceTimersByTimeAsync(n * 60000)
      const polled = async () => {
        const before = calls('mpegts/mux/grid').length
        await vi.advanceTimersByTimeAsync(10000)
        return calls('mpegts/mux/grid').length > before
      }
      muxOf(s, 'm1').scan_state = 1
      await scanButton(w, '11494H').trigger('click')
      await flushPromises()
      await minutes(8)
      muxOf(s, 'x0').scan_state = 1
      await scanButton(w, '10700V').trigger('click')
      await flushPromises()
      /* (closed: it is asked for less often) */
      await expand(w, 'Astra (2)')
      await minutes(8)
      expect(await polled()).toBe(true)
      await minutes(3)
      expect(await polled()).toBe(false)
    } finally {
      vi.useRealTimers()
    }
  })

  it('follows no scan once the view is gone, though it was left while the scan started', async () => {
    const s = server()
    const w = await mountTree(s)
    await expand(w, 'Astra (1)')
    vi.useFakeTimers({ toFake: ['setTimeout', 'clearTimeout', 'setInterval', 'clearInterval'] })
    try {
      s.muxes[0].scan_state = 1
      /* the mux grid that follows the save is on its way when the view goes */
      const gate = holdMuxGrid(s)
      await scanButton(w, '11494H').trigger('click')
      await flushPromises()
      const before = calls('mpegts/mux/grid').length
      w.unmount()
      gate.stop()
      await flushPromises()
      await vi.advanceTimersByTimeAsync(20000)
      expect(calls('mpegts/mux/grid')).toHaveLength(before)
    } finally {
      vi.useRealTimers()
    }
  })

  it('stops reloading when the scanned mux is back in the idle queue', async () => {
    const s = server()
    const w = await mountTree(s)
    await expand(w, 'Astra (1)')
    vi.useFakeTimers({ toFake: ['setTimeout', 'clearTimeout', 'setInterval', 'clearInterval'] })
    try {
      s.muxes[0].scan_state = 1
      await scanButton(w, '11494H').trigger('click')
      await flushPromises()
      const before = calls('mpegts/mux/grid').length
      /* scanned: the mux rotates in the idle queue again */
      s.muxes[0].scan_state = 2
      await vi.advanceTimersByTimeAsync(2000)
      expect(calls('mpegts/mux/grid')).toHaveLength(before + 1)
      await vi.advanceTimersByTimeAsync(20000)
      expect(calls('mpegts/mux/grid')).toHaveLength(before + 1)
    } finally {
      vi.useRealTimers()
    }
  })
})

describe('DvbMuxTreeView Scan of the selection', () => {
  const select = (w: Wrapper, text: string) => rowOf(w, text).findAll('td.mux-tree__select-cell input')[0].trigger('click')

  async function mountTwoSelected(s: FakeServer) {
    const w = await mountTree(s)
    await expand(w, 'Astra (1)')
    await expand(w, 'IPTV Automatic Network')
    await select(w, '11494H')
    await select(w, 'Channel One')
    return w
  }

  it('queues all the muxes in one request', async () => {
    await mountTwoSelected(server())
    await scanEntry('scan-any').onClick?.()
    await flushPromises()
    const scans = calls('mpegts/mux/scan')
    expect(scans).toHaveLength(1)
    expect(JSON.parse(String(scans[0].uuid))).toEqual(['m1', 'i1'])
    expect(scans[0].path).toBeUndefined()
  })

  it('leaves out a mux that is not enabled', async () => {
    const s = server()
    s.muxes[1].enabled = 0
    await mountTwoSelected(s)
    await scanEntry('scan-any').onClick?.()
    await flushPromises()
    expect(JSON.parse(String(calls('mpegts/mux/scan')[0].uuid))).toEqual(['m1'])
  })

  it('does not offer the choice of a dish for sub-muxes alone', async () => {
    const s = server()
    multistream(s)
    s.networks[0].ways = 'fixed rotor'
    const w = await mountTree(s)
    await expand(w, 'Astra (4)')
    await select(w, 'ISI 14')
    expect(scanEntry('scan-any').disabled).toBeFalsy()
    expect(scanEntry('scan-both').disabled).toBe(true)
    await select(w, '12226V')
    expect(scanEntry('scan-both').disabled).toBe(false)
  })

  it('takes a way only when all the networks of the selection have both', async () => {
    const s = server()
    s.networks[0].ways = 'fixed rotor'
    await mountTwoSelected(s)
    /* (the IPTV mux: a network without a dish) */
    expect(scanEntry('scan-both').disabled).toBe(true)
    s.networks[1].ways = 'fixed rotor'
    const w = await mountTree(s)
    await expand(w, 'Astra (1)')
    await rowOf(w, '11494H').findAll('td.mux-tree__select-cell input')[0].trigger('click')
    await scanEntry('scan-both').onClick?.()
    await flushPromises()
    const scans = calls('mpegts/mux/scan')
    expect(scans.map((c) => [JSON.parse(String(c.uuid)), c.path])).toEqual([[['m1'], 'both']])
  })

  it('follows the scans after a request that failed', async () => {
    const s = server()
    await mountTwoSelected(s)
    vi.useFakeTimers({ toFake: ['setTimeout', 'clearTimeout', 'setInterval', 'clearInterval'] })
    try {
      s.gate = (ep) => (ep === 'mpegts/mux/scan' ? Promise.reject(new Error('timeout')) : undefined)
      s.muxes[0].scan_state = 1
      await scanEntry('scan-any').onClick?.()
      await flushPromises()
      const before = calls('mpegts/mux/grid').length
      await vi.advanceTimersByTimeAsync(2000)
      expect(calls('mpegts/mux/grid').length).toBeGreaterThan(before)
    } finally {
      vi.useRealTimers()
    }
  })
})

/* a notification, and the second the view collects them for */
async function notify(cls: string, msg: Row) {
  vi.useFakeTimers({ toFake: ['setTimeout', 'clearTimeout'] })
  try {
    fireComet(cls, msg)
    await vi.advanceTimersByTimeAsync(1500)
  } finally {
    vi.useRealTimers()
  }
  await flushPromises()
}

describe('DvbMuxTreeView live updates', () => {
  it('loads the network of a changed mux again, not the others', async () => {
    const s = server()
    const w = await mountTree(s)
    await expand(w, 'Astra (1)')
    await expand(w, 'IPTV Automatic Network')
    const before = calls('mpegts/mux/grid').length
    s.muxes[0].name = '11495H'
    await notify('mpegts_mux', { change: ['m1'] })
    expect(calls('mpegts/mux/grid')).toHaveLength(before + 1)
    expect(shows(w, '11495H')).toBe(true)
  })

  it('loads a closed network that changed when it opens, not before', async () => {
    const s = server()
    const w = await mountTree(s)
    await expand(w, 'Astra (1)')
    await expand(w, 'Astra (1)')
    const before = calls('mpegts/mux/grid').length
    s.muxes[0].name = '11495H'
    await notify('mpegts_mux', { change: ['m1'] })
    expect(calls('mpegts/mux/grid')).toHaveLength(before)
    await expand(w, 'Astra (1)')
    expect(calls('mpegts/mux/grid')).toHaveLength(before + 1)
    expect(shows(w, '11495H')).toBe(true)
    /* and not again when it opens once more */
    await expand(w, 'Astra (1)')
    await expand(w, 'Astra (1)')
    expect(calls('mpegts/mux/grid')).toHaveLength(before + 1)
  })

  it('reloads all networks if the one of a new mux is unknown, closed ones when they open', async () => {
    const s = server()
    const w = await mountTree(s)
    await expand(w, 'Astra (1)')
    await expand(w, 'IPTV Automatic Network')
    await expand(w, 'IPTV Automatic Network')
    s.gate = (ep) => (ep === 'idnode/load' ? Promise.reject(new Error('timeout')) : undefined)
    const asked = (from: number) =>
      calls('mpegts/mux/grid').slice(from).map((c) => (c.filter as Array<{ value: string }>)[0].value)
    const before = calls('mpegts/mux/grid').length
    await notify('mpegts_mux', { create: ['new'] })
    expect(asked(before)).toEqual(['^n1$'])
    await expand(w, 'IPTV Automatic Network')
    expect(asked(before)).toEqual(['^n1$', '^n2$'])
  })

  it('reloads only the network of a new mux or service', async () => {
    const s = server()
    const w = await mountTree(s)
    await expand(w, 'Astra (1)')
    await expand(w, '11494H')
    await expand(w, 'IPTV Automatic Network')
    const muxCalls = calls('mpegts/mux/grid').length
    const svcCalls = calls('mpegts/service/grid').length
    const asked = (ep: string, from: number) =>
      calls(ep).slice(from).map((c) => (c.filter as Array<{ value: string }>)[0].value)
    s.muxes.push({ ...s.muxes[1], uuid: 'i2', name: 'Channel Two' })
    s.networks[1].num_mux = 2
    await notify('mpegts_mux', { create: ['i2'] })
    expect(asked('mpegts/mux/grid', muxCalls)).toEqual(['^n2$'])
    expect(shows(w, 'Channel Two')).toBe(true)
    s.services.push({ uuid: 's2', svcname: 'arte HD', sid: 10302, network: 'Astra', multiplex_uuid: 'm1', enabled: true })
    muxOf(s, 'm1').num_svc = 2
    await notify('service', { create: ['s2'] })
    expect(asked('mpegts/service/grid', svcCalls)).toEqual(['^Astra$'])
    expect(shows(w, 'arte HD')).toBe(true)
    /* two requests, because the server expects entries of one kind in each */
    expect(calls('idnode/load').map((c) => c.uuid)).toEqual(['["i2"]', '["s2"]'])
  })

  it('updates the mux count of a closed network when a mux is added or deleted', async () => {
    const s = server()
    const w = await mountTree(s)
    s.muxes.push({ ...s.muxes[0], uuid: 'm2', name: '11523H' })
    s.networks[0].num_mux = 2
    await notify('mpegts_mux', { create: ['m2'] })
    expect(shows(w, 'Astra (2)')).toBe(true)
    s.muxes.pop()
    s.networks[0].num_mux = 1
    await notify('mpegts_mux', { delete: ['m2'] })
    expect(shows(w, 'Astra (1)')).toBe(true)
  })

  it('reloads a network that changed while it was loading for the first time', async () => {
    const s = server()
    const w = await mountTree(s)
    const gate = holdMuxGrid(s)
    await expand(w, 'Astra (1)')
    s.muxes.push({ ...s.muxes[0], uuid: 'm2', name: '11523H' })
    s.networks[0].num_mux = 2
    await notify('mpegts_mux', { create: ['m2'] })
    expect(calls('mpegts/mux/grid')).toHaveLength(1)
    gate.stop()
    await flushPromises()
    /* (the answer that was on its way may be older than the new mux) */
    expect(calls('mpegts/mux/grid')).toHaveLength(2)
    expect(shows(w, '11523H')).toBe(true)
  })

  it('requests the services of a renamed network by its new name', async () => {
    const s = server()
    const w = await mountTree(s)
    await expand(w, 'Astra (1)')
    await expand(w, '11494H')
    vi.useFakeTimers({ toFake: ['setTimeout', 'clearTimeout', 'setInterval', 'clearInterval'] })
    try {
      /* a scan is running that was started before the rename */
      muxOf(s, 'm1').scan_state = 1
      await rowOf(w, '11494H').find('button.mux-tree__scan').trigger('click')
      await flushPromises()
      s.networks[0].networkname = 'Astra 19.2E'
      muxOf(s, 'm1').network = s.services[0].network = 'Astra 19.2E'
      fireComet('mpegts_network', { change: ['n1'] })
      await vi.advanceTimersByTimeAsync(1500)
      const asked = () => (calls('mpegts/service/grid').pop()?.filter as Array<{ value: string }>)[0].value
      expect(asked()).toBe('^Astra 19\\.2E$')
      expect(shows(w, 'Das Erste HD')).toBe(true)
      muxOf(s, 'm1').scan_state = 0
      const before = calls('mpegts/service/grid').length
      await vi.advanceTimersByTimeAsync(4000)
      expect(calls('mpegts/service/grid').length).toBeGreaterThan(before)
      expect(asked()).toBe('^Astra 19\\.2E$')
      expect(shows(w, 'Das Erste HD')).toBe(true)
    } finally {
      vi.useRealTimers()
    }
  })

  it('loads the services of a closed network that changed when it opens', async () => {
    const s = server()
    const w = await mountTree(s)
    await expand(w, 'Astra (1)')
    await expand(w, '11494H')
    await expand(w, 'Astra (1)')
    const before = calls('mpegts/service/grid').length
    s.services[0].svcname = 'Das Erste'
    await notify('service', { change: ['s1'] })
    expect(calls('mpegts/service/grid')).toHaveLength(before)
    await expand(w, 'Astra (1)')
    expect(calls('mpegts/service/grid')).toHaveLength(before + 1)
    expect(shows(w, 'Das Erste')).toBe(true)
  })

  it('brings back a mux hidden as disabled that was enabled elsewhere', async () => {
    const s = server()
    s.muxes[0].enabled = 0
    const w = await mountTree(s)
    await hide(w, 'all')
    await expand(w, 'Astra (1)')
    expect(shows(w, '11494H')).toBe(false)
    s.muxes[0].enabled = 1
    await notify('mpegts_mux', { change: ['m1'] })
    expect(shows(w, '11494H')).toBe(true)
  })

  it('opens a network that was loaded empty once muxes were made in it elsewhere', async () => {
    const s = server()
    s.networks[0] = { ...s.networks[0], num_mux: 0 }
    const own = s.muxes.filter((m) => m.network_uuid === 'n1')
    s.muxes = s.muxes.filter((m) => m.network_uuid !== 'n1')
    const w = await mountTree(s)
    /* its muxes are loaded - none - by an Add that is closed again */
    await rowOf(w, 'Astra (0)').trigger('click')
    await button(w, 'Add').trigger('click')
    editor(w).emit('close')
    await flushPromises()
    expect(rowOf(w, 'Astra (0)').find('button.mux-tree__toggle').exists()).toBe(false)
    /* a blindscan locks new carriers, another window adds a mux: the tree
     * is not asked */
    s.muxes.push(...own)
    s.networks[0] = { ...s.networks[0], num_mux: 1 }
    await notify('mpegts_mux', { create: ['m1'] })
    expect(rowOf(w, 'Astra (1)').find('button.mux-tree__toggle').exists()).toBe(true)
    await expand(w, 'Astra (1)')
    expect(shows(w, '11494H')).toBe(true)
  })

  it('counts a closed network that changed by the newer number of the networks grid', async () => {
    const s = server()
    const w = await mountTree(s)
    await expand(w, 'Astra (1)')
    await expand(w, 'Astra (1)')
    s.muxes.push({ ...s.muxes[0], uuid: 'm2', name: '11523H' })
    s.networks[0] = { ...s.networks[0], num_mux: 2 }
    const before = calls('mpegts/mux/grid').length
    await notify('mpegts_network', { change: ['n1'] })
    await notify('mpegts_mux', { create: ['m2'] })
    /* closed: not loaded, but the row says what the grid of the networks says */
    expect(calls('mpegts/mux/grid')).toHaveLength(before)
    expect(shows(w, 'Astra (2)')).toBe(true)
  })

  it('loads the services of a network that changed while a filter hid it, when the filter goes', async () => {
    const s = server()
    const w = await mountTree(s)
    await expand(w, 'Astra (1)')
    await expand(w, '11494H')
    /* only the other network has a match: this one has no row */
    await typeFilter(w, 'Channel One')
    expect(shows(w, 'Astra')).toBe(false)
    const before = calls('mpegts/service/grid').length
    s.services[0].svcname = 'Das Erste'
    await notify('service', { change: ['s1'] })
    expect(calls('mpegts/service/grid')).toHaveLength(before)
    await typeFilter(w, '')
    expect(calls('mpegts/service/grid')).toHaveLength(before + 1)
    expect(shows(w, 'Das Erste')).toBe(true)
  })

  it('with a Hide mode, a mux enabled by its box brings its services', async () => {
    const s = server()
    s.muxes[0].enabled = 0
    const w = await mountTree(s)
    await hide(w, 'default')
    await expand(w, 'Astra (1)')
    await expand(w, '11494H')
    const before = calls('mpegts/service/grid').length
    await rowOf(w, '11494H').findAll('td.mux-tree__select-cell input')[1].trigger('click')
    await flushPromises()
    expect(JSON.parse(String(calls('idnode/save')[0].node))).toEqual({ uuid: 'm1', enabled: 1 })
    expect(calls('mpegts/service/grid')).toHaveLength(before + 1)
  })

  it('with a Hide mode, a service that is not known here loads the services again, and a changed mux its own', async () => {
    const s = server()
    const w = await mountTree(s)
    await expand(w, 'Astra (1)')
    await expand(w, '11494H')
    /* no Hide mode: every service is known, an unknown one is none of ours */
    let before = calls('mpegts/service/grid').length
    await notify('service', { change: ['elsewhere'] })
    expect(calls('mpegts/service/grid')).toHaveLength(before)
    await hide(w, 'default')
    before = calls('mpegts/service/grid').length
    s.services.push({ uuid: 'elsewhere', svcname: 'New', sid: 7, network: 'Astra', multiplex_uuid: 'm1', enabled: true })
    await notify('service', { change: ['elsewhere'] })
    expect(calls('mpegts/service/grid')).toHaveLength(before + 1)
    await notify('mpegts_mux', { change: ['m1'] })
    expect(calls('mpegts/service/grid')).toHaveLength(before + 2)
  })

  it('follows the scan of a closed network slowly, and its muxes by the poll alone', async () => {
    const s = server()
    const w = await mountTree(s)
    vi.useFakeTimers({ toFake: ['setTimeout', 'clearTimeout', 'setInterval', 'clearInterval'] })
    try {
      s.muxes[0].scan_state = 1
      await rowOf(w, 'Astra (1)').find('button.mux-tree__scan').trigger('click')
      await flushPromises()
      const before = calls('mpegts/mux/grid').length
      /* a message of its muxes while the poll follows it: no load of its own */
      fireComet('mpegts_mux', { change: ['m1'] })
      await vi.advanceTimersByTimeAsync(2500)
      expect(calls('mpegts/mux/grid')).toHaveLength(before)
      await vi.advanceTimersByTimeAsync(8000)
      expect(calls('mpegts/mux/grid')).toHaveLength(before + 1)
    } finally {
      vi.useRealTimers()
    }
  })

  it('loads the networks again when one changed', async () => {
    const s = server()
    const w = await mountTree(s)
    s.networks[0].networkname = 'Astra 19.2E'
    await notify('mpegts_network', { change: ['n1'] })
    expect(shows(w, 'Astra 19.2E')).toBe(true)
  })

  it('loads the services of a network again for a change of one of them only', async () => {
    const s = server()
    s.networks.push({ uuid: 'n3', networkname: 'ASTRA', num_mux: 1, num_svc: 1, num_chn: 0 })
    s.muxes.push({
      uuid: 'm3', name: '10744H', network: 'ASTRA', network_uuid: 'n3',
      num_svc: 1, num_chn: 0, scan_state: 0, enabled: 1,
    })
    s.services.push({ uuid: 's3', svcname: 'Other', sid: 1, network: 'ASTRA', multiplex_uuid: 'm3', enabled: true })
    const w = await mountTree(s)
    await expand(w, 'Astra (1)')
    await expand(w, '11494H')
    const before = calls('mpegts/service/grid').length
    /* a change of the other network's service: not one of Astra's */
    await notify('service', { change: ['s3'] })
    expect(calls('mpegts/service/grid')).toHaveLength(before)
    await notify('service', { change: ['s1'] })
    expect(calls('mpegts/service/grid')).toHaveLength(before + 1)
  })
})

describe('DvbMuxTreeView with many muxes', () => {
  it('renders the rows in view only, a spacer for the rest', async () => {
    const s = server()
    manyMuxes(s, 1000)
    const w = await mountTree(s)
    await expand(w, 'Astra (1001)')
    const rows = w.findAll('tbody tr.mux-tree__row')
    expect(rows.length).toBeGreaterThan(20)
    expect(rows.length).toBeLessThan(150)
    expect(w.find('tbody tr.mux-tree__pad').exists()).toBe(true)
  })
})

describe('DvbMuxTreeView what the grid had', () => {
  it('opens the help page of the muxes', async () => {
    spies.helpToggle.mockClear()
    const w = await mountTree()
    await w.find('button.mux-tree__help').trigger('click')
    expect(spies.helpToggle).toHaveBeenCalledWith('class/mpegts_mux')
  })

  it('plays a mux and a service', async () => {
    spies.openPlay.mockClear()
    const w = await mountTree()
    await expand(w, 'Astra (1)')
    await expand(w, '11494H')
    const playOf = (text: string) => rowOf(w, text).find('button[aria-label="Play this stream"]')
    await playOf('11494H').trigger('click')
    expect(spies.openPlay).toHaveBeenLastCalledWith(`stream/mux/m1?title=${encodeURIComponent('11494H / Astra')}`)
    await playOf('Das Erste HD').trigger('click')
    expect(spies.openPlay).toHaveBeenLastCalledWith(`stream/service/s1?title=${encodeURIComponent('Das Erste HD')}`)
    /* a click on Play selects nothing */
    expect(w.findAll('tr.mux-tree__row--selected')).toHaveLength(0)
  })

  it('shows the frequency of a transponder with its unit', async () => {
    const w = await mountTree()
    await expand(w, 'Astra (1)')
    expect(rowOf(w, '11494H').find('td.mux-tree__name').attributes('title')).toContain('11494000 kHz')
  })
})

describe('DvbMuxTreeView keyboard', () => {
  it('is a treegrid: rows with level, open state and selection', async () => {
    const w = await mountTree()
    await expand(w, 'Astra (1)')
    expect(w.find('table').attributes('role')).toBe('treegrid')
    const net = rowOf(w, 'Astra (1)')
    expect(net.attributes('aria-level')).toBe('2')
    expect(net.attributes('aria-expanded')).toBe('true')
    const mux = rowOf(w, '11494H')
    expect(mux.attributes('aria-level')).toBe('3')
    expect(mux.attributes('aria-expanded')).toBe('false')
    expect(mux.attributes('aria-selected')).toBe('false')
    await mux.trigger('click')
    expect(rowOf(w, '11494H').attributes('aria-selected')).toBe('true')
  })

  it('works with the keys: move, open, select, edit', async () => {
    const w = await mountTree()
    const table = w.find('table')
    await table.trigger('focus')
    expect(table.attributes('aria-activedescendant')).toBe('mux-tree-row-n1')
    /* Right opens the network, Down goes to its mux */
    await table.trigger('keydown', { key: 'ArrowRight' })
    await flushPromises()
    expect(shows(w, '11494H')).toBe(true)
    await table.trigger('keydown', { key: 'ArrowDown' })
    expect(table.attributes('aria-activedescendant')).toBe('mux-tree-row-m1')
    await table.trigger('keydown', { key: ' ' })
    expect(rowOf(w, '11494H').attributes('aria-selected')).toBe('true')
    await table.trigger('keydown', { key: 'Enter' })
    expect(stubs.captured.editor.uuid).toBe('m1')
    /* Left: back to the network row */
    await table.trigger('keydown', { key: 'ArrowLeft' })
    expect(table.attributes('aria-activedescendant')).toBe('mux-tree-row-n1')
  })

  it('goes on from the row of a button that has the focus (Play), the keys that move in the tree', async () => {
    const w = await mountTree(server(), true)
    const table = w.find('table')
    await table.trigger('focus')
    await table.trigger('keydown', { key: 'ArrowRight' })
    await flushPromises()
    /* the focus on a button of the mux row (after a click on Play): that row is the active one */
    const btn = rowOf(w, '11494H').find('button.mux-tree__scan')
    await btn.trigger('focusin')
    expect(table.attributes('aria-activedescendant')).toBe('mux-tree-row-m1')
    /* Up from the button: the tree moves and takes the focus; Space stays the button's */
    await btn.trigger('keydown', { key: 'ArrowUp' })
    expect(table.attributes('aria-activedescendant')).toBe('mux-tree-row-n1')
    expect(document.activeElement).toBe(table.element)
    await btn.trigger('keydown', { key: ' ' })
    expect(rowOf(w, '11494H').attributes('aria-selected')).toBe('false')
  })
})

describe('DvbMuxTreeView groups of networks', () => {
  it('groups the networks by their kind: DVB, IPTV, SDR, each with how many it shows', async () => {
    const s = server()
    s.networks.push({ uuid: 'n3', class: 'dvb_network_sdr', networkname: 'Radio', num_mux: 0, num_svc: 0, num_chn: 0 })
    s.networks.push({ uuid: 'n4', class: 'dvb_network_dvbt', networkname: 'Terrestrial', num_mux: 0, num_svc: 0, num_chn: 0 })
    const w = await mountTree(s)
    expect(rowTexts(w).map((r) => r.replace(/ \(\d+\).*/, ''))).toEqual([
      'DVB', 'Astra', 'Terrestrial', 'IPTV', 'IPTV Automatic Network', 'SDR', 'Radio',
    ])
    expect(rowOf(w, 'DVB (2)').classes()).toContain('mux-tree__row--group')
    expect(rowOf(w, 'DVB (2)').attributes('aria-level')).toBe('1')
    expect(rowOf(w, 'Radio').attributes('aria-level')).toBe('2')
    /* a group has no box to select and none to enable */
    expect(rowOf(w, 'DVB (2)').findAll('input')).toHaveLength(0)
  })

  it('closes a group by its toggle and by Left from a network in it', async () => {
    const w = await mountTree()
    await rowOf(w, 'DVB (1)').find('button.mux-tree__toggle').trigger('click')
    expect(shows(w, 'Astra')).toBe(false)
    expect(shows(w, 'IPTV Automatic Network')).toBe(true)
    await rowOf(w, 'DVB (1)').find('button.mux-tree__toggle').trigger('click')
    const table = w.find('table')
    await table.trigger('focus')
    expect(table.attributes('aria-activedescendant')).toBe('mux-tree-row-n1')
    /* Left on a closed network: up to its group; again: the group closes */
    await table.trigger('keydown', { key: 'ArrowLeft' })
    expect(table.attributes('aria-activedescendant')).toBe('mux-tree-row-group%3Advb')
    await table.trigger('keydown', { key: 'ArrowLeft' })
    expect(shows(w, 'Astra')).toBe(false)
    /* Expand all opens it again */
    await button(w, 'Expand all').trigger('click')
    await flushPromises()
    expect(shows(w, 'Astra')).toBe(true)
  })

  it('has the focus as it opens, the first network its active row', async () => {
    const w = await mountTree(server(), true)
    const table = w.find('table')
    expect(document.activeElement).toBe(table.element)
    expect(table.attributes('aria-activedescendant')).toBe('mux-tree-row-n1')
  })
})

describe('DvbMuxTreeView scan of a whole network', () => {
  const netScan = (w: Wrapper) => rowOf(w, 'Astra (').find('button.mux-tree__scan')

  it('is off for a disabled network, and says why', async () => {
    const s = server()
    s.networks[0].enabled = false
    const w = await mountTree(s)
    expect(netScan(w).attributes('disabled')).toBeDefined()
    expect(netScan(w).attributes('title')).toContain('network is disabled')
  })

  it('counts the muxes queued or scanning, not those in the idle queue, and ends with them', async () => {
    const s = server()
    s.muxes.push({
      uuid: 'm2', name: '11523H', network: 'Astra', network_uuid: 'n1',
      num_svc: 0, num_chn: 0, scan_state: 0, scan_result: 1, enabled: 1,
    })
    s.networks[0].num_mux = 2
    const w = await mountTree(s)
    await expand(w, 'Astra (2)')
    vi.useFakeTimers({ toFake: ['setTimeout', 'clearTimeout', 'setInterval', 'clearInterval'] })
    try {
      /* the network scan queues one, the other rotates in the idle queue */
      s.muxes[0].scan_state = 1
      s.muxes[2].scan_state = 2
      await netScan(w).trigger('click')
      await flushPromises()
      expect(calls('mpegts/network/scan')).toHaveLength(1)
      expect(rowOf(w, 'Astra (2)').text()).toContain('scanning… · 1')
      /* scanned: both in the idle queue now */
      s.muxes[0].scan_state = 2
      await vi.advanceTimersByTimeAsync(2000)
      await flushPromises()
      expect(rowOf(w, 'Astra (2)').text()).not.toContain('scanning')
      const n = calls('mpegts/mux/grid').length
      await vi.advanceTimersByTimeAsync(20000)
      expect(calls('mpegts/mux/grid')).toHaveLength(n)
    } finally {
      vi.useRealTimers()
    }
  })
})

describe('DvbMuxTreeView a long scan', () => {
  it('is followed while muxes keep ending, and given up after ten minutes without one', async () => {
    const s = server()
    manyMuxes(s, 3)
    const w = await mountTree(s)
    vi.useFakeTimers({ toFake: ['setTimeout', 'clearTimeout', 'setInterval', 'clearInterval', 'Date'] })
    try {
      const minutes = (n: number) => vi.advanceTimersByTimeAsync(n * 60000)
      for (const m of s.muxes) if (m.network_uuid === 'n1') m.scan_state = 1
      await rowOf(w, 'Astra (4)').find('button.mux-tree__scan').trigger('click')
      await flushPromises()
      expect(rowOf(w, 'Astra (4)').text()).toContain('scanning… · 4')
      /* one mux in seven minutes */
      for (const u of ['m1', 'x0', 'x1']) {
        await minutes(7)
        muxOf(s, u).scan_state = 0
      }
      await minutes(1)
      expect(rowOf(w, 'Astra (4)').text()).toContain('scanning… · 1')
      /* the last one never ends */
      await minutes(11)
      expect(rowOf(w, 'Astra (4)').text()).not.toContain('scanning')
      const polls = calls('mpegts/mux/grid').length
      await minutes(1)
      expect(calls('mpegts/mux/grid')).toHaveLength(polls)
    } finally {
      vi.useRealTimers()
    }
  })
})

describe('DvbMuxTreeView add a sub-mux', () => {
  const addButton = (w: Wrapper, text: string) => rowOf(w, text).find('button.mux-tree__addsub')

  it('offers it for a mux whose stream a stage takes, not for a group or a mux without stages', async () => {
    const s = server()
    multistream(s)
    thor(s)
    muxOf(s, 'i1').stream_kind = ''
    s.networks[0].num_mux = 7
    const w = await mountTree(s)
    await expand(w, 'Astra (7)')
    await expand(w, 'IPTV Automatic Network')
    /* TS: MPE; BBFrames: their stages */
    expect(addButton(w, '11494H').exists()).toBe(true)
    expect(addButton(w, '12226V').exists()).toBe(true)
    expect(addButton(w, 'ISI 14').exists()).toBe(true)
    expect(addButton(w, 'ISI 171').exists()).toBe(false)
    /* a server that does not say what the mux gives */
    expect(addButton(w, 'Channel One').exists()).toBe(false)
    await addButton(w, '12226V').trigger('click')
    expect(w.find('button.add-sub-stub').text()).toBe(`12226V GS ${STAGES.length}`)
  })

  it('offers it nowhere when the server has no stages', async () => {
    const s = server()
    s.gate = (ep) => (ep === 'decap/stage/list' ? Promise.reject(new Error('no such API')) : undefined)
    const w = await mountTree(s)
    await expand(w, 'Astra (1)')
    expect(addButton(w, '11494H').exists()).toBe(false)
    /* and says nothing about it */
    expect(w.find('.mux-tree__error').exists()).toBe(false)
    /* Reload asks again */
    s.gate = undefined
    await button(w, 'Reload').trigger('click')
    await flushPromises()
    expect(addButton(w, '11494H').exists()).toBe(true)
  })

  it('adds the sub-mux by its chain and shows it below its mux', async () => {
    const s = server()
    multistream(s)
    s.create = [{ uuid: 't1c' }]
    const w = await mountTree(s)
    await expand(w, 'Astra (4)')
    await expand(w, '12226V')
    expect(shows(w, 'ISI 3')).toBe(false)
    await addButton(w, '12226V').trigger('click')
    s.muxes.push(subMux('t1c', 't1', '12226V', 'bbf-ts stream=5', '', { scan_state: 1 }))
    await w.find('button.add-sub-stub').trigger('click')
    await flushPromises()
    expect(calls('decap/submux/create')).toEqual([{ uuid: 't1', chain: 'bbf-ts stream=5' }])
    /* the transponder was closed: open again for the new stream, the active row */
    expect(shows(w, 'stream=5')).toBe(true)
    expect(rowOf(w, 'stream=5').classes()).toContain('mux-tree__row--active')
    expect(w.find('button.add-sub-stub').exists()).toBe(false)
  })

  it('sends the label, and opens the group the new sub-mux is in', async () => {
    const s = server()
    thor(s)
    s.create = [{ uuid: 'g9' }]
    const w = await mountTree(s)
    await expand(w, 'Astra (5)')
    await expand(w, 'ISI 171')
    expect(shows(w, 'NRK Riks')).toBe(false)
    await addButton(w, '10717V').trigger('click')
    s.muxes.push(subMux('g9', 'g', '10717V', 'gse stream=171 / dab-edi 239.1.2.3:1234', 'Riks'))
    await w.find('button.add-sub-stub-label').trigger('click')
    await flushPromises()
    expect(calls('decap/submux/create')).toEqual([
      { uuid: 'g', chain: 'gse stream=171 / dab-edi 239.1.2.3:1234', label: 'Riks' },
    ])
    expect(shows(w, 'NRK Riks')).toBe(true)
    const riks = w.findAll('tbody tr').find((tr) => tr.text().trim().startsWith('Riks'))
    expect(riks?.attributes('aria-level')).toBe('5')
    expect(riks?.classes()).toContain('mux-tree__row--active')
  })

  it('keeps the dialog and what was typed in while the server answers, says a refusal there', async () => {
    const s = server()
    /* as the server refuses: HTTP 400 without a body (api_decap.c sets no answer) */
    let refuse: () => void = () => {}
    s.gate = (ep) =>
      ep === 'decap/submux/create'
        ? new Promise<void>((_, reject) => (refuse = () => reject(new ApiError(400, 'Bad Request'))))
        : undefined
    const w = await mountTree(s)
    await expand(w, 'Astra (1)')
    const before = calls('mpegts/mux/grid').length
    await addButton(w, '11494H').trigger('click')
    await w.find('button.add-sub-stub').trigger('click')
    await flushPromises()
    expect(w.find('.add-sub-dialog-stub').attributes('data-busy')).toBe('true')
    refuse()
    await flushPromises()
    expect(w.find('.add-sub-dialog-stub').attributes('data-busy')).toBe('false')
    expect(w.find('.add-sub-stub-error').text()).toMatch(/^Failed to add the sub-mux: The server rejected the change/)
    expect(stubs.toast.error).not.toHaveBeenCalled()
    expect(calls('mpegts/mux/grid')).toHaveLength(before)
    /* opened again: nothing said yet */
    w.findComponent({ name: 'MuxAddSubMuxDialog' }).vm.$emit('close')
    await flushPromises()
    expect(w.find('.add-sub-dialog-stub').exists()).toBe(false)
    await addButton(w, '11494H').trigger('click')
    expect(w.find('.add-sub-stub-error').text()).toBe('')
  })

  it('says the reason the server gives for a refusal, the dialog stays', async () => {
    const s = server()
    /* as api_decap.c answers a chain it does not take: HTTP 200, the reason in "error" */
    s.create = [{ error: 'stage "foo" not known' }]
    const w = await mountTree(s)
    await expand(w, 'Astra (1)')
    const before = calls('mpegts/mux/grid').length
    await addButton(w, '11494H').trigger('click')
    await w.find('button.add-sub-stub').trigger('click')
    await flushPromises()
    expect(w.find('.add-sub-dialog-stub').exists()).toBe(true)
    expect(w.find('.add-sub-stub-error').text()).toBe('Failed to add the sub-mux: stage "foo" not known')
    expect(stubs.toast.error).not.toHaveBeenCalled()
    expect(calls('mpegts/mux/grid')).toHaveLength(before)
  })
})
