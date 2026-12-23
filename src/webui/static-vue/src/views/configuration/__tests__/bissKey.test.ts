// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Tvheadend contributors

/*
 * bissKey — unit tests. What a typed key is taken as, and which services
 * offer the key in their row.
 */
import { describe, expect, it } from 'vitest'
import { bissKeyDigits, bissKeyState, offersBissKey } from '../bissKey'

describe('bissKeyState', () => {
  it('takes 12 or 16 hex digits, with separators at will', () => {
    expect(bissKeyState('0123456789ab')).toBe('ok')
    expect(bissKeyState('01 23 45 67 89 AB')).toBe('ok')
    expect(bissKeyState('01:23:45:69:67:89:ab:9b')).toBe('ok')
    expect(bissKeyState('0123-4569.6789-AB9B')).toBe('ok')
  })

  it('tells nothing typed, a wrong length and a wrong character apart', () => {
    expect(bissKeyState('')).toBe('empty')
    expect(bissKeyState(' : - ')).toBe('empty')
    expect(bissKeyState('0123456789')).toBe('length')
    expect(bissKeyState('0123456789abcd')).toBe('length')
    expect(bissKeyState('0123456789abcdef01')).toBe('length')
    expect(bissKeyState('0123456789xy')).toBe('chars')
    expect(bissKeyState('01,23')).toBe('chars')
  })

  it('counts the digits typed', () => {
    expect(bissKeyDigits('01 23:45-6')).toBe(7)
    expect(bissKeyDigits('')).toBe(0)
  })
})

describe('offersBissKey', () => {
  it('offers it for a service with a key and for one whose PMT names BISS', () => {
    expect(offersBissKey({ const_key: true })).toBe(true)
    expect(offersBissKey({ encrypted: true, caid: '2600:000000' })).toBe(true)
    expect(offersBissKey({ encrypted: true, caid: '0D05:000004,2610:000000' })).toBe(true)
  })

  it('does not for other CA systems, a free service or one with no CA system told', () => {
    expect(offersBissKey({ encrypted: true, caid: '1883:003311,0D05:002600' })).toBe(false)
    expect(offersBissKey({ encrypted: false, caid: '2600:000000' })).toBe(false)
    expect(offersBissKey({ encrypted: true, caid: '' })).toBe(false)
    expect(offersBissKey({})).toBe(false)
  })
})
