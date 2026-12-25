<script setup lang="ts">
import type { AccordionItem, ButtonProps } from '@nuxt/ui'
import { getLocalizedSiteLinks } from '~/config/links'

const { locale, copy } = useLandingCopy()
const localizedLinks = computed(() => getLocalizedSiteLinks(locale.value))

const accordionItems = computed<AccordionItem[]>(() =>
  copy.value.faq.items.map((item) => ({
    label: item.label,
    icon: item.icon,
    content: item.content
  }))
)

const ctaLinks = computed<ButtonProps[]>(() => [
  {
    label: copy.value.faq.primaryCta,
    icon: 'i-simple-icons-github',
    to: localizedLinks.value.github,
    target: '_blank',
    color: 'primary',
    variant: 'solid',
    size: 'lg'
  },
  {
    label: copy.value.faq.secondaryCta,
    icon: 'i-lucide-book-open',
    to: localizedLinks.value.docsStart,
    color: 'neutral',
    variant: 'outline',
    size: 'lg'
  },
  {
    label: copy.value.faq.tertiaryCta,
    icon: 'i-lucide-flask-conical',
    to: localizedLinks.value.protocolsLabPath,
    color: 'neutral',
    variant: 'ghost',
    size: 'lg'
  }
])
</script>

<template>
  <div class="border-t border-muted bg-elevated/20">
    <UPageSection
      :title="copy.faq.title"
      :ui="{
        container: 'pt-12 pb-10 sm:pt-16 sm:pb-12 lg:pt-20 lg:pb-16 gap-8 sm:gap-10',
        title: 'text-2xl sm:text-4xl lg:text-4xl'
      }"
    >
      <div class="mx-auto w-full max-w-3xl">
        <UCard variant="subtle" :ui="{ root: 'ring-1 ring-default', body: 'px-5 py-2 sm:px-6' }">
          <UAccordion :items="accordionItems" />
        </UCard>
      </div>
    </UPageSection>

    <UContainer class="pb-16 sm:pb-24">
      <UPageCTA
        :title="copy.faq.ctaTitle"
        :description="copy.faq.ctaDescription"
        :links="ctaLinks"
        variant="subtle"
        class="rd-hero-backdrop"
      />
    </UContainer>
  </div>
</template>
