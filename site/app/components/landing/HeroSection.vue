<script setup lang="ts">
import type { ButtonProps } from '@nuxt/ui'
import { SITE_LINKS } from '~/config/links'

const { copy } = useLandingCopy()

const heroLinks = computed<ButtonProps[]>(() => [
  {
    label: copy.value.hero.primaryCta,
    icon: 'i-lucide-layout-grid',
    to: '/#apps-shell',
    color: 'primary',
    variant: 'solid',
    size: 'lg'
  },
  {
    label: copy.value.hero.secondaryCta,
    icon: 'i-simple-icons-github',
    to: SITE_LINKS.github,
    target: '_blank',
    color: 'neutral',
    variant: 'outline',
    size: 'lg'
  },
  {
    label: copy.value.hero.docsCta,
    trailingIcon: 'i-lucide-arrow-right',
    to: '/#build-flash',
    color: 'neutral',
    variant: 'ghost',
    size: 'lg'
  }
])
</script>

<template>
  <div class="rd-hero-backdrop relative overflow-hidden border-b border-muted">
    <div class="rd-grid-pattern pointer-events-none absolute inset-0 opacity-60" aria-hidden="true" />

    <UPageHero
      orientation="horizontal"
      :description="copy.hero.description"
      :ui="{
        root: 'relative z-10',
        container: 'py-10 sm:py-14 lg:py-14 gap-8 sm:gap-y-10 xl:gap-x-16',
        wrapper: 'text-center lg:text-left',
        headline: 'justify-center lg:justify-start',
        footer: 'mt-7',
        title: 'text-3xl sm:text-5xl lg:text-[2.8rem] xl:text-[3.35rem] leading-[1.18]',
        description: 'max-w-xl mx-auto lg:mx-0 text-balance text-base sm:text-lg leading-relaxed'
      }"
    >
      <template #headline>
        <UBadge
          :label="copy.hero.badge"
          icon="i-lucide-cpu"
          color="primary"
          variant="subtle"
          size="md"
          :ui="{
            base: 'max-w-full rounded-full px-3.5 py-1.5 text-center whitespace-normal',
            label: 'whitespace-normal text-wrap'
          }"
        />
      </template>

      <template #title>
        <span class="block">{{ copy.hero.titleLine1 }}</span>
        <span class="mt-1 block text-primary">{{ copy.hero.titleLine2 }}</span>
      </template>

      <template #footer>
        <div class="space-y-4">
          <div class="flex flex-wrap items-center justify-center gap-2 lg:justify-start">
            <UButton
              v-for="link in heroLinks"
              :key="link.label"
              v-bind="link"
              class="max-sm:px-2.5"
            />
          </div>
          <p class="text-sm text-muted">
            {{ copy.hero.hint }}
          </p>
        </div>
      </template>

      <LandingHeroDeviceShowcase />
    </UPageHero>
  </div>
</template>
