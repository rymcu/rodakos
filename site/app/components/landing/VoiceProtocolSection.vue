<script setup lang="ts">
import { getLocalizedSiteLinks } from '~/config/links'

const { locale, copy } = useLandingCopy()
const localizedLinks = computed(() => getLocalizedSiteLinks(locale.value))
</script>

<template>
  <UPageSection
    id="voice"
    :headline="copy.voice.headline"
    :title="copy.voice.title"
    :description="copy.voice.description"
    :ui="{
      container: 'py-12 sm:py-16 lg:py-20 gap-8 sm:gap-10',
      title: 'text-2xl sm:text-4xl lg:text-4xl'
    }"
  >
    <ol class="grid gap-6 lg:grid-cols-5 lg:gap-0">
      <li
        v-for="stage in copy.voice.stages"
        :key="stage.id"
        class="flex gap-4 lg:flex-col lg:border-l lg:border-muted lg:px-5 lg:first:border-0"
      >
        <span class="inline-flex size-11 shrink-0 items-center justify-center rounded-full bg-primary/10 text-primary">
          <UIcon :name="stage.icon" class="size-5" />
        </span>
        <div>
          <h3 class="flex items-center gap-2 font-semibold text-highlighted">
            <span class="font-mono text-sm text-primary">{{ stage.step }}</span>
            {{ stage.title }}
          </h3>
          <p class="mt-2 text-sm leading-relaxed text-muted lg:text-balance">{{ stage.summary }}</p>
        </div>
      </li>
    </ol>
    <div class="flex flex-wrap items-center justify-between gap-3 border-t border-muted pt-6">
      <p class="text-sm text-muted">{{ copy.voice.diagramNote }}</p>
      <div class="flex flex-wrap gap-2">
        <UButton :to="localizedLinks.docsHandbook" :label="copy.voice.handbookCta" icon="i-lucide-book-open" color="neutral" variant="outline" />
        <UButton :to="localizedLinks.protocolsLabPath" :label="copy.voice.labCta" icon="i-lucide-flask-conical" variant="soft" />
      </div>
    </div>
    <UPageGrid>
      <UPageCard
        v-for="card in copy.voice.cards"
        :key="card.title"
        :title="card.title"
        :description="card.description"
        :icon="card.icon"
        variant="outline"
      />
    </UPageGrid>
  </UPageSection>
</template>
