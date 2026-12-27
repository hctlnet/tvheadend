// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Tvheadend contributors

/*
 * useBlindscanLive — the course of a live view (BlindscanLive.vue shows it):
 * start, stop, another window, the second tuner, the asking again while it
 * runs (the server ends it when the page has not asked for it for 15 s) and
 * the messages of the server.
 *
 * Every run has a number of the server (`run` of the answers and of the
 * messages): a message of another run - the one before, its last sweep or
 * its end comes after the stop - is none of this one. What was asked before
 * a stop and is answered after it has started a run nobody looks at: that
 * run is stopped then, not before (the stop could get there first).
 */
import { ref, shallowRef } from 'vue'
import { apiCall } from '@/api/client'
import { cometClient } from '@/api/comet'
import { apiErrorMessage } from '@/utils/apiErrorMessage'
import { useI18n } from '@/composables/useI18n'
import type { LiveLock, LiveSweep, Pol } from './blindscan'

export interface LiveWindow {
  centerMhz: number
  spanMhz: number
  pol: Pol
}

/* the answer of mpegts/network/blindscan_live */
interface LiveAnswer {
  started?: boolean
  run?: number
  /* the way its tuner has to the position */
  path?: 'fixed' | 'rotor'
  /* the widest window (kHz) its tuner can fill: a user band of Unicable is
   * narrow */
  span_max?: number
  error?: string
  /* not started: the one before was stopped and has not ended yet */
  ending?: boolean
  /* it runs, the second tuner does not */
  lock_error?: string
}

const PING_MS = 5000
const WINDOW_MS = 300
/* a sweep of the widest window takes some 3 s: the run before has ended
 * after it */
const ENDING_MS = 300
const ENDING_TRIES = 40

/* a sweep of this window (one of the window asked for before comes for a
 * while yet) */
export function sweepFits(msg: LiveSweep, w: LiveWindow): boolean {
  return (
    msg.center === Math.round(w.centerMhz * 1000) &&
    msg.span === Math.round(w.spanMhz * 1000) &&
    (msg.pol === undefined || msg.pol === w.pol)
  )
}

