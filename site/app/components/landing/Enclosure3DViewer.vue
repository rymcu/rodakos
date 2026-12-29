<script setup lang="ts">
import { HEIGHT, OP, THEMES, WIDTH } from '~/lib/simulator'
import type { Finish, Part, View, createBigSmart } from '~/lib/bigSmartScene'
import type { Target } from '~/lib/bigSmartInput'
import { createBoardKey } from '~/lib/bigSmartKeys'

const props = defineProps<{ standalone?: boolean }>()
const { locale } = useLandingCopy()
const { withBase } = useSiteAssetUrl()
const en = computed(() => locale.value === 'en')
const t = (zh: string, english: string) => en.value ? english : zh
const sim = useBigSmartSimulator()
const boardKeys = {
  boot: createBoardKey(gesture => sim.send(OP.boot, gesture)),
  io10: createBoardKey(gesture => sim.send(OP.io10, gesture))
}

function resetKeys() {
  boardKeys.boot.reset()
  boardKeys.io10.reset()
}

const { active, apps, interactive, running, busy, sleeping, mode, progress, result, duration, error } = sim
const canvasHost = useTemplateRef<HTMLDivElement>('canvasHost')
const fileInput = useTemplateRef<HTMLInputElement>('fileInput')
const fullscreenButton = useTemplateRef<HTMLButtonElement>('fullscreenButton')
const view = shallowRef<View>('docked')
const detail = shallowRef<Part>()
const finish = shallowRef<Finish>('orange')
const exploded = shallowRef(0)
const full = shallowRef(false)
const panel = shallowRef<'play' | 'parts' | 'capture'>('play')
const hover = shallowRef<Target>()
const modelState = shallowRef<'loading' | 'ready' | 'fallback'>('loading')

const views = computed(() => [
  ['docked', t('底座', 'Stand'), 'i-lucide-box'],
  ['front', t('正面', 'Front'), 'i-lucide-monitor'],
  ['left', t('接口', 'Ports'), 'i-lucide-usb'],
  ['rear', t('背面', 'Rear'), 'i-lucide-camera'],
  ['open', t('开盖', 'Inside'), 'i-lucide-cpu'],
  ['exploded', t('爆炸', 'Explode'), 'i-lucide-layers']
] as const)
const finishes = computed(() => [
  ['orange', '#fc6930', t('原版橙', 'Original orange')],
  ['graphite', '#475569', t('石墨灰', 'Graphite')],
  ['ceramic', '#dce2eb', t('陶瓷白', 'Ceramic')],
  ['blue', '#356cf0', t('信号蓝', 'Blue')]
] as const)
const components = computed(() => [
  ['board', t('主板', 'Main board'), 'ESP32-S3-WROOM-1'],
  ['keys', t('按键板', 'Keypad'), t('双麦克风 · 三按键 · RGB', 'Dual microphones · 3 keys · RGB')],
  ['camera', t('摄像头', 'Camera'), 'GC0308'],
  ['battery', t('电池', 'Battery'), '104050'],
  ['speaker', t('喇叭', 'Speaker'), '3525']
] as const)
const currentPart = computed(() => components.value.find(p => p[0] === detail.value))
const title = computed(() => {
  if (sleeping.value) return t('已息屏', 'Display off')
  return apps.value.find(app => app.id === active.value)?.title ?? 'BigSmart'
})
const tabs = computed(() => [
  ['play', t('操作', 'Use'), 'i-lucide-pointer'],
  ['parts', t('内部零件', 'Parts'), 'i-lucide-layers-3'],
  ['capture', t('录制与重放', 'Record'), 'i-lucide-clapperboard']
] as const)
const themes = computed(() => [t('深色', 'Dark'), t('浅色', 'Light'), t('蓝色', 'Blue'), t('绿色', 'Green')])
const io10Hint = computed(() => t('IO10 · 单击控制中心，双击智能家居，按住 2 秒锁屏',
  'IO10 · Tap for controls, double-tap for Smart, hold 2 s to lock'))
