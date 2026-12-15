// What the panel shows right now: takes the board's last framebuffer dump from
// firmware/serial.log, writes screen.png (served at /screen.png) and decodes a QR code if there is one.
// Run: npm run screen
import { readFileSync, writeFileSync } from 'node:fs'
import { createCanvas } from '@napi-rs/canvas'
import jsQR from 'jsqr'
import { H, W } from './frame.ts'

const log = readFileSync(new URL('../../firmware/serial.log', import.meta.url), 'utf8').split('\n')
const i = log.findLastIndex((l) => l.includes(' FRAME:'))
if (i < 0) throw new Error('no FRAME: dump in firmware/serial.log')
const at = log[i].slice(0, 8)
// FRAME:P<base64> = portrait: the board draws 480 px wide rows, the panel driver rotates them
let data = log[i].slice(log[i].indexOf('FRAME:') + 6)
const portrait = data.startsWith('P')
if (portrait) data = data.slice(1)
const bytes = Buffer.from(data, 'base64')
if (bytes.length !== (W * H) / 8) throw new Error(`dump has ${bytes.length} bytes, expected ${(W * H) / 8}`)
const [w, h] = portrait ? [H, W] : [W, H]

const canvas = createCanvas(w, h)
const ctx = canvas.getContext('2d')
const img = ctx.createImageData(w, h)
for (let p = 0; p < w * h; p++) {
  const v = bytes[p >> 3] & (0x80 >> (p & 7)) ? 255 : 0
  img.data.fill(v, p * 4, p * 4 + 3)
  img.data[p * 4 + 3] = 255
}
ctx.putImageData(img, 0, 0)
writeFileSync(new URL('../screen.png', import.meta.url), await canvas.encode('png'))

const qr = jsQR(img.data, w, h)
console.log(`screen.png from dump at ${at}${qr ? `, QR: ${qr.data}` : ', no QR'}`)
