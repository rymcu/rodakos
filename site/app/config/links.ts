/**
 * 集中管理 RodakOS 官网的外部仓库链接与站内路由。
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
  protocolsLabPath: '/protocols'
} as const
