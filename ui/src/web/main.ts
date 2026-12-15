// Web UI served by the board. In dev (npm run dev) pass ?device=http://<ip> to talk to a board.
import '../../../brand/brand.css'
import { pack } from '../frame.ts'
import { H, isPortrait, mat, setPortrait, W } from './orientation.ts'
import type { FlightsConfig } from './flights.ts'
import { renderStyle, STYLES, styleById } from './styles.ts'
import { initPicker } from './picker.ts'
import { initTransit, type TransitConfig } from './transit.ts'

export const device = new URLSearchParams(location.search).get('device') ?? ''

const $ = <T extends HTMLElement>(id: string) => document.getElementById(id) as T

// forms are handled in JS only; a submit before init finished must not reload the page
document.addEventListener('submit', (e) => e.preventDefault())

// the board serves one request at a time and is busy for a few seconds after boot or a refresh:
// network errors get retried, HTTP errors don't
async function fetchRetry(url: string, init?: RequestInit, tries = 4): Promise<Response> {
  try {
    return await fetch(url, init)
  } catch (e) {
    if (tries <= 1) throw e
    await new Promise((r) => setTimeout(r, 1500))
    return fetchRetry(url, init, tries - 1)
  }
}

export async function api<T>(path: string, init?: RequestInit): Promise<T> {
  const res = await fetchRetry(device + path, init)
  if (!res.ok) throw new Error(`${path}: ${res.status} ${await res.text()}`)
  return res.status === 204 ? (undefined as T) : path === '/api/screen' ? ((await res.arrayBuffer()) as T) : res.json()
}

type Config = { app?: string; [k: string]: unknown }
let config: Config = {}
let fr24Credits = 0 // used today, from /api/status

// What is going on, always in view: every click gets an answer at once, nothing happens silently.
// busy = spinner, ok = fades after a moment, error = stays
function note(text: string, kind: 'busy' | 'ok' | 'error' = 'busy') {
  const el = $('activity')
  el.textContent = text
  el.dataset.kind = kind
  el.hidden = !text
  if (kind === 'ok') setTimeout(() => el.textContent === text && (el.hidden = true), 2500)
}

function fail(e: unknown) {
  const msg = String(e instanceof Error ? e.message : e)
  // fetch's own "Failed to fetch" says nothing: the frame is asleep, off, or on another Wi-Fi
  note(e instanceof TypeError ? "Can't reach the frame. It may be asleep: move in front of it and try again. If that doesn't help, plug in USB-C." : msg, 'error')
  $('screen').parentElement!.classList.remove('waiting')
}

// 1-bit framebuffer (MSB first, 1 = white) into the canvas
// portrait: the board draws into 480 px wide rows (the panel driver rotates while sending), so the
// buffer already is the upright picture, just with other dimensions
let screenSum = 0 // changes when the picture does
async function drawScreen() {
  const res = await fetchRetry(device + '/api/screen')
  const rot = Number(res.headers.get('X-Rotation') ?? 0)
  const buf = new Uint8Array(await res.arrayBuffer())
  screenSum = buf.reduce((a, b, i) => (a + b * (i + 1)) | 0, rot)
  const portrait = rot === 90 || rot === 270
  const [w, h] = portrait ? [480, 800] : [800, 480]
  const canvas = $<HTMLCanvasElement>('screen')
  canvas.width = w
  canvas.height = h
  canvas.parentElement!.classList.toggle('portrait', portrait)
  const ctx = canvas.getContext('2d')!
  const img = ctx.createImageData(w, h)
  for (let p = 0; p < w * h; p++) {
    const v = buf[p >> 3] & (0x80 >> (p & 7)) ? 255 : 17
    img.data.set([v, v, v, 255], p * 4)
  }
  ctx.putImageData(img, 0, 0)
}

// sends only what changed; the board merges it, so another open tab can't overwrite it with old values
let saves = 0 // only the latest save reports
async function saveConfig(delta: Config) {
  const mine = ++saves
  const panel = $('screen').parentElement!
  note('Saving…')
  panel.classList.add('waiting')
  config = await api<Config>('/api/config', { method: 'PUT', body: JSON.stringify(delta) })
  if (mine !== saves) return
  note('Saved. The frame is redrawing…')
  // follow the panel instead of guessing: look until the picture changed (a full refresh takes ~4 s)
  const before = screenSum
  for (let i = 0; i < 8 && mine === saves && screenSum === before; i++) {
    await new Promise((r) => setTimeout(r, 1200))
    await drawScreen()
  }
  if (mine !== saves) return
  panel.classList.remove('waiting')
  note('The frame is up to date.', 'ok')
}

