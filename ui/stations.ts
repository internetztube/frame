// Builds src/web/stations.json from the Wiener Linien open data (CC BY 4.0) for the station search in the UI:
// every station with the lines that stop there. The board's departure API takes the DIVA number.
//   for f in haltestellen haltepunkte linien fahrwegverlaeufe; do
//     curl -o $f.csv https://www.wienerlinien.at/ogd_realtime/doku/ogd/wienerlinien-ogd-$f.csv; done
//   node stations.ts <folder with the csvs>
import { readFileSync, writeFileSync } from 'node:fs'

const dir = process.argv[2]
const csv = (name: string) => {
  const [head, ...rows] = readFileSync(`${dir}/${name}.csv`, 'utf8').trim().split(/\r?\n/)
  const keys = head.replace(/^﻿/, '').split(';')
  return rows.map((r) => Object.fromEntries(r.split(';').map((v, i) => [keys[i], v.replace(/^"|"$/g, '')])))
}

const lines = new Map(csv('linien').map((l) => [l.LineID, { text: l.LineText, sort: Number(l.SortingHelp) }]))
const diva = new Map(csv('haltepunkte').map((p) => [p.StopID, p.DIVA]))
const atStation = new Map<string, Set<string>>()
for (const f of csv('fahrwegverlaeufe')) {
  const d = diva.get(f.StopID), l = lines.get(f.LineID)
  if (!d || !l) continue
  if (!atStation.has(d)) atStation.set(d, new Set())
  atStation.get(d)!.add(f.LineID)
}

// [diva, name, [lines]], lines in the Wiener Linien order (U-Bahn, tram, bus)
const out = csv('haltestellen')
  .filter((s) => atStation.has(s.DIVA))
  .map((s) => [
    Number(s.DIVA),
    s.Municipality === 'Wien' ? s.PlatformText : `${s.PlatformText} (${s.Municipality})`,
    [...atStation.get(s.DIVA)!].sort((a, b) => lines.get(a)!.sort - lines.get(b)!.sort).map((id) => lines.get(id)!.text),
  ])
  .sort((a, b) => String(a[1]).localeCompare(String(b[1]), 'de'))

writeFileSync('src/web/stations.json', JSON.stringify(out))
console.log(`src/web/stations.json: ${out.length} stations`)
