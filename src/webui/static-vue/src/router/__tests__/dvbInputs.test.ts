// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Tvheadend contributors

/*
 * The tabs of the DVB inputs in the route table: the tree as a tab of its
 * own, the lists of the networks, the muxes and the services where they
 * always were.
 */
import { describe, expect, it } from 'vitest'
import router from '../index'

const nameAt = (path: string) => router.getRoutes().find((r) => r.path === path)?.name

describe('the routes of the DVB inputs', () => {
  it('has the tree, and the three lists at their addresses', () => {
    expect(nameAt('/configuration/dvb/tree')).toBe('config-dvb-tree')
    expect(nameAt('/configuration/dvb/networks')).toBe('config-dvb-networks')
    expect(nameAt('/configuration/dvb/muxes')).toBe('config-dvb-muxes')
    expect(nameAt('/configuration/dvb/services')).toBe('config-dvb-services')
  })

  it('has no views below one another any more', () => {
    const paths = router.getRoutes().map((r) => r.path)
    expect(paths.filter((p) => p.startsWith('/configuration/dvb/networks/'))).toEqual([])
    expect(paths).not.toContain('/configuration/dvb/muxes/list')
  })
})