const hint = computed(() => {
  switch (hover.value) {
    case 'boot': return t('BOOT · 返回桌面', 'BOOT · Home')
    case 'io10': return io10Hint.value
    case 'power': return t('电源 · 模拟息屏或唤醒', 'Power · Sleep or wake')
    case 'display': return t('点击、滑动或长按屏幕', 'Tap, swipe or hold the display')
  }
  if (currentPart.value) return t('拖动旋转零件 · 滚轮或双指缩放', 'Drag to orbit · Scroll or pinch to zoom')
  if (view.value === 'exploded' || view.value === 'open') {
    return t('旋转查看内部 · 点击零件或下方名称放大', 'Orbit or tap a component to inspect it')
  }
  if (view.value === 'screen') return t('下拉控制中心 · 左滑翻页', 'Swipe down for controls · Swipe left for apps')
  return t('拖动机身旋转 · 直接操作屏幕', 'Drag case to orbit · Touch the LCD')
})

let viewer: Awaited<ReturnType<typeof createBigSmart>> | undefined
let observer: IntersectionObserver | undefined
let visible = false
let started = false
let disposed = false
let animation = 0
let previous = 0
let previousOverflow = ''
let fallbackAbort: AbortController | undefined
let resetFallbackInput: (() => void) | undefined

function resetAllInput() {
  resetKeys()
  viewer?.resetInput()
  resetFallbackInput?.()
}

watch(mode, (next, prev) => {
  if (next === 'starting' || next === 'packing' || (prev !== 'idle' && next === 'idle')) {
    resetAllInput()
  }
}, { flush: 'sync' })

watch(sleeping, resetAllInput, { flush: 'sync' })
watch(interactive, ok => { if (!ok) resetAllInput() }, { flush: 'sync' })

function setView(next: View) {
  resetKeys()
  view.value = next
  detail.value = undefined
  exploded.value = next === 'exploded' ? 100 : 0
  if (!busy.value) {
    if (next === 'exploded' || next === 'open') panel.value = 'parts'
    else if (panel.value === 'parts') panel.value = 'play'
  }
  viewer?.view(next)
}

function inspect(id: Part) {
  if (detail.value === id) { setView(view.value); return }
  detail.value = id
  viewer?.view(view.value, id)
}

function slide(event: Event) {
  const amount = (event.target as HTMLInputElement).valueAsNumber
  exploded.value = amount
  detail.value = undefined
  view.value = amount ? 'exploded' : 'open'
  viewer?.view(view.value, undefined, amount)
}

function setPanel(next: typeof panel.value) {
  if (next === 'parts') setView('exploded')
  if (next !== 'parts' && (view.value !== 'front' && view.value !== 'screen')) setView('front')
  panel.value = next
}

function color(id: Finish) {
  finish.value = id
  viewer?.finish(id)
}

function launch(event: Event) {
  if (view.value !== 'front' && view.value !== 'screen') setView('front')
  const index = (event.target as HTMLSelectElement).selectedIndex
  sim.send(index === 0 ? OP.home : OP.launch, index)
}

function handleFile(event: Event) {
  const field = event.target as HTMLInputElement
  const file = field.files?.[0]
  field.value = ''
  if (file) void sim.importFile(file)
}

function escape(event: KeyboardEvent) {
  if (event.key === 'Escape' && full.value) full.value = false
}

watch(full, open => {
  if (open) {
    previousOverflow = document.body.style.overflow
    document.body.style.overflow = 'hidden'
  } else document.body.style.overflow = previousOverflow
  nextTick(() => { viewer?.resize(); fullscreenButton.value?.focus({ preventScroll: true }) })
})

function draw(time: number) {
  if (disposed || !visible) return
  const updated = sim.tick(time)
  viewer?.draw(updated, sim.led.value, time - previous)
  previous = time
  animation = requestAnimationFrame(draw)
}

