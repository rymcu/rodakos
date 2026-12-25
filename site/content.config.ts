import { defineCollection, defineContentConfig, z } from '@nuxt/content'

const docsPageSchema = z.object({
  title: z.string(),
  description: z.string(),
  badge: z.string().optional(),
  category: z.string().optional(),
  chapter: z.string().optional(),
  part: z.string().optional(),
  baseline: z.string().optional(),
  contracts: z
    .array(
      z.object({
        label: z.string(),
        to: z.string()
      })
    )
    .optional()
})

export default defineContentConfig({
  collections: {
    docsZh: defineCollection({
      type: 'page',
      source: {
        include: 'zh/docs/**',
        prefix: '/docs'
      },
      schema: docsPageSchema
    }),
    docsEn: defineCollection({
      type: 'page',
      source: {
        include: 'en/docs/**',
        prefix: '/en/docs'
      },
      schema: docsPageSchema
    })
  }
})
