// Renders the setup and online screens into firmware/src/splash.h. Both share one card layout;
// the board fills the slots at runtime (QR code, text under the QR, big text at the bottom).
// Run: npm run splash, then flash and check the real panel with npm run screen.
import { writeFileSync } from 'node:fs'
import { createCanvas, type SKRSContext2D } from '@napi-rs/canvas'
import { H, pack, W } from './frame.ts'

// runtime slots, relative to the card, shared with the firmware via #defines
const QR = { dx: 25, dy: 60, size: 232 }
const SUB = { center: 141, dy: 306, maxW: 232 } // baseline, centered under the QR
const MAIN = { dx: 25, dy: 388, maxW: 232 } // baseline, below the perforation
const CARD = { w: 282, h: 420 }

// landscape: pitch left, card right. Portrait: pitch on top, card below
type Layout = {
  w: number
  h: number
  brand: number // baseline of "eink-frame"
  head: [number, number, number] // baselines, font px
  steps: [number, number] // first baseline, step
  footer: [number, number] // baseline, font px
  card: { x: number; y: number }
  path: [number, number, number, number] // flight path from the brand to the plane: x0, y0, x1, y1
  right: number // text must end before this
  x: number // left edge of the text
  step: number // steps: font px, the numbered dots scale with it
}
// Everything sits inside the default passepartout window (141 x 91 mm, matInset() in display.cpp: 64 px off
// the long edges' ends, 27 px off the others), the board's config doesn't exist yet when the setup screen shows
const LANDSCAPE: Layout = { w: W, h: H, brand: 62, head: [128, 182, 50], steps: [244, 44], footer: [438, 13], card: { x: 444, y: 25 }, path: [180, 56, 396, 68], right: 430, x: 70, step: 17 }
const PORTRAIT: Layout = { w: H, h: W, brand: 92, head: [142, 186, 42], steps: [218, 29], footer: [730, 13], card: { x: 99, y: 292 }, path: [150, 86, 384, 92], right: 450, x: 36, step: 16 }

type Screen = { headline: [string, string]; steps: string[]; footer: string; cardTitle: string; mainLabel: string }

const screens: Record<string, Screen> = {
  SETUP: {
    headline: ['Hi. Let’s get', 'me online.'],
    steps: ['Scan the QR code with your camera', 'Pick your home Wi-Fi', 'Planes, trams and home, right here'],
    footer: 'No camera? Join the Wi-Fi by hand, open 192.168.4.1',
    cardTitle: 'Boarding pass',
    mainLabel: 'Password',
  },
  ONLINE: {
    headline: ['You’re in.', 'What’s on?'],
    steps: ['Scan the QR code with your phone', 'Choose planes, trams or home', 'I keep it fresh on my own'],
    footer: 'Same Wi-Fi only. The address works on any browser.',
    cardTitle: 'Control panel',
    mainLabel: 'Address',
  },
}

function draw(ctx: SKRSContext2D, s: Screen, l: Layout) {
  // text in the pitch area; fails loudly instead of running into the card or off the edge
  const left = (t: string, x: number, y: number) => {
    const right = x + ctx.measureText(t).width
    if (right > l.right) throw new Error(`"${t}" ends at ${Math.round(right)}px, limit ${l.right}`)
    ctx.fillText(t, x, y)
  }
  const card = { ...l.card, ...CARD }
  ctx.fillStyle = '#fff'
  ctx.fillRect(0, 0, l.w, l.h)
  ctx.fillStyle = '#000'
  ctx.strokeStyle = '#000'

  // the pitch
  ctx.font = '600 18px "Avenir Next"'
  ctx.fillText('eink-frame', l.x + 4, l.brand)
  ctx.font = `bold ${l.head[2]}px "Avenir Next"`
  left(s.headline[0], l.x, l.head[0])
  left(s.headline[1], l.x, l.head[1])

  s.steps.forEach((step, i) => {
    const y = l.steps[0] + i * l.steps[1]
    ctx.beginPath()
    const r = l.step * 0.75, cx = l.x + r + 1
    ctx.arc(cx, y - r / 2, r, 0, Math.PI * 2)
    ctx.fill()
    ctx.fillStyle = '#fff'
    ctx.font = `bold ${l.step - 2}px "Avenir Next"`
    ctx.textAlign = 'center'
    ctx.fillText(String(i + 1), cx, y)
    ctx.textAlign = 'left'
    ctx.fillStyle = '#000'
    ctx.font = `500 ${l.step}px "Avenir Next"`
    left(step, cx + r + 12, y)
  })

  ctx.font = `500 ${l.footer[1]}px "Avenir Next"`
  left(s.footer, l.x + 4, l.footer[0])

  // dotted flight path from the brand, plane at its end
  const [x0, y0, x1, y1] = l.path
  ctx.setLineDash([2, 8])
  ctx.lineWidth = 3
  ctx.lineCap = 'round'
  ctx.beginPath()
  ctx.moveTo(x0, y0)
  ctx.bezierCurveTo(x0 + (x1 - x0) / 3, y0 - 28, x0 + ((x1 - x0) * 2) / 3, y1 + 22, x1, y1)
  ctx.stroke()
  ctx.setLineDash([])
  plane(ctx, x1 + 16, y1 - 2, -0.15)

  // the card with a hard offset shadow
  ctx.fillRect(card.x + 8, card.y + 8, card.w, card.h)
  ctx.fillStyle = '#fff'
  ctx.fillRect(card.x, card.y, card.w, card.h)
  ctx.fillStyle = '#000'
  ctx.lineWidth = 3
  ctx.strokeRect(card.x, card.y, card.w, card.h)

  ctx.font = 'bold 18px "Courier New"'
  ctx.fillText(s.cardTitle, card.x + 25, card.y + 40)

  // perforation with punched notches
  const py = card.y + 320
  ctx.setLineDash([6, 6])
  ctx.lineWidth = 2
  ctx.beginPath()
  ctx.moveTo(card.x + 18, py)
  ctx.lineTo(card.x + card.w - 18, py)
  ctx.stroke()
  ctx.setLineDash([])
  for (const nx of [card.x, card.x + card.w]) {
    ctx.fillStyle = '#fff'
    ctx.beginPath()
    ctx.arc(nx, py, 12, 0, Math.PI * 2)
    ctx.fill()
    ctx.fillStyle = '#000'
    ctx.beginPath()
    ctx.arc(nx, py, 12, nx === card.x ? -Math.PI / 2 : Math.PI / 2, nx === card.x ? Math.PI / 2 : (3 * Math.PI) / 2)
    ctx.lineWidth = 3
    ctx.stroke()
  }

  ctx.font = 'bold 16px "Courier New"'
  ctx.fillText(s.mainLabel, card.x + 25, card.y + 350)
}

