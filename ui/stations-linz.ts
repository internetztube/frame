// Builds src/web/stations-linz.json for the station search: every stop of the Linz AG Linien with its lines, from
// their public timetable API (EFA). Run again when the lines change: node stations-linz.ts
import { writeFileSync } from 'node:fs'

const api = async (path: string) => {
  const r = await fetch(`https://www.linzag.at/static/${path}&outputFormat=rapidJSON`)
  if (!r.ok) throw new Error(`${path}: ${r.status}`)
  return r.json() as Promise<any>
}

const { transportations } = await api('XML_LINELIST_REQUEST?lineListSubnetwork=esg&lineReqType=1')
const stops = new Map<number, { name: string; lines: Set<string> }>()
const order: string[] = [] // trams first, as the API lists them
for (const t of transportations) {
  const line = t.disassembledName ?? t.number
  if (!/^N?\d+$/.test(line)) continue // SE: rail replacement, only now and then
  if (!order.includes(line)) order.push(line)
  for (const s of (await api(`XML_LINESTOP_REQUEST?line=${t.id}`)).locationSequence ?? []) {
    const id = Number(s.properties.stopId)
    const place: string = s.parent?.name ?? 'Linz/Donau'
    const bare = s.name.startsWith(place + ' ') ? s.name.slice(place.length + 1) : s.name
    const name = bare + (place === 'Linz/Donau' || bare.includes(place.split(' ')[0]) ? '' : ` (${place})`)
    if (!stops.has(id)) stops.set(id, { name, lines: new Set() })
    stops.get(id)!.lines.add(line)
  }
}

const out = [...stops]
  .map(([id, s]) => [id, s.name, [...s.lines].sort((a, b) => order.indexOf(a) - order.indexOf(b))])
  .sort((a, b) => String(a[1]).localeCompare(String(b[1]), 'de'))
writeFileSync('src/web/stations-linz.json', JSON.stringify(out))
console.log(`src/web/stations-linz.json: ${out.length} stops, ${order.length} lines`)
