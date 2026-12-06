// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Tvheadend contributors

import { beforeEach, describe, expect, it } from 'vitest'
import {
  columnLabel,
  COLUMN_PRESETS,
  CUSTOM_VIEW,
  defaultOptions,
  loadTreeOptions,
  presetHidden,
  saveTreeOptions,
  TREE_COLUMNS,
  viewColumns,
  type TreeColumn,
  type TreeOptions,
} from '../muxTreeColumns'

const KEY = 'tvh-grid:mux-tree:columns'
const preset = (key: string) => {
  const p = COLUMN_PRESETS.find((x) => x.key === key)
  if (!p) throw new Error(`no preset ${key}`)
  return p
}

beforeEach(() => localStorage.clear())

const options = (o: Partial<TreeOptions> = {}): TreeOptions => ({
  view: 'default',
  custom: { hidden: new Set(), fields: [] },
  ids: 'dec',
  pids: 'dec',
  ...o,
})

describe('the columns of the mux tree', () => {
  it('names every column', () => {
    expect(TREE_COLUMNS.map(columnLabel)).toEqual([
      'Address', 'SID', 'TSID', 'ONID', 'Type', 'CA', 'Scan result', 'Services', 'Channels',
    ])
  })

  it('has a default preset that shows all of them, and presets of columns that exist', () => {
    expect(COLUMN_PRESETS[0].key).toBe('default')
    expect(presetHidden(preset('default')).size).toBe(0)
    for (const p of COLUMN_PRESETS) {
      expect(p.label()).not.toBe('')
      expect(p.key).not.toBe(CUSTOM_VIEW)
      expect(p.columns.every((c) => TREE_COLUMNS.includes(c))).toBe(true)
    }
    expect([...presetHidden(preset('services'))]).toEqual(['address', 'tsid', 'onid', 'scan', 'svc'])
  })

  it('shows the columns of the preset chosen and no field, or the columns of the own view', () => {
    const custom = { hidden: new Set<TreeColumn>(['ca']), fields: ['lcn', 'charset'] }
    expect(viewColumns({ view: 'scan', custom })).toEqual({ hidden: presetHidden(preset('scan')), fields: [] })
    /* (the services: with their provider in a column of its own) */
    expect(viewColumns({ view: 'services', custom })).toEqual({ hidden: presetHidden(preset('services')), fields: ['provider'] })
    expect(viewColumns({ view: 'default', custom })).toEqual({ hidden: new Set(), fields: [] })
    expect(viewColumns({ view: CUSTOM_VIEW, custom })).toBe(custom)
    /* (a view that is none: the own one) */
    expect(viewColumns({ view: 'gone', custom })).toBe(custom)
  })

  it('keeps the view, the own view and how ids and PIDs are written in the browser, nothing for the defaults', () => {
    expect(loadTreeOptions()).toEqual(options())
    expect(defaultOptions(loadTreeOptions())).toBe(true)
    const own = options({ view: CUSTOM_VIEW, custom: { hidden: new Set<TreeColumn>(['onid', 'tsid']), fields: ['lcn'] } })
    saveTreeOptions(own)
    /* (the columns in the order of the table) */
    expect(JSON.parse(localStorage.getItem(KEY) ?? '')).toEqual({
      view: 'custom',
      custom: { hidden: ['tsid', 'onid'], fields: ['lcn'] },
    })
    expect(loadTreeOptions()).toEqual(own)
    /* a preset chosen: the own view stays as it was made */
    saveTreeOptions({ ...own, view: 'scan' })
    expect(loadTreeOptions()).toEqual({ ...own, view: 'scan' })
    saveTreeOptions(options({ ids: 'hex' }))
    expect(JSON.parse(localStorage.getItem(KEY) ?? '')).toEqual({ view: 'default', custom: { hidden: [], fields: [] }, ids: 'hex' })
    saveTreeOptions(options({ pids: 'hex' }))
    expect(loadTreeOptions()).toEqual(options({ pids: 'hex' }))
    expect(defaultOptions(loadTreeOptions())).toBe(false)
    saveTreeOptions(options())
    expect(localStorage.getItem(KEY)).toBeNull()
  })

  it('takes what was kept before there were views as the own view', () => {
    localStorage.setItem(KEY, JSON.stringify({ hidden: ['address', 'onid'], ids: 'hex' }))
    expect(loadTreeOptions()).toEqual(
      options({ view: CUSTOM_VIEW, custom: { hidden: new Set<TreeColumn>(['address', 'onid']), fields: [] }, ids: 'hex' }),
    )
    localStorage.setItem(KEY, JSON.stringify({ hidden: [], pids: 'hex' }))
    expect(loadTreeOptions()).toEqual(options({ pids: 'hex' }))
  })

  it('drops what is stored that is no column or no field, and takes a broken store as the defaults', () => {
    localStorage.setItem(
      KEY,
      JSON.stringify({ view: 'nothing', custom: { hidden: ['ca', 'gone', 7], fields: ['lcn', 'lcn', 5, 'old'] }, ids: 'octal', pids: 1 }),
    )
    expect(loadTreeOptions(['lcn', 'charset'])).toEqual(
      options({ view: CUSTOM_VIEW, custom: { hidden: new Set<TreeColumn>(['ca']), fields: ['lcn'] } }),
    )
    /* (the fields not known: kept as they are) */
    expect(loadTreeOptions().custom.fields).toEqual(['lcn', 'old'])
    localStorage.setItem(KEY, '{"custom":"ca"}')
    expect(defaultOptions(loadTreeOptions())).toBe(true)
    localStorage.setItem(KEY, 'null')
    expect(defaultOptions(loadTreeOptions())).toBe(true)
    localStorage.setItem(KEY, 'not json')
    expect(defaultOptions(loadTreeOptions())).toBe(true)
  })
})
