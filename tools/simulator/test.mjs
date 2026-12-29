import assert from 'node:assert/strict'
import { execFileSync } from 'node:child_process'
import { readFileSync } from 'node:fs'
import { deflateSync } from 'node:zlib'
import { pathToFileURL } from 'node:url'
import { resolve } from 'node:path'
import { Player, WIDTH, HEIGHT, OP, parseTrack } from './web/player.ts'
import { encodePng } from './web/png.ts'

const url = process.argv[2] ? pathToFileURL(resolve(process.argv[2])) :
  new URL('../../site/public/simulator/rodakos_simulator.mjs', import.meta.url)
const { default: create } = await import(url.href)
const sim = new Player(await create())
const expected = 'home settings photos camera clock calendar files gyro system music recorder assistant smart wol themes messages'.split(' ')
assert.deepEqual(sim.apps.map(a => a.id), expected)

function event(op, x = 0, y = 0, ms = 350) {
  assert.ok(sim.input([x, y, op]), `input ${op},${x},${y}`)
  sim.step(ms)
}
function tap(x, y) {
  event(OP.down, x, y, 80)
  event(OP.up, x, y)
}
const frames = new Set()
for (const [i, id] of expected.entries()) {
  event(OP.launch, i, 0, 500)
  assert.equal(sim.active, id)
  assert.ok(sim.rgba.some((byte, index) => (index & 3) !== 3 && byte > 100), id)
  frames.add(Buffer.from(sim.rgba).toString('base64'))
  event(OP.home)
  assert.equal(sim.active, 'home')
}
assert.equal(frames.size, expected.length)
console.log('All 16 production applications rendered and returned home.')

tap(46, 54)
assert.equal(sim.active, 'settings')
tap(28, 20)
assert.equal(sim.active, 'home')
tap(198, 56)
assert.equal(sim.active, 'camera')
tap(292, 120)
event(OP.boot)
tap(123, 54)
assert.equal(sim.active, 'photos')
sim.step(500)
const gallery = Buffer.from(sim.rgba)
tap(36, 74)
const photo = Buffer.from(sim.rgba)
assert.ok(Buffer.compare(photo, gallery) !== 0)
event(OP.home)
event(OP.io10, 1)
assert.equal(sim.active, 'smart')
tap(260, 60)
assert.ok(sim.lightState >>> 31)
assert.ok(sim.led)
event(OP.home)
event(OP.power)
assert.ok(sim.sleeping)
assert.ok(sim.rgba.every((b, i) => b === ((i & 3) === 3 ? 255 : 0)))
// Theme updates while sleeping must apply cleanly and stay dark until wake.
event(OP.theme, 2)
assert.equal(sim.firmware._sim_theme(), 2)
assert.ok(sim.rgba.every((b, i) => b === ((i & 3) === 3 ? 255 : 0)))
event(OP.power)
assert.equal(sim.theme, 'blue')
assert.ok(sim.rgba.some((byte, index) => (index & 3) !== 3 && byte > 100))
for (let theme = 0; theme < 4; ++theme) {
  event(OP.theme, theme)
  assert.equal(sim.firmware._sim_theme(), theme)
}

// Durations in frames, shared by the replay and native/WASM comparisons.
const resetSequence = [
  [3, OP.theme, 2, 0], [12, OP.launch, 1, 0],
  // Drag along the right margin to avoid the brightness and voice-light sliders.
  ...Array.from({ length: 6 }, () => [
    [1, OP.down, 300, 220], [1, OP.down, 300, 140], [1, OP.down, 300, 60], [8, OP.up, 300, 60]
  ]).flat(),
  [2, OP.down, 160, 214], [8, OP.up, 160, 214], // Factory reset
  [2, OP.down, 230, 198], [8, OP.up, 230, 198], // Continue
  [8, OP.io10, 1, 0], // The armed confirmation must consume a double-click.
  [10, OP.io10, 2, 0]
]

