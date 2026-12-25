import type { SiteLocale } from '~/types/landing'

/**
 * 集中管理 RodakOS 官网的外部仓库链接与站内路由，按语言路由至中文 (/docs/*) 或英文 (/en/docs/*) 手册。
 */
export const SITE_LINKS = {
  github: 'https://github.com/rymcu/rodakos',
  releases: 'https://github.com/rymcu/rodakos/releases',
  rodakReleases: 'https://github.com/rymcu/rodak-releases',
  esp32Open: 'https://github.com/rymcu/ESP32-Open',
  hardware: 'https://github.com/rymcu/BigSmart-Open',
  contracts: 'https://github.com/rymcu/rodakos/tree/main/contracts',
  enclosure: 'https://github.com/rymcu/BigSmart-Open/tree/main/enclosure/v6_parametric',
  readinessDoc: 'https://github.com/rymcu/rodakos/blob/main/docs/ota-release-readiness.md',
  roadmapDoc: 'https://github.com/rymcu/rodakos/blob/main/docs/roadmap.md',
  issueSoak: 'https://github.com/rymcu/rodakos/issues/28',
  issuePowerCut: 'https://github.com/rymcu/rodakos/issues/29',
  issueSigning: 'https://github.com/rymcu/rodakos/issues/30',
  docsStart: '/docs/getting-started',
  docsTrimming: '/docs/architecture/feature-selection',
  docsFlash: '/docs/getting-started/build-and-flash',
  docsArchitecture: '/docs/architecture/overview',
  firmwareBuild: 'https://github.com/rymcu/rodakos/actions/runs/49473463180/job/152299277843',
  docsPeripherals: '/docs/hardware/custom-peripherals',
  docsHardware: '/docs/hardware/bigsmart-and-enclosure',
  docsProtocols: '/docs/protocols',
  docsHandbook: '/docs/protocols/onboarding-index',
  docsSimulator: '/docs/advanced-guides/protocol-minimal-simulator',
  protocolsLabPath: '/protocols'
} as const

export const SITE_LINKS_EN = {
  ...SITE_LINKS,
  roadmapDoc: 'https://github.com/rymcu/rodakos/blob/main/docs/en/roadmap.md',
  docsStart: '/en/docs/getting-started',
  docsTrimming: '/en/docs/architecture/feature-selection',
  docsFlash: '/en/docs/getting-started/build-and-flash',
  docsArchitecture: '/en/docs/architecture/overview',
  docsPeripherals: '/en/docs/hardware/custom-peripherals',
  docsHardware: '/en/docs/hardware/bigsmart-and-enclosure',
  docsProtocols: '/en/docs/protocols',
  docsHandbook: '/en/docs/protocols/onboarding-index',
  docsSimulator: '/en/docs/advanced-guides/protocol-minimal-simulator'
} as const

export function getLocalizedSiteLinks(locale: SiteLocale) {
  return locale === 'en' ? SITE_LINKS_EN : SITE_LINKS
}

export function isDocsRoutePath(routePath: string): boolean {
  const clean = routePath.replace(/\/+$/, '') || '/'
  return (
    clean === '/docs' ||
    clean.startsWith('/docs/') ||
    clean === '/en/docs' ||
    clean.startsWith('/en/docs/')
  )
}

export function switchDocsLocalePath(routePath: string, nextLocale: SiteLocale): string | null {
  const clean = routePath.replace(/\/+$/, '') || '/'
  if (!isDocsRoutePath(clean)) return null
  if (nextLocale === 'en') {
    if (clean === '/en/docs' || clean.startsWith('/en/docs/')) return clean
    return `/en${clean}`
  }
  if (clean === '/en/docs') return '/docs'
  if (clean.startsWith('/en/docs/')) return clean.slice(3)
  return clean
}
