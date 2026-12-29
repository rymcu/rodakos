export default defineNuxtConfig({
  compatibilityDate: '2025-07-15',
  devtools: { enabled: false },

  // The viewer swaps in completed local firmware builds without reloading the entire page.
  vite: { server: { watch: { ignored: ['**/public/simulator/**'] } } },

  // @nuxt/content 必须位于 @nuxt/ui 之后，以确保 Prose 组件正常注册
  modules: ['@nuxt/ui', '@nuxt/content'],

  css: ['~/assets/css/main.css'],

  ui: {
    // 关闭外部字体 CDN 拉取，保持本地优先与离线可构建
    fonts: false
  },

  colorMode: {
    preference: 'dark',
    fallback: 'dark'
  },

  icon: {
    serverBundle: {
      collections: ['lucide', 'simple-icons']
    }
  },

  content: {
    experimental: {
      sqliteConnector: 'native',
      nativeSqlite: true
    },
    build: {
      markdown: {
        highlight: {
          theme: {
            default: 'github-light',
            dark: 'github-dark'
          },
          langs: [
            'bash',
            'sh',
            'powershell',
            'python',
            'ini',
            'c',
            'cpp',
            'cmake',
            'csv',
            'json',
            'ts',
            'typescript',
            'yaml',
            'markdown',
            'vue',
            'mermaid'
          ]
        }
      }
    }
  },

  app: {
    head: {
      title: 'RodakOS — 让 ESP32 用起来像手机',
      meta: [
        { charset: 'utf-8' },
        { name: 'viewport', content: 'width=device-width, initial-scale=1' },
        {
          name: 'description',
          content:
            '开源 ESP32 系统。滑动桌面、控制中心、语音助手和 16 款应用，刷进 BigSmart 开机就能用。'
        },
        { property: 'og:type', content: 'website' },
        { property: 'og:title', content: 'RodakOS — 让 ESP32 用起来像手机' },
        {
          property: 'og:description',
          content:
            '开源 ESP32 系统。滑动桌面、控制中心、语音助手和 16 款应用，刷进 BigSmart 开机就能用。'
        },
        { name: 'theme-color', content: '#070c11' }
      ]
    }
  },

  nitro: {
    prerender: {
      crawlLinks: true,
      concurrency: 1,
      routes: ['/', '/docs', '/en/docs', '/simulator']
    }
  },

  typescript: {
    strict: true
  }
})
