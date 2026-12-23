// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Tvheadend contributors

/*
 * BissKeyDialog — unit tests. The key of a service: what it emits, what
 * it refuses while typed, and that a kept key can be replaced or removed
 * but is never shown.
 */
import { afterEach, describe, expect, it } from 'vitest'
import { enableAutoUnmount, mount } from '@vue/test-utils'
import PrimeVue from 'primevue/config'
import BissKeyDialog from '../BissKeyDialog.vue'
import { DIALOG_PASSTHROUGH_STUB } from './__helpers__/idnodeEditorTestUtils'

function mountDialog(props: { hasKey?: boolean; busy?: boolean; error?: string; visible?: boolean } = {}) {
  return mount(BissKeyDialog, {
    props: { visible: true, serviceName: 'Feed 1', hasKey: false, ...props },
    global: { plugins: [PrimeVue], stubs: { Dialog: DIALOG_PASSTHROUGH_STUB } },
  })
}

type Wrapper = ReturnType<typeof mountDialog>

const input = (w: Wrapper) => w.find('input.biss-key__input')
const setButton = (w: Wrapper) => w.find('.biss-key__set')
const removeButton = (w: Wrapper) => w.find('.biss-key__remove')

enableAutoUnmount(afterEach)

describe('BissKeyDialog', () => {
  it('names the service and sets nothing while no key is typed', async () => {
    const w = mountDialog()
    expect(w.text()).toContain('Feed 1')
    expect(setButton(w).attributes('disabled')).toBeDefined()
    expect(removeButton(w).exists()).toBe(false)
    await input(w).trigger('keydown', { key: 'Enter' })
    expect(w.emitted('set')).toBeUndefined()
  })

  it('emits the key as typed, by the button and by Enter', async () => {
    const w = mountDialog()
    await input(w).setValue(' 01 23 45 67 89 ab ')
    expect(setButton(w).attributes('disabled')).toBeUndefined()
    await setButton(w).trigger('click')
    await input(w).setValue('01:23:45:69:67:89:ab:9b')
    await input(w).trigger('keydown', { key: 'Enter' })
    expect(w.emitted('set')).toEqual([['01 23 45 67 89 ab'], ['01:23:45:69:67:89:ab:9b']])
  })

  it('says what is wrong with a key and does not emit it', async () => {
    const w = mountDialog()
    await input(w).setValue('0123456789')
    expect(w.find('.biss-key__problem').text()).toContain('10')
    expect(setButton(w).attributes('disabled')).toBeDefined()
    await input(w).setValue('0123456789xy')
    expect(w.find('.biss-key__problem').text()).toContain('hex')
    await input(w).trigger('keydown', { key: 'Enter' })
    expect(w.emitted('set')).toBeUndefined()
  })

  it('offers to remove or replace a kept key, and shows none', async () => {
    const w = mountDialog({ hasKey: true })
    expect((input(w).element as HTMLInputElement).value).toBe('')
    expect(setButton(w).text()).toContain('Replace')
    await removeButton(w).trigger('click')
    expect(w.emitted('remove')).toHaveLength(1)
  })

  it('does nothing while a request is on its way, and shows a refusal', async () => {
    const w = mountDialog({ hasKey: true, busy: true, error: 'A key has 12 or 16 hex digits' })
    await input(w).setValue('0123456789ab')
    expect(setButton(w).attributes('disabled')).toBeDefined()
    await input(w).trigger('keydown', { key: 'Enter' })
    await removeButton(w).trigger('click')
    expect(w.emitted('set')).toBeUndefined()
    expect(w.emitted('remove')).toBeUndefined()
    expect(w.find('[role="alert"]').text()).toContain('12 or 16')
  })

  it('opens empty each time', async () => {
    const w = mountDialog()
    await input(w).setValue('0123456789ab')
    await w.setProps({ visible: false })
    await w.setProps({ visible: true })
    expect((input(w).element as HTMLInputElement).value).toBe('')
  })
})