function useFlatDisplay() {
  const host = canvasHost.value
  if (!host || disposed) return
  viewer?.dispose()
  viewer = undefined
  hover.value = detail.value = undefined
  view.value = 'front'
  exploded.value = 0
  panel.value = 'play'
  modelState.value = 'fallback'
  const display = sim.display()
  host.style.containerType = 'size'
  display.style.cssText = 'touch-action:none;width:min(94cqw, calc(92cqh * 4 / 3));height:auto;aspect-ratio:4/3;'
  host.replaceChildren(display)
  fallbackAbort = new AbortController()
  const options = { signal: fallbackAbort.signal }
  let capturedPointer: number | undefined
  let lastX = 0
  let lastY = 0
  resetFallbackInput = () => {
    if (capturedPointer === undefined) return
    const id = capturedPointer
    capturedPointer = undefined
    if (display.hasPointerCapture(id)) display.releasePointerCapture(id)
    sim.send(OP.up, lastX, lastY)
  }
  function pointer(event: PointerEvent) {
    if (!event.isPrimary) return
    if (event.type === 'pointerdown') {
      if (event.button !== 0 || !interactive.value) return
      display.setPointerCapture(event.pointerId)
      capturedPointer = event.pointerId
    }
    if (capturedPointer !== event.pointerId) return
    const b = display.getBoundingClientRect()
    if (b.width > 0 && b.height > 0) {
      lastX = Math.min(WIDTH - 1, Math.max(0, Math.floor((event.clientX - b.left) * WIDTH / b.width)))
      lastY = Math.min(HEIGHT - 1, Math.max(0, Math.floor((event.clientY - b.top) * HEIGHT / b.height)))
    }
    const up = event.type === 'pointerup' || event.type === 'pointercancel' || event.type === 'lostpointercapture'
    if (up) capturedPointer = undefined
    sim.send(up ? OP.up : OP.down, lastX, lastY)
  }
  for (const event of ['pointerdown', 'pointermove', 'pointerup', 'pointercancel', 'lostpointercapture'] as const) {
    display.addEventListener(event, pointer, options)
  }
  window.addEventListener('blur', resetFallbackInput, options)
}

async function loadModel() {
  const host = canvasHost.value
  if (!host) return
  modelState.value = 'loading'
  resetKeys()
  resetFallbackInput?.()
  resetFallbackInput = undefined
  fallbackAbort?.abort()
  host.style.removeProperty('container-type')
  sim.display().remove()
  try {
    const { createBigSmart } = await import('~/lib/bigSmartScene')
    if (disposed) return
    const model = await createBigSmart(host, sim.display(), withBase('hardware/bigsmart-v6.glb'), {
      send: sim.send,
      boardKeys,
      inspect,
      enabled: () => interactive.value,
      hover: hit => { hover.value = hit },
      attitude: (x, y) => sim.send(OP.orientation, x, y),
      lost: useFlatDisplay
    })
    if (disposed) { model.dispose(); return }
    viewer = model
    viewer.view(view.value, detail.value, exploded.value)
    viewer.finish(finish.value)
    viewer.draw(true, sim.led.value, 0)
    requestAnimationFrame(() => {
      if (!disposed && viewer === model) modelState.value = 'ready'
    })
  } catch (cause) {
    console.warn('BigSmart 3D', cause)
    useFlatDisplay()
  }
}

onMounted(() => {
  window.addEventListener('keydown', escape)
  window.addEventListener('blur', resetKeys)
  observer = new IntersectionObserver(([entry]) => {
    visible = entry?.isIntersecting ?? false
    cancelAnimationFrame(animation)
    if (!visible) return
    if (!started) {
      started = true
      void sim.start()
      void loadModel()
    }
    previous = performance.now()
    animation = requestAnimationFrame(draw)
  }, { rootMargin: '160px' })
  if (canvasHost.value) observer.observe(canvasHost.value)
})

onBeforeUnmount(() => {
  disposed = true
  window.removeEventListener('keydown', escape)
  window.removeEventListener('blur', resetKeys)
  resetKeys()
  if (full.value) document.body.style.overflow = previousOverflow
  observer?.disconnect()
  fallbackAbort?.abort()
  cancelAnimationFrame(animation)
  viewer?.dispose()
})
</script>

