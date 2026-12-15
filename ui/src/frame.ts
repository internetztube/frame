export const W = 800
export const H = 480

// works with a browser canvas and @napi-rs/canvas alike
type Ctx = {
  getImageData(x: number, y: number, w: number, h: number): { data: Uint8ClampedArray }
  putImageData(img: any, x: number, y: number): void
}

// RGBA canvas -> 1 bit per pixel, MSB first, 1 = white (bb_epaper's layout).
// Writes the result back so the canvas shows exactly what the panel will show.
// threshold: luminance below it turns black; raise it to keep thin antialiased lines solid.
// Portrait: pass 480 x 800, the board draws into 480 px wide rows then (bb_epaper rotates on sending).
export function pack(ctx: Ctx, threshold = 128, w = W, h = H): Uint8Array {
  const img = ctx.getImageData(0, 0, w, h)
  const { data } = img
  const out = new Uint8Array((w * h) / 8)
  for (let i = 0; i < w * h; i++) {
    const white = data[i * 4] * 0.299 + data[i * 4 + 1] * 0.587 + data[i * 4 + 2] * 0.114 >= threshold
    if (white) out[i >> 3] |= 0x80 >> (i & 7)
    data.fill(white ? 255 : 0, i * 4, i * 4 + 3)
  }
  ctx.putImageData(img, 0, 0)
  return out
}
