import { FPS, HEIGHT, MAX_FRAME_INPUTS, OP, Player, THEMES, WIDTH, cameraExample, parseTrack, encodePng } from '~/lib/simulator'
import type { Factory, Input, Track } from '~/lib/simulator'
import { SMART_COLOR_SWATCHES } from './useRodakDemoOs'

interface Movie {
  track: Track
  replay: boolean
  files: Record<string, Uint8Array>
  pending: Input[]
  index: number
  elapsed: number
  lastFrame?: Uint8Array
  zip: typeof import('fflate')
}

export function useBigSmartSimulator() {
  const { withBase } = useSiteAssetUrl()
  const { firmwareTheme, lights } = useRodakDemoOs()
  const apps = shallowRef<Player['apps']>([])
  const active = shallowRef('home')
  const sleeping = shallowRef(false)
  const theme = shallowRef(firmwareTheme.value)
  const led = shallowRef(0)
  const running = shallowRef(false)
  const error = shallowRef<'load' | 'recording' | 'input' | null>(null)
  const mode = shallowRef<'idle' | 'starting' | 'recording' | 'replaying' | 'packing'>('idle')
  const progress = shallowRef(0)
  const duration = shallowRef(5)
  const result = shallowRef<{ archive: string, json: string, frames: number }>()
  const version = shallowRef('')
  let player: Player | undefined
  let movie: Movie | undefined
  let create: Factory | undefined
  let lastTrack: Track | undefined
  let canvas: HTMLCanvasElement
  let ctx: CanvasRenderingContext2D
  let data: ImageData
  let generation = 0
  let destroyed = false
  let syncing = false
  let lastLight = -1
  let orientation: Input = [0, 0, OP.orientation]
  let lastTime = 0
  let remainder = 0
  let redraw = false
  let loadedBuild = ''
  let nextCheck = 0

  const busy = computed(() => mode.value !== 'idle')
  const interactive = computed(() => running.value && (!busy.value || mode.value === 'recording'))

  function display() {
    if (!canvas) {
      canvas = document.createElement('canvas')
      canvas.width = WIDTH
      canvas.height = HEIGHT
      const context = canvas.getContext('2d', { alpha: false })
      if (!context) throw Error('Canvas unavailable')
      ctx = context
      data = ctx.createImageData(WIDTH, HEIGHT)
    }
    return canvas
  }

  function sync(sim: Player) {
    active.value = sim.active
    sleeping.value = sim.sleeping
    led.value = sim.led
    theme.value = sim.theme
    syncing = true
    firmwareTheme.value = theme.value
    const state = sim.lightState
    const lamp = lights.value[0]
    if (lamp && lastLight !== state) {
      const color = '#' + (state & 0xffffff).toString(16).padStart(6, '0').toUpperCase()
      Object.assign(lamp, {
        on: !!(state >>> 31), brightness: (state >>> 24) & 127, color,
        colorName: SMART_COLOR_SWATCHES.find(s => s.color === color)?.name ?? '自定义'
      })
      lastLight = state
    }
    syncing = false
  }

  function paint(sim: Player) {
    display()
    data.data.set(sim.rgba)
    ctx.putImageData(data, 0, 0)
  }

  function lampEvent(): Input {
    const lamp = lights.value[0]
    if (!lamp) return [0, -1, OP.led]
    return [Number.parseInt(lamp.color.slice(1), 16), lamp.on ? lamp.brightness : -lamp.brightness - 1, OP.led]
  }

  function install(sim: Player) {
    player = sim
    apps.value = sim.apps
    lastTime = remainder = 0
    lastLight = -1
    running.value = true
    error.value = null
    paint(sim)
    sync(sim)
    redraw = true
  }

  async function start(hot = false) {
    const id = hot ? generation : ++generation
    if (!hot) error.value = null
    try {
      const response = await fetch(withBase('simulator/version.json'), { cache: 'no-store' })
      if (!response.ok) throw Error('Simulator assets missing')
      const { build } = await response.json()
      if (!/^[a-f0-9]{64}$/.test(build)) throw Error('Invalid simulator manifest')
      if (destroyed || id !== generation || (hot && (build === loadedBuild || busy.value))) return
      const url = (name: string) => withBase('simulator/' + name + '?v=' + build.slice(0, 16))
      const factory: Factory = (await import(/* @vite-ignore */ url('rodakos_simulator.mjs'))).default
      const load = () => factory({ locateFile: url })
      const instance = await load()
      if (destroyed || id !== generation || (hot && busy.value)) return
      const sim = new Player(instance, THEMES.indexOf(firmwareTheme.value))
      sim.input(lampEvent())
      sim.input(orientation)
      if (hot) {
        const index = sim.apps.findIndex(app => app.id === active.value)
        if (index > 0) sim.input([index, 0, OP.launch])
        if (sleeping.value) sim.input([0, 0, OP.power])
        sim.step(50)
      }
      create = load
      loadedBuild = build
      version.value = build.slice(0, 8)
      install(sim)
    } catch (cause) {
      if (destroyed || id !== generation) return
      if (hot) {
        console.warn('Keeping the previous simulator until a build is available', cause)
        return
      }
      error.value = 'load'
      console.error('RodakOS simulator startup failed', cause)
    }
  }

  function send(op: number, x = 0, y = 0) {
    if (op === OP.orientation) orientation = [x, y, op]
    if (!player || !interactive.value) return
    const event: Input = [x, y, op]
    if (movie) {
      const queue = movie.pending
      const previous = queue.at(-1)
      if ((op === OP.down || op === OP.orientation) && previous?.[2] === op
        && queue.length > 1 && queue.at(-2)?.[2] === op) queue[queue.length - 1] = event
      // Leave room for a final up even if a burst of events fills the queue.
      else if (queue.length + movie.track.frames[movie.index]!.length
        < (op === OP.up ? MAX_FRAME_INPUTS : MAX_FRAME_INPUTS - 1)) queue.push(event)
      return
    }
    player.input(event)
  }

  watch(firmwareTheme, value => {
    if (!syncing && interactive.value) send(OP.theme, THEMES.indexOf(value))
  }, { flush: 'sync' })
  watch(() => lights.value[0], () => {
    if (!syncing && interactive.value) {
      const [color, brightness] = lampEvent()
      send(OP.led, color, brightness)
    }
  }, { deep: true, flush: 'sync' })

  function releaseResult() {
    if (!result.value) return
    URL.revokeObjectURL(result.value.archive)
    URL.revokeObjectURL(result.value.json)
    result.value = undefined
  }

  function fail(kind: 'recording' | 'input', cause: unknown) {
    player?.releaseTouch()
    movie = undefined
    mode.value = 'idle'
    error.value = kind
    console.warn('RodakOS LCD', kind, cause)
  }

  function finish(m: Movie, sim: Player) {
    const json = sim.exportTrack(m.track)
    m.files['gestures.json'] = m.zip.strToU8(json)
    const bytes = m.zip.zipSync(m.files, { level: 0 })
    const archiveBytes = new Uint8Array(bytes.byteLength)
    archiveBytes.set(bytes)
    releaseResult()
    result.value = {
      archive: URL.createObjectURL(new Blob([archiveBytes], { type: 'application/zip' })),
      json: URL.createObjectURL(new Blob([json], { type: 'application/json' })),
      frames: m.track.frames.length
    }
    lastTrack = m.track
    movie = undefined
    mode.value = 'idle'
  }

  async function begin(replay?: Track) {
    if (!create || !player || busy.value) return
    const id = ++generation
    player.releaseTouch()
    mode.value = 'starting'
    progress.value = 0
    try {
      const [module, zip] = await Promise.all([create(), import('fflate')])
      if (destroyed || id !== generation) return
      const initial = lampEvent()
      const sim = new Player(module, replay?.theme ?? THEMES.indexOf(player.theme))
      const track = replay ?? sim.record(duration.value)
      duration.value = track.frames.length / FPS
      if (!replay) track.frames[0]!.push(initial, orientation)
      install(sim)
      movie = { track, replay: !!replay, files: {}, pending: [], elapsed: 0, index: 0, zip }
      mode.value = replay ? 'replaying' : 'recording'
    } catch (cause) {
      if (id === generation) fail('recording', cause)
    }
  }

  async function importFile(file: File) {
    if (busy.value || !player) return
    try {
      if (file.size > 128 * 1024 * 1024) throw Error('Recording too large')
      let text: string
      if (/\.zip$/i.test(file.name)) {
        const { unzipSync, strFromU8 } = await import('fflate')
        const input = new Uint8Array(await file.arrayBuffer())
        const files = unzipSync(input, { filter: entry =>
          entry.name === 'gestures.json' && entry.originalSize <= 2000000 && entry.size <= 2000000
        })
        if (!files['gestures.json']) throw Error('Missing gestures')
        text = strFromU8(files['gestures.json'])
      } else {
        if (file.size > 2000000) throw Error('Recording too large')
        text = await file.text()
      }
      const track = parseTrack(text)
      if (!destroyed) await begin(track)
    } catch (cause) { fail('input', cause) }
  }

  function cancel() {
    ++generation
    player?.releaseTouch()
    movie = undefined
    mode.value = 'idle'
    progress.value = 0
  }

  function advance(m: Movie, sim: Player, elapsed: number) {
    m.elapsed += elapsed
    const last = m.track.frames.length
    const next = Math.min(last, 1 + Math.floor(m.elapsed * FPS / 1000), m.index + 4)
    let changed = false
    while (m.index < next) {
      if (!m.replay) m.track.frames[m.index]!.push(...m.pending.splice(0))
      const dirty = sim.frame(m.track, m.index++)
      if (dirty || !m.lastFrame) {
        m.lastFrame = encodePng(WIDTH, HEIGHT, sim.rgba, raw => m.zip.zlibSync(raw, { level: 2 }))
        changed = true
      }
      m.files[`lcd/scr_${String(m.index).padStart(4, '0')}.png`] = m.lastFrame
    }
    progress.value = m.index
    if (m.index === last && mode.value !== 'packing') {
      mode.value = 'packing'
      requestAnimationFrame(() => {
        if (movie !== m || destroyed) return
        try {
          finish(m, sim)
          sim.input(orientation)
        } catch (cause) { fail('recording', cause) }
      })
    }
    return changed
  }

  function tick(now: number) {
    const sim = player
    if (!sim) return false
    if (import.meta.dev && now >= nextCheck && !busy.value) {
      // build.py replaces version.json last. A recording stays on one build throughout.
      nextCheck = Infinity
      void start(true).finally(() => { nextCheck = performance.now() + 2500 })
    }
    const elapsed = lastTime ? Math.max(0, Math.min(150, now - lastTime)) : 0
    lastTime = now
    try {
      const dt = elapsed + remainder
      remainder = dt % 1
      const changed = movie ? advance(movie, sim, elapsed) : sim.step(Math.floor(dt))
      if (changed) paint(sim)
      // A simulated reboot runs inside sim_step, on the same clock and SD card.
      sync(sim)
      const dirty = changed || redraw
      redraw = false
      return dirty
    } catch (cause) {
      if (movie) fail('recording', cause)
      else {
        error.value = 'load'
        running.value = false
        player = undefined
        console.error('RodakOS simulator halted', cause)
      }
      return false
    }
  }

  onBeforeUnmount(() => {
    destroyed = true
    generation++
    movie = player = create = undefined
    releaseResult()
  })

  return {
    apps, active, sleeping, theme, led, mode, progress, duration, result, version, running, busy, interactive, error,
    start, display, send, tick, cancel, record: () => begin(), importFile, replay: () => begin(lastTrack),
    example: () => begin(parseTrack(JSON.stringify(cameraExample)))
  }
}