function resetTrack(player) {
  const track = player.record(5)
  let frame = 0
  for (const [wait, op, x, y] of resetSequence) {
    track.frames[frame].push([x, y, op])
    frame += wait
  }
  return track
}
{
  // On the phone that took the photo, compare the gallery, photo and recording list across boots.
  event(OP.theme, 0)
  event(OP.launch, 10)
  tap(292, 19)
  const empty = Buffer.from(sim.rgba)
  event(OP.home)
  event(OP.launch, 10)
  tap(160, 198)
  sim.step(500)
  tap(160, 198)
  tap(292, 19)
  const recordings = Buffer.from(sim.rgba)
  assert.ok(Buffer.compare(recordings, empty) !== 0)
  event(OP.home)
  for (let pass = 0; pass < 2; ++pass) {
    event(OP.led, 0x42dc78, 90)
    assert.ok(sim.led)
    const reset = resetTrack(sim)
    const hold = reset.frames.findIndex(row => row.some(([x, , op]) => op === OP.io10 && x === 2))
    for (const i of reset.frames.keys()) {
      sim.frame(reset, i)
      if (i === hold - 1) {
        assert.equal(sim.active, 'settings')
        assert.equal(sim.needsRestart, false)
      }
      if (i === hold + 1) assert.equal(sim.needsRestart, true)
    }
    assert.equal(sim.needsRestart, false)
    assert.equal(sim.active, 'home')
    assert.equal(sim.theme, 'dark')
    assert.equal(sim.led, 0)
    tap(123, 54)
    assert.equal(sim.active, 'photos')
    sim.step(500)
    assert.equal(Buffer.compare(Buffer.from(sim.rgba.buffer), gallery), 0, 'SD card gallery after reboot')
    tap(36, 74)
    assert.equal(Buffer.compare(Buffer.from(sim.rgba.buffer), photo), 0, 'captured photo after reboot')
    event(OP.boot)
    event(OP.launch, 10)
    tap(292, 19)
    assert.equal(Buffer.compare(Buffer.from(sim.rgba.buffer), recordings), 0, 'recording list after reboot')
    // Static SD probe slots must still reap and deliver capacity updates across in-place reboots.
    assert.ok(sim.input([6, 0, OP.launch]))
    sim.step(10)
    const filesPending = Buffer.from(sim.rgba)
    sim.step(40)
    assert.ok(Buffer.compare(Buffer.from(sim.rgba.buffer), filesPending) !== 0, 'SD capacity probe after reboot')
    event(OP.home)
  }
  const replay = new Player(await create())
  const reset = resetTrack(replay)
  reset.frames[125].push([3, 0, OP.launch])
  for (const i of reset.frames.keys()) replay.frame(reset, i)
  assert.deepEqual(JSON.parse(replay.exportTrack(reset)).cues.map(cue => cue[1]),
    ['home', 'settings', 'home', 'camera'])
  assert.equal(replay.theme, 'dark')
  assert.equal(replay.active, 'camera')
  console.log('Factory reset cleared settings, kept photos and recordings, and resumed the same timeline.')
}
const track = sim.record(5)
track.frames[5].push([46, 55, OP.down])
track.frames[9].push([46, 55, OP.up])
track.frames[33].push([0, 0, OP.home])
track.frames[56].push([11, 0, OP.launch])
track.frames[58].push([0, 0, OP.assistant])
track.frames[108].push([0, 0, OP.home])
const parsed = parseTrack(JSON.stringify(track))
const a = new Player(await create(), parsed.theme)
const b = new Player(await create(), parsed.theme)
for (let i = 0; i < parsed.frames.length; i++) {
  a.frame(track, i)
  b.frame(parsed, i)
  if (i === 15) assert.equal(a.active, 'settings')
  if (i === 80) assert.equal(a.active, 'assistant')
  assert.equal(Buffer.compare(Buffer.from(a.rgba.buffer), Buffer.from(b.rgba.buffer)), 0, `Frame ${i + 1}`)
}
assert.equal(a.active, 'home')
const recorded = JSON.parse(a.exportTrack(track))
assert.ok(recorded.cues.some(([, app]) => app === 'assistant'))
assert.deepEqual(parseTrack(JSON.stringify(recorded)), track)
const png = encodePng(WIDTH, HEIGHT, a.rgba, deflateSync)
assert.ok(png.length > 1000 && png[0] === 137)
const legacy = { ...sim.record(5), format: 'BigSmart-LCD/1' }
legacy.frames[0].push([277, 124, 1])
assert.equal(parseTrack(JSON.stringify(legacy)).frames[0][0][0], 277)
legacy.frames[0].push([320, 124, 1])
assert.throws(() => parseTrack(JSON.stringify(legacy)))
assert.throws(() => parseTrack(JSON.stringify({ ...track, fps: 60 })))
console.log('Touch, camera, physical buttons, LED, power, themes, legacy import and 150-frame replay passed.')

