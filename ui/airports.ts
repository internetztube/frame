// Builds src/web/airports.json from OurAirports (public domain) for the area search in the UI.
// Only airports with scheduled flights and an IATA code, so it stays small enough for the board's flash.
//   curl -o airports.csv https://davidmegginson.github.io/ourairports-data/airports.csv
//   node airports.ts airports.csv
import { readFileSync, writeFileSync } from 'node:fs'

const rows = readFileSync(process.argv[2], 'utf8').trim().split('\n')
const cols = (line: string) => [...line.matchAll(/("([^"]*(?:""[^"]*)*)"|[^,]*)(,|$)/g)].map((m) => (m[2] ?? m[1]).replace(/""/g, '"'))
const head = cols(rows[0])
const at = (name: string) => head.indexOf(name)

// [iata, icao, name, city, lat, lon]
const out = rows
  .slice(1)
  .map(cols)
  .filter((c) => ['large_airport', 'medium_airport'].includes(c[at('type')]) && c[at('scheduled_service')] === 'yes' && c[at('iata_code')])
  .map((c) => [
    c[at('iata_code')],
    c[at('icao_code')] || c[at('gps_code')],
    c[at('name')],
    c[at('municipality')],
    +Number(c[at('latitude_deg')]).toFixed(4),
    +Number(c[at('longitude_deg')]).toFixed(4),
  ])

writeFileSync('src/web/airports.json', JSON.stringify(out))
console.log(`src/web/airports.json: ${out.length} airports`)
