import assert from 'node:assert/strict'
import { createCanvas } from '@napi-rs/canvas'
import { H, pack, W } from './frame.ts'

const ctx = createCanvas(W, H).getContext('2d')
ctx.fillStyle = '#fff'
ctx.fillRect(0, 0, W, H)
ctx.fillStyle = '#000'
ctx.fillRect(0, 0, 1, 1) // top-left pixel black
ctx.fillRect(W - 1, H - 1, 1, 1) // bottom-right pixel black

const buf = pack(ctx)
assert.equal(buf.length, 48000)
assert.equal(buf[0], 0b01111111)
assert.equal(buf[1], 0xff)
assert.equal(buf[buf.length - 1], 0b11111110)
console.log('frame ok')
