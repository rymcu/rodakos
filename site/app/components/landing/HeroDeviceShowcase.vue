<script setup lang="ts">
import type { TabsItem } from '@nuxt/ui'
import type { HeroPreviewTabId, ScreenSceneId } from '~/types/landing'

const { copy } = useLandingCopy()

const activeTab = shallowRef<HeroPreviewTabId>('home')

const tabItems = computed<TabsItem[]>(() =>
  copy.value.hero.previewTabs.map((tab) => ({
    label: tab.label,
    icon: tab.icon,
    value: tab.id
  }))
)

function handleSyncActive(id: ScreenSceneId): void {
  if (copy.value.hero.previewTabs.some((tab) => tab.id === id)) {
    activeTab.value = id as HeroPreviewTabId
  }
}
</script>

<template>
  <div class="mx-auto w-full min-w-0 max-w-xl space-y-3">
    <div class="min-w-0">
      <UTabs
        v-model="activeTab"
        :items="tabItems"
        :content="false"
        size="xs"
        color="primary"
        variant="pill"
        :ui="{
          list: 'grid grid-cols-3 sm:flex sm:flex-wrap sm:justify-center',
          indicator: 'hidden',
          trigger: 'min-w-0 px-1.5 py-2 sm:px-2 data-[state=active]:bg-primary'
        }"
      />
    </div>

    <LandingRealScreenFrame
      :items="copy.hero.previewTabs"
      :active-id="activeTab"
      compact
      eager
      @update:active-id="handleSyncActive"
    />

    <p class="text-center text-xs text-muted">
      {{ copy.hero.showcase.demoDataNote }}
    </p>
  </div>
</template>
