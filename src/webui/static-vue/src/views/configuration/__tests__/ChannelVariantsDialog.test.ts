// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Tvheadend contributors

/*
 * ChannelVariantsDialog — the groups the server proposes are shown, edited
 * and applied. The API is a small fake server below.
 */
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest'
import { flushPromises, mount } from '@vue/test-utils'
import PrimeVue from 'primevue/config'
import { DIALOG_PASSTHROUGH_STUB } from '@/components/__tests__/__helpers__/idnodeEditorTestUtils'

const stubs = await vi.hoisted(() => import('@/test/__helpers__/gridViewTestUtils'))
vi.mock('@/api/client', () => stubs.apiClient)
vi.mock('@/composables/useToastNotify', () => stubs.toastNotify)

import ChannelVariantsDialog from '../ChannelVariantsDialog.vue'
import {
  addService,
  applyConf,
  defaultName,
  groupOf,
  groupProblem,
  isEdited,
  keepEdits,
  removeService,
  sameGroup,
  setDefault,
  shownGroups,
  variantNames,
  type Proposal,
} from '../channelVariants'

stubs.resetEachTest()

function service(uuid: string, name: string, variant: string, channel?: string) {
  return {
    uuid,
    name,
    sid: 13300,
    mux: '11273.25H',
    variant,
    channels: channel ? [{ uuid: channel, name }] : [],
  }
}

function orf(over: Partial<Proposal> = {}): Proposal {
  return {
    name: 'ORF2O HD',
    common_name: 'ORF2 HD',
    network: '19.2E',
    sure: 1,
    done: 0,
    channel: 'c1',
    default: 'O',
    services: [
      service('s1', 'ORF2O HD', 'O', 'c1'),
      service('s2', 'ORF2T HD', 'T', 'c2'),
      service('s3', 'ORF2W HD', 'W'),
    ],
    ...over,
  }
}

function other(over: Partial<Proposal> = {}): Proposal {
  return {
    name: 'Shop A',
    common_name: 'Shop A',
    network: '13E',
    sure: 0,
    done: 0,
    default: 'Shop A',
    services: [service('x1', 'Shop A', 'Shop A'), service('x2', 'Market', 'Market')],
    ...over,
  }
}

