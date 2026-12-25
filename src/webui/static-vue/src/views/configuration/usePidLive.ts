// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Tvheadend contributors

/*
 * usePidLive — the course of the live view of the PIDs of a mux
 * (MuxPidsDialog.vue shows it): the check before it, the confirmation
 * before a dish is turned, the question every second, and the stop.
 *
 * The server keeps one view per mux, which all pages that show this mux
 * share. Each page gives itself a name and sends it along, so the server
 * knows when the last of them has left. It creates the view with the first
 * question that is not a stop. So the stop is sent only once the question
 * still on its way has been answered: sent at once it could overtake that
 * question, which would then create the view again for a page that no
 * longer looks at it. The next view is opened after that stop. An answer
 * that never comes does not hold this up for long: the stop is sent after
 * a few seconds then, and the server ends a view nobody asks for by itself.
 */
import { ref, shallowRef } from 'vue'
import { apiCall } from '@/api/client'
import { apiErrorMessage } from '@/utils/apiErrorMessage'
import type { PidCheck, PidLive } from './muxPids'
import { addInside, type InsideSections } from './muxInside'
import { addSections, type Sections } from './siTables'

const API = 'mpegts/mux/pids'
const POLL_MS = 1000
/* the answers kept for the rates: about this many seconds back */
const RATE_SPAN = 3
/* the longest a stop waits for the answer to the question on its way */
const STOP_WAIT_MS = 3000

/* a name for the page: it only has to differ from those of the few other
 * pages that show the same mux at the same time (crypto.randomUUID() is not
 * available on a plain http address) */
function pageName(): string {
  return Date.now().toString(36) + '-' + Math.random().toString(36).slice(2, 12)
}

/* resolves once p has settled, at the latest after ms */
function settledWithin(p: Promise<unknown>, ms: number): Promise<void> {
  return new Promise((resolve) => {
    const timer = setTimeout(resolve, ms)
    const done = () => {
      clearTimeout(timer)
      resolve()
    }
    p.then(done, done)
  })
}

