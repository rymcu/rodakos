export default defineNuxtConfig({
  compatibilityDate: '2025-07-15',
  devtools: { enabled: false },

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
      title: 'RodakOS — 可按需裁剪的 ESP32 开源固件',
      meta: [
        { charset: 'utf-8' },
        { name: 'viewport', content: 'width=device-width, initial-scale=1' },
        {
          name: 'description',
          content:
            '为 ESP32、ESP32-C3 和 ESP32-S3 选择功能。比较无屏节点、温湿度小屏和 BigSmart 触控终端的构建配置。'
        },
        { property: 'og:type', content: 'website' },
        { property: 'og:title', content: 'RodakOS — 可按需裁剪的 ESP32 开源固件' },
        {
          property: 'og:description',
          content:
            '为 ESP32、ESP32-C3 和 ESP32-S3 选择功能。比较无屏节点、温湿度小屏和 BigSmart 触控终端的构建配置。'
        },
        { name: 'theme-color', content: '#070c11' }
      ]
    }
  },

  nitro: {
    prerender: {
      crawlLinks: true,
      concurrency: 1,
      routes: ['/', '/docs']
    }
  },

  typescript: {
    strict: true
  }
})