export function plane(ctx: SKRSContext2D, x: number, y: number, rot: number, scale = 1.4) {
  ctx.save()
  ctx.translate(x, y)
  ctx.rotate(rot)
  ctx.scale(scale, scale)
  ctx.beginPath() // nose to the right
  ctx.moveTo(14, 0)
  ctx.quadraticCurveTo(14, -2.5, 9, -2.5)
  ctx.lineTo(3, -2.5)
  ctx.lineTo(-4, -13)
  ctx.lineTo(-8, -13)
  ctx.lineTo(-3, -2.5)
  ctx.lineTo(-10, -2.5)
  ctx.lineTo(-13, -7)
  ctx.lineTo(-16, -7)
  ctx.lineTo(-14, 0)
  ctx.lineTo(-16, 7)
  ctx.lineTo(-13, 7)
  ctx.lineTo(-10, 2.5)
  ctx.lineTo(-3, 2.5)
  ctx.lineTo(-8, 13)
  ctx.lineTo(-4, 13)
  ctx.lineTo(3, 2.5)
  ctx.lineTo(9, 2.5)
  ctx.quadraticCurveTo(14, 2.5, 14, 0)
  ctx.fill()
  ctx.restore()
}

const hex = (bytes: Uint8Array) => {
  const rows: string[] = []
  for (let i = 0; i < bytes.length; i += 32) rows.push([...bytes.subarray(i, i + 32)].map((b) => `0x${b.toString(16).padStart(2, '0')}`).join(','))
  return rows.join(',\n')
}

// run-length: (count 1-255, byte) pairs. The screens are mostly white, 48 kB shrink to a few kB
// (four plain bitmaps cost 190 kB of a 4 MB board's 1.9 MB app slot)
export const rle = (b: Uint8Array) => {
  const out: number[] = []
  for (let i = 0, n = 1; i < b.length; i += n) {
    for (n = 1; n < 255 && b[i + n] === b[i]; n++);
    out.push(n, b[i])
  }
  return Uint8Array.from(out)
}

if (import.meta.main) {
  const arrays = Object.entries(screens).flatMap(([name, s]) =>
    [
      [LANDSCAPE, ''],
      [PORTRAIT, '_P'],
    ].map(([l, suffix]) => {
      const lay = l as Layout
      const canvas = createCanvas(lay.w, lay.h)
      const ctx = canvas.getContext('2d')
      draw(ctx, s, lay)
      if (process.argv[2] === 'png') writeFileSync(`splash-${name}${suffix}.png`, canvas.toBuffer('image/png'))
      return `const uint8_t ${name}_BG${suffix}[] PROGMEM = {\n${hex(rle(pack(ctx, 128, lay.w, lay.h)))}\n};`
    }),
  )
  writeFileSync(
    new URL('../../firmware/src/splash.h', import.meta.url),
    `// generated by ui/src/splash.ts, don't edit. _P: portrait, 480 px wide rows. Bitmaps: (count, byte) runs
#pragma once
#define CARD_X ${LANDSCAPE.card.x}
#define CARD_Y ${LANDSCAPE.card.y}
#define CARD_P_X ${PORTRAIT.card.x}
#define CARD_P_Y ${PORTRAIT.card.y}
#define SLOT_QR_DX ${QR.dx}
#define SLOT_QR_DY ${QR.dy}
#define SLOT_QR_SIZE ${QR.size}
#define SLOT_SUB_CENTER ${SUB.center}
#define SLOT_SUB_DY ${SUB.dy}
#define SLOT_SUB_MAX_W ${SUB.maxW}
#define SLOT_MAIN_DX ${MAIN.dx}
#define SLOT_MAIN_DY ${MAIN.dy}
#define SLOT_MAIN_MAX_W ${MAIN.maxW}
${arrays.join('\n')}
`,
  )
  console.log(`wrote firmware/src/splash.h (${Object.keys(screens).join(', ')}, landscape + portrait)`)
}