export function usePidLive(o: {
  /* the streams inside the mux whose rows are open: the server unpacks
   * them while it is asked for them */
  openStreams: () => number[]
  /* the server answers with another view than the one before: it numbers
   * its finds anew, so what the page keeps by those numbers no longer
   * holds */
  onNewView?: () => void
}) {
  const page = pageName()
  const state = ref<'checking' | 'confirm' | 'live' | 'failed'>('checking')
  const failure = ref('')
  /* no input takes the mux now (the view waits for one) */
  const noTuner = ref(false)
  /* the user allowed a dish to be turned for the view (the server holds
   * every dish still until it is told so) */
  const mayMove = ref(false)
  /* The server has not been told yet. It is told only once and remembers it
   * as long as the page shows the view. If the page falls silent, for
   * example because the phone is locked, the server ends the view, and the
   * next question starts one that turns no dish. If the page repeated the
   * permission, that view could turn the dish away from where somebody has
   * moved it in the meantime. */
  let tellMove = false
  /* the last answers, the newest last (they are replaced, never changed) */
  const answers = shallowRef<PidLive[]>([])
  /* the sections of the tables of the mux the page has, and of the streams
   * inside it that are unpacked */
  const sections = shallowRef<Sections>(new Map())
  const insideSecs = shallowRef<InsideSections>(new Map())
  /* the view the sections are of, and the counts of the answers the last
   * of them came with */
  let secView = -1
  let secGen = -1
  let insideGen = -1
  /* counts the views opened and stopped: an answer is taken only while its
   * number is the last */
  let run = 0
  let timer: ReturnType<typeof setTimeout> | null = null
  /* the mux the page shows, and the mux the server may have a view of for
   * this page (that one is stopped) */
  let shown: string | null = null
  let liveUuid: string | null = null
  /* the question on its way, and the stop that waits for its answer */
  let asking: Promise<unknown> | null = null
  let stopping: Promise<void> | null = null

  /* forgets all the page has of a view */
  function reset() {
    answers.value = []
    sections.value = new Map()
    insideSecs.value = new Map()
    secView = -1
    secGen = -1
    insideGen = -1
  }

  function clearTimer() {
    if (timer) clearTimeout(timer)
    timer = null
  }

  async function poll(uuid: string, id: number) {
    const move = tellMove
    const asked = apiCall<PidLive>(API, {
      uuid,
      page,
      view: secView,
      gen: secGen,
      /* with the streams inside: those whose rows are open are unpacked */
      inside: 1,
      open: o.openStreams().join(','),
      igen: insideGen,
      ...(move ? { move: 1 } : {}),
    })
    asking = asked
    try {
      const a = await asked
      if (id !== run) return
      if (move) tellMove = false
      /* (not if the user has allowed it while this question was on its way) */
      if (!tellMove) mayMove.value = a.move === true
      /* (another view than the one asked with: all its sections came) */
      if (typeof a.view === 'number' && a.view !== secView) {
        const first = secView < 0
        sections.value = new Map()
        insideSecs.value = new Map()
        secView = a.view
        if (!first) o.onNewView?.()
      }
      insideSecs.value = addInside(insideSecs.value, a.inside)
      if (a.inside) insideGen = a.inside.gen
      if (a.sections) sections.value = addSections(sections.value, a.sections)
      if (typeof a.gen === 'number') secGen = a.gen
      /* no view (too many, the mux taken by another one) */
      if (!a.list && a.error && !a.packets) {
        state.value = 'failed'
        failure.value = a.error
        liveUuid = null
        return
      }
      answers.value = [...answers.value, a].slice(-(RATE_SPAN + 1))
    } catch (e) {
      if (id !== run) return
      state.value = 'failed'
      failure.value = apiErrorMessage(e)
      return
    } finally {
      if (asking === asked) asking = null
    }
    timer = setTimeout(() => void poll(uuid, id), POLL_MS)
  }

  function start(uuid: string) {
    clearTimer()
    const id = ++run
    liveUuid = uuid
    state.value = 'live'
    void poll(uuid, id)
  }

  /* Ends the view. What the page has of it stays until the next one is
   * opened: the dialog closes with it in sight. */
  function stop() {
    clearTimer()
    run++
    const uuid = liveUuid
    liveUuid = null
    shown = null
    if (!uuid) return
    const asked = asking
    const before = stopping
    const mine = (async () => {
      if (before) await before
      if (asked) await settledWithin(asked, STOP_WAIT_MS)
      await apiCall(API, { uuid, page, op: 'stop' }).catch(() => undefined)
    })()
    stopping = mine
    void mine.then(() => {
      if (stopping === mine) stopping = null
    })
  }

  /* Opens the view of the mux uuid: asks first whether it can only begin by
   * turning a dish, and waits for the user's word then. */
  async function open(uuid: string) {
    const id = ++run
    shown = uuid
    reset()
    state.value = 'checking'
    failure.value = ''
    noTuner.value = false
    mayMove.value = tellMove = false
    /* (the stop of the view before goes first: it would end this one where
     * both are of the same mux) */
    if (stopping) {
      await stopping
      if (id !== run) return
    }
    try {
      const c = await apiCall<PidCheck>(API, { uuid, op: 'check' })
      if (id !== run) return
      noTuner.value = !c.live && !c.active && c.tuners === 0
      if (c.moves_dish && !c.live && !c.active) state.value = 'confirm'
      else start(uuid)
    } catch (e) {
      if (id !== run) return
      state.value = 'failed'
      failure.value = apiErrorMessage(e)
    }
  }

  /* The user allows a dish to be turned for the view: one that waited for
   * that starts, one that runs tells the server with its next question.
   * The word holds for the view it was given for, and only while the page
   * shows that view. */
  function allowMove() {
    if (state.value === 'confirm' && shown) {
      mayMove.value = tellMove = true
      start(shown)
    } else if (state.value === 'live' && liveUuid) mayMove.value = tellMove = true
  }

  return { state, failure, noTuner, mayMove, answers, sections, insideSecs, open, allowMove, stop }
}