export function useBlindscanLive(o: {
  networkUuid: string
  /* the way to the position: '' any */
  path: () => '' | 'fixed' | 'rotor'
  window: () => LiveWindow
  /* a window that can be asked for */
  valid: () => boolean
  /* a sweep of the window */
  onSweep: (sweep: LiveSweep) => void
  /* the state of the second tuner, reported with each sweep of the window
   * (null if there is none) */
  onLock: (lock: LiveLock | null) => void
}) {
  const { t } = useI18n()
  const running = ref(false)
  const status = ref('')
  const failed = ref(false)
  /* why the second tuner did not go, '' none */
  const lockError = ref('')
  /* the way the run takes, undefined before the first one */
  const path = shallowRef<'fixed' | 'rotor' | undefined>()
  /* the widest window of that way (MHz) */
  const spanMaxMhz = ref(Infinity)
  let run: number | undefined
  let pingTimer: number | undefined
  let windowTimer: number | undefined
  let retryTimer: number | undefined
  /* counts the starts and ends: a start goes on only while it is the last */
  let turn = 0
  let disposed = false

  function request(extra: Record<string, unknown> = {}): Promise<LiveAnswer> {
    const w = o.window()
    return apiCall<LiveAnswer>('mpegts/network/blindscan_live', {
      uuid: o.networkUuid,
      freq: Math.round(w.centerMhz * 1000),
      span: Math.round(w.spanMhz * 1000),
      pol: w.pol,
      path: o.path() || undefined,
      ...extra,
    })
  }

  async function stopRun(id: number | undefined) {
    try {
      await apiCall('mpegts/network/blindscan_stop', { uuid: o.networkUuid, run: id })
    } catch {
      /* (it ends by itself after 15 s) */
    }
  }

  function ended(isFailure: boolean, text: string) {
    turn++
    window.clearInterval(pingTimer)
    window.clearTimeout(windowTimer)
    window.clearTimeout(retryTimer)
    run = undefined
    running.value = false
    failed.value = isFailure
    status.value = text
  }

  /* an answer that came after the stop: it runs for nobody */
  function unwanted(r: LiveAnswer) {
    if (r.started && (disposed || !running.value)) void stopRun(r.run)
  }

  /* an answer: whether the run goes on here */
  function taken(r: LiveAnswer): boolean {
    if (!r.started) {
      ended(true, r.error ?? t('The live view did not start'))
      return false
    }
    run = r.run
    path.value = r.path
    spanMaxMhz.value = r.span_max ? r.span_max / 1000 : Infinity
    return true
  }

  /* asks again for the run: the window it has now, the second tuner */
  async function ask(extra: Record<string, unknown> = {}) {
    const id = run
    if (!running.value || id === undefined || !o.valid()) return
    try {
      const r = await request(extra)
      if (disposed || run !== id) {
        unwanted(r)
        return
      }
      /* (being ended by another page: its end comes as a message) */
      if (r.ending) return
      if (taken(r) && 'lock' in extra) lockError.value = r.lock_error ?? ''
    } catch (e) {
      /* (the next one may get there; without any the run ends by itself) */
      if (disposed || run !== id) return
      failed.value = true
      status.value = `${t('The live view failed')}: ${apiErrorMessage(e)}`
    }
  }

  async function start() {
    if (!o.valid()) return
    const mine = ++turn
    running.value = true
    failed.value = false
    lockError.value = ''
    status.value = t('Starting…')
    for (let tries = 0; ; tries++) {
      let r: LiveAnswer
      try {
        r = await request()
      } catch (e) {
        if (!disposed && mine === turn)
          ended(true, `${t('The live view failed')}: ${apiErrorMessage(e)}`)
        return
      }
      if (mine !== turn || disposed) {
        /* (stopped meanwhile - or started once more: that start has it) */
        unwanted(r)
        return
      }
      if (r.ending && tries < ENDING_TRIES) {
        await new Promise<void>((resolve) => {
          retryTimer = window.setTimeout(resolve, ENDING_MS)
        })
        if (mine !== turn || disposed) return
        continue
      }
      if (taken(r)) {
        window.clearInterval(pingTimer)
        pingTimer = window.setInterval(() => void ask(), PING_MS)
      }
      return
    }
  }

  async function stop() {
    if (!running.value) return
    const id = run
    ended(false, t('Stopped'))
    /* (no run yet: the answer of its start stops it) */
    if (id !== undefined) await stopRun(id)
  }

  /* another window: asked for at once (a little later while typing) */
  function windowChanged() {
    if (!running.value) return
    window.clearTimeout(windowTimer)
    windowTimer = window.setTimeout(() => void ask(), WINDOW_MS)
  }

  function lockOn(freq: number, sr: number): Promise<void> {
    return ask({ lock: 1, lock_freq: freq, lock_sr: sr })
  }

  async function lockOff() {
    await ask({ lock: 1, lock_freq: 0 })
    o.onLock(null)
  }

  const cometOff = cometClient.on('blindscan_live', (m) => {
    const msg = m as unknown as LiveSweep
    if (disposed || msg.uuid !== o.networkUuid) return
    if (!running.value || run === undefined || msg.run !== run) return
    if (msg.state !== 'running') {
      ended(
        msg.state === 'failed',
        msg.state === 'cancelled'
          ? t('Stopped')
          : `${msg.state === 'failed' ? t('Failed') : t('Ended')}${msg.error ? `: ${msg.error}` : ''}`
      )
      return
    }
    /* The server keeps sweeping the previous window until it has picked up
     * the new one. Those messages are dropped as a whole: neither the sweep
     * nor the readings of the second tuner belong to the current window. */
    if (!sweepFits(msg, o.window())) return
    o.onLock(msg.lock ?? null)
    if (!msg.freq || !msg.level) return
    failed.value = false
    status.value = t('{0} ms a sweep, {1}', String(msg.ms ?? ''), msg.frontend ?? '')
    o.onSweep(msg)
  })

  function dispose() {
    cometOff()
    void stop()
    disposed = true
  }

  return {
    running,
    status,
    failed,
    lockError,
    path,
    spanMaxMhz,
    start,
    stop,
    windowChanged,
    lockOn,
    lockOff,
    dispose,
  }
}