<template>
  <div class="relative">
    <div v-if="full" class="h-[590px]" />
    <Teleport to="body" :disabled="!full">
      <div v-if="full" class="fixed inset-0 z-[100] bg-black/70 backdrop-blur-sm" @click="full = false" />
      <section
        class="device flex flex-col overflow-hidden rounded-2xl border border-default bg-default text-default"
        :class="full ? 'fixed inset-1.5 z-[101] sm:inset-4' : 'shadow-lg shadow-black/5'"
        :aria-label="t('BigSmart 交互模拟器', 'Interactive BigSmart simulator')"
        data-testid="bigsmart-viewer"
        :data-state="modelState"
        :data-app="active"
        :data-theme="sim.theme.value"
        :data-led="sim.led.value"
        :data-view="detail || view"
        :data-build="sim.version.value"
        :data-capture="mode"
      >
        <div class="flex shrink-0 items-center justify-between gap-1 border-b border-default px-3 py-2">
          <div class="flex min-w-0 items-center gap-2 text-xs">
            <span class="size-1.5 shrink-0 rounded-full"
              :class="running && !sleeping ? 'bg-emerald-400 ring-4 ring-emerald-400/10' : 'bg-muted'" />
            <span class="font-mono font-medium tracking-wider text-highlighted" :title="sim.version.value">LVGL</span>
            <span class="text-dimmed">/</span>
            <span class="truncate text-toned">{{ title }}</span>
          </div>
          <div class="flex shrink-0 items-center gap-2">
            <div v-if="modelState === 'ready'" class="flex items-center">
              <button
                v-for="[id, dot, label] in finishes"
                :key="id"
                type="button"
                class="grid size-6 cursor-pointer place-items-center rounded-full"
                :aria-label="label"
                :title="label"
                :aria-pressed="finish === id"
                @click="color(id)"
              >
                <span class="size-3.5 rounded-full border border-black/10"
                  :class="finish === id && 'ring-1 ring-primary ring-offset-2 ring-offset-default'"
                  :style="{ backgroundColor: dot }" />
              </button>
            </div>
            <button
              ref="fullscreenButton"
              type="button"
              class="grid size-7 cursor-pointer place-items-center rounded-md text-toned hover:bg-elevated"
              :aria-label="full ? t('退出全屏', 'Exit full screen') : t('全屏查看', 'Full screen')"
              :aria-pressed="full"
              data-testid="viewer-fullscreen"
              @click="full = !full"
            >
              <UIcon :name="full ? 'i-lucide-minimize' : 'i-lucide-maximize'" class="size-4" />
            </button>
          </div>
        </div>

        <div class="stage relative flex flex-col" :class="full ? 'min-h-0 flex-1' : props.standalone ? 'stage-large' : 'stage-card'">
          <div
            ref="canvasHost"
            data-testid="device-viewport"
            class="absolute inset-x-0 top-0 bottom-7 flex items-center justify-center"
            :class="hover ? 'cursor-pointer' : 'cursor-grab active:cursor-grabbing'"
          />
          <div
            v-if="modelState === 'loading' || (!running && error !== 'load')"
            class="pointer-events-none absolute inset-0 grid place-content-center justify-items-center gap-2 text-xs text-muted"
          >
            <UIcon name="i-lucide-loader-circle" class="size-5 animate-spin text-primary" />
            {{ modelState === 'loading' ? t('加载装配体', 'Loading assembly') : t('启动 RodakOS', 'Starting RodakOS') }}
          </div>
          <div v-if="running && modelState !== 'loading'"
            class="pointer-events-none absolute inset-x-2 bottom-2 truncate text-center text-[11px] text-muted">
            {{ modelState === 'ready' ? hint : t('当前为二维屏幕', 'LCD view') }}
          </div>
          <UButton v-if="running && modelState === 'ready' && panel !== 'parts'"
            class="absolute top-2 right-2 rounded-lg bg-default/80 backdrop-blur-sm"
            data-testid="zoom-lcd"
            :icon="view === 'screen' ? 'i-lucide-zoom-out' : 'i-lucide-scan'"
            :label="view === 'screen' ? undefined : t('放大屏幕', 'Zoom LCD')"
            :aria-label="view === 'screen' ? t('查看整机', 'Show case') : t('放大屏幕', 'Zoom display')"
            :title="view === 'screen' ? t('查看整机', 'Show case') : t('放大屏幕', 'Zoom display')"
            color="neutral" variant="outline" size="sm"
            @click="setView(view === 'screen' ? 'front' : 'screen')"
          />
          <div v-if="busy" class="pointer-events-none absolute top-2 left-2 flex items-center gap-2 rounded-lg border border-default bg-default/90 px-2 py-1 font-mono text-[11px]">
            <span class="size-2 rounded-full" :class="mode === 'recording' ? 'bg-red-500' : 'bg-primary'" />
            {{ mode === 'recording' ? 'REC' : mode === 'replaying' ? 'PLAY' : 'LCD' }}
            {{ progress }} / {{ duration * 30 }}
          </div>
          <div v-if="error === 'load'" class="absolute inset-x-4 bottom-3 flex items-center justify-center gap-2 rounded-lg bg-default/95 p-2 text-xs">
            {{ t('模拟器未能启动', 'Simulator unavailable') }}
            <UButton size="xs" variant="soft" @click="sim.start()">{{ t('重试', 'Retry') }}</UButton>
          </div>
        </div>

        <div v-if="modelState === 'ready'" class="flex shrink-0 items-center justify-evenly gap-0.5 border-y border-default bg-elevated/50 px-1 py-1.5">
          <UButton
            v-for="[id, label, icon] in views"
            :key="id"
            :icon="icon"
            :data-view-id="id"
            :aria-pressed="view === id && !detail"
            :color="view === id && !detail ? 'primary' : 'neutral'"
            :variant="view === id && !detail ? 'soft' : 'ghost'"
            size="xs"
            :disabled="busy && (id === 'exploded' || id === 'open')"
            class="view-btn justify-center whitespace-nowrap"
            @click="setView(id)"
          >{{ label }}</UButton>
        </div>
        <div v-else-if="modelState === 'fallback'" class="flex shrink-0 items-center justify-center gap-2 border-y border-default p-1 text-xs text-muted">
          {{ t('3D 暂不可用', '3D unavailable') }}
          <UButton size="xs" variant="ghost" icon="i-lucide-rotate-cw" @click="loadModel">
            {{ t('重试', 'Retry') }}
          </UButton>
        </div>

        <div class="shrink-0 space-y-2.5 p-3">
          <div class="flex items-center justify-between gap-1">
            <div class="flex gap-1">
              <button v-for="[id, label, icon] in tabs" :key="id" type="button"
                class="flex cursor-pointer items-center gap-1 border-b-2 px-1.5 pb-1.5 text-xs font-medium whitespace-nowrap transition-colors disabled:cursor-default disabled:opacity-50"
                :class="panel === id ? 'border-primary text-primary' : 'border-transparent text-muted hover:text-highlighted'"
                :aria-pressed="panel === id" :data-panel="id"
                :disabled="(busy && panel !== id) || (id === 'parts' && modelState !== 'ready')"
                @click="setPanel(id)">
                <UIcon :name="icon" class="size-3.5" />{{ label }}
              </button>
            </div>
            <NuxtLink v-if="!full && !props.standalone" to="/simulator"
              class="flex items-center gap-1 pb-1 text-xs text-muted hover:text-primary"
              :aria-label="t('打开模拟器', 'Open simulator')">
              <span class="wide">{{ t('独立打开', 'Open') }}</span>
              <UIcon name="i-lucide-arrow-up-right" class="size-4" />
            </NuxtLink>
            <span v-else class="wide pb-1 font-mono text-[10px] text-muted">320 × 240</span>
          </div>

          <template v-if="panel === 'parts'">
            <div class="flex flex-wrap items-center justify-between gap-1">
              <UButton
                v-for="[id, label] in components" :key="id" size="xs" :data-part="id"
                :aria-pressed="detail === id"
                :variant="detail === id ? 'soft' : 'outline'"
                :color="detail === id ? 'primary' : 'neutral'"
                class="grow justify-center whitespace-nowrap"
                @click="inspect(id)"
              >{{ label }}</UButton>
            </div>
            <div v-if="currentPart" class="flex items-center justify-between gap-2 text-xs">
              <span class="truncate text-muted">{{ currentPart[2] }}</span>
              <UButton size="xs" variant="link" icon="i-lucide-layers" @click="setView(view)">
                {{ t('返回装配体', 'Assembly') }}
              </UButton>
            </div>
            <label v-else class="flex h-6 items-center gap-3 text-xs text-muted">
              {{ t('爆炸分解', 'Explode') }}
              <input type="range" min="0" max="100" :value="exploded" step="1"
                class="h-1.5 min-w-0 flex-1 cursor-pointer accent-sky-500"
                :aria-label="t('爆炸分解', 'Explode assembly')" @input="slide">
              <span class="w-9 text-right font-mono tabular-nums text-primary">{{ exploded }}%</span>
            </label>
          </template>

          <template v-else>
            <div class="sim-controls flex flex-wrap items-center gap-1.5">
              <select
                :value="active" class="sim-select min-w-22 flex-1" :disabled="!interactive || sleeping"
                :aria-label="t('打开应用', 'Open app')" data-testid="app-select" @change="launch"
              >
                <option v-for="app in apps" :key="app.id" :value="app.id">{{ app.title }}</option>
              </select>
              <UButton icon="i-lucide-arrow-left" color="neutral" variant="outline" size="sm"
                :aria-label="t('返回', 'Back')" :title="t('返回', 'Back')" :disabled="!interactive || sleeping"
                data-testid="sim-back" @click="sim.send(OP.back)" />
              <UButton icon="i-lucide-house" color="neutral" variant="outline" size="sm"
                :aria-label="t('桌面', 'Home')" :title="t('桌面', 'Home')" :disabled="!interactive || sleeping"
                data-testid="sim-home" @click="sim.send(OP.home)" />
              <UButton v-if="modelState === 'fallback'" color="neutral" variant="outline" size="sm"
                :aria-label="t('BOOT 键', 'BOOT key')" :title="t('BOOT 键', 'BOOT key')" :disabled="!interactive || sleeping"
                data-testid="sim-boot" class="touch-none select-none" v-bind="boardKeys.boot.button"
                @contextmenu.prevent>BOOT</UButton>
              <UButton icon="i-lucide-sliders-horizontal" color="neutral" variant="outline" size="sm"
                :label="modelState === 'fallback' ? 'IO10' : undefined"
                :aria-label="io10Hint" :title="io10Hint" :disabled="!interactive || sleeping"
                data-testid="sim-io10" class="touch-none select-none" v-bind="boardKeys.io10.button"
                @contextmenu.prevent />
              <UButton icon="i-lucide-power" :color="sleeping ? 'primary' : 'neutral'" size="sm" variant="outline"
                :aria-label="t('模拟电源键', 'Power')" :title="t('模拟电源键', 'Power')" :disabled="!interactive"
                data-testid="sim-power" @click="sim.send(OP.power)" />
              <select class="sim-select" :value="sim.theme.value" :disabled="!interactive || sleeping"
                :aria-label="t('屏幕主题', 'Theme')" data-testid="theme-select"
                @change="sim.send(OP.theme, ($event.target as HTMLSelectElement).selectedIndex)">
                <option v-for="(id, i) of THEMES" :key="id" :value="id">{{ themes[i] }}</option>
              </select>
            </div>
            <div v-if="panel === 'play' || active === 'assistant'" class="flex min-h-6 items-center justify-between gap-2 text-[11px] text-muted">
              <span>{{ t('本地模拟 · 硬件与云端使用示例数据', 'Local preview · Simulated hardware and cloud') }}</span>
              <UButton v-if="active === 'assistant'" icon="i-lucide-audio-lines" size="xs" variant="soft" data-testid="sim-assistant"
                :disabled="!interactive || sleeping" @click="sim.send(OP.assistant)">
                {{ t('演示对话', 'Simulate turn') }}
              </UButton>
              <span v-else class="wide font-mono">{{ apps.length }} APPS</span>
            </div>
            <template v-if="panel === 'capture'">
              <input ref="fileInput" type="file" class="hidden" accept=".json,.zip" @change="handleFile">
              <div v-if="!busy" class="flex flex-wrap items-center gap-2">
                <select v-model.number="duration" class="sim-select" :aria-label="t('录制时长', 'Duration')">
                  <option v-for="seconds in [5, 14, 16, 24]" :key="seconds" :value="seconds">{{ seconds }} s</option>
                </select>
                <UButton size="xs" color="error" variant="soft" icon="i-lucide-circle-dot" :disabled="!running"
                  data-testid="capture-start" @click="sim.record()">{{ t('录制', 'Record') }}</UButton>
                <UButton size="xs" color="neutral" variant="outline" icon="i-lucide-folder-open" :disabled="!running"
                  @click="fileInput?.click()">{{ t('导入', 'Import') }}</UButton>
                <UButton size="xs" color="neutral" variant="ghost" icon="i-lucide-camera" :disabled="!running"
                  data-testid="capture-example" @click="sim.example()">{{ t('拍照示例', 'Camera demo') }}</UButton>
                <UButton v-if="result" size="xs" variant="soft" icon="i-lucide-play"
                  data-testid="capture-replay" @click="sim.replay()">{{ t('重放', 'Replay') }}</UButton>
              </div>
              <div v-else class="flex items-center gap-3">
                <progress :value="progress" :max="duration * 30" class="h-1.5 min-w-0 flex-1 accent-sky-500" />
                <span class="font-mono text-xs">{{ Math.ceil((duration * 30 - progress) / 30) }} s</span>
                <UButton color="neutral" variant="outline" size="xs" @click="sim.cancel()">{{ t('取消', 'Cancel') }}</UButton>
              </div>
              <div v-if="result && !busy" class="flex flex-wrap items-center gap-3 text-xs">
                <a class="inline-flex items-center gap-1 font-medium text-primary hover:underline"
                  :href="result.archive" :download="`RodakOS-LCD-${result.frames}f.zip`" data-testid="capture-zip">
                  <UIcon name="i-lucide-download" /> Blender ZIP · {{ result.frames }}f
                </a>
                <a class="text-muted hover:text-primary hover:underline" :href="result.json"
                  download="gestures.json" data-testid="capture-json">gestures.json</a>
              </div>
              <p v-if="error && error !== 'load'" role="alert" class="text-xs text-error">
                {{ t('录制或导入失败，请检查手势文件后重试。', 'Capture failed. Check your recording and retry.') }}
              </p>
              <p v-else class="text-[11px] text-muted">
                {{ t('从桌面开始录制屏幕、操作和灯光 · 30 fps · 可导入 JSON 或 ZIP', 'Records LCD, input and LED from Home · 30 fps · Import JSON or ZIP') }}
              </p>
            </template>
          </template>
        </div>
      </section>
    </Teleport>
  </div>
