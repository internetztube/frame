// frame.k4.at/flash/: puts the firmware on a frame from the browser (Web Serial: Chrome or Edge on a computer).
// npm run flasher bundles this into site/flash/flash.js and copies the last firmware build next to it.
import { ESPLoader, Transport } from 'esptool-js'

export type Part = { data: Uint8Array; address: number }
// Only these ranges are written: Wi-Fi (NVS, 0x9000) and settings (LittleFS) stay where they are
export const PARTS: [string, number][] = [['bootloader.bin', 0x0], ['partitions.bin', 0x8000], ['boot_app0.bin', 0xe000], ['firmware.bin', 0x10000]]
type Code = 'busy' | 'silent' | 'chip' | 'broke' | 'offline'
export class Trouble extends Error { code: Code; constructor(code: Code, cause?: unknown) { super(code, { cause }); this.code = code } }

export async function flash(port: SerialPort, parts: Part[], progress: (percent: number) => void) {
  const transport = new Transport(port)
  const loader = new ESPLoader({ transport, baudrate: 921600, terminal: { clean() {}, write() {}, writeLine() {} } })
  try {
    try { await loader.main() } catch (e) { throw new Trouble(/open/i.test(String(e)) ? 'busy' : 'silent', e) }
    if (loader.chip.CHIP_NAME !== 'ESP32-S3') throw new Trouble('chip')
    const sum = parts.reduce((n, p) => n + p.data.length, 0)
    try {
      await loader.writeFlash({ fileArray: parts, flashMode: 'keep', flashFreq: 'keep', flashSize: 'keep', eraseAll: false, compress: true,
        // written / total count compressed bytes, so scale them to the part's share
        reportProgress: (i, written, total) => progress(Math.floor((parts.slice(0, i).reduce((n, p) => n + p.data.length, 0) + parts[i].data.length * written / total) / sum * 100)) })
    } catch (e) { throw new Trouble('broke', e) }
    // not loader.after('hard_reset'): that only releases RTS without having pulled it, the frame stays in the bootloader
    await transport.setDTR(false)
    await transport.setRTS(true)
    await new Promise((r) => setTimeout(r, 200))
    await transport.setRTS(false)
  } finally { await transport.disconnect().catch(() => {}) }
}

async function download(): Promise<Part[]> {
  return Promise.all(PARTS.map(async ([name, address]) => {
    const res = await fetch(`/flash/${name}`, { cache: 'no-cache' }).catch(() => null)
    const data = new Uint8Array(res?.ok ? await res.arrayBuffer() : 0)
    if (!data.length || (name === 'firmware.bin' && data[0] !== 0xe9)) throw new Trouble('offline') // 0xe9: an ESP image
    return { data, address }
  }))
}

const TEXT = {
  en: { load: 'Getting the software …', connect: 'Talking to the frame …', write: 'Writing. Please leave the cable in.',
    done: 'Done. The frame restarts by itself. A new one shows a QR code next, one you already use carries on as before.',
    none: 'No frame selected. Not in the list? See “It is not in the list” below.',
    busy: 'Another program is talking to the frame. Close it, unplug the frame, plug it in again and try once more.',
    silent: 'The frame does not answer. Unplug it, plug it in again and try once more. If that does not help, see “It is not in the list” below.',
    chip: 'This is a different device. Nothing was changed on it.', broke: 'The connection broke off. Nothing is lost: plug it in again and start over.',
    offline: 'The software could not be loaded. Check your internet connection and try again. Nothing was changed on the frame.' },
  de: { load: 'Software wird geholt …', connect: 'Verbindung zum Rahmen …', write: 'Wird aufgespielt. Bitte das Kabel stecken lassen.',
    done: 'Fertig. Der Rahmen startet von selbst neu. Ein neuer zeigt gleich einen QR-Code, einer, den du schon verwendest, macht weiter wie vorher.',
    none: 'Kein Rahmen ausgewählt. Er steht nicht in der Liste? Schau unten bei „Er steht nicht in der Liste“.',
    busy: 'Ein anderes Programm spricht gerade mit dem Rahmen. Schließ es, steck den Rahmen ab und wieder an und probier es noch einmal.',
    silent: 'Der Rahmen antwortet nicht. Steck ihn ab und wieder an und probier es noch einmal. Hilft das nicht, schau unten bei „Er steht nicht in der Liste“.',
    chip: 'Das ist ein anderes Gerät. Es wurde nichts daran geändert.', broke: 'Die Verbindung ist abgerissen. Es ist nichts verloren: Steck ihn wieder an und fang von vorne an.',
    offline: 'Die Software konnte nicht geladen werden. Prüf deine Internetverbindung und probier es noch einmal. Am Rahmen wurde nichts geändert.' },
}

if (globalThis.document) {
  const t = TEXT[document.documentElement.lang === 'de' ? 'de' : 'en']
  const $ = <T extends HTMLElement>(id: string) => document.getElementById(id) as T
  const button = $<HTMLButtonElement>('go'), bar = $<HTMLProgressElement>('bar'), status = $('status')
  if ('serial' in navigator) button.disabled = false
  else $('unsupported').hidden = false, $('tool').hidden = true
  let busy = false
  addEventListener('beforeunload', (e) => { if (busy) e.preventDefault() })
  button.onclick = async () => {
    let port: SerialPort
    try { port = await navigator.serial.requestPort({ filters: [{ usbVendorId: 0x303a }] }) } catch { status.textContent = t.none; return }
    busy = button.disabled = true
    bar.value = 0
    try {
      status.textContent = t.load
      const parts = await download()
      status.textContent = t.connect
      await flash(port, parts, (p) => { bar.value = p; if (status.textContent !== t.write) status.textContent = t.write })
      bar.value = 100
      status.textContent = t.done
    } catch (e) {
      console.error(e)
      status.textContent = t[e instanceof Trouble ? e.code : 'broke']
    }
    busy = button.disabled = false
  }
}
