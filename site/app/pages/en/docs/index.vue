<script setup lang="ts">
const { withBase } = useSiteAssetUrl()
const target = withBase('en/docs/getting-started')

useHead({
  meta: [{ 'http-equiv': 'refresh', content: `0; url=${target}` }]
})

if (import.meta.client) {
  await navigateTo('/en/docs/getting-started', { replace: true })
}
</script>

<template>
  <UContainer class="py-20 text-center text-sm text-muted">
    Redirecting to
    <NuxtLink to="/en/docs/getting-started" class="font-medium text-primary underline">
      RodakOS Documentation
    </NuxtLink>
    ...
  </UContainer>
</template>