function showSections() {
  $('flights').hidden = (config.app ?? 'online') !== 'flights'
  $('transit').hidden = config.app !== 'transit'
}

function base64(bytes: Uint8Array) {
  let s = ''
  for (let i = 0; i < bytes.length; i += 0x8000) s += String.fromCharCode(...bytes.subarray(i, i + 0x8000))
  return btoa(s)
}

function initFlights() {
  const form = $<HTMLFormElement>('area')
  const send = $<HTMLButtonElement>('send')
  const status = $('map-status')
  const gallery = $('styles')
  const cfg = (config.flights as FlightsConfig | undefined) ?? { lat: 48.2082, lon: 16.3738, radius: 25 }
  for (const k of ['lat', 'lon', 'radius'] as const) (form.elements.namedItem(k) as HTMLInputElement).value = String(cfg[k])
  let frame: Uint8Array | null = null
  let area: FlightsConfig = { ...cfg, style: styleById(cfg.style).id }
  let rendered = { title: '', cx: 0, cy: 0 }

  // gallery: one thumbnail per style, the click picks it and renders the big preview
  const thumbs = new Map<string, HTMLCanvasElement>()
  for (const st of STYLES) {
    const b = document.createElement('button')
    b.type = 'button'
    b.setAttribute('aria-pressed', String(st.id === area.style))
    b.innerHTML = '<canvas width="240" height="144"></canvas><strong></strong><span class="meta"></span>'
    b.querySelector('strong')!.textContent = st.name
    b.querySelector('span')!.textContent = st.blurb
    b.addEventListener('click', () => {
      area.style = st.id
      for (const o of gallery.querySelectorAll('button')) o.setAttribute('aria-pressed', String(o === b))
      preview().catch(fail)
    })
    thumbs.set(st.id, b.querySelector('canvas')!)
    gallery.append(b)
  }

  // canvases and the picker's frame follow the orientation
  function size() {
    const map = $<HTMLCanvasElement>('map')
    map.width = W
    map.height = H
    map.parentElement!.classList.toggle('portrait', H > W)
    $('picker-frame').parentElement!.classList.toggle('portrait', H > W)
    for (const t of thumbs.values()) (t.width = W * 0.3), (t.height = H * 0.3)
  }
  size()

  // big preview of the chosen style, packed to 1 bit: exactly what goes to the panel
  async function preview() {
    send.disabled = true
    status.textContent = 'Loading map tiles…'
    const ctx = $<HTMLCanvasElement>('map').getContext('2d')!
    rendered = await renderStyle(ctx, area, styleById(area.style))
    frame = pack(ctx, styleById(area.style).threshold ?? 200, W, H)
    status.textContent = 'This is exactly what the panel will show, planes come on top.'
    send.disabled = false
  }

  async function renderGallery() {
    const big = document.createElement('canvas')
    big.width = W
    big.height = H
    const bctx = big.getContext('2d')!
    for (const st of STYLES) {
      await renderStyle(bctx, area, st)
      pack(bctx, st.threshold ?? 200, W, H)
      const t = thumbs.get(st.id)!.getContext('2d')!
      t.imageSmoothingQuality = 'high'
      t.drawImage(big, 0, 0, t.canvas.width, t.canvas.height)
      await new Promise((r) => setTimeout(r)) // let the page breathe between styles
    }
  }

  async function refresh() {
    try {
      await preview()
      await renderGallery()
    } catch (err) {
      status.textContent = ''
      fail(err)
    }
  }

  // moving the map fills the fields and re-renders once it settles
  let timer = 0
  const picker = initPicker(cfg, (a) => {
    for (const k of ['lat', 'lon', 'radius'] as const) (form.elements.namedItem(k) as HTMLInputElement).value = String(a[k])
    clearTimeout(timer)
    timer = window.setTimeout(() => form.requestSubmit(), 500)
  })

  refresh() // first preview + gallery for the saved area

  form.addEventListener('submit', (e) => {
    e.preventDefault()
    const f = new FormData(form)
    area = { ...area, lat: Number(f.get('lat')), lon: Number(f.get('lon')), radius: Number(f.get('radius')) }
    if (e.submitter) picker.show(area.lat, area.lon, area.radius) // typed in by hand: move the map along
    refresh()
  })

  async function sendMap(app = 'flights') {
    if (!frame) return
    send.disabled = true
    status.textContent = 'Sending…'
    note('Sending the map to the frame…')
    try {
      // how the image was made travels with it: the board projects and styles the planes with this
      const st = styleById(area.style)
      const meta = { ...area, w: W, h: H, cx: rendered.cx, cy: rendered.cy, title: rendered.title, margin: st.margin, overlay: st.overlay }
      await api(`/api/bg?app=flights&meta=${encodeURIComponent(JSON.stringify(meta))}`, { method: 'PUT', body: base64(frame) })
      await saveConfig({ app, flights: area })
      status.textContent = 'Sent. The frame redraws in a few seconds.'
    } catch (err) {
      fail(err)
    }
    send.disabled = false
  }
  send.addEventListener('click', () => sendMap())

  // portrait <-> landscape: the map is rendered for one shape, so render and send it again
  return {
    async reorient() {
      size()
      picker.show(area.lat, area.lon, area.radius) // same area, the frame has a new shape
      await refresh()
      await sendMap(String(config.app ?? 'flights'))
    },
  }
}

