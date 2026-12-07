// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Tvheadend contributors

import { describe, expect, it } from 'vitest'
import {
  columnKinds,
  fieldColumns,
  listAddsField,
  fieldLabel,
  fieldText,
  gridColumns,
  ROW_KINDS,
  SHOWN,
  type FieldColumn,
  type KindMeta,
} from '../muxTreeFields'
import { TREE_COLUMNS } from '../muxTreeColumns'

const columns = fieldColumns()
const column = (field: string): FieldColumn => {
  const c = columns.find((x) => x.field === field)
  if (!c) throw new Error(`no column ${field}`)
  return c
}

describe('the fields of the grids as columns of the mux tree', () => {
  it('offers every field of the three grids the tree does not show already - none is left out', () => {
    for (const kind of ROW_KINDS) {
      for (const def of gridColumns(kind)) {
        const shown = SHOWN[kind][def.field] !== undefined
        const offered = columns.some((c) => c.field === def.field && c.defs[kind] !== undefined)
        expect([kind, def.field, shown !== offered]).toEqual([kind, def.field, true])
      }
    }
  })

  it('says of a field the tree shows already where: a column of the tree, or what a row always has', () => {
    const places = new Set<string>([...TREE_COLUMNS, 'name', 'on', 'place', 'button'])
    for (const kind of ROW_KINDS) {
      const fields = gridColumns(kind).map((d) => d.field)
      for (const [field, where] of Object.entries(SHOWN[kind])) {
        /* (a field its grid has, not one of old) */
        expect([kind, field, fields.includes(field)]).toEqual([kind, field, true])
        expect(places.has(where)).toBe(true)
      }
    }
  })

  it('has the fields of the networks first, then of the muxes, then of the services', () => {
    const fields = columns.map((c) => c.field)
    expect(fields.slice(0, 6)).toEqual(['scanq_length', 'autodiscovery', 'bouquet', 'skipinitscan', 'idlescan', 'charset'])
    expect(fields.indexOf('frequency')).toBeGreaterThan(fields.indexOf('charset'))
    expect(fields.indexOf('lcn')).toBeGreaterThan(fields.indexOf('polarisation'))
    expect(new Set(fields).size).toBe(fields.length)
  })

  it('makes one column of a field several kinds of rows have', () => {
    expect(columnKinds(column('charset'))).toEqual(['network', 'mux', 'service'])
    expect(columnKinds(column('frequency'))).toEqual(['mux'])
    expect(columnKinds(column('lcn'))).toEqual(['service'])
    /* the provider of a service: a column of its own, on request (with the name else) */
    expect(columnKinds(column('provider'))).toEqual(['service'])
    /* when a mux and when a service was made */
    expect(columnKinds(column('created'))).toEqual(['mux', 'service'])
    expect(column('frequency').width).toBe(150)
  })

  it('has the times of a mux and of a service: made, scanned or seen with success, tried', () => {
    for (const field of ['created', 'scan_first', 'scan_last', 'scan_tried']) expect(column(field).defs.mux).toBeDefined()
    expect(columnKinds(column('scan_tried'))).toEqual(['mux'])
    expect(columnKinds(column('last_seen'))).toEqual(['service'])
    const meta: KindMeta = {
      mux: { class: 'mpegts_mux', props: [{ id: 'scan_tried', caption: 'Last tried', type: 'time' }] },
    }
    expect(fieldLabel(column('scan_tried'), meta)).toBe('Last tried')
    /* a time of the server as a date; none yet: nothing */
    expect(fieldText(column('scan_tried'), 'mux', { scan_tried: 1700000000 }, meta)).not.toBe('1700000000')
    expect(fieldText(column('scan_tried'), 'mux', { scan_tried: 0 }, meta)).toBe('')
  })

  it('has how a mux was received at its last scan: SNR, signal strength, lock - shown by their scales', () => {
    for (const field of ['scan_snr', 'scan_signal', 'scan_lock']) expect(columnKinds(column(field))).toEqual(['mux'])
    /* (the scales are no columns: the values are read by them) */
    expect(columns.some((c) => /_scale$/.test(c.field))).toBe(false)
    expect(fieldText(column('scan_snr'), 'mux', { scan_snr: 9800, scan_snr_scale: 2 }, {})).toBe('9.8 dB')
    expect(fieldText(column('scan_signal'), 'mux', { scan_signal: -51200, scan_signal_scale: 2 }, {})).toBe('-51.2 dBm')
    expect(fieldText(column('scan_signal'), 'mux', { scan_signal: 32768, scan_signal_scale: 1 }, {})).toBe('50 %')
    expect(fieldText(column('scan_snr'), 'mux', { scan_snr: 0, scan_snr_scale: 0 }, {})).toBe('')
    expect(fieldText(column('scan_lock'), 'mux', { scan_lock: 2 }, {})).toBe('Yes')
    expect(fieldText(column('scan_lock'), 'mux', { scan_lock: 0 }, {})).toBe('')
  })

  it('calls a field as the server does, else as its grid does, else by its id', () => {
    const meta: KindMeta = {
      service: { class: 'mpegts_service', props: [{ id: 'lcn', caption: 'Local channel number' }, { id: 'charset', caption: 'Character set' }] },
      mux: { class: 'mpegts_mux', props: [] },
    }
    expect(fieldLabel(column('lcn'), meta)).toBe('Local channel number')
    /* (the class of the networks is not there yet: that of the services has it) */
    expect(fieldLabel(column('charset'), meta)).toBe('Character set')
    /* the muxes of the server have no caption for a field of their subclasses */
    expect(fieldLabel(column('frequency'), meta)).toBe('Frequency')
    expect(fieldLabel(column('lcn'), {})).toBe('lcn')
    /* (a class the server answered nothing for) */
    expect(fieldLabel(column('lcn'), { service: null })).toBe('lcn')
  })

  it('shows a value as its grid does: by the format of the column, a value of a list by its name, a time as a date', () => {
    const meta: KindMeta = {
      network: {
        class: 'mpegts_network',
        props: [{ id: 'autodiscovery', enum: [{ key: 0, val: 'Disable' }, { key: 1, val: 'New muxes only' }] }],
      },
      service: { class: 'mpegts_service', props: [{ id: 'created', type: 'time' }] },
    }
    expect(fieldText(column('autodiscovery'), 'network', { autodiscovery: 1 }, meta)).toBe('New muxes only')
    /* (a value its list does not have: as it is; the list not there yet: as it is) */
    expect(fieldText(column('autodiscovery'), 'network', { autodiscovery: 7 }, meta)).toBe('7')
    expect(fieldText(column('autodiscovery'), 'network', { autodiscovery: 1 }, {})).toBe('1')
    expect(fieldText(column('frequency'), 'mux', { frequency: 11494000, delsys: 'DVB-S2' }, {})).toMatch(/11[.,]?494/)
    expect(fieldText(column('created'), 'service', { created: 1700000000 }, meta)).not.toBe('1700000000')
    expect(fieldText(column('created'), 'service', { created: 1700000000 }, meta)).not.toBe('')
    expect(fieldText(column('lcn'), 'service', { lcn: 12 }, meta)).toBe('12')
    expect(fieldText(column('lcn'), 'service', {}, meta)).toBe('')
    expect(fieldText(column('lcn'), 'service', { lcn: null }, meta)).toBe('')
    /* a kind of row that has not the field: nothing */
    expect(fieldText(column('lcn'), 'mux', { lcn: 12 }, meta)).toBe('')
    expect(fieldText(column('charset'), 'mux', { charset: 'ISO-6937' }, meta)).toBe('ISO-6937')
  })
})

describe('listAddsField', () => {
  it('by the fields, not by the length of the list', () => {
    expect(listAddsField('name,scan_snr', 'name,scan_tried')).toBe(true)
    expect(listAddsField('name', 'name,scan_tried')).toBe(false)
    expect(listAddsField('scan_tried,name', 'name,scan_tried')).toBe(false)
    expect(listAddsField('name,lcn', 'name')).toBe(true)
  })
})
