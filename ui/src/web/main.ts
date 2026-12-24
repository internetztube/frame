// Web UI served by the board. In dev (npm run dev) pass ?device=http://<ip> to talk to a board.
import '../../../brand/brand.css'
import { pack } from '../frame.ts'
import { H, inset, isPortrait, mat, setPortrait, W } from './orientation.ts'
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
  console.error(e) // the note below is for people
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
  // as it hangs on the wall: only what the passepartout's window shows (the content sits 2 mm = 10 px inside it)
  const at = w === W ? inset() : { x: 0, y: 0 }, cx = Math.max(0, at.x - 10), cy = Math.max(0, at.y - 10)
  const canvas = $<HTMLCanvasElement>('screen')
  canvas.width = w - 2 * cx
  canvas.height = h - 2 * cy
  canvas.parentElement!.classList.toggle('portrait', portrait)
  const ctx = canvas.getContext('2d')!
  const img = ctx.createImageData(w, h)
  for (let p = 0; p < w * h; p++) {
    const v = buf[p >> 3] & (0x80 >> (p & 7)) ? 255 : 17
    img.data.set([v, v, v, 255], p * 4)
  }
  ctx.putImageData(img, -cx, -cy)
  drawLayout() // the areas lie on the picture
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

// The areas of the screen. config.app (+ config.span) is the first, config.below = [{app, share, span}] the others.
// They flow into rows of 2 columns (3 in landscape): span = columns (0: all), share = % of the height of the row a part
// starts. flow() mirrors layParts() in main.cpp, the rectangles partBegin() in display.cpp
// An entry can have more: hours = [from, to] (only then on the screen), under = no cell of its own but the lower share %
// of the part before it (with config.manual), and whatever comes later: all of it goes back to the frame as it came.
// low = an under part's share while the automatic layout uses `share` for the row (never saved)
type Part = { app: string; share: number; span: number; under?: boolean; hours?: number[]; low?: number }
const STACKABLE: Record<string, string> = { transit: 'Departures', news: 'Headlines', local: 'Waste collection', weather: 'Weather: bike or walk', stib: 'Brussels departures', football: 'Football', council: 'EU Council', stocks: 'Quotes', flights: 'Planes' }
const ALONE: Record<string, string> = { online: 'Welcome screen', debug: 'Debug' } // need the whole screen
function flow(parts: Part[], cols: number, manual: boolean) {
  const at = parts.map(() => ({ row: 0, col: 0, span: 0, from: 0, pct: 0 })), first: number[] = [], pct = [0]
  const f = parts.map((_, i) => i).filter((i) => !i || !manual || !parts[i].under) // the parts that flow
  let c = cols, sum = 0, from = 0
  f.forEach((i, k) => {
    const p = parts[i], s = p.span < 1 || p.span > cols ? cols : p.span
    if (c + s > cols) {
      if (k) at[f[k - 1]].span += cols - c
      first.push(i)
      c = 0
    }
    Object.assign(at[i], { row: first.length - 1, col: c, span: s })
    c += s
  })
  at[f[f.length - 1]].span += cols - c
  for (let r = 1; r < first.length; r++) sum += pct[r] = Math.min(Math.max(10, Math.min(70, parts[first[r]].share || 25)), 80 - sum - 10 * (first.length - 1 - r))
  pct[0] = 100 - sum
  f.forEach((i, k) => {
    if (k && at[i].row !== at[f[k - 1]].row) from += pct[at[f[k - 1]].row]
    Object.assign(at[i], { from, pct: pct[at[i].row] })
  })
  parts.forEach((p, i) => { // under: the lower part of the cell before it
    if (f.includes(i)) return
    const up = at[i - 1], h = Math.max(1, Math.floor((up.pct * Math.min(80, Math.max(20, Number(p.low ?? p.share) || 40))) / 100))
    at[i] = { ...up, from: up.from + up.pct - h, pct: h }
  })
  return { at, first, pct }
}

