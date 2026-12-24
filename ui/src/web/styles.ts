// Ten map styles for the flight radar. Each one draws the background in the browser and tells the board
// how to draw planes on top (overlay, sent along with the image, see firmware/src/flights.cpp).
// Everything ends up 1-bit: pure black and white, textures instead of greys.
import { H, inset, setSize, W } from './orientation.ts'
import { type FlightsConfig, features, halo, type Margin, type Painter, painter, pattern, type Place } from './flights.ts'

export type Overlay = {
  paper: 'white' | 'black'
  plane: 'silhouette' | 'triangle' | 'blip' | 'cross' | 'dot'
  label: 'serif' | 'mono' | 'sans' | 'deco' | 'tiny' | 'none'
  labelBox: boolean
  trail: 'dots' | 'dash' | 'line' | 'none'
  trailLen: number
  caption: 'serif' | 'mono' | 'sans' | 'thin' | 'deco' | 'tiny' | 'none'
  upper?: boolean
  planeScale?: number // times the user's icon size
}
// threshold: luminance below it turns black. High keeps thin black lines solid on white; dark styles need it low
// so thin white lines on black survive
export type Style = { id: string; name: string; blurb: string; margin: Margin; overlay: Overlay; threshold?: number; draw: (ctx: CanvasRenderingContext2D, p: Painter, cfg: FlightsConfig) => void }

const K = '#000', P = '#fff'
const SERIF = 'Baskerville, "Libre Baskerville", Georgia, serif'
const DIDOT = 'Didot, "Bodoni 72", "Bodoni MT", Georgia, serif'
const SANS = '"Avenir Next", "Helvetica Neue", Arial, sans-serif'
const GROTESK = '"Helvetica Neue", Helvetica, Arial, sans-serif'
const MONO = 'Menlo, "Courier New", monospace'
const FUTURA = 'Futura, "Avenir Next", sans-serif'

const print: Margin = { l: 16, t: 16, r: 16, b: 40 } // passe-partout with a caption band
const bleed: Margin = { l: 0, t: 0, r: 0, b: 32 }

// --- shared pieces ------------------------------------------------------------------------------

function paper(ctx: CanvasRenderingContext2D, m: Margin, color: string) {
  ctx.fillStyle = color
  ctx.fillRect(0, 0, W, H)
  ctx.save()
  ctx.beginPath()
  ctx.rect(m.l, m.t, W - m.l - m.r, H - m.t - m.b)
  ctx.clip()
  ctx.lineCap = ctx.lineJoin = 'round'
}

let frameless = false // cfg.fill: the styles' frame lines stay away too
function rule(ctx: CanvasRenderingContext2D, m: Margin, color = K, width = 1, inset = 0) {
  if (frameless) return
  ctx.strokeStyle = color
  ctx.lineWidth = width
  ctx.strokeRect(m.l + inset + width / 2, m.t + inset + width / 2, W - m.l - m.r - 2 * inset - width, H - m.t - m.b - 2 * inset - width)
}

// round distances (1, 2, 5, 10, 20, 50 ... km) that fit inside radius R px
function ringSteps(p: Painter, R: number, perScope = 3.5) {
  const steps = [1, 2, 5, 10, 20, 50, 100, 200, 500]
  const step = steps.find((k) => k * p.ppk >= R / perScope) ?? 500
  const out: [number, number][] = []
  for (let km = step; km * p.ppk < R - 20; km += step) out.push([km * p.ppk, km])
  return out
}

