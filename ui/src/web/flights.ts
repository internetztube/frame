// Map data for the flight radar: OpenFreeMap vector tiles (OpenStreetMap data, no key, CDN), decoded in
// the browser. The styles in styles.ts draw it; the board only draws the planes on top.
// Projection must match firmware/src/flights.cpp: equirectangular around (cx, cy), radius km = H/2 px.
import { VectorTile } from '@mapbox/vector-tile'
import { PbfReader } from 'pbf'
import { H, W } from './orientation.ts'

export type FlightsConfig = { lat: number; lon: number; radius: number; style?: string; fill?: boolean }
export type Margin = { l: number; t: number; r: number; b: number }
export type Feature = { layer: string; props: Record<string, unknown>; type: number; rings: [number, number][][] } // lat/lon

const KM_PER_DEG = 111.32
const TILEJSON = 'https://tiles.openfreemap.org/planet'

// the map's center sits in the middle of the image area, i.e. inside the style's margins
export function projector({ lat, lon, radius }: FlightsConfig, m: Margin = { l: 0, t: 0, r: 0, b: 0 }) {
  const ppk = H / 2 / radius
  const cos = Math.cos((lat * Math.PI) / 180)
  const cx = (m.l + W - m.r) / 2, cy = (m.t + H - m.b) / 2
  const dLat = (radius * 1.15) / KM_PER_DEG
  const dLon = ((radius * W) / H / (KM_PER_DEG * cos)) * 1.05
  return {
    ppk,
    cx,
    cy,
    xy: (la: number, lo: number): [number, number] => [cx + (lo - lon) * KM_PER_DEG * cos * ppk, cy - (la - lat) * KM_PER_DEG * ppk],
    south: lat - dLat,
    north: lat + dLat,
    west: lon - dLon,
    east: lon + dLon,
  }
}

const tileX = (lon: number, z: number) => Math.floor(((lon + 180) / 360) * 2 ** z)
const tileY = (lat: number, z: number) => {
  const r = (lat * Math.PI) / 180
  return Math.floor(((1 - Math.log(Math.tan(r) + 1 / Math.cos(r)) / Math.PI) / 2) * 2 ** z)
}

// one download per area, all styles (and the gallery) draw from it
const cache = new Map<string, Promise<Feature[]>>()
export function features(cfg: FlightsConfig): Promise<Feature[]> {
  const key = `${cfg.lat},${cfg.lon},${cfg.radius},${W}x${H}` // the shape decides how far the map reaches to the sides
  if (!cache.has(key)) {
    cache.clear()
    cache.set(key, load(cfg).catch((e) => (cache.delete(key), Promise.reject(e))))
  }
  return cache.get(key)!
}

async function load(cfg: FlightsConfig): Promise<Feature[]> {
  const p = projector(cfg)
  // ~6-10 tiles across the screen: a zoom deeper than the scale needs, because the tiles only have the smaller
  // roads from there on (roads "ended" where they became a lesser class). Not more than 64 tiles
  let z = Math.max(4, Math.min(14, Math.round(Math.log2(360 / (p.east - p.west))) + 3))
  while (z > 4 && (tileX(p.east, z) - tileX(p.west, z) + 1) * (tileY(p.south, z) - tileY(p.north, z) + 1) > 64) z--
  const meta = await fetch(TILEJSON).then((r) => r.json())
  const url: string = meta.tiles[0]
  const jobs: Promise<Feature[]>[] = []
  for (let x = tileX(p.west, z); x <= tileX(p.east, z); x++)
    for (let y = tileY(p.north, z); y <= tileY(p.south, z); y++)
      jobs.push(
        fetch(url.replace('{z}', String(z)).replace('{x}', String(x)).replace('{y}', String(y)))
          .then((r) => (r.ok ? r.arrayBuffer() : Promise.reject(new Error(`map tile ${z}/${x}/${y}: ${r.status}`))))
          .then((buf) => decode(new Uint8Array(buf), x, y, z)),
      )
  return (await Promise.all(jobs)).flat()
}

