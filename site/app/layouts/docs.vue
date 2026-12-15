<script setup lang="ts">
import type { ContentNavigationItem } from '@nuxt/content'
import type { Ref } from 'vue'

const navigation = inject<Ref<ContentNavigationItem[] | null>>('docs-navigation')

const route = useRoute()
</script>

<template>
  <UContainer>
    <UPage>
      <template #left>
        <UPageAside :ui="{ root: 'lg:pr-6' }">
          <UContentNavigation
            :navigation="navigation ?? []"
            highlight
            :key="route.path.split('/')[2]"
            default-open
          />
        </UPageAside>
      </template>

      <slot />
    </UPage>
  </UContainer>
</template>