{
  const held = new Player(await create())
  const track = held.record(5)
  track.frames[143].push([46, 54, OP.down])
  track.frames[149].push([15, 2, OP.orientation])
  const old = JSON.stringify({ ...track, format: 'BigSmart-LCD/1',
    frames: track.frames.map(row => row.filter(event => event[2] <= OP.theme))
  })
  for (const i of track.frames.keys()) held.frame(track, i)
  const exported = parseTrack(held.exportTrack(track))
  assert.deepEqual(exported.frames.at(-1).at(-1), [46, 54, OP.up])
  held.step(350)
  assert.equal(held.active, 'settings')
  const replay = new Player(await create())
  // Exercise the old missing-up format, a full last row, and a fixed export.
  const full = parseTrack(JSON.stringify(exported))
  full.frames[149] = Array.from({ length: 128 }, () => [0, 0, OP.orientation])
  for (const input of [parseTrack(old), full, exported]) {
    for (const i of input.frames.keys()) replay.frame(input, i)
    replay.step(350)
    assert.equal(replay.active, 'settings')
    assert.equal(replay.releaseTouch(), undefined)
    assert.doesNotThrow(() => parseTrack(replay.exportTrack(input)))
    replay.input([28, 20, OP.down])
    replay.step(80)
    replay.input([28, 20, OP.up])
    replay.step(350)
    assert.equal(replay.active, 'home', 'first tap after a held final touch')
  }
  replay.input([198, 56, OP.down])
  replay.step(80)
  assert.deepEqual(replay.releaseTouch(), [198, 56, OP.up])
  assert.equal(replay.releaseTouch(), undefined)
  replay.step(350)
  assert.equal(replay.active, 'camera')
  console.log('Held final touches released on capture, replay, legacy imports and cancellation.')
}

const example = parseTrack(readFileSync(new URL('./examples/camera-gallery.json', import.meta.url), 'utf8'))
const camera = new Player(await create(), example.theme)
for (const i of example.frames.keys()) camera.frame(example, i)
const timeline = JSON.parse(camera.exportTrack(example)).cues
assert.deepEqual(timeline.map(cue => cue[1]), ['home', 'camera', 'home', 'photos'])
assert.ok(timeline.every(cue => cue[2] > 0))

const vertical = parseTrack(readFileSync(new URL('./examples/vertical-24s.json', import.meta.url), 'utf8'))
const spot = new Player(await create(), vertical.theme)
for (const i of vertical.frames.keys()) spot.frame(vertical, i)
const cues = JSON.parse(spot.exportTrack(vertical)).cues
assert.deepEqual([...new Set(cues.map(cue => cue[1]))], ['home', 'assistant', 'smart', 'clock'])
assert.ok(cues.some(([, app, color]) => app === 'smart' && color === 0x42dc78))
assert.equal(spot.active, 'home')
assert.equal(spot.theme, 'blue')
console.log('Camera and 24-second promo tracks replayed with their app and LED changes.')

if (process.argv[3]) {
  const reference = new Player(await create())
  // ms, op, x, y. Compare the same LVGL flush before applying the browser's backlight.
  const steps = expected.flatMap((_, i) => [[500, OP.launch, i, 0], [300, OP.home, 0, 0]])
  steps.push([80, OP.down, 198, 54], [350, OP.up, 198, 54],
    [80, OP.down, 292, 121], [350, OP.up, 292, 121], [250, OP.boot, 0, 0],
    [60, OP.down, 121, 54], [480, OP.up, 121, 54], [250, OP.home, 0, 0],
    [300, OP.theme, 2, 0], [260, OP.io10, 1, 0], [360, OP.home, 0, 0])
  steps.push(...resetSequence.map(([wait, op, x, y]) => [Math.floor(wait * 1000 / 30), op, x, y]),
    [400, OP.launch, 2, 0], [80, OP.down, 36, 74], [350, OP.up, 36, 74], [300, OP.boot, 0, 0],
    [10, OP.launch, 6, 0])
  const size = WIDTH * HEIGHT * 4
  const bytes = execFileSync(resolve(process.argv[3]), ['--pipe'], {
    input: steps.map(row => row.join(' ')).join('\n') + '\n',
    maxBuffer: (size + 160) * steps.length, timeout: 60000
  })
  let offset = 0
  for (const [i, [ms, op, x, y]] of steps.entries()) {
    reference.input([x, y, op])
    reference.step(ms)
    const end = bytes.indexOf(10, offset)
    const wasm = reference.firmware
    const ptr = wasm._sim_pixels()
    assert.equal(bytes.toString('utf8', offset, end),
      `${reference.active} ${wasm._sim_theme()} ${wasm._sim_brightness()}`)
    offset = end + 1
    const actual = wasm.HEAPU8.subarray(ptr, ptr + size)
    assert.equal(Buffer.compare(bytes.subarray(offset, offset + size), actual), 0,
      `Native/WASM pixel mismatch at step ${i} (${reference.active})`)
    offset += size
  }
  assert.equal(bytes.length, offset)
  console.log(`All ${steps.length} native and WASM display buffers match byte for byte.`)
}