function scope(ctx: CanvasRenderingContext2D, p: Painter, R: number, o: { ink?: string; paper?: string; font: string; cardinal?: boolean; numbers?: boolean; ringLabels?: boolean; spokes?: boolean }) {
  const ink = o.ink ?? K, bg = o.paper ?? P
  const { cx, cy } = p
  ctx.strokeStyle = ink
  ctx.lineWidth = 1
  ctx.beginPath()
  ctx.arc(cx, cy, R, 0, Math.PI * 2)
  ctx.stroke()
  for (let d = 0; d < 360; d += 5) {
    const a = (d * Math.PI) / 180, len = d % 30 === 0 ? 10 : d % 10 === 0 ? 6 : 3
    ctx.beginPath()
    ctx.moveTo(cx + Math.sin(a) * R, cy - Math.cos(a) * R)
    ctx.lineTo(cx + Math.sin(a) * (R - len), cy - Math.cos(a) * (R - len))
    ctx.stroke()
  }
  const rings = ringSteps(p, R)
  ctx.setLineDash([1, 5])
  for (const [r] of rings) {
    ctx.beginPath()
    ctx.arc(cx, cy, r, 0, Math.PI * 2)
    ctx.stroke()
  }
  if (o.spokes)
    for (let d = 0; d < 360; d += 30) {
      const a = (d * Math.PI) / 180
      ctx.beginPath()
      ctx.moveTo(cx + Math.sin(a) * 8, cy - Math.cos(a) * 8)
      ctx.lineTo(cx + Math.sin(a) * (R - 12), cy - Math.cos(a) * (R - 12))
      ctx.stroke()
    }
  ctx.setLineDash([])
  ctx.textAlign = 'center'
  ctx.textBaseline = 'middle'
  ctx.font = o.font
  if (o.cardinal)
    for (const [t, d] of [['N', 0], ['E', 90], ['S', 180], ['W', 270]] as const) {
      const a = (d * Math.PI) / 180
      halo(ctx, t, cx + Math.sin(a) * (R - 22), cy - Math.cos(a) * (R - 22), ink, bg)
    }
  if (o.numbers)
    for (let d = 30; d <= 360; d += 30) {
      if (o.cardinal && d % 90 === 0) continue
      const a = (d * Math.PI) / 180
      halo(ctx, String(d / 10).padStart(2, '0'), cx + Math.sin(a) * (R - 22), cy - Math.cos(a) * (R - 22), ink, bg)
    }
  if (o.ringLabels)
    for (const [r, km] of rings) halo(ctx, `${km} km`, cx + Math.SQRT1_2 * r, cy - Math.SQRT1_2 * r, ink, bg)
  ctx.textAlign = 'left'
  ctx.textBaseline = 'alphabetic'
}

// place names without overlaps: greedy, most important first. draw(pl, dry) measures when dry and
// draws otherwise; dx/dy say where the box sits relative to the point (default: centered)
type Box = { w: number; h: number; dx?: number; dy?: number }
function names(ctx: CanvasRenderingContext2D, list: Place[], max: number, draw: (pl: Place, dry: boolean) => Box | null, m: Margin = print) {
  const boxes: [number, number, number, number][] = []
  let n = 0
  for (const pl of list) {
    if (n >= max) break
    ctx.save()
    const size = draw(pl, true)
    ctx.restore()
    if (!size) continue
    const x = pl.x + (size.dx ?? -size.w / 2), y = pl.y + (size.dy ?? -size.h / 2)
    if (x < m.l + 4 || x + size.w > W - m.r - 4 || y < m.t + 4 || y + size.h > H - m.b - 4) continue
    if (boxes.some(([bx, by, bw, bh]) => x < bx + bw + 6 && bx < x + size.w + 6 && y < by + bh + 4 && by < y + size.h + 4)) continue
    boxes.push([x, y, size.w, size.h])
    draw(pl, false)
    n++
  }
}

const near = (p: Painter, list: Place[]) => [...list].sort((a, b) => Math.hypot(a.x - p.cx, a.y - p.cy) - Math.hypot(b.x - p.cx, b.y - p.cy))

// --- the ten styles ------------------------------------------------------------------------------

