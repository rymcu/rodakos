<script setup lang="ts">
import { SITE_LINKS } from '~/config/links'
import type { BuildProfile } from '~/types/landing'

const { copy } = useLandingCopy()
const { copiedKey, copyText } = useClipboardCopy()
const labels = computed(() => copy.value.highlights)

// Compare the seven development images from the same ESP-IDF run (SITE_LINKS.firmwareBuild).
const nodes = [
  { label: 'ESP32-S3 · DevKitC-1', value: 'rymcu_esp32s3_devkitc_1', bytes: 1500288 },
  { label: 'ESP32 · DevKitC', value: 'rymcu_esp32_devkitc', bytes: 1487584 },
  { label: 'ESP32-C3 · DevKitM-1', value: 'rymcu_esp32c3_devkitm_1', bytes: 1624080 },
  { label: 'ESP32-S3 · PSRAM', value: 'esp32s3_devkitc_psram_node', bytes: 1511392 }
]
const board = shallowRef(nodes[0]!.value)
const node = computed(() => nodes.find(item => item.value === board.value)!)
const profiles = computed(() => [
  {
    id: 'headless', icon: 'i-lucide-cpu', hardware: node.value.label + ' · 4 MiB · Direct A/B',
    features: 'iot_kit', bytes: node.value.bytes, capacity: 1900544,
    args: board.value === 'esp32s3_devkitc_psram_node'
      ? `-Product ${board.value}` : `-Board ${board.value} -Isolated`
  },
  {
    id: 'oled', icon: 'i-lucide-monitor', hardware: 'ESP32 · 4 MiB · Direct A/B',
    features: 'iot_kit', bytes: 1370176, capacity: 1900544,
    args: '-Product esp32_oled_button_node'
  },
  {
    id: 'display', icon: 'i-lucide-thermometer', hardware: 'ESP32-S3 · 4 MiB · Direct A/B',
    features: 'iot_kit + ui', bytes: 1744800, capacity: 1900544,
    args: '-Product env_display_node'
  },
  {
    id: 'bigsmart', icon: 'i-lucide-smartphone', hardware: 'ESP32-S3 · 16 MiB · SD + Recovery',
    features: 'ui + apps + voice + …', bytes: 7630992, capacity: 13959168,
    args: '-Board rymcu_bigsmart'
  }
] as const)

const selected = shallowRef<BuildProfile>('display')
const active = computed(() => profiles.value.find(profile => profile.id === selected.value)!)
const command = computed(() =>
  `. .\\activate_idf.ps1 -Version v6.0.2\n.\\build_rodakos.ps1 ${active.value.args}`
)
const commandPanel = useTemplateRef('commandPanel')

function revealCommand() {
  if (window.matchMedia('(min-width: 48rem)').matches) return
  // The board selector can change the panel height after the radio click.
  requestAnimationFrame(() => commandPanel.value?.scrollIntoView({ block: 'nearest' }))
}

const format = (bytes: number) => bytes.toLocaleString('en-US') + ' B'
</script>