</template>

<style scoped>
.device {
  container-type: inline-size;
}
.stage {
  background:
    radial-gradient(ellipse at 55% 38%, color-mix(in srgb, var(--ui-primary) 11%, transparent), transparent 75%),
    var(--ui-bg-muted);
}
.stage-card { height: clamp(305px, 74cqw, 442px); }
.stage-large { height: clamp(340px, 58dvh, 820px); }
.sim-select {
  min-height: 2rem;
  padding: 0 0.45rem;
  border-radius: 0.45rem;
  border: 1px solid var(--ui-border-accented);
  background: var(--ui-bg);
  font-size: 0.75rem;
  cursor: pointer;
}
.sim-select:disabled { opacity: 0.55; cursor: default; }
@container (max-width: 460px) {
  .stage-large { height: clamp(305px, 100cqw, 410px); }
  .wide, .view-btn :deep(.iconify) { display: none; }
  .view-btn { padding-inline: 0.26rem; }
}
@container (max-width: 355px) {
  .sim-controls { gap: 0.25rem; }
  .sim-controls button { padding-inline: 0.28rem; }
  .sim-select { min-width: 0; padding-inline: 0.2rem; }
  .sim-select:first-child { min-width: 4.2rem; }
}
@media (max-height: 480px) {
  .device.fixed { overflow-y: auto; }
  .device.fixed .stage { min-height: 195px; }
}
</style>
