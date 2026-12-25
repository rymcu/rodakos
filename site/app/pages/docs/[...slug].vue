<script setup lang="ts">
definePageMeta({
  layout: 'docs',
  middleware: (to) => {
    // Pages appends a slash to directory URLs. Content links use paths without it.
    if (to.path.endsWith('/')) {
      return navigateTo(
        { path: to.path.replace(/\/+$/, ''), query: to.query, hash: to.hash },
        { replace: true }
      )
    }
  }
})
</script>

<template>
  <DocsArticleView doc-locale="zh" />
</template>
