/*
 *  Tvheadend - the quality of the data through a way to a transponder
 *
 *  Copyright (C) 2026 L-S-D
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation, either version 3 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#include <string.h>

#include "dvb_path_meter.h"

static inline uint32_t
meter_add ( uint32_t a, uint32_t b )
{
  return a > UINT32_MAX - b ? UINT32_MAX : a + b;
}

int
dvb_path_meter_bad ( int bits, int n )
{
  int bad = 0;

  if (n > DVB_MUX_Q_WINDOWS)
    n = DVB_MUX_Q_WINDOWS;
  for (bits &= (1 << n) - 1; bits; bits >>= 1)
    bad += bits & 1;
  return bad;
}

/* the window that ends counts: it becomes the newest of the last ones */
static void
meter_count ( dvb_path_meter_t *m, int bad )
{
  m->bits = ((m->bits << 1) | bad) & ((1 << DVB_MUX_Q_WINDOWS) - 1);
  memmove(m->data + 1, m->data, sizeof(m->data) - sizeof(m->data[0]));
  m->data[0] = m->packets;
  if (m->n < DVB_MUX_Q_WINDOWS)
    m->n++;
}

int
dvb_path_meter_feed
  ( dvb_path_meter_t *m, int64_t now, int locked, uint32_t errors, uint32_t packets )
{
  int bad, r = 0;

  if (!locked) {
    /* The lock is lost in a window with packets of a stream: somebody
     * watches or records and has a gap now, so the window ends here as one
     * with errors. If the window before it already had errors (those that
     * came ahead of the loss), or this one has only just begun, the loss
     * belongs to the window before instead, so that one loss makes one
     * window bad wherever in a window it falls. The next window begins as
     * soon as the lock is back, and the errors the gap leaves count in it.
     * Without such a window (the tune still settles, or no stream is in
     * use) the windows begin anew after the next lock, as after the first
     * one. Further losses within the time of one window after a loss that
     * was counted belong to it: a lock that flickers for some seconds is
     * one fault, as errors in these seconds would be */
    if (m->next != 0) {
      if (m->loss && now - m->loss < DVB_MUX_Q_WINDOW) {
        m->lost = 1;
      } else if (m->prev && ((m->bits & 1) || m->packets == 0)) {
        r = !(m->bits & 1);
        m->bits |= 1;
        m->lost = 1;
        m->loss = now;
      } else if (m->packets > 0) {
        meter_count(m, 1);
        m->lost = 1;
        m->loss = now;
        r = 1;
      }
    }
    m->from = m->next = 0;
    m->prev = 0;
    return r;
  }
  if (m->from == 0)
    m->from = m->lost ? now : now + DVB_MUX_Q_SETTLE;
  if (m->next == 0) {
    if (now < m->from)
      return 0;
    m->errors = m->packets = 0;
    m->next = now + DVB_MUX_Q_WINDOW;
    if (!m->lost)
      return 0;
    /* (the lock is back: what this look brings belongs to the window) */
    m->lost = 0;
  }
  m->errors = meter_add(m->errors, errors);
  m->packets = meter_add(m->packets, packets);
  if (now < m->next)
    return 0;
  /* (no packet of a stream: nobody watches or records. A transponder the
   * buffer keeps tuned could only ever become bad by its errors, its clean
   * windows do not count) */
  bad = m->errors > 0 && m->packets > 0;
  if (bad || m->packets >= DVB_MUX_Q_PACKETS) {
    meter_count(m, bad);
    r = 1;
  }
  m->prev = r;
  m->errors = m->packets = 0;
  m->next = now + DVB_MUX_Q_WINDOW;
  return r;
}

void
dvb_path_meter_drop ( dvb_path_meter_t *m, int64_t now )
{
  /* (without a lock, there is no window) */
  if (m->from == 0)
    return;
  m->from = now + DVB_MUX_Q_SETTLE;
  m->next = 0;
  m->prev = 0;
}

uint32_t
dvb_path_meter_data ( const dvb_path_meter_t *m )
{
  uint64_t sum = 0;
  int i;

  for (i = 0; i < m->n; i++)
    sum += m->data[i];
  return m->n ? sum / m->n : 0;
}

int
dvb_path_meter_verdict
  ( const dvb_path_meter_t *m, int need, int verdict, uint32_t bad_data )
{
  int bad = dvb_path_meter_bad(m->bits, m->n);

  if (need > 0 && m->n >= DVB_MUX_Q_MIN && bad >= need)
    return DVB_MUX_Q_BAD;
  if ((m->n >= DVB_MUX_Q_WINDOWS && (need <= 0 || bad < need)) ||
      (m->n >= DVB_MUX_Q_MIN && bad == 0))
    if (verdict != DVB_MUX_Q_BAD || dvb_path_meter_data(m) >= bad_data / 2)
      return DVB_MUX_Q_GOOD;
  return verdict;
}