// the key goes to the board and never comes back: /api/config only says whether one is set
function initSources() {
  const form = $<HTMLFormElement>('sources')
  const key = form.elements.namedItem('fr24Key') as HTMLInputElement
  const budget = form.elements.namedItem('fr24Budget') as HTMLInputElement
  const status = $('sources-status')
  const flights = () => (config.flights ?? {}) as { fr24KeySet?: boolean; fr24Budget?: number }
  const show = () => {
    key.value = ''
    key.placeholder = flights().fr24KeySet ? 'Saved. Paste a new one to replace it' : 'Optional. Without it: routes from adsbdb'
    $('fr24-remove').hidden = !flights().fr24KeySet
    $('fr24-used').textContent = flights().fr24KeySet ? `Used today: ${fr24Credits} of ${flights().fr24Budget ?? 900} credits (≈ $${(fr24Credits * 0.0003).toFixed(2)}).` : ''
  }
  budget.value = String(flights().fr24Budget ?? 900)
  show()
  const save = async (delta: Record<string, unknown>) => {
    status.textContent = 'Saving…'
    try {
      await saveConfig({ flights: delta })
      status.textContent = 'Saved.'
      show()
    } catch (err) {
      status.textContent = ''
      fail(err)
    }
  }
  form.addEventListener('submit', () => save({ fr24Budget: Number(budget.value), ...(key.value.trim() && { fr24Key: key.value.trim() }) }))
  $('fr24-remove').addEventListener('click', () => save({ fr24Key: '' }))
}

type Values = Record<string, string | number | boolean>

// form <-> object: fills the inputs, saves on every change (no submit button, the click is the answer)
function bindSettings(form: HTMLFormElement, defaults: Values, get: () => Values, save: (v: Values) => Promise<void>) {
  // a setting the board doesn't have yet must not hide its default (matW came out as "undefined" and was saved as 0)
  const values = { ...defaults, ...Object.fromEntries(Object.entries(get()).filter(([, v]) => v !== undefined && v !== null)) }
  if (Number(values.matW) < 20 || Number(values.matH) < 20) Object.assign(values, { matW: defaults.matW, matH: defaults.matH }) // unset, as matInset()
  for (const el of form.querySelectorAll<HTMLInputElement>('input')) {
    if (el.type === 'checkbox') el.checked = Boolean(values[el.name])
    else if (el.type === 'number') el.value = String(values[el.name])
    else el.checked = String(values[el.name]) === el.value
  }
  form.querySelector('[data-reset]')?.addEventListener('click', (e) => {
    for (const name of ((e.currentTarget as HTMLElement).dataset.reset ?? '').split(' ')) form.querySelector<HTMLInputElement>(`input[name="${name}"]`)!.value = String(defaults[name])
    form.dispatchEvent(new Event('change'))
  })
  form.addEventListener('change', () => {
    const next: Values = {}
    for (const el of form.querySelectorAll<HTMLInputElement>('input')) {
      if (el.type === 'checkbox') next[el.name] = el.checked
      else if (el.type === 'number') next[el.name] = Number(el.value) || 0
      else if (el.checked) next[el.name] = isNaN(Number(el.value)) ? el.value : Number(el.value)
    }
    save(next).catch(fail)
  })
}