describe('channelVariants', () => {
  it('takes the name that all have in common, and the channel that has one of them', () => {
    const g = groupOf(orf())
    expect(g).toMatchObject({ name: 'ORF2 HD', channel: 'c1', defaultService: 's1', picked: false })
    expect(defaultName(g)).toBe('O')
    expect(g.channels.map((c) => c.uuid)).toEqual(['c1', 'c2'])
    expect(groupProblem(g)).toBe('')
  })

  it('makes a new channel where none has the services', () => {
    expect(groupOf(other()).channel).toBe('')
  })

  it('keeps the default with its service while the name is typed', () => {
    const g = groupOf(orf())
    /* on the way from "O" to "Tirol-Ost" the name is that of another variant */
    for (const typed of ['', 'T', 'Tirol-Ost']) g.services[0].variant = typed
    expect(defaultName(g)).toBe('Tirol-Ost')
    expect(g.services[1].variant).toBe('T')
  })

  it('chooses the default by the name of a variant in use, and has none without its service', () => {
    const g = groupOf(orf())
    setDefault(g, 'W')
    expect(g.defaultService).toBe('s3')
    setDefault(g, 'no such')
    expect(g.defaultService).toBe('s3')
    g.services[2].use = false
    expect(defaultName(g)).toBe('')
    expect(groupProblem(g)).toBe('default')
  })

  it('keeps what was edited in groups not applied over a new load', () => {
    const old = [groupOf(orf()), groupOf(other())]
    expect(old.some(isEdited)).toBe(false)
    old[0].services[1].variant = 'Tirol'
    old[0].picked = true
    old[1].name = 'Shops'
    const fresh = [orf({ done: 1 }), other({ network: '13.0E' })].map(groupOf)
    /* the first one was applied: as the server has it now */
    const kept = keepEdits(fresh, old, new Set([old[0].id]))
    expect(kept[0]).toBe(fresh[0])
    /* the other keeps the name typed, with what the server tells now */
    expect(kept[1]).toMatchObject({ name: 'Shops', network: '13.0E' })
    expect(isEdited(kept[1])).toBe(true)
    /* nothing applied: both keep theirs; a group not edited is the new one */
    const none = keepEdits(fresh, old, new Set())
    expect(none[0]).toMatchObject({ picked: true, done: true })
    expect(none[0].services[1].variant).toBe('Tirol')
    expect(keepEdits(fresh, [groupOf(orf())], new Set())[0]).toBe(fresh[0])
  })

  it('takes the channel of the new load when the chosen one is gone', () => {
    const old = groupOf(orf())
    old.channel = 'c2'
    old.name = 'ORF 2'
    const fresh = groupOf(
      orf({
        services: [
          service('s1', 'ORF2O HD', 'O', 'c1'),
          service('s2', 'ORF2T HD', 'T'),
          service('s3', 'ORF2W HD', 'W'),
        ],
      })
    )
    expect(keepEdits([fresh], [old], new Set())[0]).toMatchObject({ name: 'ORF 2', channel: 'c1' })
  })

  it('counts services of one name as one variant', () => {
    const g = groupOf(orf())
    g.services[2].variant = ' T '
    expect(variantNames(g)).toEqual(['O', 'T'])
  })

  it('tells what is missing', () => {
    const g = groupOf(orf())
    g.name = ' '
    expect(groupProblem(g)).toBe('name')
    g.name = 'ORF2 HD'
    g.services[1].variant = ''
    expect(groupProblem(g)).toBe('variant')
    g.services[1].use = false
    expect(groupProblem(g)).toBe('')
    g.services[0].use = false
    expect(groupProblem(g)).toBe('single')
    g.services[1].use = true
    g.services[1].variant = 'T'
    expect(groupProblem(g)).toBe('default')
  })

  it('sends only the services used, trimmed, and no removal without the move', () => {
    const g = groupOf(orf())
    g.name = ' ORF2 HD '
    g.services[1].variant = ' Tirol '
    g.services[2].use = false
    expect(applyConf(g, false, true)).toEqual({
      channel: 'c1',
      name: 'ORF2 HD',
      default: 'O',
      move: false,
      remove_empty: false,
      services: [
        { uuid: 's1', variant: 'O' },
        { uuid: 's2', variant: 'Tirol' },
      ],
      remove: [],
    })
  })

  it('keeps the name that a channel was given, and suggests one for the others', () => {
    /* the channel has the name of one of its services, set by hand or automatically */
    expect(groupOf(orf()).name).toBe('ORF2 HD')
    expect(groupOf(orf({ name: 'ORF 2 (S2)', autoname: 1 })).name).toBe('ORF2 HD')
    /* it was named by hand, or has its variants already */
    expect(groupOf(orf({ name: 'ORF 2' })).name).toBe('ORF 2')
    expect(groupOf(orf({ has_variants: 1, done: 1 })).name).toBe('ORF2O HD')
    /* no channel yet */
    expect(groupOf(other({ name: 'Shop A', common_name: 'Shop' })).name).toBe('Shop')
  })

  it('shows a channel that has variants as it is, and takes out what is unticked', () => {
    const g = groupOf(
      orf({
        name: 'ORF 2',
        has_variants: 1,
        services: [
          service('s1', 'ORF2O HD', 'O', 'c1'),
          service('s2', 'ORF2T HD', 'T', 'c1'),
          service('s3', 'ORF2W HD', 'W', 'c1'),
          service('s4', 'ORF2St HD', 'St', 'c4'),
        ],
      })
    )
    expect(g.services.map((s) => s.use)).toEqual([true, true, true, false])
    expect(isEdited(g)).toBe(false)
    g.services[1].use = false
    expect(isEdited(g)).toBe(true)
    const conf = applyConf(g, true, false)
    expect(conf.services.map((s) => s.uuid)).toEqual(['s1', 's3'])
    /* (the one that is in another channel has nothing to leave) */
    expect(conf.remove).toEqual(['s2'])
    g.channel = 'c4'
    expect(applyConf(g, true, false).remove).toEqual(['s4'])
    g.channel = ''
    expect(applyConf(g, true, false).remove).toEqual([])
  })

  it('adds a service by hand, with its channel to choose, and takes it out again', () => {
    const g = groupOf(orf())
    const n = { ...service('s9', 'ORF2N HD', 'N', 'c9'), network: '19.2E', mux: '11302.75H' }
    addService(g, n)
    addService(g, n)
    expect(g.services.map((s) => s.uuid)).toEqual(['s1', 's2', 's3', 's9'])
    expect(g.services[3]).toMatchObject({ use: true, added: true, variant: 'N' })
    expect(g.channels.map((c) => c.uuid)).toEqual(['c1', 'c2', 'c9'])
    expect(isEdited(g)).toBe(true)
    expect(applyConf(g, true, false).services).toContainEqual({ uuid: 's9', variant: 'N' })

    g.channel = 'c9'
    g.defaultService = 's9'
    removeService(g, 's9')
    expect(g.services.map((s) => s.uuid)).toEqual(['s1', 's2', 's3'])
    expect(g.channel).toBe('c1')
    expect(g.defaultService).toBe('s1')
    expect(isEdited(g)).toBe(false)
    /* (one of the server's group is not taken out, it is unticked) */
    removeService(g, 's1')
    expect(g.services).toHaveLength(3)
  })

  it('keeps a service added by hand over a new load of a group not applied', () => {
    const old = [groupOf(orf())]
    addService(old[0], service('s9', 'ORF2N HD', 'N', 'c9'))
    old[0].services[3].variant = 'Niederösterreich'
    old[0].channel = 'c9'
    const [g] = keepEdits([groupOf(orf())], old, new Set())
    expect(g.services.map((s) => [s.uuid, s.variant])).toContainEqual(['s9', 'Niederösterreich'])
    expect(g.channel).toBe('c9')
    /* applied: as the server has it now */
    const [a] = keepEdits([groupOf(orf())], old, new Set([old[0].id]))
    expect(a.services).toHaveLength(3)
  })

  it('keeps what was edited in a group that has got another service, or lost one', () => {
    const old = groupOf(orf())
    old.name = 'ORF zwei'
    old.services[1].variant = 'Tirol'
    const more = orf({ services: [...orf().services, service('s9', 'ORF2N HD', 'N')] })
    const less = orf({ services: orf().services.slice(0, 2) })
    for (const p of [more, less]) {
      const lost: string[] = []
      const [, g] = keepEdits([groupOf(other()), groupOf(p)], [old], new Set(), lost)
      expect(g.name).toBe('ORF zwei')
      expect(g.services.map((s) => s.variant).slice(0, 2)).toEqual(['O', 'Tirol'])
      expect(g.services).toHaveLength(p.services.length)
      expect(lost).toEqual([])
    }
  })

  it('reports an edited group that no longer exists', () => {
    const old = groupOf(orf())
    old.name = 'ORF zwei'
    /* (one of three services is not enough to be the same group) */
    const rest = orf({ services: [orf().services[0], service('s8', 'ORF1 HD', '1')] })
    const lost: string[] = []
    const fresh = [groupOf(rest)]
    expect(keepEdits(fresh, [old], new Set(), lost)[0]).toBe(fresh[0])
    expect(lost).toEqual(['ORF zwei'])
  })

  it('distinguishes two groups that were put into the same channel', () => {
    const hd = orf()
    const sd = orf({
      services: [service('d1', 'ORF2O', 'O'), service('d2', 'ORF2T', 'T'), service('d3', 'ORF2W', 'W')],
    })
    const old = [groupOf(hd), groupOf(sd)]
    old[1].name = 'ORF zwei'
    /* the first one was applied, so each also has the services of the other */
    const fresh = [
      groupOf(orf({ services: [...hd.services, ...sd.services] })),
      groupOf(orf({ services: [...sd.services, ...hd.services] })),
    ]
    const kept = keepEdits(fresh, old, new Set([old[0].id]))
    expect(kept.map((g) => g.name)).toEqual(['ORF2 HD', 'ORF zwei'])
    expect(sameGroup(fresh, old[0])).toBe(fresh[0].id)
    expect(sameGroup(fresh, old[1])).toBe(fresh[1].id)
  })

  it('finds the group again that has more services after the apply', () => {
    const old = groupOf(orf())
    const more = orf({ services: [...orf().services, service('s9', 'ORF2N HD', 'N', 'c1')] })
    const fresh = [groupOf(other()), groupOf(more)]
    expect(fresh[1].id).not.toBe(old.id)
    expect(sameGroup(fresh, old)).toBe(fresh[1].id)
    expect(sameGroup([groupOf(other())], old)).toBe('')
  })

  it('filters by name of a service, network, certainty and what is done', () => {
    const all = [groupOf(orf()), groupOf(other()), groupOf(orf({ done: 1, network: '13E' }))]
    const f = { text: '', network: '', unsure: false, done: false }
    expect(shownGroups(all, f)).toHaveLength(1)
    expect(shownGroups(all, { ...f, unsure: true, done: true })).toHaveLength(3)
    expect(shownGroups(all, { ...f, unsure: true, text: 'MARKET' })).toEqual([all[1]])
    expect(shownGroups(all, { ...f, done: true, network: '13E' })).toEqual([all[2]])
    /* a group that was found stays in the list while its name is changed */
    all[0].name = 'ORF 2'
    expect(shownGroups(all, { ...f, text: 'orf2 hd' })).toEqual([all[0]])
    expect(shownGroups(all, { ...f, text: 'orf 2' })).toEqual([all[0]])
  })
})

