// npm run flasher: the last firmware build (cd firmware && pio run -e frame) and the page's script -> site/flash/
import { copyFileSync, statSync } from 'node:fs'
import { homedir } from 'node:os'
import * as esbuild from 'esbuild'
const out = '../site/flash/', build = '../firmware/.pio/build/frame/'
for (const f of ['bootloader.bin', 'partitions.bin', 'firmware.bin']) copyFileSync(build + f, out + f)
copyFileSync(`${homedir()}/.platformio/packages/framework-arduinoespressif32/tools/partitions/boot_app0.bin`, out + 'boot_app0.bin')
await esbuild.build({ entryPoints: ['src/flash.ts'], bundle: true, minify: true, format: 'esm', target: 'es2022', outfile: out + 'flash.js', legalComments: 'eof' })
console.log(`site/flash: firmware ${statSync(out + 'firmware.bin').size} bytes, flash.js ${statSync(out + 'flash.js').size} bytes`)
