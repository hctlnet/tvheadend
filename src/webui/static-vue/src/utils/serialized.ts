// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Tvheadend contributors

/*
 * Loads one at a time: a request of a kind (by its key) runs alone. A
 * call while one runs makes it run once more afterwards, with the last
 * argument, and returns when that is done: the answers come in order (the
 * later state wins), and a burst of calls gives two requests at most.
 */

export function serialized<T>(
  run: (arg: T) => Promise<void>,
  key: (arg: T) => string
): (arg: T) => Promise<void> {
  const running = new Map<string, { again: boolean; arg: T; done: Promise<void> }>()
  return (arg: T) => {
    const k = key(arg)
    const cur = running.get(k)
    if (cur) {
      cur.again = true
      cur.arg = arg
      return cur.done
    }
    const entry = { again: true, arg, done: Promise.resolve() }
    running.set(k, entry)
    entry.done = (async () => {
      try {
        while (entry.again) {
          entry.again = false
          await run(entry.arg)
        }
      } finally {
        running.delete(k)
      }
    })()
    return entry.done
  }
}
