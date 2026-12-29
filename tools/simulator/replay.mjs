import { mkdirSync, readFileSync, writeFileSync } from 'node:fs'
import { pathToFileURL } from 'node:url'
import { join, resolve } from 'node:path'
import { deflateSync } from 'node:zlib'
import { Player, WIDTH, HEIGHT, parseTrack } from './web/player.ts'
import { encodePng } from './web/png.ts'

const [input, output, modulePath] = process.argv.slice(2)
if (!input || !output) throw Error('Usage: node replay.mjs gestures.json new-output-folder [rodakos_simulator.mjs]')
const moduleUrl = modulePath
  ? pathToFileURL(resolve(modulePath))
  : new URL('../../site/public/simulator/rodakos_simulator.mjs', import.meta.url)
const { default: create } = await import(moduleUrl.href)
const track = parseTrack(readFileSync(input, 'utf8'))
const sim = new Player(await create(), track.theme)
mkdirSync(output)
mkdirSync(join(output, 'lcd'))
let bytes
for (let i = 0; i < track.frames.length; i++) {
  if (sim.frame(track, i) || !bytes) {
    bytes = encodePng(WIDTH, HEIGHT, sim.rgba, data => deflateSync(data, { level: 3 }))
  }
  writeFileSync(join(output, 'lcd', `scr_${String(i + 1).padStart(4, '0')}.png`), bytes)
}
writeFileSync(join(output, 'gestures.json'), sim.exportTrack(track))
console.log(`Rendered ${track.frames.length} LCD frames at ${track.fps} fps to ${output}`)
