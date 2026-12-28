/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * What the keys do in HbbTV applications.
 *
 * An application only announces WHICH keys it takes, not what they do, so this
 * is a list kept by hand. Nothing is guessed: a key without an entry shows its
 * colour. "url" is matched against the address of the open application.
 *
 *   { url: /^https?:\/\/hbbtv\.example\.org\//, name: 'Example',
 *     keys: { red: { de: 'Schließen', en: 'Close' } } }
 */
const HBBTV_KEYS = [
]
