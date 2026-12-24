// Departure board: pick stations of Wiener Linien and Linz AG Linien (offline lists, built by ../../stations.ts and
// stations-linz.ts) and of ÖBB (searched live, through the board), mixed as you like. Optionally only some lines per
// station, for trains only those to one destination, and the lines whose service notices show up. The board fetches
// the live data itself.
import vienna from './stations.json'
import linz from './stations-linz.json'
import { api } from './main.ts'

type Station = [diva: number, name: string, lines: string[]]
type Train = { diva: number; name: string; match: string } // match: the name in ÖBB's nationwide notices
export type Stop = { diva: number; name: string; lines: string[]; match?: string; to?: Train[]; label?: string } // lines empty: all
type Leg = { diva: number; name?: string; line: string; dir: string }
type Route = { name: string; from: Leg; ride: number; via: Leg; walk: number } // see fetchRoutes() in transit.cpp
export type TransitConfig = { routes?: Route[]; stops?: Stop[]; info?: { lines?: string[]; linz?: string[]; kinds?: string[]; from?: string[]; brief?: boolean }; look?: string; theme?: string; size?: number; departures?: number; trains?: number; columns?: number }

const list = [...vienna, ...linz] as Station[]
// the station's number says whose it is, like in transit.cpp
const isLinz = (diva: number) => Math.floor(diva / 100000) === 605
const isOebb = (diva: number) => !isLinz(diva) && Math.floor(diva / 100000) !== 602
const LINZ = 'Linz ' // in front of a line: both cities have a 1 and a 2
const LINZ_LINES = [...new Set((linz as unknown as Station[]).flatMap((s) => s[2]))].sort((a, b) => a.localeCompare(b, 'de', { numeric: true }))
const MAX_TO = 5 // destinations per station: the board asks ÖBB once for each
const MAX_STOPS = 5 // more doesn't fit

// Längenfeldgasse = laengenfeldgasse = langenfeldgasse, Straße = strasse
const norm = (s: string) => s.toLowerCase().replace(/ß/g, 'ss').replace(/ä/g, 'a').replace(/ö/g, 'o').replace(/ü/g, 'u').normalize('NFD').replace(/\p{M}/gu, '')
const plain = (s: string) => norm(s).replace(/ae/g, 'a').replace(/oe/g, 'o').replace(/ue/g, 'u')

function search(q: string): Station[] {
  const n = plain(q.trim())
  if (n.length < 2) return []
  const starts = list.filter((s) => plain(s[1]).startsWith(n))
  const inside = list.filter((s) => !plain(s[1]).startsWith(n) && plain(s[1]).includes(n))
  return [...starts, ...inside].slice(0, 8)
}

// ÖBB: "Linz/Donau Hbf" -> "Linz Hbf", "Hütteldorf (Wien)" -> "Wien Hütteldorf", "Wien Hütteldorf Bahnhof (U)" too
async function searchTrains(q: string): Promise<Train[]> {
  if (q.trim().length < 3) return []
  const found = await api<{ suggestions: { value: string; extId: string; type: string; prodClass: string }[] }>(`/api/oebb?q=${encodeURIComponent(q.trim())}`)
  const all = found.suggestions
    .filter((s) => s.type === '1' && Number(s.prodClass) & 4157) // where trains stop
    .map((s) => {
      const raw = s.value.replace(/^(.+) \((Wien|Linz|Graz|Salzburg|Innsbruck)\)$/, '$2 $1').replace(/ \(.*\)$/, '').replace(/ (Bahnhof|Bahnhst)$/, '')
      return { diva: Number(s.extId), name: raw.replace('/Donau', ''), match: raw }
    })
  return all.filter((s, i) => all.findIndex((x) => x.name === s.name) === i).slice(0, 6)
}

const linesAt = (diva: number) => list.find((s) => s[0] === diva)?.[2] ?? []

function chip(name: string, checked: boolean, onChange: (on: boolean) => void) {
  const label = document.createElement('label')
  label.className = 'chip'
  const input = document.createElement('input')
  input.type = 'checkbox'
  input.checked = checked
  input.addEventListener('change', () => onChange(input.checked))
  label.append(input, name)
  return label
}

