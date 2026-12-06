// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Tvheadend contributors

/*
 * Access Entries: the editor's field list follows Classic's
 * `acleditor.js` list2, including the per-user Default tab
 * (`default_tab`), which the server applies at login
 * (src/webui/comet.c). The editor loads only the listed props, so a
 * field missing here cannot be set at all.
 */
import { readFileSync } from 'node:fs'
import { resolve } from 'node:path'
import { describe, expect, it, vi } from 'vitest'
import { mount } from '@vue/test-utils'
import ConfigUsersAccessEntriesView from '../ConfigUsersAccessEntriesView.vue'

vi.mock('@/composables/useI18n', () => ({
  t: (s: string) => s,
  useI18n: () => ({ t: (s: string) => s }),
}))

const editorModeOpts: Array<{ editList: { value: string }; createList: string }> = []

vi.mock('@/composables/useEditorMode', async () => {
  const { ref } = await import('vue')
  return {
    useEditorMode: (opts: { editList: { value: string }; createList: string }) => {
      editorModeOpts.push(opts)
      return {
        editingUuid: ref(null),
        editingUuids: ref(null),
        creatingBase: ref(null),
        gridRef: ref(null),
        editorLevel: ref(undefined),
        editorList: ref(opts.editList.value),
        openEditor: vi.fn(),
        openCreate: vi.fn(),
        closeEditor: vi.fn(),
        flipToEdit: vi.fn(),
      }
    },
  }
})

vi.mock('@/composables/useBulkAction', async () => {
  const { ref } = await import('vue')
  return { useBulkAction: () => ({ inflight: ref(false), run: vi.fn() }) }
})

vi.mock('@/composables/useIdnodeMove', async () => {
  const { ref } = await import('vue')
  return {
    useIdnodeMove: () => ({
      moveInflight: ref(false),
      moveSelected: vi.fn(),
      canMove: () => false,
    }),
  }
})

describe('Access Entries editor field list', () => {
  it('includes default_tab after langui, in Classic order, for edit and create', () => {
    mount(ConfigUsersAccessEntriesView, {
      global: { stubs: { IdnodeGrid: true, IdnodeEditor: true, ActionMenu: true, AccessCheckDialog: true } },
    })
    const opts = editorModeOpts[editorModeOpts.length - 1]!
    for (const list of [opts.editList.value, opts.createList]) {
      const ids = list.split(',')
      expect(ids).toContain('default_tab')
      expect(ids.indexOf('default_tab')).toBe(ids.indexOf('langui') + 1)
      expect(ids.indexOf('uilevel')).toBe(ids.indexOf('default_tab') + 1)
    }
  })

  /* The list is a copy of Classic's: a field the server adds to the
   * access entry was added there only once (`htsp_internal_tags`, the
   * right for the internal channel tags over HTSP) and could not be set
   * here. The two are compared, so the next one fails this test. */
  it('is the list2 of acleditor.js without its password, field for field', () => {
    const js = readFileSync(resolve(__dirname, '../../../../../static/app/acleditor.js'), 'utf8')
    const m = /var list2 = ((?:'[^']*'\s*\+?\s*)+);/.exec(js)
    expect(m).not.toBeNull()
    const classic = (m![1]!.match(/'([^']*)'/g) ?? [])
      .map((x) => x.slice(1, -1))
      .join('')
      .replace('password,', '')
    mount(ConfigUsersAccessEntriesView, {
      global: {
        stubs: { IdnodeGrid: true, IdnodeEditor: true, ActionMenu: true, AccessCheckDialog: true },
      },
    })
    const opts = editorModeOpts[editorModeOpts.length - 1]!
    expect(opts.editList.value.split(',')).toContain('htsp_internal_tags')
    expect(opts.editList.value).toBe(classic)
    expect(opts.createList).toBe(classic)
  })
})
