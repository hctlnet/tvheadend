// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Tvheadend contributors

/*
 * Helpers for the LNB alignment dialog (LnbAlignDialog.vue): the types of the
 * server's answer (`mpegts/network/lnb_align_status`, see src/input/mpegts/
 * linuxdvb/linuxdvb_blindscan.c) and the texts that present it.
 *
 * An LNB has one local oscillator for the low and one for the high band, and
 * each of them can be off by up to a few MHz. For each band the satellite has a
 * reference carrier, a transponder whose true frequency is known. A tuner
 * measures how far off that frequency it is received, and the correction of the
 * LNB is set accordingly.
 */

/* an LNB that receives the network */
export interface AlignLnb {
  /* the uuid of a satconf element that uses it */
  uuid: string
  name: string
  tuner: string
  path: 'fixed' | 'rotor'
  type: string
  /* nominal frequency and correction of its low and its high oscillator, kHz */
  lo: number[]
  corr: number[]
}

/* a transponder of the network */
export interface AlignCarrier {
  uuid: string
  /* the frequency in the settings of the mux, kHz */
  freq: number
  pol: string
  sr: number
  delsys: string
  /* the band of the LNB in which it is received: 0 low, 1 high */
  band: number
  received: boolean
  /* C/N received through this LNB, 0.01 dB */
  cn?: number
  /* only for the reference carrier of the band: its true frequency, kHz */
  ref?: number
}

/* a reference carrier of an alignment */
export interface AlignRef {
  band: number
  mux: string
  freq: number
  state: 'waiting' | 'running' | 'found' | 'failed'
  /* the frequency at which it was received minus the true one, and the
   * correction before and after the alignment, kHz */
  dev?: number
  corr_old?: number
  corr_new?: number
  error?: string
}

/* the current or last alignment */
export interface AlignRun {
  /* the LNB, one of `lnbs`; missing if it no longer receives the network */
  lnb?: string
  state: 'running' | 'done' | 'failed' | 'cancelled'
  error?: string
  tuner: string
  element: string
  path: 'fixed' | 'rotor'
  time?: number
  /* the number of satconf elements at which the correction was set */
  elements?: number
  refs: AlignRef[]
}

export interface AlignStatus {
  lnbs: AlignLnb[]
  /* the LNB to which `carriers` refers */
  lnb?: string
  carriers?: AlignCarrier[]
  run?: AlignRun
}

/* the choice for a band: the mux ('' for none) and its true frequency as typed
 * in, MHz */
export interface RefChoice {
  mux: string
  mhz: string
}

/* the largest difference between the true frequency and that of the mux that
 * the server accepts (LB_ALIGN_BESIDE) */
export const REF_BESIDE_KHZ = 20000

export function mhzText(khz: number): string {
  return (khz / 1000).toFixed(3)
}

/* converts MHz as typed in, with a decimal point or comma, to kHz; null if it
 * is not a number */
export function khzOf(text: string): number | null {
  const s = text.trim().replace(',', '.')
  if (!/^\d+(\.\d+)?$/.test(s)) return null
  return Math.round(Number(s) * 1000)
}

/* a difference in kHz with its sign */
export function signedKhz(khz: number): string {
  return khz < 0 ? `\u2212${-khz}` : khz > 0 ? `+${khz}` : '0'
}

/* the carriers of a band, sorted by frequency */
export function carriersOfBand(carriers: AlignCarrier[], band: number): AlignCarrier[] {
  return carriers.filter((c) => c.band === band).sort((a, b) => a.freq - b.freq)
}

/* the bands in which the LNB receives transponders of the network */
export function bandsOf(carriers: AlignCarrier[]): number[] {
  return [0, 1].filter((b) => carriers.some((c) => c.band === b))
}

export function carrierText(c: AlignCarrier): string {
  const cn = c.cn === undefined ? '' : `, ${(c.cn / 100).toFixed(1)} dB`
  return `${mhzText(c.freq)} ${c.pol}, ${Math.round(c.sr / 1000)} kBd, ${c.delsys}${cn}`
}

/* the reference carrier that is stored for a band */
export function savedChoice(carriers: AlignCarrier[], band: number): RefChoice {
  const c = carriers.find((x) => x.band === band && x.ref)
  return c?.ref ? { mux: c.uuid, mhz: mhzText(c.ref) } : { mux: '', mhz: '' }
}

export type ChoiceProblem = '' | 'number' | 'beside'

/* why a choice cannot be used: its frequency is not a number, or it is too far
 * from that of the mux; '' if it can be used or if the band has none */
export function choiceProblem(choice: RefChoice, carriers: AlignCarrier[]): ChoiceProblem {
  if (!choice.mux) return ''
  const khz = khzOf(choice.mhz)
  if (khz === null) return 'number'
  const c = carriers.find((x) => x.uuid === choice.mux)
  return c && Math.abs(khz - c.freq) > REF_BESIDE_KHZ ? 'beside' : ''
}
