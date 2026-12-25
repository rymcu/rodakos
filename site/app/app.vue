<script setup lang="ts">
import type { ContentNavigationItem } from '@nuxt/content'
import { isDocsRoutePath } from '~/config/links'
import type { SiteLocale } from '~/types/landing'

const route = useRoute()
const { locale, setLocale, hydrateLocale } = useSiteLocale()
const { withBase } = useSiteAssetUrl()

const { data: navigationZh } = await useAsyncData('docs-navigation-zh', () =>
  queryCollectionNavigation('docsZh')
)
const { data: navigationEn } = await useAsyncData('docs-navigation-en', () =>
  queryCollectionNavigation('docsEn')
)

const { data: filesZh } = useLazyAsyncData(
  'docs-search-sections-zh',
  () => queryCollectionSearchSections('docsZh'),
  { server: false }
)
const { data: filesEn } = useLazyAsyncData(
  'docs-search-sections-en',
  () => queryCollectionSearchSections('docsEn'),
  { server: false }
)

const activeLocale = computed<SiteLocale>(() => {
  const clean = route.path.replace(/\/+$/, '') || '/'
  if (clean === '/en/docs' || clean.startsWith('/en/docs/')) return 'en'
  if (clean === '/docs' || clean.startsWith('/docs/')) return 'zh'
  return locale.value
})

function unwrapDocsNavigation(
  items: ContentNavigationItem[] | null | undefined
): ContentNavigationItem[] {
  let current = items ?? []
  while (
    current.length === 1 &&
    (current[0]?.path === '/docs' ||
      current[0]?.path === '/en' ||
      current[0]?.path === '/en/docs') &&
    current[0].children?.length
  ) {
    current = current[0].children
  }
  return current
}

const rawActiveNavigation = computed(() =>
  activeLocale.value === 'en' ? navigationEn.value : navigationZh.value
)
const activeDocsNavigation = computed(() => unwrapDocsNavigation(rawActiveNavigation.value))
const activeSearchFiles = computed(() =>
  activeLocale.value === 'en' ? filesEn.value : filesZh.value
)

provide('docs-navigation', activeDocsNavigation)

watch(
  () => route.path,
  (nextPath) => {
    const clean = nextPath.replace(/\/+$/, '') || '/'
    if (clean === '/en/docs' || clean.startsWith('/en/docs/')) {
      setLocale('en')
    } else if (clean === '/docs' || clean.startsWith('/docs/')) {
      setLocale('zh')
    }
  },
  { immediate: true }
)

onMounted(() => {
  if (!isDocsRoutePath(route.path)) {
    hydrateLocale()
  }
})

useHead(() => ({
  htmlAttrs: {
    lang: activeLocale.value === 'en' ? 'en' : 'zh-CN'
  },
  meta: [{ property: 'og:image', content: withBase('icon.png') }],
  link: [{ rel: 'icon', type: 'image/png', href: withBase('favicon.png') }]
}))
</script>

<template>
  <UApp>
    <div class="flex min-h-screen flex-col bg-default">
      <SiteHeader />

      <UMain class="flex-1">
        <NuxtLayout>
          <NuxtPage />
        </NuxtLayout>
      </UMain>

      <SiteFooter />
    </div>

    <ClientOnly>
      <LazyUContentSearch :files="activeSearchFiles" :navigation="rawActiveNavigation" />
    </ClientOnly>
  </UApp>
</template>