// Nobody set sizes (config.manual false): the frame arranges the parts itself. Mirrors layParts() in main.cpp
function arrange(parts: Part[], cols: number): Part[] {
  const wide = (id: string) => ['news', 'flights', 'football'].includes(id), weight = (id: string) => (['transit', 'flights', 'football', 'news'].includes(id) ? 3 : 2)
  const pair = cols === 3 || parts.length >= 3, row: number[] = []
  let rows = 0, inRow = cols
  for (const [i, p] of parts.entries()) {
    if (!i || wide(p.app) || !pair || inRow >= cols) rows++, (inRow = wide(p.app) ? cols : 1)
    else inRow++
    row.push(rows - 1)
  }
  const w = Array.from({ length: rows }, (_, r) => Math.max(...parts.filter((_, i) => row[i] === r).map((p) => weight(p.app))))
  const total = w.reduce((a, b) => a + b, 0)
  return parts.map((p, i) => {
    const k = row.filter((r) => r === row[i]).length, j = row.slice(0, i).filter((r) => r === row[i]).length
    return { ...p, ...(p.under ? { low: p.low ?? p.share } : {}), span: k === 1 ? 0 : cols === 3 && k === 2 ? (j ? 1 : 2) : 1, share: Math.floor((100 * w[row[i]]) / total) }
  })
}

