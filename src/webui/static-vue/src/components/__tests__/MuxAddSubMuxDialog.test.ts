// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Tvheadend contributors

/*
 * MuxAddSubMuxDialog — unit tests. The chain of stages of a new sub-mux:
 * which stages it offers, the stage after one that gives no TS, the chain
 * and label it emits, and that it opens empty.
 */
import { afterEach, describe, expect, it } from 'vitest'
import { enableAutoUnmount, mount } from '@vue/test-utils'
import PrimeVue from 'primevue/config'
import MuxAddSubMuxDialog from '../MuxAddSubMuxDialog.vue'
import { DIALOG_PASSTHROUGH_STUB } from './__helpers__/idnodeEditorTestUtils'
import type { DecapStage } from '@/views/configuration/muxTree'

const STAGES: DecapStage[] = [
  { name: 'mpe', title: 'MPE datagram sections', in: 'TS', out: 'IP' },
  { name: 'udp-ts', title: 'TS in UDP', in: 'IP', out: 'TS' },
  { name: 'bbf-ts', title: 'TS in BBFrames', in: 'GS', out: 'TS' },
  { name: 'gse', title: 'GSE', in: 'GS', out: 'IP' },
  { name: 'dab-edi', title: 'DAB ensemble in UDP (EDI)', in: 'IP', out: 'TS' },
  { name: 'dab-eti', title: 'DAB ensemble as ETI-NA', in: 'TS', out: 'TS' },
  { name: 'dab-air', title: 'DAB on air', in: 'IQ', out: 'TS' },
]

function mountDialog(kind = 'GS', visible = true, stages: DecapStage[] = STAGES) {
  return mount(MuxAddSubMuxDialog, {
    props: { visible, muxName: '12226V', kind, stages },
    global: { plugins: [PrimeVue], stubs: { Dialog: DIALOG_PASSTHROUGH_STUB } },
  })
}

type Wrapper = ReturnType<typeof mountDialog>

const selects = (w: Wrapper) => w.findAll('select.mux-add-sub__stage')
const addresses = (w: Wrapper) => w.findAll('input.mux-add-sub__address')
const labelInput = (w: Wrapper) => w.find('input.mux-add-sub__name')
const addButton = (w: Wrapper) => w.find('.mux-add-sub__add')
const options = (w: Wrapper, i: number) =>
  selects(w)[i]
    .findAll('option')
    .map((o) => o.attributes('value'))
    .filter(Boolean)

enableAutoUnmount(afterEach)

describe('MuxAddSubMuxDialog', () => {
  it('names the mux and offers the stages that take its stream', () => {
    const w = mountDialog('GS')
    expect(w.text()).toContain('12226V')
    expect(options(w, 0)).toEqual(['bbf-ts', 'gse'])
    expect(addButton(w).attributes('disabled')).toBeDefined()
    expect(options(mountDialog('TS'), 0)).toEqual(['mpe', 'dab-eti'])
  })

  it('emits the chain of one stage and its address, by the button and by Enter', async () => {
    const w = mountDialog('GS')
    await selects(w)[0].setValue('bbf-ts')
    await addresses(w)[0].setValue(' stream=5 ')
    expect(w.find('.mux-add-sub__chain').text()).toContain('bbf-ts stream=5')
    await addButton(w).trigger('click')
    await addresses(w)[0].setValue('')
    await addresses(w)[0].trigger('keydown', { key: 'Enter' })
    expect(w.emitted('add')).toEqual([[{ chain: 'bbf-ts stream=5', label: '' }], [{ chain: 'bbf-ts', label: '' }]])
  })

  it('asks for the stage after one that gives no TS, and emits the whole chain with the label', async () => {
    const w = mountDialog('GS')
    await selects(w)[0].setValue('gse')
    await addresses(w)[0].setValue('stream=171')
    expect(selects(w)).toHaveLength(2)
    expect(options(w, 1)).toEqual(['udp-ts', 'dab-edi'])
    expect(addButton(w).attributes('disabled')).toBeDefined()
    await selects(w)[1].setValue('dab-edi')
    await addresses(w)[1].setValue('239.199.2.1:1234')
    await labelInput(w).setValue(' NRK Riks ')
    await labelInput(w).trigger('keydown', { key: 'Enter' })
    expect(w.emitted('add')).toEqual([
      [{ chain: 'gse stream=171 / dab-edi 239.199.2.1:1234', label: 'NRK Riks' }],
    ])
    /* a stage that gives a TS ends the chain again */
    await selects(w)[0].setValue('bbf-ts')
    expect(selects(w)).toHaveLength(1)
  })

  it('takes the only stage there is, and adds nothing with a "/" in an address', async () => {
    const w = mountDialog('IQ')
    expect((selects(w)[0].element as HTMLSelectElement).value).toBe('dab-air')
    expect(addButton(w).attributes('disabled')).toBeUndefined()
    await addresses(w)[0].setValue('block=12C / x')
    expect(addButton(w).attributes('disabled')).toBeDefined()
    expect(w.find('.mux-add-sub__error').exists()).toBe(true)
    await addresses(w)[0].trigger('keydown', { key: 'Enter' })
    expect(w.emitted('add')).toBeUndefined()
  })

  it('says when no stage takes the stream', () => {
    const w = mountDialog('TS', true, [STAGES[2]])
    expect(w.find('[role="alert"]').text()).toContain('No stage')
    expect(addButton(w).attributes('disabled')).toBeDefined()
  })

  it('opens empty each time', async () => {
    const w = mountDialog('GS')
    await selects(w)[0].setValue('gse')
    await labelInput(w).setValue('x')
    await w.setProps({ visible: false })
    await w.setProps({ visible: true })
    expect(selects(w)).toHaveLength(1)
    expect((selects(w)[0].element as HTMLSelectElement).value).toBe('')
    expect((labelInput(w).element as HTMLInputElement).value).toBe('')
  })

  it('waits for the answer with what was typed in, and says a refusal', async () => {
    const w = mountDialog('GS')
    await selects(w)[0].setValue('bbf-ts')
    await addresses(w)[0].setValue('stream=5')
    await labelInput(w).setValue('Five')
    await w.setProps({ busy: true })
    expect(addButton(w).attributes('disabled')).toBeDefined()
    expect(addButton(w).text()).toBe('Adding…')
    await addresses(w)[0].trigger('keydown', { key: 'Enter' })
    expect(w.emitted('add')).toBeUndefined()
    await w.setProps({ busy: false, error: 'Failed to add the sub-mux: refused' })
    expect(w.find('.mux-add-sub__refused').text()).toBe('Failed to add the sub-mux: refused')
    expect(w.find('.mux-add-sub__refused').attributes('role')).toBe('alert')
    expect((addresses(w)[0].element as HTMLInputElement).value).toBe('stream=5')
    expect((labelInput(w).element as HTMLInputElement).value).toBe('Five')
    await addButton(w).trigger('click')
    expect(w.emitted('add')?.[0]).toEqual([{ chain: 'bbf-ts stream=5', label: 'Five' }])
  })

  it('closes by Cancel', async () => {
    const w = mountDialog()
    await w.findAll('button').find((b) => b.text() === 'Cancel')?.trigger('click')
    expect(w.emitted('close')).toHaveLength(1)
  })
})