export const STYLES: Style[] = [
  {
    id: 'engraving',
    name: 'Engraving',
    blurb: 'Copperplate print: hatched water, stippled forest, radar rose',
    margin: print,
    overlay: { paper: 'white', plane: 'silhouette', label: 'serif', labelBox: true, trail: 'dots', trailLen: 20, caption: 'serif', planeScale: 0.75 },
    draw(ctx, p, cfg) {
      const m = print
      paper(ctx, m, P)
      p.fill(p.cls('landcover', 'wood', 'forest'), pattern(ctx, 10, (c) => (c.fillRect(0, 0, 1, 1), c.fillRect(5, 5, 1, 1))))
      p.fill((f) => f.layer === 'water', pattern(ctx, 3, (c) => c.fillRect(0, 0, 3, 1)))
      p.stroke(p.cls('waterway', 'river'), 1.2)
      p.stroke(p.cls('transportation', 'motorway'), 1)
      p.stroke(p.cls('aeroway', 'runway'), 5)
      p.fill(p.cls('aeroway', 'runway'), K)
      const R = (H - m.t - m.b) / 2 - 6
      scope(ctx, p, R, { font: `italic 13px ${SERIF}`, cardinal: true, ringLabels: true })
      names(ctx, p.places(), 7, (pl, dry) => {
        ctx.font = `italic 16px ${SERIF}`
        const w = ctx.measureText(pl.name).width
        if (!dry) (ctx.textAlign = 'center'), halo(ctx, pl.name, pl.x, pl.y + 5), (ctx.textAlign = 'left')
        return { w, h: 16 }
      }, m)
      ctx.restore()
      rule(ctx, m)
    },
  },
  {
    id: 'night',
    threshold: 70,
    name: 'Night Radar',
    blurb: 'Black scope, hairline coastlines, planes as blips',
    margin: bleed,
    overlay: { paper: 'black', plane: 'blip', label: 'tiny', labelBox: true, trail: 'dots', trailLen: 14, caption: 'tiny', upper: true, planeScale: 0.9 },
    draw(ctx, p) {
      const m = bleed
      paper(ctx, m, K)
      p.fill((f) => f.layer === 'water', pattern(ctx, 4, (c) => c.fillRect(0, 0, 1, 1), P, K))
      p.stroke(p.cls('waterway', 'river'), 1, P)
      p.stroke(p.cls('transportation', 'motorway'), 1, P, [2, 3])
      p.fill(p.cls('aeroway', 'runway'), P)
      p.stroke(p.cls('aeroway', 'runway'), 3, P)
      // the sweep: a wedge of sparse dots trailing the beam at 60 degrees
      const R = (H - m.t - m.b) / 2 - 4
      ctx.save()
      ctx.beginPath()
      ctx.moveTo(p.cx, p.cy)
      ctx.arc(p.cx, p.cy, R, -Math.PI / 2 + (20 * Math.PI) / 180, -Math.PI / 2 + (60 * Math.PI) / 180)
      ctx.closePath()
      ctx.fillStyle = pattern(ctx, 4, (c) => (c.fillRect(0, 0, 1, 1), c.fillRect(2, 2, 1, 1)), P, K)
      ctx.fill()
      ctx.restore()
      ctx.strokeStyle = P
      ctx.lineWidth = 2
      ctx.beginPath()
      ctx.moveTo(p.cx, p.cy)
      ctx.lineTo(p.cx + Math.sin(Math.PI / 3) * R, p.cy - Math.cos(Math.PI / 3) * R)
      ctx.stroke()
      scope(ctx, p, R, { ink: P, paper: K, font: `bold 11px ${MONO}`, numbers: true, ringLabels: true, spokes: true })
      names(ctx, p.places(), 6, (pl, dry) => {
        ctx.font = `11px ${MONO}`
        const t = pl.name.toUpperCase()
        const w = ctx.measureText(t).width + 10
        if (!dry) {
          ctx.fillStyle = P
          ctx.fillRect(pl.x - 2, pl.y - 2, 4, 4)
          halo(ctx, t, pl.x + 6, pl.y + 4, P, K, 3)
        }
        return { w, h: 12, dx: 0, dy: -8 }
      }, m)
      ctx.restore()
    },
  },
  {
    id: 'blueprint',
    name: 'Blueprint',
    blurb: 'Technical drawing: grid, coordinates on the frame, outlined runways',
    margin: { l: 24, t: 24, r: 24, b: 40 },
    overlay: { paper: 'white', plane: 'triangle', label: 'mono', labelBox: true, trail: 'dash', trailLen: 12, caption: 'mono', upper: true, planeScale: 0.8 },
    draw(ctx, p, cfg) {
      const m = { l: 24, t: 24, r: 24, b: 40 }
      paper(ctx, m, P)
      ctx.strokeStyle = K
      ctx.lineWidth = 1
      // fine dotted grid, quieter than the drawing on it
      ctx.fillStyle = K
      for (let x = m.l + 80; x < W - m.r; x += 80) for (let y = m.t; y < H - m.b; y += 6) ctx.fillRect(x, y, 1, 1)
      for (let y = m.t + 80; y < H - m.b; y += 80) for (let x = m.l; x < W - m.r; x += 6) ctx.fillRect(x, y, 1, 1)
      p.fill((f) => f.layer === 'water', P)
      p.fill((f) => f.layer === 'water', pattern(ctx, 6, (c) => (c.beginPath(), c.moveTo(0, 6), c.lineTo(6, 0), c.lineWidth = 1, c.stroke())))
      p.stroke(p.cls('waterway', 'river'), 1)
      p.stroke(p.cls('transportation', 'motorway'), 3)
      p.stroke(p.cls('transportation', 'motorway'), 1, P)
      p.stroke(p.cls('transportation', 'rail'), 1, K, [6, 3])
      // runways as outlines, like on a drawing
      p.stroke(p.cls('aeroway', 'runway'), 7)
      p.stroke(p.cls('aeroway', 'runway'), 3, P)
      names(ctx, p.places(), 7, (pl, dry) => {
        ctx.font = `11px ${MONO}`
        const t = pl.name.toUpperCase()
        const w = ctx.measureText(t).width
        if (!dry) (ctx.textAlign = 'center'), halo(ctx, t, pl.x, pl.y + 4, K, P, 4), (ctx.textAlign = 'left')
        return { w, h: 12 }
      }, m)
      ctx.restore()
      // double frame with coordinate ticks every 0.1 / 0.2 / 0.5 degrees
      rule(ctx, m, K, 2)
      rule(ctx, m, K, 1, -5)
      ctx.font = `9px ${MONO}`
      ctx.fillStyle = K
      const spanLon = p.east - p.west
      const step = [0.05, 0.1, 0.2, 0.5, 1, 2, 5].find((s) => spanLon / s <= 8) ?? 5
      for (let lo = Math.ceil(p.west / step) * step; lo < p.east; lo += step) {
        const [x] = p.xy(cfg.lat, lo)
        if (x < m.l + 10 || x > W - m.r - 10) continue
        ctx.fillRect(x, m.t - 5, 1, 5)
        ctx.textAlign = 'center'
        ctx.fillText(`${lo.toFixed(step < 0.1 ? 2 : 1)}°E`, x, m.t - 8)
      }
      for (let la = Math.ceil(p.south / step) * step; la < p.north; la += step) {
        const [, y] = p.xy(la, cfg.lon)
        if (y < m.t + 10 || y > H - m.b - 10) continue
        ctx.fillRect(m.l - 5, y, 5, 1)
        ctx.save()
        ctx.translate(m.l - 8, y)
        ctx.rotate(-Math.PI / 2)
        ctx.textAlign = 'center'
        ctx.fillText(`${la.toFixed(step < 0.1 ? 2 : 1)}°N`, 0, 0)
        ctx.restore()
      }
      ctx.textAlign = 'left'
    },
  },
  {
    id: 'swiss',
    name: 'Swiss',
    blurb: 'Only water as bold black shapes, big grotesk, lots of air',
    margin: { l: 32, t: 32, r: 32, b: 48 },
    overlay: { paper: 'white', plane: 'triangle', label: 'sans', labelBox: true, trail: 'line', trailLen: 8, caption: 'sans', planeScale: 0.85 },
    draw(ctx, p) {
      const m = { l: 32, t: 32, r: 32, b: 48 }
      paper(ctx, m, P)
      p.fill((f) => f.layer === 'water', K)
      p.stroke(p.cls('waterway', 'river'), 1.5)
      p.stroke(p.cls('aeroway', 'runway'), 4)
      p.fill(p.cls('aeroway', 'runway'), K)
      // one geometric ring, one dot: the center
      const R = (H - m.t - m.b) / 2 - 20
      ctx.strokeStyle = K
      ctx.lineWidth = 2
      ctx.beginPath()
      ctx.arc(p.cx, p.cy, R, 0, Math.PI * 2)
      ctx.stroke()
      ctx.fillStyle = K
      ctx.beginPath()
      ctx.arc(p.cx, p.cy, 5, 0, Math.PI * 2)
      ctx.fill()
      // title block, top left, on solid paper like a poster label
      const c = near(p, p.places(['city', 'town']))[0]
      if (c) {
        ctx.font = `bold 40px ${GROTESK}`
        const w = ctx.measureText(c.name).width
        ctx.fillStyle = P
        ctx.fillRect(m.l, m.t, w + 28, 64)
        ctx.fillStyle = K
        ctx.fillText(c.name, m.l + 12, m.t + 48)
      }
      // scale bar, bottom right
      const km = [1, 2, 5, 10, 20, 50, 100].find((k) => k * p.ppk > 60) ?? 100
      const bw = km * p.ppk, bx = W - m.r - 16 - bw, by = H - m.b - 22
      ctx.fillStyle = P
      ctx.fillRect(bx - 10, by - 18, bw + 20, 34)
      ctx.fillStyle = K
      ctx.fillRect(bx, by, bw, 4)
      ctx.fillRect(bx, by - 4, 2, 12)
      ctx.fillRect(bx + bw - 2, by - 4, 2, 12)
      ctx.font = `bold 11px ${GROTESK}`
      ctx.textAlign = 'right'
      ctx.fillText(`${km} km`, bx + bw, by - 7)
      ctx.textAlign = 'left'
      ctx.restore()
      ctx.fillStyle = K
      ctx.fillRect(m.l, H - m.b + 6, W - m.l - m.r, 4) // a single bold bar above the caption
    },
  },
  {
    id: 'pointillism',
    name: 'Pointillism',
    blurb: 'Everything made of dots, like a Seurat of the airspace',
    margin: print,
    overlay: { paper: 'white', plane: 'dot', label: 'tiny', labelBox: true, trail: 'dots', trailLen: 30, caption: 'serif', planeScale: 1 },
    draw(ctx, p) {
      const m = print
      paper(ctx, m, P)
      p.fill(p.cls('landcover', 'wood', 'forest'), pattern(ctx, 9, (c) => (c.fillRect(0, 0, 1, 1), c.fillRect(4, 5, 1, 1))))
      p.fill((f) => f.layer === 'water', pattern(ctx, 3, (c) => c.fillRect(0, 0, 2, 2)))
      ctx.lineCap = 'round'
      p.stroke(p.cls('waterway', 'river'), 2.5, K, [0.1, 5])
      p.stroke(p.cls('transportation', 'motorway', 'trunk'), 2.5, K, [0.1, 6])
      p.stroke(p.cls('transportation', 'primary'), 1.5, K, [0.1, 7])
      p.fill(p.cls('aeroway', 'runway'), K)
      for (const pl of p.places(['city', 'town', 'village'])) {
        const r = pl.cls === 'city' ? 6 : pl.cls === 'town' ? 3.5 : 2
        ctx.fillStyle = P
        ctx.beginPath()
        ctx.arc(pl.x, pl.y, r + 2, 0, Math.PI * 2)
        ctx.fill()
        ctx.fillStyle = K
        ctx.beginPath()
        ctx.arc(pl.x, pl.y, r, 0, Math.PI * 2)
        ctx.fill()
      }
      ctx.restore()
      rule(ctx, m, K, 1)
    },
  },
  {
    id: 'chart',
    name: 'Aviation Chart',
    blurb: 'A navigator’s chart: compass rose with headings, art deco type',
    margin: print,
    overlay: { paper: 'white', plane: 'silhouette', label: 'mono', labelBox: true, trail: 'dash', trailLen: 14, caption: 'deco', upper: true, planeScale: 0.75 },
    draw(ctx, p) {
      const m = print
      paper(ctx, m, P)
      p.fill((f) => f.layer === 'water', pattern(ctx, 4, (c) => (c.fillRect(0, 0, 4, 1), c.fillRect(0, 2, 1, 1))))
      p.stroke(p.cls('waterway', 'river'), 1.5)
      p.stroke(p.cls('transportation', 'motorway', 'trunk'), 1.5)
      p.stroke(p.cls('aeroway', 'runway'), 6)
      p.fill(p.cls('aeroway', 'runway'), K)
      const R = (H - m.t - m.b) / 2 - 8
      // double ring compass rose with headings every 30
      ctx.strokeStyle = K
      ctx.lineWidth = 2
      ctx.beginPath()
      ctx.arc(p.cx, p.cy, R - 26, 0, Math.PI * 2)
      ctx.stroke()
      scope(ctx, p, R, { font: `bold 13px ${FUTURA}`, cardinal: true, numbers: true })
      // north arrow inside the rose
      ctx.fillStyle = K
      ctx.beginPath()
      ctx.moveTo(p.cx, p.cy - R + 34)
      ctx.lineTo(p.cx - 6, p.cy - R + 52)
      ctx.lineTo(p.cx + 6, p.cy - R + 52)
      ctx.fill()
      names(ctx, p.places(), 6, (pl, dry) => {
        ctx.font = `600 11px ${FUTURA}`
        const t = pl.name.toUpperCase().split('').join(' ')
        const w = ctx.measureText(t).width
        if (!dry) (ctx.textAlign = 'center'), halo(ctx, t, pl.x, pl.y + 4), (ctx.textAlign = 'left')
        return { w, h: 12 }
      }, m)
      ctx.restore()
      rule(ctx, m, K, 2)
      rule(ctx, m, K, 1, 4)
    },
  },
  {
    id: 'linocut',
    name: 'Linocut',
    blurb: 'Carved and bold: black water with ripples, thick roads',
    margin: print,
    overlay: { paper: 'white', plane: 'silhouette', label: 'sans', labelBox: true, trail: 'line', trailLen: 10, caption: 'sans', upper: true, planeScale: 0.85 },
    draw(ctx, p) {
      const m = print
      paper(ctx, m, P)
      p.fill(p.cls('landcover', 'wood', 'forest'), pattern(ctx, 12, (c) => (c.fillRect(2, 0, 1, 4), c.fillRect(8, 6, 1, 4))))
      p.fill((f) => f.layer === 'water', K)
      p.fill((f) => f.layer === 'water', pattern(ctx, 12, (c) => (c.fillRect(0, 3, 5, 1), c.fillRect(6, 9, 5, 1)), P, K))
      p.stroke(p.cls('waterway', 'river'), 3)
      p.stroke(p.cls('transportation', 'motorway', 'trunk'), 5)
      p.stroke(p.cls('aeroway', 'runway'), 8)
      names(ctx, p.places(), 6, (pl, dry) => {
        ctx.font = `900 13px ${GROTESK}`
        const t = pl.name.toUpperCase()
        const w = ctx.measureText(t).width + 12
        if (!dry) {
          ctx.fillStyle = K
          ctx.fillRect(pl.x - w / 2, pl.y - 10, w, 20)
          ctx.fillStyle = P
          ctx.textAlign = 'center'
          ctx.fillText(t, pl.x, pl.y + 5)
          ctx.textAlign = 'left'
        }
        return { w, h: 20 }
      }, m)
      ctx.restore()
      rule(ctx, m, K, 4)
    },
  },
  {
    id: 'constellation',
    threshold: 70,
    name: 'Constellation',
    blurb: 'Night sky: towns are stars, joined into constellations',
    margin: bleed,
    overlay: { paper: 'black', plane: 'cross', label: 'tiny', labelBox: true, trail: 'dots', trailLen: 24, caption: 'serif', planeScale: 0.9 },
    draw(ctx, p) {
      const m = bleed
      paper(ctx, m, K)
      // faint star field where the water is
      p.fill((f) => f.layer === 'water', pattern(ctx, 7, (c) => c.fillRect(3, 3, 1, 1), P, K))
      const stars = p.places(['city', 'town', 'village'])
      // each star joins its two nearest neighbours: constellation lines
      ctx.strokeStyle = P
      ctx.lineWidth = 1
      ctx.setLineDash([1, 3])
      const big = stars.filter((s) => s.cls !== 'village').slice(0, 40)
      for (const s of big) {
        const nn = big.filter((o) => o !== s).sort((a, b) => Math.hypot(a.x - s.x, a.y - s.y) - Math.hypot(b.x - s.x, b.y - s.y)).slice(0, 2)
        for (const o of nn) (ctx.beginPath(), ctx.moveTo(s.x, s.y), ctx.lineTo(o.x, o.y), ctx.stroke())
      }
      ctx.setLineDash([])
      for (const s of stars) {
        const r = s.cls === 'city' ? 4 : s.cls === 'town' ? 2.5 : 1
        ctx.fillStyle = P
        ctx.beginPath()
        ctx.arc(s.x, s.y, r, 0, Math.PI * 2)
        ctx.fill()
        if (s.cls === 'city') {
          // a four-point sparkle for the brightest
          ctx.fillRect(s.x - 9, s.y, 18, 1)
          ctx.fillRect(s.x, s.y - 9, 1, 18)
        }
      }
      names(ctx, big, 6, (pl, dry) => {
        ctx.font = `italic 13px ${SERIF}`
        const w = ctx.measureText(pl.name).width
        if (!dry) halo(ctx, pl.name, pl.x + 8, pl.y + 14, P, K, 3)
        return { w, h: 14, dx: 8, dy: 2 }
      }, m)
      ctx.restore()
    },
  },
  {
    id: 'typographic',
    name: 'Typographic',
    blurb: 'The map is made of names only, sized by importance',
    margin: print,
    overlay: { paper: 'white', plane: 'dot', label: 'serif', labelBox: true, trail: 'dots', trailLen: 16, caption: 'serif', planeScale: 0.8 },
    draw(ctx, p) {
      const m = print
      paper(ctx, m, P)
      p.fill((f) => f.layer === 'water', pattern(ctx, 3, (c) => c.fillRect(0, 0, 3, 1)))
      const all = p.places(['city', 'town', 'village', 'suburb'])
      names(ctx, all, 90, (pl, dry) => {
        const size = pl.cls === 'city' ? 30 : pl.cls === 'town' ? 15 : 10
        const weight = pl.cls === 'city' ? 'bold' : pl.cls === 'town' ? '600' : '400'
        ctx.font = `${pl.cls === 'village' || pl.cls === 'suburb' ? 'italic ' : ''}${weight} ${size}px ${pl.cls === 'city' ? DIDOT : SERIF}`
        const w = ctx.measureText(pl.name).width
        if (!dry) (ctx.textAlign = 'center'), halo(ctx, pl.name, pl.x, pl.y + size * 0.35, K, P, 3), (ctx.textAlign = 'left')
        return { w, h: size }
      }, m)
      p.fill(p.cls('aeroway', 'runway'), K)
      p.stroke(p.cls('aeroway', 'runway'), 4)
      ctx.restore()
      rule(ctx, m)
    },
  },
  {
    id: 'newspaper',
    name: 'Newspaper',
    blurb: 'Front page: masthead, halftone water, double-line roads',
    margin: { l: 16, t: 56, r: 16, b: 40 },
    overlay: { paper: 'white', plane: 'silhouette', label: 'serif', labelBox: true, trail: 'dash', trailLen: 12, caption: 'serif', planeScale: 0.75 },
    draw(ctx, p) {
      const m = { l: 16, t: 56, r: 16, b: 40 }
      paper(ctx, m, P)
      // halftone: round dots on a 45 degree screen
      p.fill((f) => f.layer === 'water', pattern(ctx, 5, (c) => (c.beginPath(), c.arc(1.5, 1.5, 1.4, 0, Math.PI * 2), c.fill())))
      p.fill(p.cls('landcover', 'wood', 'forest'), pattern(ctx, 8, (c) => (c.beginPath(), c.arc(2, 2, 1, 0, Math.PI * 2), c.fill())))
      p.stroke(p.cls('waterway', 'river'), 1.5)
      p.stroke(p.cls('transportation', 'motorway', 'trunk'), 4)
      p.stroke(p.cls('transportation', 'motorway', 'trunk'), 1.5, P)
      p.stroke(p.cls('transportation', 'primary'), 1)
      p.stroke(p.cls('aeroway', 'runway'), 5)
      names(ctx, p.places(), 7, (pl, dry) => {
        ctx.font = `bold 14px ${SERIF}`
        const w = ctx.measureText(pl.name).width
        if (!dry) (ctx.textAlign = 'center'), halo(ctx, pl.name, pl.x, pl.y + 5), (ctx.textAlign = 'left')
        return { w, h: 14 }
      }, m)
      ctx.restore()
      // masthead
      const c = near(p, p.places(['city', 'town']))[0]
      ctx.fillStyle = K
      ctx.textAlign = 'center'
      ctx.font = `bold 30px ${DIDOT}`
      ctx.fillText(`The ${c?.name ?? 'Local'} Airspace`, W / 2, 34)
      ctx.font = `italic 11px ${SERIF}`
      ctx.textAlign = 'left'
      ctx.fillText('Late edition', m.l, 46)
      ctx.textAlign = 'right'
      ctx.fillText('Live from the radio waves', W - m.r, 46)
      ctx.textAlign = 'left'
      ctx.fillRect(m.l, 50, W - m.l - m.r, 2)
      ctx.fillRect(m.l, 53, W - m.l - m.r, 1)
      rule(ctx, m)
    },
  },
]