let drawLayout = () => {}
let mapBox: { w: number; h: number } | null = null // the map is one area among others: its size in px (display.cpp, partBegin())
let refitMap = (_send: boolean) => {} // render the map for that size, and send it
let pickedApp = '' // the app of the area that is picked: its settings are the ones on the page
function initLayout() {
  const areas = $('areas'), add = $<HTMLButtonElement>('area-add'), remove = $<HTMLButtonElement>('area-remove')
  const top = String(config.app ?? 'online')
  let parts: Part[] = [{ app: top, share: 0, span: Number(config.span) || 0 }]
  // not on the screen now (outside its hours: inHours() in main.cpp, by this browser's clock), unknown here or one too many:
  // kept as it is and saved back behind the entry it came after (null: at the start)
  const off: { after: string | null; part: Part }[] = [], rest: Part[] = []
  const inHours = ({ hours: h }: Part, now = new Date().getHours()) => {
    if (!h) return true
    const from = Number(h[0]) || 0, to = Number(h[1] ?? 24)
    return from <= to ? now >= from && now < to : now >= from || now < to
  }
  let after: string | null = null
  for (const p of (config.below as Part[] | undefined) ?? []) {
    if (p.app in STACKABLE && inHours(p) && rest.length < 4 && p.app !== top && !rest.some((r) => r.app === p.app))
      rest.push({ ...p, share: Number(p.share) || (p.under ? 40 : 25), span: Number(p.span) || 0 })
    else off.push({ after, part: p })
    after = p.app
  }
  if (top in STACKABLE) parts.push(...rest)
  let sel = 0, dragging = false, manual = !!config.manual, mapKey = ''
  let parked: Part[] = top in STACKABLE ? [] : rest // wait while one app has the whole screen
  const cols = () => (W > H ? 3 : 2)
  const title = (id: string) => STACKABLE[id] ?? ALONE[id] ?? id
  const commit = () => {
    sel = Math.max(0, Math.min(sel, parts.length - 1))
    const me = parts[sel], plain = parts.findIndex((p) => !p.hours && !p.under)
    if (plain > 0) parts.unshift(...parts.splice(plain, 1)) // config.app is a name only: a part with hours or under can't be the first
    sel = parts.indexOf(me)
    if (!manual) parts = arrange(parts, cols())
    const f = flow(parts, cols(), manual)
    f.first.forEach((i, r) => r && (parts[i].share = f.pct[r])) // what the frame makes of it
    config.app = parts[0].app
    config.span = parts[0].span
    const below = [...parts.slice(1), ...parked].map(({ low, ...p }) => (low === undefined ? p : { ...p, share: low }))
    for (const o of off) below.splice(o.after === null ? 0 : below.findIndex((p) => p.app === o.after) + 1 || below.length, 0, o.part)
    config.below = below
    config.manual = manual
    showSections() // draws the areas too
    const key = JSON.stringify(mapBox)
    const refit = key !== mapKey && parts.some((p) => p.app === 'flights') // the map's area has another size: it needs a new map
    mapKey = key
    saveConfig({ app: config.app, span: config.span, below: config.below, manual }).then(() => refit && refitMap(true), fail)
  }
  const button = (text: string, key: string, click: () => void, pressed?: boolean) => {
    const b = document.createElement('button')
    Object.assign(b, { type: 'button', textContent: text })
    b.dataset.k = key
    if (pressed !== undefined) b.setAttribute('aria-pressed', String(pressed))
    b.addEventListener('click', click)
    return b
  }
  const label = (text: string) => Object.assign(document.createElement('span'), { textContent: text })
  const fill = (id: string, show: boolean, ...kids: (Node | string)[]) => {
    $(id).hidden = !show
    $(id).replaceChildren(...(show ? kids : []))
  }
  const swap = (i: number, j: number) => {
    const a = parts[i], b = parts[j] // the areas (share, span) stay, the apps change places and take the rest along
    parts[i] = { ...b, share: a.share, span: a.span }
    parts[j] = { ...a, share: b.share, span: b.span }
    sel = j
    commit()
  }
  const move = (i: number, j: number) => { // takes that place, the others move up
    parts.splice(j, 0, ...parts.splice(i, 1))
    sel = j
    commit()
  }
  add.addEventListener('click', () => {
    const free = Object.keys(STACKABLE).find((id) => !parts.some((p) => p.app === id) && !off.some((o) => o.part.app === id))
    if (!free || parts.length >= 5) return // PARTS in main.cpp
    parts.push({ app: free, share: 25, span: 0 })
    sel = parts.length - 1
    commit()
  })
  remove.addEventListener('click', () => (parts.splice(sel, 1), commit()))
  queueMicrotask(() => (mapKey = JSON.stringify(mapBox))) // after the first draw: the map on the frame is taken to fit

  return () => {
    if (dragging) return
    const focus = (document.activeElement as HTMLElement | null)?.dataset?.k
    const n = cols()
    if (!manual) parts = arrange(parts, n)
    const f = flow(parts, n, manual), me = parts[sel], stack = parts[0].app in STACKABLE, many = parts.length > 1
    pickedApp = me.app
    // where each area is in the picture (the canvas shows the passepartout's window only)
    const { x: mx, y: my } = inset(), cx = Math.max(0, mx - 10), cy = Math.max(0, my - 10)
    const room = H - 2 * my - 22, // 22: FOOTER_H in frame.h
       x0 = Math.max(0, mx - 6), colW = Math.floor((W - 2 * x0) / n)
    const pc = (v: number, off: number, size: number) => `${Math.max(0, Math.min(100, ((v - off) / (size - 2 * off)) * 100))}%`
    const box = (i: number) => {
      const o = f.at[i], end = o.col + o.span >= n
      const xa = o.col ? x0 + o.col * colW : 0, xb = end ? W : x0 + (o.col + o.span) * colW
      const ya = o.row ? my + Math.floor((room * o.from) / 100) : 0, yb = o.from + o.pct >= 100 ? (many ? my + room : H) : my + Math.floor((room * (o.from + o.pct)) / 100)
      return { left: pc(xa, cx, W), right: pc(W - xb, cx, W), top: pc(ya, cy, H), bottom: pc(H - yb, cy, H) }
    }
    const fl = many ? parts.findIndex((p) => p.app === 'flights') : -1
    if (fl < 0) mapBox = null
    else { // as partBegin() cuts it: as wide as the other parts' content, whole bytes
      const o = f.at[fl], edge = (mx + 7) & ~7
      const l = o.col ? (x0 + o.col * colW + 8) & ~7 : edge, r = o.col + o.span >= n ? W - edge : (x0 + (o.col + o.span) * colW) & ~7
      const ya = Math.floor((room * o.from) / 100), yb = o.from + o.pct >= 100 ? room : Math.floor((room * (o.from + o.pct)) / 100)
      mapBox = { w: r - l, h: yb - ya }
    }
    const spots = parts.map((p, i) => {
      const b = button('', `area${i}`, () => ((sel = i), showSections()), i === sel)
      b.className = 'area'
      b.setAttribute('aria-label', `${title(p.app)}: set this area up`)
      Object.assign(b.style, box(i))
      return b
    })
    const grip = button('', 'grip', () => {})
    grip.className = 'grip'
    grip.setAttribute('aria-label', `Move ${title(me.app)}: drag it to where it should go, or use the arrow keys`)
    Object.assign(grip.style, { top: box(sel).top, right: box(sel).right })
    grip.addEventListener('pointerdown', (e) => {
      e.preventDefault()
      try { grip.setPointerCapture(e.pointerId) } catch {}
      dragging = true
      let over = -1
      const drag = (e: PointerEvent) => { // not `move`: that one puts the area in its new place
        const r = areas.getBoundingClientRect()
        over = spots.findIndex((s, i) => {
          const q = s.getBoundingClientRect()
          return i !== sel && e.clientX >= q.left && e.clientX < q.right && e.clientY >= q.top && e.clientY < q.bottom
        })
        spots.forEach((s, i) => s.classList.toggle('target', i === over))
        Object.assign(grip.style, { left: `${e.clientX - r.left - 22}px`, top: `${e.clientY - r.top - 22}px`, right: 'auto' }) // follows the finger
      }
      const drop = () => {
        if (!dragging) return
        dragging = false
        grip.removeEventListener('pointermove', drag)
        if (over >= 0) move(sel, over)
        else drawLayout()
      }
      grip.addEventListener('pointermove', drag)
      grip.addEventListener('pointerup', drop, { once: true })
      grip.addEventListener('pointercancel', drop, { once: true })
    })
    grip.addEventListener('keydown', (e) => {
      const to = sel + (e.key === 'ArrowUp' || e.key === 'ArrowLeft' ? -1 : e.key === 'ArrowDown' || e.key === 'ArrowRight' ? 1 : 0)
      if (to !== sel && parts[to]) e.preventDefault(), move(sel, to)
    })
    areas.replaceChildren(...spots, ...(many ? [grip] : []))
    $('areas-hint').textContent = many ? 'Tap an area to set it up. Drag the orange handle onto another area to put it there: the others move on. The frame arranges them by itself.' : stack ? 'One app fills the screen. Add an area to show more.' : 'One app fills the screen.'
    add.hidden = !stack || parts.length >= 5

    // the picked area
    $('area-name').textContent = title(me.app)
    remove.hidden = !many
    fill('area-app', true, label(many ? 'This area shows' : 'The frame shows'),
      ...Object.entries(STACKABLE).map(([id, name]) => button(name, `app-${id}`, () => {
        const j = parts.findIndex((p) => p.app === id)
        if (j >= 0 && j !== sel) return swap(sel, j)
        me.app = id
        parts.push(...parked.filter((p) => p.app !== id).slice(0, 4))
        parked = []
        commit()
      }, id === me.app)))
    // one list of apps; Planes is one of them and takes the whole screen. The rest is not for every day: Advanced
    // the order without dragging: plain buttons
    const earlier = button('Move up', 'up', () => move(sel, sel - 1)), later = button('Move down', 'down', () => move(sel, sel + 1))
    earlier.disabled = sel === 0
    later.disabled = sel === parts.length - 1
    fill('area-order', many, label('Order (top to bottom)'), earlier, later)
    const whole = (id: string) => button(ALONE[id], `app-${id}`, () => {
      if (stack) parked = parts // the areas come back with the first app that shares
      parts = [{ app: id, share: 0, span: 0 }]
      commit()
    }, id === me.app)
    $('area-note').hidden = !(me.app === 'flights' && many) && stack
    $('area-note').textContent = !stack ? `${title(me.app)} needs the whole screen.${parked.length ? ' Your other areas come back when you pick something else.' : ''}` : 'The map is drawn for exactly this area. Change the layout and a new one goes to the frame by itself.'
    fill('area-alone', true, label('Other screens'), whole('online'), whole('debug'))
    const widths: [number, string][] = n === 2 ? [[1, 'Half'], [2, 'Full']] : [[1, 'One third'], [2, 'Two thirds'], [3, 'Full']]
    fill('area-how', many, label('Size and place'),
      button('Automatic', 'auto', () => ((manual = false), commit()), !manual),
      button('By hand', 'hand', () => ((manual = true), commit()), manual))
    fill('area-width', many && manual, label('Width'),
      ...widths.map(([s, name]) => button(name, `w${s}`, () => {
        me.span = s >= n ? 0 : s
        const other = parts[sel + 1] ?? parts[sel - 1] // somebody has to take the rest of the row
        if (s < n && flow(parts, n, manual).at[sel].span !== s) other.span = n - s
        commit()
      }, f.at[sel].span === s)))
    const row = f.at[sel].row, to = f.pct[row + 1] !== undefined ? row + 1 : row - 1
    const step = (by: number, text: string) => {
      const pct = [...f.pct]
      pct[row] += by
      pct[to] -= by
      const b = button(text, `h${by}`, () => {
        f.first.forEach((i, r) => r && (parts[i].share = pct[r]))
        commit()
      })
      b.className = 'step'
      b.setAttribute('aria-label', by < 0 ? 'Lower' : 'Higher')
      b.disabled = pct.some((v, r) => v < (r ? 10 : 20) || (r > 0 && v > 70))
      return b
    }
    fill('area-height', manual && f.pct.length > 1, label('Height'), step(-5, '−'), Object.assign(document.createElement('output'), { textContent: `${f.pct[row]} %` }), step(5, '+'))
    if (me.app === 'online' || me.app === 'debug') $('area-alone').closest('details')!.open = true
    if (focus) document.querySelector<HTMLElement>(`[data-k="${focus}"]`)?.focus()
  }
}