type Hit = { title: string; sub: string; pick: () => void }

// a search field with its hits below. `now` answers at once, `later` after a short pause (it asks the board)
function bindSearch(input: HTMLInputElement, results: HTMLElement, now: (q: string) => Hit[], later: (q: string) => Promise<Hit[]>) {
  let timer = 0
  const render = (hits: Hit[], note = '') => {
    results.replaceChildren(
      ...hits.map((h) => {
        const b = document.createElement('button')
        b.type = 'button'
        b.innerHTML = '<strong></strong> <span class="meta"></span>'
        b.querySelector('strong')!.textContent = h.title
        b.querySelector('span')!.textContent = h.sub
        b.addEventListener('click', () => {
          clearTimeout(timer)
          results.replaceChildren()
          input.value = ''
          h.pick()
        })
        return b
      }),
    )
    if (!note) return
    const p = document.createElement('p')
    p.className = 'meta'
    p.textContent = note
    results.append(p)
  }
  input.addEventListener('input', () => {
    const q = input.value
    const hits = now(q)
    clearTimeout(timer)
    const ask = q.trim().length >= 3
    render(hits, ask ? 'Looking for train stations…' : '')
    if (!ask) return
    timer = window.setTimeout(async () => {
      const trains = await later(q).catch(() => null)
      if (input.value !== q) return // typed on
      render([...hits, ...(trains ?? [])], trains ? (hits.length || trains.length ? '' : 'Nothing found.') : 'The train stations could not be searched, try again.')
    }, 500)
  })
  input.addEventListener('keydown', (e) => {
    if (e.key === 'Enter') e.preventDefault(), results.querySelector('button')?.click()
  })
}