export const styleById = (id?: string) => STYLES.find((s) => s.id === id) ?? STYLES[0]

// renders a style; returns the title for the caption (the place at the center)
// box: the map is one area of the screen, that big, and fills it (no passepartout in it)
export async function renderStyle(ctx: CanvasRenderingContext2D, cfg: FlightsConfig, style: Style, box?: { w: number; h: number } | null) {
  // passepartout: the style draws into the window as if it were the whole panel, paper around it
  const { x, y } = box ? { x: 0, y: 0 } : inset(), fw = W, fh = H, ow = box?.w ?? fw, oh = box?.h ?? fh
  // the map data for the shape it is drawn in: loaded for the tall panel, a wide area had no map left and right
  // cfg.fill: only the map, to the edges. The style draws on a sheet bigger by its margins (frame, caption band),
  // those are cut off
  const mg = cfg.fill ? style.margin : { l: 0, t: 0, r: 0, b: 0 }
  const win = document.createElement('canvas')
  win.width = ow - 2 * x + mg.l + mg.r
  win.height = oh - 2 * y + mg.t + mg.b
  setSize(win.width, win.height)
  const loading = features(cfg) // reads the size before its first await
  setSize(fw, fh)
  const all = await loading
  const wctx = win.getContext('2d')!
  setSize(win.width, win.height)
  try {
    const p = painter(wctx, cfg, all, style.margin)
    frameless = !!cfg.fill
    style.draw(wctx, p, cfg)
    const c = near(p, p.places(['city', 'town', 'village']))[0]
    // scale: the frame takes the radius as half the height it sees, the sheet was higher
    return { title: c && Math.hypot(c.x - p.cx, c.y - p.cy) < 120 ? c.name : '', cx: p.cx + x - mg.l, cy: p.cy + y - mg.t, scale: (oh - 2 * y) / win.height }
  } finally {
    frameless = false
    setSize(fw, fh)
    ctx.fillStyle = style.overlay.paper === 'black' ? '#000' : '#fff' // under the passepartout: just paper
    ctx.fillRect(0, 0, ow, oh)
    ctx.drawImage(win, x - mg.l, y - mg.t)
  }
}
