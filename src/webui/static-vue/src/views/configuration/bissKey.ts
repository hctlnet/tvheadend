// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Tvheadend contributors

/*
 * The constant key (BISS) of a service as it is typed in the mux tree: a
 * BISS-1 session word of 12 hex digits or a whole control word of 16, with
 * " ", ":", "-" or "." between the bytes at will. The server checks it
 * again and makes the control word (`mpegts/service/biss`); this tells
 * what is wrong while it is typed.
 */

/* 'empty': nothing typed - 'ok' - 'chars': something that is no hex digit
 * - 'length': not 12 or 16 digits */
export type BissKeyState = 'empty' | 'ok' | 'chars' | 'length'

const SEPARATORS = /[ :.-]/g

/* the hex digits typed so far (the count tells how many are missing) */
export function bissKeyDigits(text: string): number {
  return text.replace(SEPARATORS, '').length
}

export function bissKeyState(text: string): BissKeyState {
  const digits = text.replace(SEPARATORS, '')
  if (!digits) return 'empty'
  if (!/^[0-9a-fA-F]+$/.test(digits)) return 'chars'
  return digits.length === 12 || digits.length === 16 ? 'ok' : 'length'
}

/* whether the row of a service offers the key: one is kept for it, or its
 * PMT names BISS (the CA systems 0x26xx, "2600:000000") */
export function offersBissKey(s: { encrypted?: boolean; caid?: string; const_key?: boolean }): boolean {
  if (s.const_key) return true
  if (!s.encrypted || !s.caid) return false
  return s.caid.split(',').some((c) => /^26[0-9a-f]{2}$/i.test(c.split(':')[0].trim()))
}