describe('ChannelVariantsDialog', () => {
  let proposals: Proposal[]
  let applied: unknown[]
  let applyAnswer: () => Promise<unknown>
  let searches: unknown[]
  let searchAnswer: () => Promise<unknown>

  beforeEach(() => {
    proposals = [orf(), other()]
    applied = []
    applyAnswer = () => Promise.resolve({ uuid: ['c1'] })
    searches = []
    searchAnswer = () =>
      Promise.resolve({
        entries: [
          { ...service('s3', 'ORF2W HD', 'W'), network: '19.2E' },
          { ...service('s9', 'ORF2W HD', 'W', 'c9'), network: 'File', mux: 'orf.ts' },
        ],
        more: 0,
      })
    stubs.apiMock.mockImplementation((ep: string, params: { conf?: unknown }) => {
      if (ep === 'channel/variants/proposals') return Promise.resolve({ entries: proposals })
      if (ep === 'channel/variants/apply') {
        applied.push(params.conf)
        return applyAnswer()
      }
      if (ep === 'channel/variants/services') {
        searches.push(params)
        return searchAnswer()
      }
      return Promise.reject(new Error(`unexpected ${ep}`))
    })
  })

  afterEach(() => {
    vi.useRealTimers()
  })

  /* type into the search for services to add, and wait for the answer */
  async function searchFor(w: Awaited<ReturnType<typeof open>>, text: string) {
    await w.find('.cv-add-text').setValue(text)
    vi.advanceTimersByTime(300)
    await flushPromises()
  }

  async function open() {
    const w = mount(ChannelVariantsDialog, {
      props: { visible: true },
      global: { plugins: [PrimeVue], stubs: { Dialog: DIALOG_PASSTHROUGH_STUB } },
    })
    await flushPromises()
    return w
  }

  it('can be mounted closed and loads nothing until it is opened', async () => {
    const w = mount(ChannelVariantsDialog, {
      props: { visible: false },
      global: { plugins: [PrimeVue], stubs: { Dialog: DIALOG_PASSTHROUGH_STUB } },
    })
    await flushPromises()
    expect(stubs.apiMock).not.toHaveBeenCalled()
    await w.setProps({ visible: true })
    await flushPromises()
    expect(w.findAll('.cv-item')).toHaveLength(1)
  })

  it('shows the groups that are sure, the first one with its services', async () => {
    const w = await open()
    expect(w.findAll('.cv-item')).toHaveLength(1)
    expect(w.findAll('.cv-variant').map((i) => (i.element as HTMLInputElement).value)).toEqual([
      'O',
      'T',
      'W',
    ])
    await w.find('.cv-unsure').setValue(true)
    expect(w.findAll('.cv-item')).toHaveLength(2)
  })

  it('applies the ticked group with the names typed in', async () => {
    const w = await open()
    expect(w.find('.cv-apply').attributes('disabled')).toBeDefined()
    await w.findAll('.cv-variant')[0].setValue('Oberösterreich')
    await w.find('.cv-item input').setValue(true)
    await w.find('.cv-apply').trigger('click')
    await flushPromises()
    expect(applied).toEqual([
      [
        {
          channel: 'c1',
          name: 'ORF2 HD',
          default: 'Oberösterreich',
          move: true,
          remove_empty: false,
          services: [
            { uuid: 's1', variant: 'Oberösterreich' },
            { uuid: 's2', variant: 'T' },
            { uuid: 's3', variant: 'W' },
          ],
          remove: [],
        },
      ],
    ])
  })

  it('shows that an unticked service leaves the channel', async () => {
    const w = await open()
    expect(w.find('.cv-unused').exists()).toBe(false)
    const use = w.findAll('.cv-table input[type=checkbox]')
    await use[0].setValue(false)
    await use[1].setValue(false)
    expect(w.findAll('.cv-unused').map((e) => e.text())).toEqual([
      'Leaves the channel',
      'Not in the channel',
    ])
  })

  it('clears the error of a search when the next one succeeds', async () => {
    vi.useFakeTimers()
    searchAnswer = () => Promise.reject(new Error('server is busy'))
    const w = await open()
    await searchFor(w, 'orf')
    expect(w.find('.cv-search-error').text()).toContain('server is busy')
    searchAnswer = () => Promise.resolve({ entries: [], more: 0 })
    await searchFor(w, 'orf2')
    expect(w.find('.cv-search-error').exists()).toBe(false)
  })

  it('reports a failed apply in a message if the dialog was closed', async () => {
    let fail: (e: Error) => void = () => {}
    applyAnswer = () => new Promise((_, no) => (fail = no))
    const w = await open()
    await w.find('.cv-item input').setValue(true)
    await w.find('.cv-apply').trigger('click')
    await w.setProps({ visible: false })
    fail(new Error('no such service'))
    await flushPromises()
    expect(stubs.toast.error).toHaveBeenCalledWith(expect.stringContaining('no such service'))
  })

  it('does not apply a group with a service without a name, and says why', async () => {
    const w = await open()
    await w.find('.cv-item input').setValue(true)
    await w.findAll('.cv-variant')[1].setValue('')
    expect(w.find('.cv-apply').attributes('disabled')).toBeDefined()
    expect(w.text()).toContain('Every service needs the name of its variant')
  })

  it('does not apply a ticked group that the filter hides', async () => {
    const w = await open()
    await w.find('.cv-item input').setValue(true)
    await w.find('.cv-search').setValue('nothing like it')
    expect(w.findAll('.cv-item')).toHaveLength(0)
    expect(w.find('.cv-apply').attributes('disabled')).toBeDefined()
  })

  function loadsDone(): number {
    return stubs.apiMock.mock.calls.filter((c) => c[0] === 'channel/variants/proposals').length
  }

  function typed(w: Awaited<ReturnType<typeof open>>): string[] {
    return w.findAll('.cv-variant').map((i) => (i.element as HTMLInputElement).value)
  }

  it('keeps what was typed when the apply fails, and loads nothing over it', async () => {
    applyAnswer = () => Promise.reject(new Error('no such service'))
    const w = await open()
    await w.findAll('.cv-variant')[1].setValue('Tirol')
    await w.find('.cv-item input').setValue(true)
    await w.find('.cv-apply').trigger('click')
    await flushPromises()
    expect(w.find('[role=alert]').text()).toContain('no such service')
    expect(loadsDone()).toBe(1)
    expect(typed(w)).toEqual(['O', 'Tirol', 'W'])
    expect((w.find('.cv-item input').element as HTMLInputElement).checked).toBe(true)
    /* and it can be sent again as it is */
    expect(w.find('.cv-apply').attributes('disabled')).toBeUndefined()
  })

  it('keeps the group that was not applied as it was typed, and tells', async () => {
    applyAnswer = () => Promise.resolve({ uuid: ['c1'], failed: [1] })
    const w = await open()
    await w.find('.cv-unsure').setValue(true)
    const ticks = w.findAll('.cv-item input')
    await ticks[0].setValue(true)
    await w.findAll('.cv-variant')[1].setValue('Tirol')
    await ticks[1].setValue(true)
    await w.findAll('.cv-variant')[1].setValue('Markt')
    await w.find('.cv-apply').trigger('click')
    await flushPromises()
    expect(w.find('[role=alert]').text()).toContain('not applied')
    expect(loadsDone()).toBe(2)
    /* the second group is still the current one, ticked, with its name */
    expect(typed(w)).toEqual(['Shop A', 'Markt'])
    const after = w.findAll('.cv-item input').map((i) => (i.element as HTMLInputElement).checked)
    expect(after).toEqual([false, true])
    /* the first one was applied: as the server has it */
    await w.findAll('.cv-item__name')[0].trigger('click')
    expect(typed(w)).toEqual(['O', 'T', 'W'])
  })

  it('keeps the default with its service while its name is typed', async () => {
    const w = await open()
    const first = w.findAll('.cv-variant')[0]
    for (const name of ['', 'T', 'Tirol-Ost']) await first.setValue(name)
    expect((w.find('.cv-default').element as HTMLSelectElement).value).toBe('Tirol-Ost')
    await w.find('.cv-default').setValue('W')
    await w.find('.cv-item input').setValue(true)
    await w.find('.cv-apply').trigger('click')
    await flushPromises()
    expect((applied[0] as { default: string }[])[0].default).toBe('W')
  })

  it('sends nothing while the groups are loading', async () => {
    let answer: (v: unknown) => void = () => {}
    const w = await open()
    await w.find('.cv-item input').setValue(true)
    await w.find('.cv-apply').trigger('click')
    await flushPromises()
    expect(applied).toHaveLength(1)
    /* the load after the apply is still on its way */
    stubs.apiMock.mockImplementation((ep: string, params: { conf?: unknown }) => {
      if (ep === 'channel/variants/proposals') return new Promise((r) => (answer = r))
      applied.push(params.conf)
      return applyAnswer()
    })
    await w.find('.cv-item input').setValue(true)
    await w.find('.cv-apply').trigger('click')
    await flushPromises()
    expect(applied).toHaveLength(2)
    expect(w.find('.cv-apply').attributes('disabled')).toBeDefined()
    await w.find('.cv-apply').trigger('click')
    await flushPromises()
    expect(applied).toHaveLength(2)
    answer({ entries: proposals })
    await flushPromises()
    expect(w.find('.cv-apply').attributes('disabled')).toBeDefined() /* (nothing ticked now) */
  })

  it('searches the services to add by a part of their name, not at every key', async () => {
    vi.useFakeTimers({ toFake: ['setTimeout', 'clearTimeout'] })
    const w = await open()
    await w.find('.cv-add-text').setValue('o')
    vi.advanceTimersByTime(300)
    await w.find('.cv-add-text').setValue('or')
    vi.advanceTimersByTime(100)
    await w.find('.cv-add-text').setValue('orf2w')
    vi.advanceTimersByTime(299)
    expect(searches).toEqual([])
    vi.advanceTimersByTime(1)
    await flushPromises()
    expect(searches).toEqual([{ text: 'orf2w', name: 'ORF2 HD' }])
    /* (the one the group has is not offered again) */
    const rows = w.findAll('.cv-found tr')
    expect(rows).toHaveLength(1)
    expect(rows[0].text()).toContain('File · orf.ts')
  })

  it('adds a found service, ticks the group and applies it with the others', async () => {
    vi.useFakeTimers({ toFake: ['setTimeout', 'clearTimeout'] })
    const w = await open()
    await searchFor(w, 'orf2w')
    await w.find('.cv-add-service').trigger('click')
    expect(w.findAll('.cv-variant')).toHaveLength(4)
    expect(w.find('.cv-found').exists()).toBe(false)
    expect(w.find('.cv-none').text()).toContain('in the group already')
    expect((w.find('.cv-item input').element as HTMLInputElement).checked).toBe(true)
    await w.findAll('.cv-variant')[3].setValue('Wien (file)')
    proposals = [
      orf({
        done: 1,
        services: [...orf().services, service('s9', 'ORF2W HD', 'Wien (file)', 'c1')],
      }),
      other(),
    ]
    await w.find('.cv-done').setValue(true)
    await w.find('.cv-apply').trigger('click')
    await flushPromises()
    expect((applied[0] as { services: unknown[] }[])[0].services).toEqual([
      { uuid: 's1', variant: 'O' },
      { uuid: 's2', variant: 'T' },
      { uuid: 's3', variant: 'W' },
      { uuid: 's9', variant: 'Wien (file)' },
    ])
    /* the group stays the one shown, as the server has it now: nothing to take out */
    expect(w.findAll('.cv-variant')).toHaveLength(4)
    expect(w.find('.cv-remove-service').exists()).toBe(false)
    expect((w.find('.cv-add-text').element as HTMLInputElement).value).toBe('')
  })

  it('takes a service added by hand out again', async () => {
    vi.useFakeTimers({ toFake: ['setTimeout', 'clearTimeout'] })
    const w = await open()
    await searchFor(w, 'orf2w')
    await w.find('.cv-add-service').trigger('click')
    expect(w.findAll('.cv-remove-service')).toHaveLength(1)
    await w.find('.cv-remove-service').trigger('click')
    expect(w.findAll('.cv-variant')).toHaveLength(3)
    expect(w.findAll('.cv-found tr')).toHaveLength(1)
  })

  it('tells when nothing is found, and when there is more than is shown', async () => {
    vi.useFakeTimers({ toFake: ['setTimeout', 'clearTimeout'] })
    const w = await open()
    searchAnswer = () => Promise.resolve({ entries: [], more: 0 })
    await searchFor(w, 'xyz')
    expect(w.find('.cv-none').text()).toContain('No such services')
    expect(w.find('.cv-hint').exists()).toBe(false)
    searchAnswer = () => Promise.resolve({ entries: [service('s9', 'Shop 1', '1')], more: 1 })
    await searchFor(w, 'shop')
    expect(w.findAll('.cv-found tr')).toHaveLength(1)
    expect(w.find('.cv-hint').exists()).toBe(true)
    /* too short a text: nothing is asked, what was found is gone */
    await searchFor(w, 's')
    expect(searches).toHaveLength(2)
    expect(w.find('.cv-found').exists()).toBe(false)
    expect(w.find('.cv-none').exists()).toBe(false)
  })

  it('drops what was found for another group', async () => {
    vi.useFakeTimers({ toFake: ['setTimeout', 'clearTimeout'] })
    const w = await open()
    await w.find('.cv-unsure').setValue(true)
    await searchFor(w, 'orf2w')
    expect(w.find('.cv-found').exists()).toBe(true)
    await w.findAll('.cv-item__name')[1].trigger('click')
    expect(w.find('.cv-found').exists()).toBe(false)
    expect((w.find('.cv-add-text').element as HTMLInputElement).value).toBe('')
  })

  it('clears the service search when it is closed', async () => {
    vi.useFakeTimers({ toFake: ['setTimeout', 'clearTimeout'] })
    const w = await open()
    await searchFor(w, 'orf2w')
    expect(w.find('.cv-found').exists()).toBe(true)
    await w.setProps({ visible: false })
    await w.setProps({ visible: true })
    await flushPromises()
    expect(w.find('.cv-found').exists()).toBe(false)
    expect((w.find('.cv-add-text').element as HTMLInputElement).value).toBe('')
  })
}, 30_000)