async function init() {
  const status = await api<{ name: string; ip: string; rssi: number; uptime: number; fr24Credits: number; battery?: number; batteryMv?: number }>('/api/status')
  fr24Credits = status.fr24Credits ?? 0
  const battery = (status.battery ?? -1) >= 0 ? ` · battery ${status.battery} % (${((status.batteryMv ?? 0) / 1000).toFixed(2)} V)` : ''
  $('status').textContent = `${status.name} · ${status.ip} · Wi-Fi ${status.rssi} dBm${battery} · up ${Math.round(status.uptime / 60)} min`
  config = await api<Config>('/api/config')
  const form = $<HTMLFormElement>('apps')
  const radio = form.querySelector<HTMLInputElement>(`input[value="${config.app ?? 'online'}"]`)
  if (radio) radio.checked = true
  form.addEventListener('change', (e) => {
    config.app = (e.target as HTMLInputElement).value
    showSections() // answers the click right away, the save follows
    saveConfig({ app: config.app }).catch(fail)
  })
  showSections()
  setPortrait(isPortrait(config.rotation ?? 90))
  Object.assign(mat, { w: Number(config.matW ?? 141), h: Number(config.matH ?? 91) }) // defaults as in matInset()
  const flights = initFlights()
  initSources()
  initTransit((config.transit ?? {}) as TransitConfig, async (t) => void (await saveConfig({ transit: t })))
  // defaults mirror the firmware's fallbacks (flights.cpp, display.cpp)
  bindSettings(
    $('plane-settings'),
    { labels: 'callsign', size: 1, trails: true, home: false },
    () => (config.flights ?? {}) as Values,
    (v) => saveConfig({ flights: v }),
  )
  bindSettings(
    $('display-settings'),
    { power: 'saver', idleMin: 60, fullEvery: 10, partialFrames: 15, rotation: 90, matW: 141, matH: 91 },
    () => ({
      power: config.power as string,
      idleMin: config.idleMin as number,
      fullEvery: config.fullEvery as number,
      partialFrames: config.partialFrames as number,
      rotation: config.rotation as number,
      matW: config.matW as number,
      matH: config.matH as number,
    }),
    async (v) => {
      const was = isPortrait(config.rotation ?? 90), wasMat = `${mat.w}x${mat.h}`
      await saveConfig(v)
      Object.assign(mat, { w: v.matW, h: v.matH })
      if (isPortrait(v.rotation) !== was) setPortrait(isPortrait(v.rotation))
      if (isPortrait(v.rotation) !== was || `${mat.w}x${mat.h}` !== wasMat) await flights.reorient() // the map has a new shape
    },
  )
  // two clicks instead of a dialog: the first one arms it for a few seconds
  const factory = $<HTMLButtonElement>('factory')
  let armed = 0
  factory.addEventListener('click', async () => {
    if (!armed) {
      factory.textContent = 'Really erase everything? Click again'
      armed = window.setTimeout(() => ((armed = 0), (factory.textContent = 'Reset everything')), 5000)
      return
    }
    clearTimeout(armed)
    factory.disabled = true
    note('Resetting…')
    await api('/api/factory', { method: 'PUT' }).catch(() => {}) // it restarts while answering
    note('Done. The frame restarts and shows its setup screen. This page stops working until it is on a Wi-Fi again.', 'error')
  })
  await drawScreen()
  note('')
  // An open page keeps the frame live (every look at /api/screen buys it 5 min), so it can't fall asleep under
  // your hands. A tab in the background stops asking, or a forgotten tab would keep it awake for days; back in
  // front it looks at once and says so if the frame went to sleep meanwhile.
  // A visible tab nobody touches is a forgotten tab too (second monitor, phone on the table): after
  // IDLE_MS without input the page stops asking and says so; any click or key takes it up again.
  const IDLE_MS = 10 * 60000
  let lost = false, used = Date.now(), paused = false
  const look = () => {
    if (document.hidden) return
    if (Date.now() - used > IDLE_MS) {
      if (!paused) (paused = true), note('Paused, so the frame can sleep. Click anywhere to go on.', 'error')
      return
    }
    paused = false
    drawScreen().then(
      () => lost && ((lost = false), note('Connected again.', 'ok')),
      () => ((lost = true), note('The frame is asleep or out of reach. Move in front of it or press its button; this page reconnects by itself.', 'error')),
    )
  }
  for (const e of ['pointerdown', 'keydown', 'input', 'scroll'])
    addEventListener(e, () => ((used = Date.now()), paused && (note(''), look())), { capture: true, passive: true })
  setInterval(look, 15000)
  document.addEventListener('visibilitychange', look)
}

init().catch(fail)
