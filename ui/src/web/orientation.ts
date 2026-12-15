// The panel in the current orientation: 800 x 480, or 480 x 800 in portrait (config.rotation 90 / 270).
// ES module live bindings: every module importing W and H sees the change.
export let W = 800
export let H = 480

export const isPortrait = (rotation: unknown) => rotation === 90 || rotation === 270
export function setPortrait(portrait: boolean) {
  setSize(...((portrait ? [480, 800] : [800, 480]) as [number, number]))
}
export function setSize(w: number, h: number) {
  ;[W, H] = [w, h]
}

// passepartout (config.matW / matH, its window in mm): the content inside, 2 mm off its edge. Mirrors matInset() in firmware/src/display.cpp; 0.204 mm per px
export const mat = { w: 0, h: 0 }
export function inset() {
  const m = mat.w < 20 || mat.h < 20 ? { w: 141, h: 91 } : mat // unset: the default, as in matInset()
  const long = Math.round((Math.max(m.w, m.h) - 4) / 0.204), short = Math.round((Math.min(m.w, m.h) - 4) / 0.204)
  return { x: Math.max(0, Math.trunc((W - (W >= H ? long : short)) / 2)), y: Math.max(0, Math.trunc((H - (W >= H ? short : long)) / 2)) }
}
