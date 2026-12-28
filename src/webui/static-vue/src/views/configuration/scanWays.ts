// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Tvheadend contributors

/*
 * The way of a scan at a position a fixed dish and the rotor both reach
 * (src/api/api_mpegts.c, argument path): one of them, or both - the rotor
 * after the fixed dish; none: by where the dish stands. The server refuses
 * a way a network does not have, so a way is offered only where the
 * networks have both (the network grid's `ways`).
 */
import type { ActionDef } from '@/types/action'

export type ScanWay = 'fixed' | 'rotor' | 'both'

/* a row of the network grid */
interface WaysRow {
  uuid?: string
  ways?: unknown
}

type Translate = (s: string, ...args: unknown[]) => string

/* a network of both ways */
export function hasBothWays(network: WaysRow): boolean {
  return network.ways === 'fixed rotor'
}

/* there are some, and every one has both ways */
export function allBothWays(networks: Iterable<WaysRow>): boolean {
  let some = false
  for (const n of networks) {
    if (!hasBothWays(n)) return false
    some = true
  }
  return some
}

/* the entries of a scan menu. disabled: there is nothing to scan (or a scan
 * is being started); both: what is to scan has both ways */
export function scanWayActions(
  t: Translate,
  o: { disabled: boolean; both: boolean; run: (way?: ScanWay) => void }
): ActionDef[] {
  const oneWay = t('Only for networks a fixed dish and the rotor both reach')
  const way = (id: string, label: string, tooltip: string, w: ScanWay): ActionDef => ({
    id,
    label,
    tooltip: o.disabled || o.both ? tooltip : oneWay,
    disabled: o.disabled || !o.both,
    onClick: () => o.run(w),
  })
  return [
    {
      id: 'scan-any',
      label: t('Any way'),
      tooltip: t(
        'Where a fixed dish and the rotor both reach: through the rotor when the dish stands there, else through the fixed dish'
      ),
      disabled: o.disabled,
      onClick: () => o.run(),
    },
    way('scan-fixed', t('Fixed dish'), t('Scan through the fixed dish only'), 'fixed'),
    way('scan-rotor', t('Rotor'), t('Scan through the rotor only (moves the dish)'), 'rotor'),
    way(
      'scan-both',
      t('Both ways'),
      t('Scan through the fixed dish, then through the rotor'),
      'both'
    ),
  ]
}