<template>
  <UPageSection
    id="highlights"
    :headline="labels.headline"
    :title="labels.title"
    :description="labels.description"
    :ui="{
      container: 'py-12 sm:py-16 lg:py-20 gap-8 sm:gap-10',
      title: 'text-2xl sm:text-4xl lg:text-4xl',
      description: 'mx-auto max-w-3xl'
    }"
  >
    <div class="min-w-0 space-y-5">
      <fieldset :aria-label="labels.headline" class="grid min-w-0 gap-3 sm:grid-cols-2 xl:grid-cols-4">
        <label
          v-for="profile in profiles"
          :key="profile.id"
          class="flex cursor-pointer flex-col rounded-2xl border border-default p-5 text-left transition-colors hover:border-primary/60 has-focus-visible:outline-2 has-focus-visible:outline-primary has-checked:border-primary has-checked:bg-primary/5 sm:p-6"
        >
          <input
            v-model="selected"
            type="radio"
            name="firmware-profile"
            :value="profile.id"
            :aria-label="labels.profiles[profile.id].title"
            class="sr-only"
            @click="revealCommand"
          >
          <span class="flex w-full items-center gap-2 text-lg font-semibold text-highlighted">
            <UIcon :name="profile.icon" class="size-5 shrink-0 text-primary" />
            {{ labels.profiles[profile.id].title }}
            <UIcon
              :name="selected === profile.id ? 'i-lucide-circle-check' : 'i-lucide-circle'"
              class="ml-auto size-4 shrink-0"
              :class="selected === profile.id ? 'text-primary' : 'text-dimmed'"
            />
          </span>
          <span class="mt-2 font-mono text-xs text-muted">{{ profile.hardware }}</span>
          <span class="my-4 grow text-sm leading-relaxed text-toned">
            {{ labels.profiles[profile.id].description }}
          </span>
          <code class="text-sm text-primary">{{ profile.features }}</code>
          <span class="mt-5 flex w-full flex-wrap justify-between gap-1 text-xs text-muted">
            <span>{{ labels.used }} <b class="font-mono text-highlighted">{{ format(profile.bytes) }}</b></span>
            <span class="font-mono">{{ (100 * profile.bytes / profile.capacity).toFixed(1) }}%</span>
          </span>
          <span class="my-2 h-1.5 w-full overflow-hidden rounded-full bg-accented" aria-hidden="true">
            <span class="block h-full rounded-full bg-primary" :style="{ width: `${100 * profile.bytes / profile.capacity}%` }" />
          </span>
          <span class="text-xs text-muted">{{ labels.free }} {{ format(profile.capacity - profile.bytes) }}</span>
        </label>
      </fieldset>

      <div ref="commandPanel" class="scroll-mb-4 rounded-2xl border border-default bg-elevated/40 p-4 sm:p-6">
        <div class="flex flex-wrap items-center justify-between gap-3">
          <div class="flex flex-wrap items-center gap-3">
            <span class="font-semibold text-highlighted">{{ labels.profiles[selected].title }}</span>
            <USelect
              v-if="selected === 'headless'"
              v-model="board"
              :items="nodes"
              :aria-label="labels.board"
              size="sm"
              class="w-52"
            />
          </div>
          <UButton
            :label="copiedKey === command ? copy.buildFlash.copiedLabel : copy.buildFlash.copyLabel"
            :icon="copiedKey === command ? 'i-lucide-check' : 'i-lucide-copy'"
            variant="soft"
            size="sm"
            @click="copyText(command, command)"
          />
        </div>
        <pre class="mt-4 whitespace-pre-wrap [overflow-wrap:anywhere] font-mono text-sm leading-6 text-highlighted" aria-live="polite"><code>{{ command }}</code></pre>
        <p class="mt-3 text-xs leading-relaxed text-muted">{{ selected === 'bigsmart' ? labels.bigsmartWarning : labels.warning }}</p>
      </div>

      <div class="grid gap-3 text-sm leading-relaxed text-muted md:grid-cols-2 md:gap-8">
        <p><strong class="mr-2 text-primary">Stage A</strong>{{ labels.stageA }}</p>
        <p><strong class="mr-2 text-primary">Stage B</strong>{{ labels.stageB }}</p>
      </div>
      <div class="flex flex-wrap items-center justify-between gap-3">
        <UButton :to="SITE_LINKS.docsTrimming" :label="labels.guide" trailing-icon="i-lucide-arrow-right" />
        <UButton
          :to="SITE_LINKS.docsPeripherals"
          :label="labels.peripherals"
          variant="soft"
          trailing-icon="i-lucide-arrow-right"
        />
        <ULink :to="SITE_LINKS.firmwareBuild" target="_blank" class="text-xs leading-relaxed">
          {{ labels.evidence }} <UIcon name="i-lucide-arrow-up-right" />
        </ULink>
      </div>
    </div>
  </UPageSection>
</template>
