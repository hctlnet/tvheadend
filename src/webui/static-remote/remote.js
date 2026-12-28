/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Remote control for TVs running TVF.
 *
 * Plain JavaScript without a build step. Every view is a function that returns
 * HTML; morph() brings the page to it and leaves what is unchanged alone, so a
 * button survives the refresh that happens while a finger is on it. Everything
 * from outside goes through esc().
 */
'use strict'
{
const lang = /^de\b/i.test(navigator.language || '') ? 'de' : 'en'
const T = (key, ...a) => (TEXT[lang][key] ?? TEXT.en[key] ?? key).replace(/\{(\d)\}/g, (_, i) => a[i])
const $ = (id) => document.getElementById(id)
const esc = (s) => String(s ?? '').replace(/[&<>"']/g, (c) => '&#' + c.charCodeAt(0) + ';')

/* ---- state ---- */

const store = {
  get(k) { try { return localStorage.getItem('tvremote.' + k) } catch { return null } },
  set(k, v) { try { localStorage.setItem('tvremote.' + k, v) } catch { /* private mode */ } }
}
const S = {
  loaded: false, tvs: [], admin: false, recorder: false, skew: 0, tv: store.get('tv'), tab: store.get('tab') || 'control',
  channels: [], byNumber: new Map(), byId: new Map(), tags: [], channelsAt: 0, haveChannels: false,
  tag: store.get('tag') || '', q: '', tip: !store.get('held'),
  digits: '', seg: 'have', recs: null, plan: null, open: null, ask: null, sheet: null, msg: '', seen: {}
}
const now = () => Date.now() / 1000 + S.skew
const tv = () => S.tvs.find((t) => t.uuid === S.tv)
const isOn = (t) => t?.power === 'on'

/* ---- server ---- */

async function api(path, params) {
  const r = await fetch('api/' + path, {
    method: 'POST', credentials: 'same-origin', body: new URLSearchParams(params || {})
  })
  if (!r.ok) throw Object.assign(new Error(path), { status: r.status })
  const j = await r.json()
  if (!j.login) return j
  /* nobody is signed in, or no longer */
  S.login = true
  S.sheet = null
  render()
  throw Object.assign(new Error(path), { status: 401, challenge: j.challenge })
}

/* The password does not leave the phone, only a hash of it with what the
 * server asks for. The browser's own SHA-256 is there with https only. */
function sha256(text) {
  const rotr = (x, n) => x >>> n | x << 32 - n, frac = (x) => (x - Math.floor(x)) * 2 ** 32 | 0
  const primes = []
  for (let n = 2; primes.length < 64; n++) if (primes.every((p) => n % p)) primes.push(n)
  const K = primes.map((p) => frac(Math.cbrt(p))), H = primes.slice(0, 8).map((p) => frac(Math.sqrt(p)))
  const bytes = new TextEncoder().encode(text), size = (bytes.length + 72 >> 6) * 64
  const data = new DataView(new ArrayBuffer(size)), w = new Int32Array(64)
  bytes.forEach((b, i) => data.setUint8(i, b))
  data.setUint8(bytes.length, 128)
  data.setUint32(size - 4, bytes.length * 8)
  for (let at = 0; at < size; at += 64) {
    let [a, b, c, d, e, f, g, h] = H
    for (let i = 0; i < 64; i++) {
      const x = w[i - 15], y = w[i - 2]
      w[i] = i < 16 ? data.getInt32(at + i * 4) : w[i - 16] + w[i - 7] + (rotr(x, 7) ^ rotr(x, 18) ^ x >>> 3) + (rotr(y, 17) ^ rotr(y, 19) ^ y >>> 10)
      const t = h + (rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25)) + (e & f ^ ~e & g) + K[i] + w[i] | 0
      const u = (rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22)) + (a & b ^ a & c ^ b & c) | 0
      h = g; g = f; f = e; e = d + t | 0; d = c; c = b; b = a; a = t + u | 0
    }
    for (const [i, v] of [a, b, c, d, e, f, g, h].entries()) H[i] = H[i] + v | 0
  }
  return H.map((v) => (v >>> 0).toString(16).padStart(8, '0')).join('')
}

async function signIn(username, password) {
  try {
    /* a fresh question, as typing may have taken a while */
    const challenge = await api('remote/status').then(() => null, (e) => { if (!e.challenge) throw e; return e.challenge })
    if (challenge) await api('session/login', { username, challenge, response: sha256(`${challenge}:${username}:${password}`) })
  } catch (e) {
    const err = $('loginerr')
    if (err) err.textContent = T(e.status === 401 ? 'badLogin' : 'mOffline')
    return
  }
  document.activeElement?.blur()
  S.login = false
  S.msg = ''
  await status()
  loadChannels()
  if (S.tab === 'recordings') loadRecordings()
}

const MSG = { pair_ok: 'mPairOk', pair_refused: 'mPairRefused', not_reachable: 'mNotReachable', not_paired: 'mNotPaired',
  wake_timeout: 'mWake', tvf_timeout: 'mTvf', not_found: 'mNotFound', tvf_login: 'mTvfLogin', failed: 'mFailed' }

let statusTimer = 0, statusBusy = false, statusAgain = false
async function status() {
  clearTimeout(statusTimer)
  if (S.login) return
  if (statusBusy) { statusAgain = true; return }
  statusBusy = true
  statusAgain = false
  try {
    const r = await api('remote/status')
    S.skew = r.now - Date.now() / 1000
    S.tvs = r.tvs
    S.admin = r.admin
    S.recorder = r.recorder
    S.user = r.session
    /* the one used last, also after it was missing for a while */
    const last = store.get('tv')
    S.tv = (S.tvs.find((t) => t.uuid === last) || tv() || S.tvs[0])?.uuid
    if (S.offline) { S.offline = false; say('') }
    for (const t of S.tvs) {
      if (S.loaded && t.uuid === S.tv && t.msgSeq && t.msgSeq !== S.seen[t.uuid] && MSG[t.msg]) say(T(MSG[t.msg]))
      S.seen[t.uuid] = t.msgSeq
    }
    S.loaded = true
  } catch (e) {
    S.offline = e.status !== 401
    S.msg = S.offline ? T('mOffline') : ''
  }
  statusBusy = false
  render()
  if (!document.hidden) statusTimer = setTimeout(status, statusAgain ? 150 : ['starting', 'unknown'].includes(tv()?.power) && tv()?.paired !== false || tv()?.pairing ? 700 : 2000)
}
const statusSoon = () => { clearTimeout(statusTimer); statusTimer = setTimeout(status, 350) }

async function command(cmd, id) {
  if (!tv()) return
  try {
    await api('remote/command', id ? { tv: S.tv, cmd, id } : { tv: S.tv, cmd })
    statusSoon()
  } catch (e) {
    say(T(e.status === 400 && cmd === 'channel' ? 'mNoChNumber' : e.status ? 'mError' : 'mOffline'))
  }
}

async function loadChannels() {
  S.channelsAt = Date.now()
  try {
    const r = await api('remote/channels')
    S.tags = r.tags.filter((t) => r.channels.some((c) => c.tags.includes(t.uuid)))
    /* TVF opens channels by number, those without one go last */
    S.channels = r.channels.filter((c) => c.number).concat(r.channels.filter((c) => !c.number && c.name))
    S.byNumber = new Map(S.channels.filter((c) => c.number).map((c) => [c.number, c]))
    S.byId = new Map(S.channels.map((c) => [c.uuid, c]))
    for (const c of S.channels) c.find = (c.number + ' ' + c.name).toLowerCase()
    if (!S.tags.some((t) => t.uuid === S.tag)) S.tag = ''
    S.haveChannels = true
    render()
  } catch { S.channelsAt = Date.now() - 50000 }
}

async function loadRecordings() {
  if (!S.recorder) return
  try {
    const [up, done] = await Promise.all([
      api('dvr/entry/grid_upcoming', { sort: 'start', dir: 'ASC', limit: 500 }),
      api('dvr/entry/grid_finished', { sort: 'start', dir: 'DESC', limit: 500 })])
    const live = up.entries.filter((r) => r.sched_status === 'recording')
    S.recs = live.concat(done.entries)
    S.plan = up.entries.filter((r) => r.sched_status !== 'recording')
    render()
  } catch { say(T('mError')) }
}

/* ---- small helpers ---- */

const hm = (t) => new Date(t * 1000).toLocaleTimeString(lang, { hour: '2-digit', minute: '2-digit' })
const day = (t) => {
  const d = new Date(t * 1000), diff = Math.round((new Date(d).setHours(0, 0, 0, 0) - new Date(now() * 1000).setHours(0, 0, 0, 0)) / 864e5)
  if (Math.abs(diff) <= 1) {
    const s = new Intl.RelativeTimeFormat(lang, { numeric: 'auto' }).format(diff, 'day')
    return s[0].toUpperCase() + s.slice(1)
  }
  return d.toLocaleDateString(lang, Math.abs(diff) < 7 ? { weekday: 'long' } : { weekday: 'short', day: 'numeric', month: 'numeric' })
}
const pct = (e) => Math.round(Math.min(1, Math.max(0, (now() - e.start) / (e.stop - e.start))) * 100)
const left = (e) => T('left', Math.max(0, Math.ceil((e.stop - now()) / 60)))
/* the list may be a minute old: the next programme moves up by itself */
const nowOf = (c) => c?.now && c.now.stop > now() ? c.now : c?.next && c.next.start <= now() && c.next.stop > now() ? c.next : null
const nextOf = (c) => c?.next && c.next.start > now() ? c.next : null
const bar = (p) => `<span class="bar"><i style="width:${+p || 0}%"></i></span>`
const icon = (d, fill) => `<svg viewBox="0 0 24 24" aria-hidden="true"${fill ? ' class="f"' : ''}><path d="${d}"/></svg>`
const I = {
  up: icon('M6 15l6-6 6 6'), down: icon('M6 9l6 6 6-6'), left: icon('M15 6l-6 6 6 6'), right: icon('M9 6l6 6-6 6'),
  power: icon('M12 3v9M6.3 7a8 8 0 1 0 11.4 0'), x: icon('M7 7l10 10M17 7L7 17'), sound: icon('M4 9.5v5h3.5L12 18.5v-13L7.5 9.5zM16 9a4.5 4.5 0 0 1 0 6'),
  rew: icon('M11.5 6v12L3.5 12zM20.5 6v12l-8-6z', 1), fwd: icon('M12.5 6v12l8-6zM3.5 6v12l8-6z', 1), pause: icon('M7 5h3.5v14H7zM13.5 5H17v14h-3.5z', 1),
  play: icon('M7 5v14l12-7z', 1), rec: icon('M12 5a7 7 0 1 0 0 14a7 7 0 1 0 0-14z', 1), stop: icon('M7 7h10v10H7z', 1)
}
const recDot = () => `<svg class="dot" viewBox="0 0 24 24" role="img" aria-label="${esc(T('recording'))}"><circle cx="12" cy="12" r="10"/><circle cx="12" cy="12" r="5" fill="currentColor"/></svg>`

/* imagecache/… belongs to tvheadend, other schemes than http do not load */
const broken = new Set(), pale = new Map()
function logo(c) {
  let u = c?.icon || ''
  u = /^imagecache\//.test(u) ? '../' + u : /^https?:/.test(u) ? u : ''
  return `<span class="logo${pale.get(u) ? ' pale' : ''}" aria-hidden="true">${u && !broken.has(u) ? `<img src="${esc(u)}" alt="" decoding="async">` : esc((c?.name || '').replace(/ (U?HD|SD|4K)$/i, '').slice(0, 14))}</span>`
}
document.addEventListener('error', (e) => {
  if (e.target.tagName === 'IMG') { broken.add(e.target.getAttribute('src')); render() }
}, true)

/* logos made for a dark ground vanish on the light tile: look at them once.
 * Only possible with tvheadend's own copies, the browser hides others */
document.addEventListener('load', (e) => {
  const u = e.target.tagName === 'IMG' && e.target.getAttribute('src')
  if (!u || pale.has(u)) return
  pale.set(u, false)
  try {
    const c = document.createElement('canvas'), x = c.getContext('2d')
    c.width = c.height = 24
    x.drawImage(e.target, 0, 0, 24, 24)
    const d = x.getImageData(0, 0, 24, 24).data
    let sum = 0, all = 0
    for (let i = 0; i < d.length; i += 4) {
      sum += (d[i] * .3 + d[i + 1] * .59 + d[i + 2] * .11) * d[i + 3]
      all += d[i + 3]
    }
    if (all && sum / all > 190 && all < 255 * 576 * .9) { pale.set(u, true); render() }
  } catch { /* from elsewhere */ }
}, true)

let msgTimer = 0
function say(text, ms) {
  clearTimeout(msgTimer)
  S.msg = text
  if (text) msgTimer = setTimeout(() => { S.msg = ''; S.ask = null; render() }, ms || 2600)
  render()
}
/* the second press on the same thing confirms */
function confirmed(id) {
  if (S.ask === id) { S.ask = null; return true }
  S.ask = id
  say(T('again'), 4000)
  return false
}

/* ---- bring the page to the wanted HTML ---- */

function morph(el, html) {
  if (el._html === html) return
  el._html = html
  const t = document.createElement('template')
  t.innerHTML = html
  children(el, t.content)
}
function children(a, b) {
  const want = [...b.childNodes]
  want.forEach((n, i) => {
    const o = a.childNodes[i]
    if (!o) a.appendChild(n)
    else if (o.nodeType !== n.nodeType || o.nodeName !== n.nodeName || o.id !== n.id) a.replaceChild(n, o)
    else if (n.nodeType === 3) { if (o.data !== n.data) o.data = n.data }
    else if (n.nodeType === 1) {
      if (o.dataset.keep) return
      for (const x of [...o.attributes]) if (!n.hasAttribute(x.name)) o.removeAttribute(x.name)
      for (const x of n.attributes) if (o.getAttribute(x.name) !== x.value) o.setAttribute(x.name, x.value)
      children(o, n)
    }
  })
  while (a.childNodes.length > want.length) a.lastChild.remove()
}

/* ---- views ---- */

const APPS = { netflix: 'Netflix', 'youtube.leanback.v4': 'YouTube', amazon: 'Prime Video', 'com.disney.disneyplus-prod': 'Disney+', 'com.webos.app.livetv': 'Live TV', 'com.webos.app.home': 'Home' }
const appName = (id) => APPS[id] || (/hdmi(\d)/.exec(id) ? 'HDMI ' + /hdmi(\d)/.exec(id)[1] : T('on'))

/* what the TV shows: { ch, ev, rec, title, app } */
function playing(t) {
  if (!isOn(t)) return {}
  if (!t.tvf) return t.app ? { app: appName(t.app) } : {}
  const p = t.play
  if (!p) return {}
  if (p.type === 'recording') return { rec: true, title: p.title, pct: p.percentage }
  const ch = S.byNumber.get(String(p.id))
  return p.id ? { ch, ev: nowOf(ch), title: p.title } : {}
}
/* open HbbTV application: { name, keys } with keys[x] = { on, label } */
function hbbtv(t) {
  const h = isOn(t) && t.play?.state?.hbbtv
  if (!h || !h.url) return null
  const known = HBBTV_KEYS.find((k) => k.url.test(h.url)), keys = {}
  for (const k of ['red', 'green', 'yellow', 'blue', 'navigation', 'numeric', 'info', 'vcr'])
    keys[k] = { on: (h.keys || []).includes(k), label: known?.keys?.[k]?.[lang] || known?.keys?.[k]?.en }
  return { name: h.title || known?.name || 'HbbTV', keys }
}
function stateText(t) {
  if (t.pairing) return T('pairing')
  if (t.paired === false) return T('unpaired')
  if (t.power === 'off') return T('off')
  if (t.power === 'starting') return T('starting')
  if (t.power !== 'on') return '…'
  const p = playing(t), h = hbbtv(t)
  return h?.name || p.app || (p.rec ? p.title : p.ch?.name) || T('on')
}

function head() {
  const t = tv()
  return `<div class="tvs" role="group">${S.tvs.map((x) => `<button class="tv" data-a="tv" data-v="${esc(x.uuid)}" aria-pressed="${x === t}"><b class="cut">${esc(x.name)}</b><span><i class="${esc(x.power)}"></i><span class="cut">${esc(stateText(x))}</span></span></button>`).join('')}</div>` +
    (t ? `<button class="power${isOn(t) ? ' on' : ''}" data-a="power" aria-label="${esc(T(isOn(t) || t.power === 'starting' ? 'switchOff' : 'switchOn'))}">${I.power}</button>` : '')
}

const key = (cmd, label, inner, dis, cls, rep) => `<button${cls ? ` class="${cls}"` : ''} data-a="key" data-v="${cmd}"${rep ? ' data-rep="1"' : ''} aria-label="${esc(label)}"${dis ? ' disabled' : ''}>${inner ?? esc(label)}</button>`

function control() {
  const t = tv(), on = isOn(t), p = playing(t), h = hbbtv(t), ev = p.ev, off = !on
  let top = '', title, below = ''
  if (t.pairing) { title = T('pairing'); below = `<p>${esc(T('pairHint'))}</p>` }
  else if (t.paired === false) { title = T('unpaired'); below = `<p>${esc(T('unpairedHint'))}</p>` }
  else if (t.power === 'starting') { title = T('starting'); below = `<p>${esc(T('startHint'))}</p>` }
  else if (off) { title = T(t.power === 'off' ? 'offTitle' : 'unknown'); below = `<p>${esc(T('offHint'))}</p>` }
  else if (h) { top = p.ch ? logo(p.ch) + `<span class="cut">${esc(T('app', p.ch.name))}</span>` : ''; title = h.name; below = `<p>${esc(T('appHint'))}</p>` }
  else if (p.app) { title = p.app; below = `<p>${esc(T('otherHint'))}</p>` }
  else if (t.tvfProblem && !p.ch) { title = T(t.tvfProblem === 'login' ? 'tvfLogin' : 'tvfSilent'); below = `<p>${esc(T(t.tvfProblem === 'login' ? 'tvfLoginHint' : 'tvfSilentHint'))}</p>` }
  else if (p.rec) { top = `<span class="cut">${esc(T('recording'))}</span>`; title = p.title; below = bar(p.pct) }
  else if (p.ch || p.title) {
    const n = nextOf(p.ch)
    top = logo(p.ch) + `<span class="cut">${esc(p.ch?.name)}</span>` + (ev ? `<span>${hm(ev.start)} ${esc(T('until'))} ${hm(ev.stop)}</span>` : '')
    title = ev?.title || p.title || p.ch?.name
    below = (ev ? bar(pct(ev)) : '') + (p.ch?.rec && ev ? `<p class="rec">${esc(T('recUntil', hm(ev.stop)))}</p>` : n ? `<p class="cut">${hm(n.start)}&ensp;${esc(n.title)}</p>` : ev ? '' : `<p>${esc(T('noInfo'))}</p>`)
  } else title = T('idle')
  const need = t.paired === false && S.admin
  const no = (k) => off || (h && !h.keys[k].on)
  const col = (c) => key(c, h?.keys[c].label ? T(c) + ': ' + h.keys[c].label : T(c), esc(h?.keys[c].label || T(c)), no(c), c)
  const rec = !!(p.ch && p.ch.rec)
  const ringOff = off, noNav = h ? !h.keys.navigation.on : false
  return `<div class="pane control"><section class="now"><div class="top">${top || `<span class="cut">${esc(t.name)}</span>`}</div><h1>${esc(title)}</h1>${below}</section>
${need ? `<button class="wide main" data-a="pair"${t.pairing ? ' disabled' : ''}>${esc(T('pair'))}</button>` : ''}
<div class="pad"><div class="rocker">${key('volumeup', T('louder'), '+', off, '', 1)}<div aria-hidden="true">${t.volume >= 0 && on ? +t.volume : I.sound}</div>${key('volumedown', T('quieter'), '−', off, '', 1)}</div>
<div class="ring">${key('up', T('up'), I.up, ringOff || noNav, 'u', 1)}${key('down', T('down'), I.down, ringOff || noNav, 'd', 1)}${key('left', T('left_'), I.left, ringOff || noNav, 'l', 1)}${key('right', T('right'), I.right, ringOff || noNav, 'r', 1)}${off
    ? `<button class="ok" data-a="on" aria-label="${esc(T('switchOn'))}"${t.paired === false && !S.admin || t.power === 'starting' ? ' disabled' : ''}>${I.power}</button>` : key('select', T('ok'), 'OK', noNav, 'ok')}</div>
<div class="rocker">${key('channelup', T('chUp'), I.up, off)}<div aria-hidden="true">${esc(p.ch?.number || '')}</div>${key('channeldown', T('chDown'), I.down, off)}</div></div>
<div class="keys">${key('back', T('back'), null, off)}${key('info', T('info'), null, no('info'))}${key('text', T('text'), null, off || !!h)}${key('mute', T(t.muted ? 'unmute' : 'mute'), null, off)}</div>
<div class="keys colors${h ? ' named' : ''}">${['red', 'green', 'yellow', 'blue'].map(col).join('')}</div>
<div class="keys">${key('rewind', T('rewind'), I.rew, no('vcr'))}${key('playpause', T(t.play?.speed === 0 ? 'play' : 'pause'), t.play?.speed === 0 ? I.play : I.pause, no('vcr'))}${key('fastforward', T('forward'), I.fwd, no('vcr'))}<button class="rec${rec ? ' on' : ''}" data-a="record" aria-label="${esc(T(rec ? 'stopRec' : 'record'))}"${!p.ch || !S.recorder ? ' disabled' : ''}>${rec ? I.stop : I.rec}</button></div></div>`
}

function channelsView() {
  return `<div class="pane list-pane"><input id="q" type="search" data-keep="1" enterkeyhint="search" autocomplete="off" placeholder="${esc(T('search'))}" aria-label="${esc(T('search'))}">
<div class="chips" role="group">${[{ uuid: '', name: T('all') }, ...S.tags].map((g) => `<button data-a="tag" data-v="${esc(g.uuid)}" aria-pressed="${g.uuid === S.tag}">${esc(g.name)}</button>`).join('')}</div>
<div class="tip"${S.tip ? '' : ' hidden'}>${esc(T('tip'))}</div>
<div class="scroll" id="list" data-keep="1"></div></div>`
}

/* 2000 channels: only the rows in sight exist */
const ROW = 102
let shown = [], rowsKey = ''
const rowEls = new Map()
function filterRows() {
  const q = S.q.trim().toLowerCase()
  shown = S.channels.filter((c) => q ? c.find.includes(q) || (nowOf(c)?.title || '').toLowerCase().includes(q) : !S.tag || c.tags.includes(S.tag))
}
function rows() {
  const list = $('list')
  if (!list) { rowEls.clear(); return }
  const k = S.q + '|' + S.tag + '|' + S.channelsAt
  if (k !== rowsKey || !list.firstChild) {
    const keepPos = rowsKey.split('|').slice(0, -1).join('|') === S.q + '|' + S.tag
    rowsKey = k
    filterRows()
    if (!list.firstChild) { list.innerHTML = '<div class="rows"></div>'; rowEls.clear(); list.addEventListener('scroll', rows, { passive: true }) }
    if (!keepPos) list.scrollTop = 0
  }
  const box = list.firstChild
  if (!shown.length) {
    rowEls.clear()
    box.style.height = ''
    morph(box, S.haveChannels ? `<p class="empty">${esc(T(S.q ? 'none' : 'noChannels'))}</p>` : '')
    return
  }
  if (box._html) { box.textContent = ''; box._html = null }
  box.style.height = shown.length * ROW + 'px'
  const from = Math.max(0, Math.floor(list.scrollTop / ROW) - 4), to = Math.min(shown.length, Math.ceil((list.scrollTop + list.clientHeight) / ROW) + 4)
  const cur = playing(tv()).ch, keep = new Set()
  for (let i = from; i < to; i++) {
    const c = shown[i]
    keep.add(c.uuid)
    let el = rowEls.get(c.uuid)
    if (!el) {
      el = document.createElement('button')
      el.dataset.a = 'channel'
      el.dataset.v = c.uuid
      el.setAttribute('aria-haspopup', 'dialog')
      rowEls.set(c.uuid, el)
      box.appendChild(el)
    }
    el.className = 'row' + (c === cur ? ' cur' : '')
    el.style.top = i * ROW + 'px'
    const e = nowOf(c), n = nextOf(c)
    morph(el, `<span class="side">${logo(c)}<small>${esc(c.number)}</small></span><span style="min-width:0"><span class="l1"><span class="cut">${esc(c.name)}</span>${c.rec ? recDot() : ''}${e ? `<span class="t">${esc(left(e))}</span>` : ''}</span><strong class="cut">${esc(e?.title || T('noInfo'))}</strong>${bar(e ? pct(e) : 0)}<span class="l3">${n ? `<b>${hm(n.start)}</b><span class="cut">${esc(n.title)}</span>` : '&nbsp;'}</span></span>`)
  }
  for (const [u, el] of rowEls) if (!keep.has(u)) { el.remove(); rowEls.delete(u) }
}

function recordingsView() {
  const seg = (id, name) => `<button data-a="seg" data-v="${id}" aria-pressed="${S.seg === id}">${esc(T(name))}</button>`
  const l = S.seg === 'have' ? S.recs : S.plan
  const item = (r) => {
    const live = r.sched_status === 'recording', s = r.start_real || r.start, e = r.stop_real || r.stop, open = S.open === r.uuid
    const pos = r.playposition || 0, dur = r.duration || e - s
    const info = live ? `${T('recording')}, ${r.channelname} ${T('until')} ${hm(r.stop)}` : S.seg === 'have' ? `${day(s)} ${hm(s)}, ${r.channelname}, ${T('min', Math.round(dur / 60))}` : `${day(r.start)} ${hm(r.start)} ${T('until')} ${hm(r.stop)}, ${r.channelname}`
    const b = (a, name, main) => `<button data-a="${a}" data-v="${esc(r.uuid)}"${main ? ' class="main"' : ''}>${esc(T(name))}</button>`
    const acts = S.seg === 'plan' ? b('unplan', 'unplan') : (tv() ? b('playrec', pos ? 'resume' : 'watchRec', 1) + (pos || live ? b('playstart', 'fromStart') : '') : '') + (live ? b('stoprec', 'stopRec') : b('delrec', 'del'))
    return `<div class="item${open ? ' open' : ''}${live ? ' live' : ''}"><button data-a="open" data-v="${esc(r.uuid)}" aria-expanded="${open}"><strong class="cut">${esc(r.disp_title)}</strong><small class="cut">${esc(info)}</small>${live ? bar(pct(r)) : pos && dur ? bar(Math.min(100, pos / dur * 100)) : ''}</button>${open ? `<div class="acts">${acts}</div>` : ''}</div>`
  }
  return `<div class="pane"><div class="seg" role="group">${seg('have', 'have')}${seg('plan', 'planned')}</div><div class="scroll">${!S.recorder ? `<p class="empty">${esc(T('noRight'))}</p>` : !l ? '' : l.length ? l.map(item).join('') : `<p class="empty">${esc(T(S.seg === 'have' ? 'noRecs' : 'noPlan'))}</p>`}${signOut()}</div></div>`
}

function digitsView() {
  const c = S.byNumber.get(S.digits)
  const h = hbbtv(tv())?.keys.numeric.on
  return `<div class="pane digits"><div class="n"><b>${esc(S.digits || '–')}</b><span>${esc(h ? T('appHint') : S.digits ? c?.name || T('noNumber') : T('enter'))}</span></div><div class="grid">${['1', '2', '3', '4', '5', '6', '7', '8', '9', 'clear', '0', 'ok'].map((d) => `<button data-a="digit" data-v="${d}"${d.length > 1 ? ` class="w ${d}"` : ''}>${d.length > 1 ? esc(T(d)) : d}</button>`).join('')}</div></div>`
}

const appLogo = '<img class="applogo" src="icon-192.png" alt="" width="96" height="96">'
const loginView = () => `<div class="pane start">${appLogo}<h1>${esc(T('page'))}</h1><p>${esc(T('loginHint'))}</p><form data-keep="1" id="login">` +
  `<label>${esc(T('user'))}<input name="username" required autocomplete="username" autocapitalize="none" autocorrect="off" spellcheck="false"></label>` +
  `<label>${esc(T('password'))}<input name="password" type="password" required autocomplete="current-password"></label>` +
  `<p id="loginerr" class="err" role="alert"></p><button class="wide main">${esc(T('signIn'))}</button></form></div>`
const signOut = () => S.user ? `<button class="signout" data-a="signout">${esc(S.ask === 'signout' ? T('again') : T('signOut', S.user))}</button>` : ''
const startView = () => `<div class="pane start">${appLogo}<h1>${esc(T('welcome'))}</h1><p>${esc(T(S.admin ? 'welcomeHint' : 'noTv'))}</p>${S.admin ? `<button class="wide main" data-a="addtv">${esc(T('addTv'))}</button>` : ''}${signOut()}</div>`

/* ---- sheets ---- */

function sheet() {
  const s = S.sheet
  if (!s) return ''
  const x = `<button class="x" data-a="close" aria-label="${esc(T('close'))}">${I.x}</button>`
  const wrap = (inner, label) => `<div class="shade" data-a="close"></div><div class="sheet in" role="dialog" aria-modal="true" aria-label="${esc(label)}">${inner}</div>`
  if (s.kind === 'channel') {
    const c = S.byId.get(s.id)
    if (!c) return ''
    const e = nowOf(c), full = e && s.events?.find((v) => v.eventId === e.id)
    let last = day(now())
    const guide = (s.events || []).filter((v) => v.start > now()).map((v) => {
      const d = day(v.start), sep = d !== last ? `<div class="ev day">${esc(d)}</div>` : ''
      last = d
      const w = v.dvrUuid && v.dvrState !== 'completed'
      return sep + `<div class="ev"><time>${hm(v.start)}</time><b>${esc(v.title || T('noInfo'))}</b>${S.recorder ? `<button data-a="evrec" data-v="${+v.eventId}"${w ? ' class="on"' : ''} aria-label="${esc(T(w ? 'plannedRemove' : 'recordThis', v.title))}">${esc(T(w ? 'planned' : 'record'))}</button>` : ''}</div>`
    }).join('')
    const desc = full && [full.subtitle, full.description || full.summary].map((x) => (x || '').trim()).filter(Boolean).join('\n').replace(/\n{2,}/g, '\n')
    return wrap(`<div class="top">${logo(c)}<div><small>${esc([c.number, c.name].filter(Boolean).join('  '))}</small><h2>${esc(e?.title || T('noInfo'))}</h2></div>${x}</div>
${e ? `<div class="when"><span>${hm(e.start)} ${esc(T('until'))} ${hm(e.stop)}</span><span class="cut">${esc(s.genres?.[full?.genre?.[0]] || '')}</span><span>${esc(left(e))}</span></div>${bar(pct(e))}` : ''}
${desc ? `<p class="desc">${esc(desc)}</p>` : ''}
<div class="two">${tv() ? `<button class="wide main" data-a="watch" data-v="${esc(c.uuid)}">${esc(T(isOn(tv()) ? 'watch' : 'watchOn'))}</button>` : ''}${S.recorder && e ? `<button class="wide${c.rec ? ' rec' : ''}" data-a="chrec" data-v="${esc(c.uuid)}">${esc(T(c.rec ? 'stopRec' : 'record'))}</button>` : ''}</div>
<div class="say" role="status">${esc(S.msg)}</div>${guide ? `<h3>${esc(T('then'))}</h3><div class="guide">${guide}</div>` : ''}`, c.name)
  }
  if (s.kind === 'tv') {
    const t = tv()
    if (!t) return ''
    return wrap(`<div class="top"><span></span><div><small>${esc(stateText(t))}</small><h2>${esc(t.name)}</h2></div>${x}</div><div class="say" role="status">${esc(S.msg)}</div><div class="list">
<button class="wide main" data-a="pair"${t.pairing ? ' disabled' : ''}>${esc(t.pairing ? T('pairing') : T('pair'))}</button><button class="wide" data-a="edittv">${esc(T('editTv'))}</button><button class="wide" data-a="addtv">${esc(T('addTv'))}</button></div>`, t.name)
  }
  const f = (name, label, attr) => `<label>${esc(T(label))}<input name="${name}" id="f-${name}" value="${esc(s.values[name] ?? '')}" autocomplete="off" autocapitalize="off" spellcheck="false" ${attr || ''}></label>`
  return wrap(`<div class="top"><span></span><h2>${esc(T(s.id ? 'editTv' : 'addTv'))}</h2>${x}</div><form data-keep="1" id="tvform">${f('name', 'name', 'required autocapitalize="words"')}${f('address', 'address', 'required inputmode="url" placeholder="192.168.0.20"')}${f('mac', 'mac', 'placeholder="aa:bb:cc:dd:ee:ff"')}${f('users', 'users')}
<div class="half">${f('tvf_username', 'tvfUser')}${f('tvf_password', 'tvfPass', `type="password" placeholder="${esc(s.values.has_password ? T('keep') : '')}"`)}</div>${f('tvf_port', 'tvfPort', 'inputmode="numeric"')}
<p class="err" id="tverr" role="alert"></p><button class="wide main" type="submit">${esc(T('save'))}</button>${s.id ? `<button class="wide" type="button" data-a="deltv">${esc(T('removeTv'))}</button>` : ''}</form><div class="say" role="status">${esc(S.msg)}</div>`, T('editTv'))
}

/* the back button of the phone closes a sheet */
let opener = null
function openSheet(s) {
  if (!S.sheet) {
    opener = document.activeElement
    history.pushState({ sheet: 1 }, '')
  }
  S.sheet = s
  $('sheet')._html = null
  $('sheet').textContent = ''
  S.msg = ''
  render()
  $('sheet').querySelector('.x')?.focus({ preventScroll: true })
}
const closeSheet = () => { if (S.sheet) history.back() }
addEventListener('popstate', () => {
  if (!S.sheet) return
  S.sheet = null
  render()
  opener?.focus?.({ preventScroll: true })
})

let genres = null
async function openChannel(id) {
  S.tip = false
  store.set('held', 1)
  openSheet({ kind: 'channel', id, events: null, genres })
  await loadEvents(id)
}
async function loadEvents(id) {
  try {
    if (!genres) genres = Object.fromEntries((await api('epg/content_type/list', { full: 1 })).entries.map((g) => [g.key, g.val]))
    const r = await api('epg/events/grid', { channel: id, limit: 60, sort: 'start', dir: 'ASC' })
    if (S.sheet?.id === id) { S.sheet.events = r.entries; S.sheet.genres = genres; render() }
  } catch { say(T('mError')) }
}

/* ---- recording ---- */

async function recordEvent(id) {
  await api('dvr/entry/create_by_event', { event_id: id, config_uuid: '' })
  say(T('mRec'))
}
async function toggleChannelRec(c) {
  try {
    if (c.rec) {
      if (!confirmed('rec' + c.uuid)) return
      await api('dvr/entry/stop', { uuid: c.rec })
      say(T('mRecStop'))
    } else {
      const e = nowOf(c)
      if (!e) return say(T('mNoNow'))
      await recordEvent(e.id)
    }
    setTimeout(loadChannels, 900)
  } catch { say(T('mError')) }
}

/* ---- actions ---- */

let digitTimer = 0
const watch = (id) => { setTab('control'); say(S.byId.get(id)?.name || ''); command('channel', id) }
function setTab(t) {
  S.tab = t
  store.set('tab', t)
  if (t === 'recordings') loadRecordings()
  if (t === 'control' && S.q) { S.q = '' }
  render()
}
const A = {
  tab: setTab,
  tv(v) {
    if (v === S.tv) { if (S.admin) openSheet({ kind: 'tv' }); return }
    S.tv = v
    store.set('tv', v)
    render()
  },
  power() { const t = tv(); command(isOn(t) || t.power === 'starting' ? 'off' : 'on') },
  on() { command('on') },
  pair() { command('pair') },
  key(v) { command(v) },
  channel(v) { watch(v) },
  watch(v) { closeSheet(); watch(v) },
  tag(v) { S.tag = v; S.q = ''; if ($('q')) $('q').value = ''; store.set('tag', v); render() },
  record() { const c = playing(tv()).ch; if (c) toggleChannelRec(c) },
  chrec(v) { toggleChannelRec(S.byId.get(v)) },
  async evrec(v) {
    const e = S.sheet?.events?.find((x) => x.eventId === +v)
    if (!e) return
    try {
      if (e.dvrUuid && e.dvrState !== 'completed') { await api('dvr/entry/cancel', { uuid: e.dvrUuid }); say(T('mUnplan')) } else await recordEvent(v)
      await loadEvents(S.sheet.id)
    } catch { say(T('mError')) }
  },
  seg(v) { S.seg = v; S.open = null; render() },
  open(v) { S.open = S.open === v ? null : v; render() },
  playrec(v) { setTab('control'); command('recording', v) },
  playstart(v) { setTab('control'); command('recording_start', v) },
  stoprec: (v) => drop(v, 'stop', 'mRecStop'),
  delrec: (v) => drop(v, 'remove', 'mDeleted'),
  unplan: (v) => drop(v, 'cancel', 'mUnplan'),
  digit(v) {
    clearTimeout(digitTimer)
    if (v.length === 1 && hbbtv(tv())?.keys.numeric.on) return command('number' + v)
    if (v === 'clear') { S.digits = ''; return render() }
    const go = () => { const c = S.byNumber.get(S.digits); S.digits = ''; if (c) watch(c.uuid); else say(T('noNumber')) }
    if (v === 'ok') { if (S.digits) go(); return }
    S.digits = (S.digits + v).replace(/^0+/, '').slice(-5)
    if (S.digits) digitTimer = setTimeout(go, 1800)
    render()
  },
  close: closeSheet,
  async signout() {
    if (!confirmed('signout')) return
    try { await api('session/logout') } catch { return say(T('mOffline')) }
    S.loaded = false
    S.tvs = []
    S.channels = []
    status()
  },
  addtv() { openSheet({ kind: 'form', id: '', values: { tvf_port: 8080 } }) },
  async edittv() {
    try {
      const v = (await api('remote/tv/list')).entries.find((x) => x.uuid === S.tv)
      if (v) openSheet({ kind: 'form', id: v.uuid, values: v })
    } catch { say(T('mError')) }
  },
  async deltv() {
    if (!confirmed('deltv')) return
    try { await api('remote/tv/delete', { uuid: S.sheet.id }); closeSheet(); status() } catch { say(T('mError')) }
  }
}
async function drop(uuid, what, done) {
  if (!confirmed(what + uuid)) return
  try {
    await api('dvr/entry/' + what, { uuid })
    say(T(done))
    setTimeout(() => { loadRecordings(); loadChannels() }, 500)
  } catch { say(T('mError')) }
}

document.addEventListener('submit', async (ev) => {
  ev.preventDefault()
  if (ev.target.id === 'login') {
    const f = ev.target, b = f.querySelector('button')
    b.disabled = true
    $('loginerr').textContent = ''
    await signIn(f.username.value.trim(), f.password.value)
    b.disabled = false
    return
  }
  const v = Object.fromEntries(new FormData(ev.target)), id = S.sheet.id
  if (!v.tvf_password) delete v.tvf_password
  if (id) v.uuid = id
  try {
    const r = await api('remote/tv/save', v)
    S.tv = r.uuid
    store.set('tv', r.uuid)
    closeSheet()
    await status()
    say(T(id ? 'saved' : 'pairNext'), 5000)
  } catch { $('tverr').textContent = T('badTv') }
})

/* ---- fingers ---- */

/* Keys act when touched, not when released, and repeat while held. Channel
 * rows tell a tap from a hold; moving the finger is scrolling, neither. */
let press = null, swallow = 0
const stopPress = () => {
  if (!press) return
  clearTimeout(press.timer)
  clearInterval(press.rep)
  press.el.classList.remove('down')
  press = null
}
document.addEventListener('pointerdown', (e) => {
  stopPress()
  const el = e.target.closest?.('[data-a]')
  if (!el || el.disabled || e.button) return
  press = { el, x: e.clientX, y: e.clientY }
  if (el.dataset.rep) {
    el.classList.add('down')
    A.key(el.dataset.v)
    swallow = Date.now() + 1e6
    press.timer = setTimeout(() => { if (press) press.rep = setInterval(() => A.key(el.dataset.v), 180) }, 450)
  } else if (el.dataset.a === 'channel') {
    press.timer = setTimeout(() => {
      swallow = Date.now() + 1e6
      navigator.vibrate?.(15)
      openChannel(el.dataset.v)
    }, 450)
  }
})
document.addEventListener('pointermove', (e) => {
  if (press && Math.hypot(e.clientX - press.x, e.clientY - press.y) > 10 && !press.el.dataset.rep) stopPress()
})
for (const n of ['pointerup', 'pointercancel']) document.addEventListener(n, () => {
  stopPress()
  /* the click that belongs to this press still comes, a later one counts */
  if (swallow > Date.now()) swallow = Date.now() + 350
})
document.addEventListener('contextmenu', (e) => {
  const el = e.target.closest('[data-a]')
  if (!el) return
  e.preventDefault()
  if (el.dataset.a === 'channel' && !S.sheet) { stopPress(); swallow = e.button === 2 ? 0 : Date.now() + 1e6; openChannel(el.dataset.v) }
})
document.addEventListener('click', (e) => {
  const el = e.target.closest('[data-a]')
  if (!el) return
  if (e.detail && swallow > Date.now()) { swallow = 0; return }
  swallow = 0
  A[el.dataset.a](el.dataset.v)
})
document.addEventListener('keydown', (e) => {
  if (e.key === 'Escape') return closeSheet()
  if (S.sheet && e.key === 'Tab') {
    const f = [...$('sheet').querySelectorAll('button:not(:disabled), input')], i = f.indexOf(document.activeElement)
    if (f.length && (e.shiftKey ? i <= 0 : i === f.length - 1)) { e.preventDefault(); f[e.shiftKey ? f.length - 1 : 0].focus() }
  }
})
document.addEventListener('input', (e) => { if (e.target.id === 'q') { S.q = e.target.value; render() } })

/* ---- all of it ---- */

let inSight = null
function render() {
  if (S.login) {
    for (const id of ['head', 'tabs', 'sheet']) morph($(id), '')
    $('msg').textContent = ''
    rowEls.clear()
    return morph($('view'), loginView())
  }
  if (!S.loaded) { $('msg').textContent = S.msg; return }
  const t = tv()
  morph($('head'), t ? head() : '')
  if (t && S.tv !== inSight) {
    inSight = S.tv
    $('head').querySelector('[data-a=tv][aria-pressed=true]')?.scrollIntoView({ block: 'nearest', inline: 'nearest' })
  }
  const v = !t && S.tab !== 'recordings' ? 'start' : S.tab
  morph($('view'), { start: startView, control, channels: channelsView, recordings: recordingsView, digits: digitsView }[v]())
  if (v === 'channels') rows()
  else rowEls.clear()
  morph($('tabs'), ['control', 'channels', 'recordings', 'digits'].map((id) => `<button data-a="tab" data-v="${id}"${S.tab === id ? ' aria-current="page"' : ''}>${esc(T(id))}</button>`).join(''))
  $('msg').textContent = S.sheet ? '' : S.msg
  morph($('sheet'), sheet())
}

setInterval(() => {
  if (document.hidden) return
  if (Date.now() - S.channelsAt > 60000) loadChannels()
  else render()
}, 10000)
document.addEventListener('visibilitychange', () => {
  if (document.hidden) { clearTimeout(statusTimer); stopPress(); return }
  status()
  if (Date.now() - S.channelsAt > 60000) loadChannels()
})
addEventListener('resize', () => render())

document.documentElement.lang = lang
document.title = T('page')
if (!['control', 'channels', 'recordings', 'digits'].includes(S.tab)) S.tab = 'control'
if (history.state?.sheet) history.replaceState(null, '')
status()
loadChannels()
if (S.tab === 'recordings') setTimeout(loadRecordings, 300)
}