function showSections() {
  drawLayout()
  for (const id of ['transit', 'local', 'flights']) $(id).hidden = pickedApp !== id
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
  let rendered = { title: '', cx: 0, cy: 0, w: W, h: H, scale: 1 }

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
    const map = $<HTMLCanvasElement>('map'), { w, h } = mapBox ?? { w: W, h: H }
    map.width = w
    map.height = h
    map.parentElement!.classList.toggle('portrait', h > w)
    $('picker-frame').parentElement!.classList.toggle('portrait', h > w)
    $('picker-frame').style.aspectRatio = `${w} / ${h}`
    for (const t of thumbs.values()) (t.width = w * 0.3), (t.height = h * 0.3)
  }
  size()

  // big preview of the chosen style, packed to 1 bit: exactly what goes to the panel
  async function preview() {
    send.disabled = true
    status.textContent = 'Loading map tiles…'
    const ctx = $<HTMLCanvasElement>('map').getContext('2d')!
    const box = mapBox, { w, h } = box ?? { w: W, h: H }
    area = { ...area, fill: (config.flights as Values | undefined)?.fill !== false } // frameless unless switched off
    rendered = { ...(await renderStyle(ctx, area, styleById(area.style), box)), w, h }
    frame = new Uint8Array(48000).fill(255) // the frame takes whole framebuffers: a smaller map is its first rows
    frame.set(pack(ctx, styleById(area.style).threshold ?? 200, w, h))
    status.textContent = 'This is exactly what the panel will show, planes come on top.'
    send.disabled = false
  }

  async function renderGallery() {
    const big = document.createElement('canvas'), box = mapBox, { w, h } = box ?? { w: W, h: H }
    big.width = w
    big.height = h
    const bctx = big.getContext('2d')!
    for (const st of STYLES) {
      await renderStyle(bctx, area, st, box)
      pack(bctx, st.threshold ?? 200, w, h)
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
      const bare = area.fill ? { radius: area.radius * rendered.scale, margin: { l: 0, t: 0, r: 0, b: 0 }, overlay: { ...st.overlay, caption: 'none' } } : {}
      const meta = { ...area, w: rendered.w, h: rendered.h, cx: rendered.cx, cy: rendered.cy, title: rendered.title, margin: st.margin, overlay: st.overlay, ...bare }
      await api(`/api/bg?app=flights&meta=${encodeURIComponent(JSON.stringify(meta))}`, { method: 'PUT', body: base64(frame) })
      await saveConfig({ app, flights: area })
      status.textContent = 'Sent. The frame redraws in a few seconds.'
    } catch (err) {
      fail(err)
    }
    send.disabled = false
  }
  send.addEventListener('click', () => sendMap(String(mapBox ? config.app : 'flights')))
  refitMap = (now) => {
    size()
    refresh().then(() => now && sendMap(String(config.app ?? 'flights')))
  }

  // portrait <-> landscape: the map is rendered for one shape, so render and send it again
  return {
    async reorient() {
      drawLayout() // the map's area may have another size now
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
  showSections()
  setPortrait(isPortrait(config.rotation ?? 90))
  Object.assign(mat, { w: Number(config.matW ?? 141), h: Number(config.matH ?? 91) }) // defaults as in matInset()
  const flights = initFlights()
  initSources()
  initTransit((config.transit ?? {}) as TransitConfig, async (t) => void (await saveConfig({ transit: t })))
  // defaults mirror the firmware's fallbacks (flights.cpp, display.cpp)
  bindSettings(
    $('plane-settings'),
    { labels: 'callsign', size: 1, trails: true, home: false, fill: true },
    () => (config.flights ?? {}) as Values,
    (v) => {
      const fill = (config.flights as Values | undefined)?.fill !== false
      return saveConfig({ flights: v }).then(() => void (!!v.fill !== fill && refitMap(true))) // another map
    },
  )
  drawLayout = initLayout()
  showSections()
  if (mapBox) refitMap(false) // the preview in the size of its area
  bindSettings($('local-settings'), { place: 'Freiland', bio: true }, () => ({ ...(config.local as Values | undefined) }), (v) => saveConfig({ local: { ...(config.local as Values | undefined), ...v } }))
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
