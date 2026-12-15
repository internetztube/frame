// Wiener Linien app: pick stations (offline list, built by ../../stations.ts), optionally only some lines
// per station, and the lines whose service notices show up. The board fetches the live data itself.
import stations from './stations.json'

type Station = [diva: number, name: string, lines: string[]]
export type Stop = { diva: number; name: string; lines: string[] } // lines empty: all
export type TransitConfig = { stops?: Stop[]; info?: { lines?: string[]; kinds?: string[] }; theme?: string; size?: number; departures?: number; columns?: number }

const list = stations as Station[]
const MAX_STOPS = 3 // more doesn't fit on 480 px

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

export function initTransit(initial: TransitConfig, save: (t: TransitConfig) => Promise<void>) {
  let stops: Stop[] = initial.stops ?? []
  let info = { lines: initial.info?.lines ?? [], kinds: initial.info?.kinds ?? ['stoerungkurz', 'stoerunglang'] }
  const input = document.getElementById('station-search') as HTMLInputElement
  const results = document.getElementById('station-results')!
  const chosen = document.getElementById('stations')!
  const noticeLines = document.getElementById('notice-lines')!
  const kinds = document.getElementById('notice-kinds')!

  const commit = () => save({ stops, info }).then(draw)

  function draw() {
    // chosen stations, each with its lines: none ticked = all of them
    chosen.replaceChildren(
      ...stops.map((st) => {
        const li = document.createElement('li')
        const head = document.createElement('div')
        head.className = 'station'
        const name = document.createElement('strong')
        name.textContent = st.name
        const remove = document.createElement('button')
        remove.type = 'button'
        remove.textContent = 'Remove'
        remove.addEventListener('click', () => ((stops = stops.filter((s) => s !== st)), commit()))
        head.append(name, remove)
        const chips = document.createElement('div')
        chips.className = 'chips'
        for (const l of linesAt(st.diva))
          chips.append(chip(l, st.lines.includes(l), (on) => ((st.lines = on ? [...st.lines, l] : st.lines.filter((x) => x !== l)), commit())))
        const hint = document.createElement('p')
        hint.className = 'meta'
        hint.textContent = st.lines.length ? `Only ${st.lines.join(', ')}.` : 'All lines. Tick some to show only those.'
        li.append(head, chips, hint)
        return li
      }),
    )
    input.disabled = stops.length >= MAX_STOPS
    input.placeholder = input.disabled ? `${MAX_STOPS} stations is the most that fits` : 'Station, e.g. Karlsplatz'

    // notices: the lines of the chosen stations, plus any picked earlier
    const all = [...new Set([...stops.flatMap((s) => linesAt(s.diva)), ...info.lines])]
    noticeLines.replaceChildren(
      ...all.map((l) => chip(l, info.lines.includes(l), (on) => ((info.lines = on ? [...info.lines, l] : info.lines.filter((x) => x !== l)), commit()))),
    )
    if (!all.length) noticeLines.textContent = 'Pick a station first.'
    for (const k of kinds.querySelectorAll<HTMLInputElement>('input')) k.checked = info.kinds.includes(k.value)
  }

  // look: every radio is one setting, saved on the click. Defaults mirror the firmware's
  const look = document.getElementById('transit-look') as HTMLFormElement
  const { theme = 'dark', size = 0, departures = 2, columns = 1 } = initial
  const values: Record<string, string | number> = { theme, size, departures, columns }
  for (const el of look.querySelectorAll<HTMLInputElement>('input')) el.checked = el.value === String(values[el.name])
  look.addEventListener('change', (e) => {
    const el = e.target as HTMLInputElement
    save({ [el.name]: isNaN(Number(el.value)) ? el.value : Number(el.value) })
  })

  kinds.addEventListener('change', () => {
    info.kinds = [...kinds.querySelectorAll<HTMLInputElement>('input:checked')].map((k) => k.value)
    commit()
  })

  input.addEventListener('input', () => {
    results.replaceChildren(
      ...search(input.value).map((s) => {
        const b = document.createElement('button')
        b.type = 'button'
        b.innerHTML = '<strong></strong> <span class="meta"></span>'
        b.querySelector('strong')!.textContent = s[1]
        b.querySelector('span')!.textContent = s[2].slice(0, 8).join(' ')
        b.addEventListener('click', () => {
          results.replaceChildren()
          input.value = ''
          if (!stops.some((x) => x.diva === s[0])) stops = [...stops, { diva: s[0], name: s[1], lines: [] }]
          commit()
        })
        return b
      }),
    )
  })
  input.addEventListener('keydown', (e) => {
    if (e.key === 'Enter') e.preventDefault(), results.querySelector('button')?.click()
  })

  draw()
}