function decode(buf: Uint8Array, tx: number, ty: number, z: number): Feature[] {
  const tile = new VectorTile(new PbfReader(buf))
  const out: Feature[] = []
  for (const name of ['water', 'waterway', 'landcover', 'landuse', 'park', 'transportation', 'aeroway', 'place']) {
    const layer = tile.layers[name]
    if (!layer) continue
    const n = 2 ** z
    for (let i = 0; i < layer.length; i++) {
      const f = layer.feature(i)
      const rings = f.loadGeometry().map((ring) =>
        ring.map((pt): [number, number] => {
          const wx = (tx + pt.x / layer.extent) / n
          const wy = (ty + pt.y / layer.extent) / n
          return [(Math.atan(Math.sinh(Math.PI * (1 - 2 * wy))) * 180) / Math.PI, wx * 360 - 180]
        }),
      )
      out.push({ layer: name, props: f.properties, type: f.type, rings })
    }
  }
  return out
}

// --- drawing helpers shared by the styles ---------------------------------------------------------

export function pattern(ctx: CanvasRenderingContext2D, size: number, draw: (c: CanvasRenderingContext2D) => void, ink = '#000', paper = '#fff') {
  const c = document.createElement('canvas')
  c.width = c.height = size
  const p = c.getContext('2d')!
  p.fillStyle = paper
  p.fillRect(0, 0, size, size)
  p.fillStyle = ink
  p.strokeStyle = ink
  draw(p)
  return ctx.createPattern(c, 'repeat')!
}

export type Test = (f: Feature) => boolean
export type Place = { name: string; x: number; y: number; cls: string; rank: number }

export function painter(ctx: CanvasRenderingContext2D, cfg: FlightsConfig, all: Feature[], m: Margin) {
  const proj = projector(cfg, m)
  const { xy } = proj
  const trace = (test: Test) => {
    ctx.beginPath()
    for (const f of all)
      if (test(f)) for (const ring of f.rings) ring.forEach(([la, lo], i) => (i ? ctx.lineTo(...xy(la, lo)) : ctx.moveTo(...xy(la, lo))))
  }
  const fill = (test: Test, style: CanvasPattern | string) => {
    trace((f) => f.type === 3 && test(f))
    ctx.fillStyle = style
    ctx.fill('evenodd')
  }
  let minor = false
  const lesser = (color: string) => { // every road goes on to where it really ends. The lesser, the lighter: thin, dashed, dotted
    minor = true
    stroke(cls('transportation', 'tertiary', 'minor'), 1, color, [1, 4])
    stroke(cls('transportation', 'secondary'), 1, color, [3, 3])
    stroke(cls('transportation', 'trunk', 'primary'), 1, color)
  }
  const stroke = (test: Test, width: number, color = '#000', dash: number[] = []) => {
    if ((test as Test & { roads?: boolean }).roads && !minor) lesser(color) // with a style's first roads, in its colour
    trace((f) => f.type === 2 && test(f))
    ctx.strokeStyle = color
    ctx.lineWidth = width
    ctx.setLineDash(dash)
    ctx.stroke()
    ctx.setLineDash([])
  }
  function cls(layer: string, ...c: string[]) {
    const test = (f: Feature) => f.layer === layer && (!c.length || c.includes(String(f.props.class)))
    return Object.assign(test, { roads: layer === 'transportation' && c.includes('motorway') })
  }
  // places by importance (cities first, then rank), deduplicated across tiles, inside the image
  const places = (classes = ['city', 'town']): Place[] => {
    const seen = new Set<string>()
    const out: Place[] = []
    const order = ['city', 'town', 'village', 'suburb']
    const sorted = all
      .filter((f) => f.layer === 'place' && classes.includes(String(f.props.class)))
      .sort((a, b) => order.indexOf(String(a.props.class)) - order.indexOf(String(b.props.class)) || Number(a.props.rank ?? 99) - Number(b.props.rank ?? 99))
    for (const f of sorted) {
      const name = String(f.props['name:en'] ?? f.props.name ?? '')
      const [x, y] = xy(...f.rings[0][0])
      if (!name || seen.has(name) || x < m.l || x > W - m.r || y < m.t || y > H - m.b) continue
      seen.add(name)
      out.push({ name, x, y, cls: String(f.props.class), rank: Number(f.props.rank ?? 99) })
    }
    return out
  }
  return { ...proj, trace, fill, stroke, cls, places }
}
export type Painter = ReturnType<typeof painter>

export function halo(ctx: CanvasRenderingContext2D, text: string, x: number, y: number, ink = '#000', paper = '#fff', width = 4) {
  ctx.strokeStyle = paper
  ctx.lineWidth = width
  ctx.lineJoin = 'round'
  ctx.strokeText(text, x, y)
  ctx.fillStyle = ink
  ctx.fillText(text, x, y)
}
