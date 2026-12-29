export const WIDTH = 320
export const HEIGHT = 240
export const FPS = 30
export const MAX_FRAME_INPUTS = 128
export const THEMES = ['dark', 'light', 'blue', 'green'] as const
export type Theme = typeof THEMES[number]
export type Input = [x: number, y: number, op: number]
export const OP = {
  up: 0, down: 1, home: 2, theme: 3, back: 4, io10: 5, power: 6,
  launch: 7, lock: 8, orientation: 9, boot: 10, assistant: 11, led: 12
} as const

export interface Track {
  format: 'RodakOS-LCD/2'
  fps: 30
  theme: number
  apps: string[]
  frames: Input[][]
}

export interface Firmware {
  HEAPU8: Uint8Array
  UTF8ToString: (ptr: number) => string
  _sim_init: (theme: number) => number
  _sim_dispatch: (op: number, x: number, y: number) => number
  _sim_step: (ms: number) => number
  _sim_pixels: () => number
  _sim_current: () => number
  _sim_app_id: (i: number) => number
  _sim_app_title: (i: number) => number
  _sim_theme: () => number
  _sim_brightness: () => number
  _sim_light: () => number
  _sim_light_state: () => number
  _sim_sleeping: () => number
  _sim_reboot: () => number
}

export type Factory = (options?: { locateFile?: (name: string) => string }) => Promise<Firmware>
export const frameMs = (i: number) => Math.floor(1000 * (i + 1) / FPS) - Math.floor(1000 * i / FPS)

function validEvent(value: unknown, appCount: number, legacy: boolean): value is Input {
  if (!Array.isArray(value) || value.length !== 3 || !value.every(Number.isInteger)) return false
  const [x, y, op] = value
  if (legacy && op > OP.theme) return false
  switch (op) {
    case OP.up: case OP.down: return x >= 0 && x < WIDTH && y >= 0 && y < HEIGHT
    case OP.home: case OP.back: case OP.power: case OP.lock: case OP.assistant: return x === 0 && y === 0
    case OP.theme: return x >= 0 && x < THEMES.length && y === 0
    case OP.launch: return x >= 0 && x < appCount && y === 0
    case OP.io10: case OP.boot: return x >= 0 && x <= 2 && y === 0
    case OP.orientation: return Math.abs(x) <= 180 && Math.abs(y) <= 90
    case OP.led: return x >= 0 && x <= 0xffffff && y >= -101 && y <= 100
    default: return false
  }
}

export function parseTrack(text: string): Track {
  if (text.length > 2000000) throw Error('Recording too large')
  const data = JSON.parse(text)
  const legacy = data?.format === 'BigSmart-LCD/1'
  const apps = legacy ? [] : data?.apps
  if ((!legacy && data?.format !== 'RodakOS-LCD/2') || data.fps !== FPS
      || !Number.isInteger(data.theme) || !THEMES[data.theme as number]
      || !Array.isArray(apps) || apps.length > 128 || new Set(apps).size !== apps.length
      || apps.some(id => typeof id !== 'string' || !/^[a-z0-9_-]{1,64}$/.test(id))
      || !Array.isArray(data.frames) || ![150, 420, 480, 720].includes(data.frames.length)) {
    throw Error('Invalid RodakOS recording')
  }
  for (const row of data.frames) {
    if (!Array.isArray(row) || row.length > MAX_FRAME_INPUTS || !row.every(input => validEvent(input, apps.length, legacy))) {
      throw Error('Invalid LCD event')
    }
  }
  return { format: 'RodakOS-LCD/2', fps: FPS, theme: data.theme, apps, frames: data.frames }
}

export class Player {
  readonly apps: { id: string, title: string }[]
  readonly firmware: Firmware
  readonly rgba = new Uint8ClampedArray(WIDTH * HEIGHT * 4)
  // Rendered output for Blender. Regenerate it on replay, never trust a previous build's data.
  private cues: [frame: number, app: string, rgb: number][] = []
  private revision = -1
  private brightness = -1
  private pointer: number
  private pendingUp?: Input

  constructor(firmware: Firmware, theme = 0) {
    this.firmware = firmware
    const count = firmware._sim_init(theme)
    if (!count) throw Error('Cannot start PhoneSystem')
    this.apps = Array.from({ length: count }, (_, i) => ({
      id: firmware.UTF8ToString(firmware._sim_app_id(i)),
      title: firmware.UTF8ToString(firmware._sim_app_title(i))
    }))
    this.pointer = firmware._sim_pixels()
    this.step(0)
  }

  get active() { return this.apps[this.firmware._sim_current()]?.id || 'home' }
  get theme() { return THEMES[this.firmware._sim_theme()] || 'dark' }
  get sleeping() { return Boolean(this.firmware._sim_sleeping()) }
  get led() { return this.firmware._sim_light() }
  get lightState() { return this.firmware._sim_light_state() >>> 0 }
  get needsRestart() { return Boolean(this.firmware._sim_reboot()) }

  input([x, y, op]: Input) {
    const accepted = Boolean(this.firmware._sim_dispatch(op, x, y))
    if (op === OP.down) {
      if (accepted) this.pendingUp = [x, y, OP.up]
    } else if (op !== OP.orientation && op !== OP.led) {
      // sim_dispatch releases the screen before navigation and key commands.
      this.pendingUp = undefined
    }
    return accepted
  }

  releaseTouch() {
    const up = this.pendingUp
    if (up) this.input(up)
    return up
  }

  step(ms: number) {
    const revision = this.firmware._sim_step(ms)
    const brightness = this.firmware._sim_brightness()
    if (this.revision === revision && this.brightness === brightness) return false
    this.revision = revision
    this.brightness = brightness
    const out = this.rgba
    // HEAPU8 can change identity after the wasm heap grows.
    out.set(this.firmware.HEAPU8.subarray(this.pointer, this.pointer + out.length))
    if (brightness < 100) {
      const factor = brightness / 100
      for (let i = 0; i < out.length; i += 4) {
        out[i] = out[i]! * factor
        out[i + 1] = out[i + 1]! * factor
        out[i + 2] = out[i + 2]! * factor
      }
    }
    return true
  }

  record(seconds: number): Track {
    if (![5, 14, 16, 24].includes(seconds)) throw Error('Unsupported scene duration')
    return {
      format: 'RodakOS-LCD/2', fps: FPS, theme: THEMES.indexOf(this.theme),
      apps: this.apps.map(a => a.id), frames: Array.from({ length: seconds * FPS }, () => [])
    }
  }

  frame(track: Track, i: number) {
    if (i === 0) this.cues.length = 0
    for (const event of track.frames[i]!) {
      if (event[2] === OP.launch) {
        // A firmware update may reorder or trim the registry between recording and replay.
        const id = track.apps[event[0]]
        const index = this.apps.findIndex(app => app.id === id)
        if (index < 0) throw Error(`Missing recorded app: ${id}`)
        this.input([index, 0, OP.launch])
      } else this.input(event)
    }
    if (i === track.frames.length - 1) {
      // Close a held contact before rendering the last frame, also on old tracks
      // without an explicit release. A full imported row still replays identically.
      const up = this.releaseTouch()
      const row = track.frames[i]!
      if (up && row.length < MAX_FRAME_INPUTS) row.push(up)
    }
    const changed = this.step(frameMs(i))
    const previous = this.cues.at(-1)
    const app = this.active
    const led = this.led
    if (!previous || previous[1] !== app || previous[2] !== led) this.cues.push([i, app, led])
    return changed
  }

  exportTrack(track: Track) {
    return JSON.stringify({ ...track, cues: this.cues })
  }
}
