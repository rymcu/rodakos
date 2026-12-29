<script setup lang="ts">
const { locale } = useSiteLocale()
const en = computed(() => locale.value === 'en')
const title = computed(() => en.value ? 'BigSmart simulator' : 'BigSmart 模拟器')
useSeoMeta({ title: () => title.value + ' · RodakOS' })
</script>

<template>
  <UContainer class="max-w-5xl py-5 sm:py-8">
    <div class="mb-4 flex flex-wrap items-center justify-between gap-2">
      <h1 class="text-xl font-semibold text-highlighted">{{ title }}</h1>
      <UButton to="/#bigsmart" variant="ghost" color="neutral" size="sm" icon="i-lucide-arrow-left">
        {{ en ? 'Back to the product' : '返回产品介绍' }}
      </UButton>
    </div>
    <ClientOnly>
      <LandingEnclosure3DViewer standalone />
      <template #fallback>
        <USkeleton class="h-[62vh] w-full rounded-2xl" />
      </template>
    </ClientOnly>
    <p class="mt-4 text-sm leading-relaxed text-muted">
      {{ en
        ? 'Swipe left on Home for more apps. From the top edge, swipe down to open controls. Double-tap IO10 for Smart. The camera, audio, storage and network are simulated locally.'
        : '在桌面左滑翻页，从屏幕顶部下拉打开控制中心。双击 IO10 可打开智能家居。相机、声音、存储和网络都使用本地模拟数据。' }}
    </p>
  </UContainer>
</template>
