// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Tvheadend contributors

import { describe, expect, it } from 'vitest'
import {
  bandsOf,
  carriersOfBand,
  carrierText,
  choiceProblem,
  khzOf,
  mhzText,
  savedChoice,
  signedKhz,
  type AlignCarrier,
} from '../lnbAlign'

function carrier(
  uuid: string,
  freq: number,
  band: number,
  more: Partial<AlignCarrier> = {}
): AlignCarrier {
  return { uuid, freq, pol: 'H', sr: 27500000, delsys: 'DVB-S2', band, received: true, ...more }
}

describe('khzOf', () => {
  it('reads MHz with a decimal point or a comma', () => {
    expect(khzOf('11470.75')).toBe(11470750)
    expect(khzOf(' 11470,751 ')).toBe(11470751)
    expect(khzOf('12564')).toBe(12564000)
  })
  it('rejects everything else', () => {
    for (const s of ['', ' ', '11.470.750', '11470.', '-3', '11470 MHz', 'x'])
      expect(khzOf(s)).toBeNull()
  })
  it('reads the output of mhzText', () => {
    expect(khzOf(mhzText(11470001))).toBe(11470001)
  })
})

describe('signedKhz', () => {
  it('shows the sign of a difference, but none for zero', () => {
    expect(signedKhz(1650)).toBe('+1650')
    expect(signedKhz(-4426)).toBe('\u22124426')
    expect(signedKhz(0)).toBe('0')
  })
})

describe('carriersOfBand, bandsOf and carrierText', () => {
  const carriers = [carrier('c', 12564000, 1), carrier('b', 11600000, 0), carrier('a', 11470000, 0)]
  it('sort the carriers of a band by frequency', () => {
    expect(carriersOfBand(carriers, 0).map((c) => c.uuid)).toEqual(['a', 'b'])
    expect(carriersOfBand(carriers, 1).map((c) => c.uuid)).toEqual(['c'])
  })
  it('tell which bands are received', () => {
    expect(bandsOf(carriers)).toEqual([0, 1])
    expect(bandsOf(carriers.slice(1))).toEqual([0])
    expect(bandsOf([])).toEqual([])
  })
  it('describe a carrier by frequency, symbol rate, system and C/N', () => {
    expect(carrierText(carrier('a', 11470750, 0, { cn: 1453 }))).toBe(
      '11470.750 H, 27500 kBd, DVB-S2, 14.5 dB'
    )
    expect(carrierText(carrier('a', 11470750, 0))).toBe('11470.750 H, 27500 kBd, DVB-S2')
  })
})

describe('savedChoice', () => {
  it('returns the stored reference carrier with its true frequency', () => {
    const carriers = [carrier('a', 11472400, 0, { ref: 11470750 }), carrier('c', 12564000, 1)]
    expect(savedChoice(carriers, 0)).toEqual({ mux: 'a', mhz: '11470.750' })
    expect(savedChoice(carriers, 1)).toEqual({ mux: '', mhz: '' })
  })
})

describe('choiceProblem', () => {
  const carriers = [carrier('a', 11472400, 0)]
  it('accepts a frequency close to that of the mux, and a band without a carrier', () => {
    expect(choiceProblem({ mux: 'a', mhz: '11470.750' }, carriers)).toBe('')
    expect(choiceProblem({ mux: '', mhz: '' }, carriers)).toBe('')
  })
  it('rejects anything that is not a number or too far from the frequency of the mux', () => {
    expect(choiceProblem({ mux: 'a', mhz: '' }, carriers)).toBe('number')
    expect(choiceProblem({ mux: 'a', mhz: '11470750' }, carriers)).toBe('beside')
    expect(choiceProblem({ mux: 'a', mhz: '11492.401' }, carriers)).toBe('beside')
    expect(choiceProblem({ mux: 'a', mhz: '11492.4' }, carriers)).toBe('')
  })
})
