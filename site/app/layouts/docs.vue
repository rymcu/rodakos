<script setup lang="ts">
import type { ContentNavigationItem } from '@nuxt/content'
import type { ComputedRef, Ref } from 'vue'

const navigation = inject<
  | Ref<ContentNavigationItem[] | null | undefined>
  | ComputedRef<ContentNavigationItem[] | null | undefined>
>('docs-navigation')

const route = useRoute()

const navSectionKey = computed(() => {
  const parts = route.path.split('/').filter(Boolean)
  if (parts[0] === 'en' && parts[1] === 'docs') return `en-${parts[2] ?? 'root'}`
  if (parts[0] === 'docs') return `zh-${parts[1] ?? 'root'}`
  return route.path
})
</script>

<template>
  <UContainer>
    <UPage>
      <template #left>
        <UPageAside :ui="{ root: 'lg:pr-6' }">
          <UContentNavigation
            :key="navSectionKey"
            :navigation="navigation ?? []"
            highlight
            default-open
          />
        </UPageAside>
      </template>

      <slot />
    </UPage>
  </UContainer>
</template>
