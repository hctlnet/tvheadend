// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Tvheadend contributors

/*
 * serialized — one load of a kind at a time, a call while it runs makes
 * it run once more with the last argument.
 */

import { describe, expect, it } from 'vitest'
import { serialized } from '../serialized'

/* a run that waits until it is let go, and what it was called with */
function gated() {
  const calls: string[] = []
  const gates: Array<() => void> = []
  const run = (arg: string) => {
    calls.push(arg)
    return new Promise<void>((resolve) => gates.push(resolve))
  }
  return { calls, gates, run }
}

const tick = () => new Promise((r) => setTimeout(r, 0))

describe('serialized', () => {
  it('runs a call while one runs once more afterwards, with the last argument', async () => {
    const g = gated()
    const load = serialized(g.run, () => 'k')
    const first = load('a')
    const second = load('b')
    const third = load('c')
    expect(g.calls).toEqual(['a'])
    g.gates[0]()
    await tick()
    expect(g.calls).toEqual(['a', 'c'])
    let done = false
    void third.then(() => (done = true))
    await tick()
    expect(done).toBe(false)
    g.gates[1]()
    await Promise.all([first, second, third])
    expect(g.calls).toEqual(['a', 'c'])
  })

  it('runs the keys apart', () => {
    const g = gated()
    const load = serialized(g.run, (arg: string) => arg)
    void load('a')
    void load('b')
    expect(g.calls).toEqual(['a', 'b'])
  })

  it('goes on after a run that failed', async () => {
    let n = 0
    const load = serialized(
      async () => {
        n++
        if (n === 1) throw new Error('down')
      },
      () => 'k'
    )
    await expect(load(undefined)).rejects.toThrow('down')
    await load(undefined)
    expect(n).toBe(2)
  })
})
