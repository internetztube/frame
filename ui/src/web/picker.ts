// Area picker: pan/zoom a map under a frame with the panel's aspect ratio, or search an airport code
// (offline list from OurAirports) or a place (Photon geocoder). What's inside the frame is the map area.
import L from 'leaflet'
import 'leaflet/dist/leaflet.css'
import airports from './airports.json'
import type { FlightsConfig } from './flights.ts'

type Airport = [iata: string, icao: string, name: string, city: string, lat: number, lon: number]
type Hit = { label: string; sub: string; lat: number; lon: number; radius: number }

const list = airports as Airport[]

const hit = (a: Airport): Hit => ({ label: `${a[0]} · ${a[2]}`, sub: a[3], lat: a[4], lon: a[5], radius: 20 })

function searchAirports(q: string): Hit[] {
  const u = q.trim().toUpperCase()
  if (u.length < 2) return []
  const exact = list.filter((a) => a[0] === u || a[1] === u)
  if (exact.length) return exact.map(hit) // a code was meant, name matches like Ka-VIE-ng are noise
  const loose = list.filter((a) => `${a[2]} ${a[3]}`.toUpperCase().includes(u))
  return loose.slice(0, 6).map(hit)
}

async function searchPlaces(q: string, signal: AbortSignal): Promise<Hit[]> {
  if (q.trim().length < 3) return []
  const res = await fetch(`https://photon.komoot.io/api/?limit=5&q=${encodeURIComponent(q)}`, { signal })
  const data = await res.json()
  return data.features.map((f: any) => {
    const p = f.properties
    const [lon, lat] = f.geometry.coordinates
    const big = ['city', 'state', 'country', 'county'].includes(p.type)
    return { label: p.name, sub: [p.city, p.state, p.country].filter((s: string) => s && s !== p.name).join(', '), lat, lon, radius: big ? 30 : 10 }
  })
}

export function initPicker(initial: FlightsConfig, onChange: (a: FlightsConfig) => void) {
  const el = document.getElementById('picker-map')!
  const frame = document.getElementById('picker-frame')!
  // zoomSnap 0: a typed-in radius lands exactly, not on the nearest quarter zoom step
  const map = L.map(el, { zoomSnap: 0, zoomDelta: 0.5, wheelPxPerZoomLevel: 120, attributionControl: true }).setView([initial.lat, initial.lon], 9)
  L.tileLayer('https://tile.openstreetmap.org/{z}/{x}/{y}.png', {
    maxZoom: 14,
    attribution: '© <a href="https://www.openstreetmap.org/copyright">OpenStreetMap</a>',
  }).addTo(map)

  // the frame is the panel: its half height in km is the radius
  // web mercator metres per px at a latitude and zoom; area() and show() use the same formula,
  // so a typed-in radius comes back exactly
  const mpp = (lat: number, z: number) => (40075016 * Math.cos((lat * Math.PI) / 180)) / (256 * 2 ** z)
  const area = (): FlightsConfig => {
    const c = map.getCenter()
    const radius = ((frame.clientHeight / 2) * mpp(c.lat, map.getZoom())) / 1000
    return { lat: +c.lat.toFixed(4), lon: +c.lng.toFixed(4), radius: Math.round(radius * 10) / 10 }
  }
  // what should be in the frame. The section may be hidden (0 x 0) when this runs: then it's shown
  // once the map gets a size. Moves made here aren't reported, only the user's
  let want = { lat: initial.lat, lon: initial.lon, radius: initial.radius }
  let quiet = false
  const show = (lat: number, lon: number, radius: number) => {
    want = { lat, lon, radius }
    const half = frame.clientHeight / 2
    if (!half) return
    const z = Math.log2((40075016 * Math.cos((lat * Math.PI) / 180)) / (256 * ((radius * 1000) / half)))
    quiet = true
    map.setView([lat, lon], z, { animate: false })
    quiet = false
  }
  new ResizeObserver(() => {
    quiet = true // invalidateSize() pans and fires moveend: not a user move either
    map.invalidateSize({ pan: false })
    quiet = false
    show(want.lat, want.lon, want.radius)
  }).observe(el)
  let ready = false
  map.whenReady(() => (show(initial.lat, initial.lon, initial.radius), (ready = true)))
  map.on('moveend', () => {
    if (!ready || quiet || !frame.clientHeight) return
    want = area()
    onChange(want)
  })

  // search: airport codes instantly from the list, places from Photon after a short pause
  const input = document.getElementById('picker-search') as HTMLInputElement
  const results = document.getElementById('picker-results')!
  let ctrl: AbortController | null = null
  let timer = 0
  const render = (hits: Hit[]) => {
    results.replaceChildren(
      ...hits.map((h) => {
        const b = document.createElement('button')
        b.type = 'button'
        b.innerHTML = '<strong></strong> <span class="meta"></span>'
        b.querySelector('strong')!.textContent = h.label
        b.querySelector('span')!.textContent = h.sub
        b.addEventListener('click', () => {
          results.replaceChildren()
          input.value = h.label
          show(h.lat, h.lon, h.radius)
          if (frame.clientHeight) onChange((want = area())) // a pick is a user move
        })
        return b
      }),
    )
  }
  input.addEventListener('input', () => {
    const q = input.value
    const quick = searchAirports(q)
    render(quick)
    clearTimeout(timer)
    ctrl?.abort()
    const u = q.trim().toUpperCase()
    if (list.some((a) => a[0] === u || a[1] === u)) return // a code hit: places would only add noise
    timer = window.setTimeout(async () => {
      ctrl = new AbortController()
      try {
        render([...quick, ...(await searchPlaces(q, ctrl.signal))].slice(0, 8))
      } catch {} // aborted or offline: the airport hits stay
    }, 350)
  })
  input.addEventListener('keydown', (e) => {
    if (e.key === 'Enter') {
      e.preventDefault()
      results.querySelector('button')?.click()
    }
  })

  return { show }
}