export function initTransit(initial: TransitConfig, save: (t: TransitConfig) => Promise<void>) {
  let stops: Stop[] = (initial.stops ?? []).map((s) => (s.to ? { ...s, to: [s.to].flat() } : s)) // once a single destination
  let notices = [...(initial.info?.lines ?? []), ...(initial.info?.linz ?? []).map((l) => LINZ + l)]
  let picked = initial.info?.kinds ?? ['stoerungkurz', 'stoerunglang']
  let from = initial.info?.from ?? ['wl', 'linz', 'oebb']
  const input = document.getElementById('station-search') as HTMLInputElement
  const results = document.getElementById('station-results')!
  const chosen = document.getElementById('stations')!
  const noticeLines = document.getElementById('notice-lines')!
  const kinds = document.getElementById('notice-kinds')!
  const sources = document.getElementById('notice-from')!
  const brief = document.getElementById('notice-brief') as HTMLInputElement
  brief.checked = initial.info?.brief ?? false

  const commit = () => {
    draw() // at once, the save waits for the board
    const [lines, linz] = [false, true].map((want) => notices.filter((l) => l.startsWith(LINZ) === want))
    return save({ stops, info: { lines, linz: linz.map((l) => l.slice(LINZ.length)), kinds: picked, from, brief: brief.checked } })
  }

  // the notices follow the board: a line that appears on it gets its notices ticked, one that leaves loses them
  const keys = (s: Stop, lines: string[]) => lines.map((l) => (isLinz(s.diva) ? LINZ : '') + l)
  const onBoard = () => new Set(stops.flatMap((s) => keys(s, s.lines.length ? s.lines : linesAt(s.diva))))
  const change = (apply: () => void) => {
    const before = onBoard()
    apply()
    const after = onBoard()
    const added = [...after].filter((l) => !before.has(l) && !notices.includes(l))
    notices = [...notices.filter((l) => after.has(l) || !before.has(l)), ...added]
    return commit()
  }

  // trains: the destinations (one of them is enough), or all trains
  function destination(st: Stop): HTMLElement[] {
    const hint = document.createElement('p')
    hint.className = 'meta'
    const to = st.to ?? []
    const chosen = document.createElement('div')
    chosen.className = 'chips'
    for (const t of to) chosen.append(chip(t.name, true, () => change(() => (st.to = to.filter((x) => x !== t)))))
    hint.textContent = to.length ? 'Only direct trains to these. Click one to remove it.' : 'All trains. Pick destinations to show only direct trains there.'
    if (to.length >= MAX_TO) return [chosen, hint]
    const box = document.createElement('div')
    box.className = 'search'
    const field = document.createElement('input')
    field.type = 'search'
    field.autocomplete = 'off'
    field.placeholder = to.length ? 'Another destination' : 'Destination, e.g. Linz Hbf'
    field.setAttribute('aria-label', `Destination of the trains from ${st.name}`)
    const hits = document.createElement('div')
    hits.className = 'results'
    box.append(field, hits)
    bindSearch(field, hits, () => [], async (q) =>
      (await searchTrains(q)).filter((t) => ![st, ...to].some((x) => x.diva === t.diva)).map((t) => ({ title: t.name, sub: '', pick: () => change(() => (st.to = [...to, t])) })))
    return [chosen, hint, box]
  }

  function draw() {
    // chosen stations, each with its lines: none ticked = all of them
    chosen.replaceChildren(
      ...stops.map((st) => {
        const li = document.createElement('li')
        const head = document.createElement('div')
        head.className = 'station'
        const name = document.createElement('strong')
        name.textContent = st.name + (isLinz(st.diva) ? ', Linz AG' : isOebb(st.diva) ? ', trains' : '')
        const remove = document.createElement('button')
        remove.type = 'button'
        remove.textContent = 'Remove'
        remove.addEventListener('click', () => change(() => (stops = stops.filter((s) => s !== st))))
        head.append(name, remove)
        const own = document.createElement('input') // the name on the panel
        own.type = 'text'
        own.className = 'own'
        own.maxLength = 40
        own.value = st.label ?? ''
        own.placeholder = 'Own name on the panel (optional)'
        own.setAttribute('aria-label', `Own name for ${st.name} on the panel`)
        own.addEventListener('change', () => ((st.label = own.value.trim()), commit()))
        own.addEventListener('keydown', (e) => {
          if (e.key === 'Enter') e.preventDefault(), own.blur()
        })
        if (isOebb(st.diva)) {
          li.append(head, own, ...destination(st))
          return li
        }
        const chips = document.createElement('div')
        chips.className = 'chips'
        for (const l of linesAt(st.diva))
          chips.append(chip(l, st.lines.includes(l), (on) => change(() => (st.lines = on ? [...st.lines, l] : st.lines.filter((x) => x !== l)))))
        const hint = document.createElement('p')
        hint.className = 'meta'
        hint.textContent = st.lines.length ? `Only ${st.lines.join(', ')}.` : 'All lines. Tick some to show only those.'
        li.append(head, own, chips, hint)
        return li
      }),
    )
    input.disabled = stops.length >= MAX_STOPS
    input.placeholder = input.disabled ? `${MAX_STOPS} stations is the most that fits` : 'Station: Wiener Linien, Linz AG or train'

    // notices: in Vienna the lines of the chosen stations, plus any picked earlier; Linz has few enough to offer them all
    const all = [...new Set([...stops.flatMap((s) => keys(s, linesAt(s.diva))), ...notices])]
    const groups: [string, string, string[]][] = [
      ['wl', 'Wiener Linien', all.filter((l) => !l.startsWith(LINZ))],
      ['linz', 'Linz AG Linien', LINZ_LINES.map((l) => LINZ + l)],
    ]
    noticeLines.replaceChildren(
      ...groups.filter(([id, , lines]) => from.includes(id) && lines.length).flatMap(([id, title, lines]) => {
        const name = document.createElement('p')
        name.className = 'meta'
        name.textContent = title
        const chips = document.createElement('div')
        chips.className = 'chips'
        chips.append(...lines.map((l) => chip(id === 'linz' ? l.slice(LINZ.length) : l, notices.includes(l), (on) => ((notices = on ? [...notices, l] : notices.filter((x) => x !== l)), commit()))))
        return [name, chips]
      }),
    )
    if (!noticeLines.childElementCount) noticeLines.textContent = 'No lines to pick. ÖBB: always the trains on the panel.'
    for (const k of kinds.querySelectorAll<HTMLInputElement>('input')) k.checked = picked.includes(k.value)
    for (const k of sources.querySelectorAll<HTMLInputElement>('input')) k.checked = from.includes(k.value)
  }

  // look: every radio is one setting, saved on the click. Defaults mirror the firmware's
  const look = document.getElementById('transit-look') as HTMLFormElement
  const { look: style = 'board', theme = 'dark', size = 0, departures = 2, trains = 0, columns = 1 } = initial
  const values: Record<string, string | number> = { look: style, theme, size, departures, trains, columns }
  for (const el of look.querySelectorAll<HTMLInputElement>('input')) el.checked = el.value === String(values[el.name])
  // the routes look: say what the panel shows and how it is worked out; the two times it rests on can be tuned
  const routesBox = document.getElementById('routes') as HTMLElement
  const routes = initial.routes ?? []
  const drawRoutes = (on: boolean) => {
    routesBox.hidden = !on
    const p = (text: string) => Object.assign(document.createElement('p'), { className: 'meta', textContent: text })
    const minutes = (label: string, r: Route, key: 'ride' | 'walk') => {
      const field = document.createElement('label')
      const n = Object.assign(document.createElement('input'), { type: 'number', min: '0', max: '60', value: String(r[key]) })
      n.style.width = '5em'
      n.addEventListener('change', () => ((r[key] = Math.max(0, Number(n.value) || 0)), void save({ routes })))
      field.append(label + ' ', n, ' min')
      return field
    }
    routesBox.replaceChildren(
      p('The panel shows the next three departures of your line, like a departure board. Under each of them: the minutes you have for the change if you take that one.'),
      p('How it is worked out: you arrive at the change after the ride. The connection is the first train of the other line that leaves at least the change time after that. The figure is the wait between arriving and that train. White on black means it is only just the change time: hurry.'),
      ...(routes.length ? [] : [p('No routes on this frame yet. They are set over USB for now.')]),
      ...routes.flatMap((r) => {
        const set = document.createElement('fieldset')
        set.append(Object.assign(document.createElement('legend'), { textContent: `${r.from.line} from ${r.from.name ?? 'your station'}, change at ${r.via.name ?? 'the next station'} to the ${r.via.line}, to ${r.name}` }), minutes('Ride to the change', r, 'ride'), minutes('The change takes', r, 'walk'))
        return [set]
      }),
    )
  }
  drawRoutes(style === 'routes')
  look.addEventListener('change', (e) => {
    const el = e.target as HTMLInputElement
    if (el.name === 'look') drawRoutes(el.value === 'routes')
    save({ [el.name]: isNaN(Number(el.value)) ? el.value : Number(el.value) })
  })

  brief.addEventListener('change', () => commit())

  sources.addEventListener('change', () => {
    from = [...sources.querySelectorAll<HTMLInputElement>('input:checked')].map((k) => k.value)
    commit()
  })

  kinds.addEventListener('change', () => {
    picked = [...kinds.querySelectorAll<HTMLInputElement>('input:checked')].map((k) => k.value)
    commit()
  })

  const add = (s: Stop) => () => void (stops.some((x) => x.diva === s.diva) || change(() => (stops = [...stops, s])))
  bindSearch(
    input,
    results,
    (q) =>
      search(q).map(([diva, name, lines]) => ({
        title: name,
        sub: `${isLinz(diva) ? 'Linz AG' : 'Wiener Linien'} · ${lines.slice(0, 8).join(' ')}`,
        pick: add({ diva, name, lines: [] }),
      })),
    async (q) => (await searchTrains(q)).map((t) => ({ title: t.name, sub: 'ÖBB · trains', pick: add({ ...t, lines: [] }) })),
  )

  draw()
}
