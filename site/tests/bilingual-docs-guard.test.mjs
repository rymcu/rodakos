import assert from 'node:assert/strict'
import { existsSync, readdirSync, readFileSync, statSync } from 'node:fs'
import path from 'node:path'
import test from 'node:test'
import { fileURLToPath } from 'node:url'
import {
  buildSiteDocRouteSet,
  checkChineseText,
  checkEnglishText,
  checkMarkdownLinks,
  checkRepoPathCitations,
  parseMarkdownStructure,
  toSiteDocRoute
} from '../../scripts/check-doc-text.mjs'

const THIS_DIR = path.dirname(fileURLToPath(import.meta.url))
const ROOT = path.resolve(THIS_DIR, '../..')

const SKIPPED_WALK_DIRS = new Set([
  '.git',
  'node_modules',
  '.nuxt',
  '.output',
  '.data',
  '.cache',
  'dist',
  'build',
  'managed_components',
  'gen_bmgr_codes',
  'host-check-results'
])

const VENDORED_PREFIXES = [
  'components/esp_board_manager/',
  'components/cmake_utilities/',
  'third_party/'
]

const LANGUAGE_SUFFIX_MD_RE = /(?:\.(?:en|zh)|[-_](?:cn|en|zh))\.md$/i

function toRepoRel(absPath) {
  return path.relative(ROOT, absPath).replace(/\\/g, '/')
}

function walkFiles(dirAbs, predicate) {
  if (!existsSync(dirAbs)) return []
  return readdirSync(dirAbs, { withFileTypes: true }).flatMap((entry) => {
    const full = path.join(dirAbs, entry.name)
    if (entry.isDirectory()) {
      if (SKIPPED_WALK_DIRS.has(entry.name) || entry.name.startsWith('build-')) {
        return []
      }
      return walkFiles(full, predicate)
    }
    return predicate(entry.name, full) ? [full] : []
  })
}

function loadManifest() {
  const manifestAbs = path.join(ROOT, 'docs/bilingual-manifest.json')
  assert.equal(existsSync(manifestAbs), true, 'Missing docs/bilingual-manifest.json')
  return JSON.parse(readFileSync(manifestAbs, 'utf8'))
}

function formatFindings(findings) {
  return findings.map((f) => `${f.file}:${f.line} [${f.rule}] (${f.match}) ${f.message}`)
}

function isExistingFile(fileAbs) {
  return existsSync(fileAbs) && statSync(fileAbs).isFile()
}

function parseNavYamlTitle(rawText) {
  const normalized = rawText.replace(/\r\n/g, '\n')
  const match = normalized.match(/^\s*title\s*:\s*(.+)$/m)
  return match ? match[1].trim().replace(/^['"]|['"]$/g, '') : ''
}

test('1. Linter mutation self-tests (ZH calques/fake-physical/nominalized-verb, EN STE100, and stale repo paths)', () => {
  // 1a. Chinese calques, fake 物理, zh-nominalized-verb, and fenced-code immunity
  const badZh = checkChineseText(
    [
      '**产品北极星**：通过顶部脉搏条与配置逃生舱维持单一事实来源和编译护栏。',
      '四槽位采用物理正交与物理槽位设计，作为一等公民降低心智负担并赋能黄金路径，实现无缝切换与高鲁棒性。',
      '启动阶段对板级配置进行校验，并通过串口日志的方式输出结果。',
      '```cpp',
      'const char* kIgnoredInFence = "产品北极星 物理正交 对配置进行校验";',
      '```'
    ].join('\n'),
    'docs/fixture-zh.md'
  )
  const zhHardRules = new Set(badZh.hard.map((f) => f.rule))
  for (const expectedRule of [
    'zh-calque-north-star',
    'zh-calque-pulse-bar',
    'zh-calque-escape-hatch',
    'zh-calque-ssot',
    'zh-calque-guardrail',
    'zh-calque-fake-physical',
    'zh-calque-first-class',
    'zh-calque-mental-load',
    'zh-calque-happy-path',
    'zh-marketing-seamless',
    'zh-calque-robust',
    'zh-empty-buzzword'
  ]) {
    assert.equal(zhHardRules.has(expectedRule), true, `Expected Chinese rule ${expectedRule}`)
  }
  assert.equal(
    badZh.hard.filter((f) => f.rule === 'zh-calque-north-star').length,
    1,
    'Code fence content must not trigger Chinese prose calque rules'
  )
  assert.equal(
    badZh.advisory.filter((f) => f.rule === 'zh-nominalized-verb').length,
    2,
    'Expected both 对...进行... and 通过...的方式 to trigger zh-nominalized-verb'
  )

  // 1b. English ASD-STE100 hard violations (semicolon, phrasal verb, marketing fluff, nominalization, dangling conjunction, synonym rotation)
  const badEnStrict = checkEnglishText(
    [
      'Dive into the seamless firmware; perform an analysis of the boot trace.',
      'This cutting-edge runtime works out-of-the-box when you spin up a node.',
      '',
      '- Check the manifest signature, and',
      '- Validate the journal slot.'
    ].join('\n'),
    'contracts/fixture/README.md',
    'en-strict'
  )
  const enHardRules = new Set(badEnStrict.hard.map((f) => f.rule))
  for (const expectedRule of [
    'en-semicolon',
    'en-phrasal-verb',
    'en-marketing-adjective',
    'en-nominalization',
    'en-dangling-conjunction',
    'en-synonym-rotation'
  ]) {
    assert.equal(enHardRules.has(expectedRule), true, `Expected English rule ${expectedRule}`)
  }

  // 1c. Sentence length caps: > 25 words rejected in en-strict (accepted at <= 30 in en-flavored); > 30 words rejected in en-flavored
  const sentence28Words =
    'The device reads the signed manifest from the server and checks every required field before the update service writes the new firmware image into the active flash partition.'
  const strict28 = checkEnglishText(sentence28Words, 'contracts/README.md', 'en-strict')
  assert.equal(
    strict28.hard.some((f) => f.rule === 'en-long-sentence'),
    true,
    '28-word sentence must fail en-strict (> 25 words)'
  )
  const flavored28 = checkEnglishText(sentence28Words, 'docs/en/fixture.md', 'en-flavored')
  assert.deepEqual(
    flavored28.hard,
    [],
    '28-word sentence must pass en-flavored (<= 30 words)'
  )

  const sentence32Words =
    'The device reads the signed manifest from the configured local server and checks every required header field before the update service writes the new firmware image into the active target flash partition.'
  const flavored32 = checkEnglishText(sentence32Words, 'docs/en/fixture.md', 'en-flavored')
  assert.equal(
    flavored32.hard.some((f) => f.rule === 'en-long-sentence'),
    true,
    '32-word sentence must fail en-flavored (> 30 words)'
  )

  // 1d. Modal uncertainty preservation & CJK wake-word literal rule
  const cleanWakeEn = checkEnglishText(
    [
      '[简体中文](../voice-assistant.md)',
      '',
      'The wake service listens for `"你好，小容"`, "你好，小容", \'小容\', or "你好达克".',
      'The request may have timed out if the network link dropped before the receipt arrived.'
    ].join('\n'),
    'docs/en/voice-assistant.md',
    'en-flavored'
  )
  assert.deepEqual(cleanWakeEn.hard, [])
  assert.deepEqual(
    cleanWakeEn.advisory.filter((f) => f.rule === 'en-present-perfect'),
    []
  )

  const leakedCjkEn = checkEnglishText(
    '## 语音配置\n\nSay 你好，小容 without quotes or click [连接服务](foo.md#构建门禁).',
    'docs/en/leaked.md',
    'en-flavored'
  )
  assert.equal(
    leakedCjkEn.hard.filter((f) => f.rule === 'en-cjk-leak').length >= 2,
    true,
    'Unquoted CJK in headings and prose must trigger en-cjk-leak'
  )
  assert.equal(
    leakedCjkEn.hard.some((f) => f.rule === 'en-cross-lang-anchor'),
    true,
    'Chinese anchor in English doc link must trigger en-cross-lang-anchor'
  )

  // 1e. Stale repo path detection (main/phone_os/old.cc & main/phone_os/foo.cc) vs retired/generated exemptions
  const pathExistsOnDisk = (candidate) => existsSync(path.join(ROOT, candidate))
  const stalePathFindings = checkRepoPathCitations(
    [
      'Voice transport lives in `main/phone_os/old.cc` and `main/phone_os/foo.cc`.',
      'Board setup lives in `main/board/custom_board.cc`.'
    ].join('\n'),
    'docs/fixture-stale-paths.md',
    pathExistsOnDisk
  )
  assert.deepEqual(
    stalePathFindings.map((f) => `${f.rule}:${f.match}`),
    [
      'doc-stale-repo-path:main/phone_os/old.cc',
      'doc-stale-repo-path:main/phone_os/foo.cc',
      'doc-stale-repo-path:main/board/custom_board.cc'
    ]
  )

  const validAndExemptPathFindings = checkRepoPathCitations(
    [
      '- Entry file `CMakeLists.txt` and `components/rodakos_core/CMakeLists.txt:1-5` exist.',
      '- Do not add a hand-written `main/board/`.',
      '- Legacy `main/phone_os/old.cc` was retired in Architecture V2.',
      '- 旧目录 `main/phone_os/foo.cc` 已退役，禁止新增手写 `main/board/`。',
      '- Generated artifacts land in `build/rodakos.bin` and `components/gen_bmgr_codes/CMakeLists.txt`.',
      '```text',
      'main/phone_os/fenced_ignored.cc',
      '```'
    ].join('\n'),
    'docs/fixture-valid-paths.md',
    pathExistsOnDisk
  )
  assert.deepEqual(validAndExemptPathFindings, [])

  // 1f. Gitignored markdown link ban & site route mapping
  assert.equal(toSiteDocRoute('1.getting-started/1.index.md', '/docs'), '/docs/getting-started')
  assert.equal(
    toSiteDocRoute('3.hardware/2.custom-peripherals.md', '/en/docs'),
    '/en/docs/hardware/custom-peripherals'
  )
  const gitignoredLinkFindings = checkMarkdownLinks(
    'See [generated CMake](components/gen_bmgr_codes/CMakeLists.txt) and [binary](build/rodakos.bin).',
    'README.md',
    { repoRoot: ROOT }
  )
  assert.deepEqual(
    gitignoredLinkFindings.map((f) => f.rule),
    ['md-gitignored-link', 'md-gitignored-link']
  )
  const validBuildRouteFindings = checkMarkdownLinks(
    'Continue to [Build and Flash](/en/docs/getting-started/build-and-flash).',
    'site/content/en/docs/1.getting-started/1.index.md',
    {
      repoRoot: ROOT,
      enSiteRoutes: new Set(['/en/docs', '/en/docs/getting-started/build-and-flash'])
    }
  )
  assert.deepEqual(validBuildRouteFindings, [])
})

test('2. Zero language-suffix markdown files (*.en.md, *.zh.md, *_CN.md, *_EN.md) outside vendored components', () => {
  const allMdRel = walkFiles(ROOT, (name) => /\.md$/i.test(name))
    .map(toRepoRel)
    .filter((rel) => !VENDORED_PREFIXES.some((prefix) => rel.startsWith(prefix)))

  const violations = allMdRel.filter((rel) => LANGUAGE_SUFFIX_MD_RE.test(path.posix.basename(rel)))
  assert.deepEqual(
    violations,
    [],
    `Banned language-suffix Markdown files found (use directory isolation under docs/en/ or site/content/en/ instead): ${violations.join(', ')}`
  )
})

test('3. 1:1 file existence and structural parity across all 45 tier1Pairs + 22 site docs pairs + 7 .navigation.yml pairs', () => {
  const manifest = loadManifest()
  assert.equal(manifest.zhNominalizedVerbBaseline, 0)
  assert.equal(
    manifest.tier1Pairs.length,
    45,
    `Expected exactly 45 static tier1Pairs in docs/bilingual-manifest.json, got ${manifest.tier1Pairs.length}`
  )

  // Legacy unsplit site/content/docs directory must not remain populated
  const legacySiteDocs = walkFiles(
    path.join(ROOT, 'site/content/docs'),
    (name) => /\.(?:md|ya?ml)$/i.test(name)
  ).map(toRepoRel)
  assert.deepEqual(
    legacySiteDocs,
    [],
    `Legacy unsplit site/content/docs files must be moved under site/content/zh/docs: ${legacySiteDocs.join(', ')}`
  )

  const zhSiteRoot = path.join(ROOT, manifest.siteDocsPairRoot.zhDir)
  const enSiteRoot = path.join(ROOT, manifest.siteDocsPairRoot.enDir)

  const zhSiteMdRels = walkFiles(zhSiteRoot, (name) => /\.md$/i.test(name))
    .map(toRepoRel)
    .sort()
  assert.equal(
    zhSiteMdRels.length,
    22,
    `Expected 22 Chinese site manual pages under ${manifest.siteDocsPairRoot.zhDir}, got ${zhSiteMdRels.length}`
  )

  const zhSiteNavRels = walkFiles(zhSiteRoot, (name) => name === '.navigation.yml')
    .map(toRepoRel)
    .sort()
  assert.equal(
    zhSiteNavRels.length,
    7,
    `Expected 7 .navigation.yml files under ${manifest.siteDocsPairRoot.zhDir}, got ${zhSiteNavRels.length}`
  )

  const siteMdPairs = zhSiteMdRels.map((zhRel) => ({
    zh: zhRel,
    en: zhRel.replace(
      `${manifest.siteDocsPairRoot.zhDir}/`,
      `${manifest.siteDocsPairRoot.enDir}/`
    )
  }))

  const all67MdPairs = [...manifest.tier1Pairs, ...siteMdPairs]
  assert.equal(all67MdPairs.length, 67)

  const mismatches = []

  for (const pair of all67MdPairs) {
    const zhAbs = path.join(ROOT, pair.zh)
    const enAbs = path.join(ROOT, pair.en)
    if (!isExistingFile(zhAbs)) {
      mismatches.push(`Missing Chinese source doc: ${pair.zh}`)
      continue
    }
    if (!isExistingFile(enAbs)) {
      mismatches.push(`Missing paired English doc: ${pair.en} (for ${pair.zh})`)
      continue
    }
    const zhStruct = parseMarkdownStructure(readFileSync(zhAbs, 'utf8'))
    const enStruct = parseMarkdownStructure(readFileSync(enAbs, 'utf8'))
    if (zhStruct.h1Count !== enStruct.h1Count) {
      mismatches.push(
        `h1Count mismatch: ${pair.zh} (${zhStruct.h1Count}) vs ${pair.en} (${enStruct.h1Count})`
      )
    }
    if (zhStruct.h2Count !== enStruct.h2Count) {
      mismatches.push(
        `h2Count mismatch: ${pair.zh} (${zhStruct.h2Count}) vs ${pair.en} (${enStruct.h2Count})`
      )
    }
    if (zhStruct.codeFenceCount !== enStruct.codeFenceCount) {
      mismatches.push(
        `codeFenceCount mismatch: ${pair.zh} (${zhStruct.codeFenceCount}) vs ${pair.en} (${enStruct.codeFenceCount})`
      )
    }
  }

  for (const zhNavRel of zhSiteNavRels) {
    const enNavRel = zhNavRel.replace(
      `${manifest.siteDocsPairRoot.zhDir}/`,
      `${manifest.siteDocsPairRoot.enDir}/`
    )
    const zhNavAbs = path.join(ROOT, zhNavRel)
    const enNavAbs = path.join(ROOT, enNavRel)
    if (!isExistingFile(enNavAbs)) {
      mismatches.push(`Missing paired English navigation file: ${enNavRel}`)
      continue
    }
    const zhTitle = parseNavYamlTitle(readFileSync(zhNavAbs, 'utf8'))
    const enTitle = parseNavYamlTitle(readFileSync(enNavAbs, 'utf8'))
    if (!zhTitle || !enTitle) {
      mismatches.push(`Empty title in navigation pair: ${zhNavRel} / ${enNavRel}`)
    }
  }

  assert.deepEqual(mismatches, [])

  // Ensure every active docs/*.md file is registered in tier1Pairs (except Tier 3 docs/ota-release-readiness.md)
  const declaredZhSet = new Set(manifest.tier1Pairs.map((p) => p.zh))
  const exemptSet = new Set(manifest.tier3Exempt)
  const rootDocsMd = readdirSync(path.join(ROOT, 'docs'), { withFileTypes: true })
    .filter((e) => e.isFile() && /\.md$/i.test(e.name))
    .map((e) => `docs/${e.name}`)
    .filter((rel) => !declaredZhSet.has(rel) && !exemptSet.has(rel))
  assert.deepEqual(
    rootDocsMd,
    [],
    `Unpaired docs/*.md files missing from tier1Pairs: ${rootDocsMd.join(', ')}`
  )

  // Ensure no orphan English docs exist in docs/en/** or site/content/en/docs/**
  const declaredEnMdSet = new Set(all67MdPairs.map((p) => p.en))
  const actualEnMd = [
    ...walkFiles(path.join(ROOT, 'docs/en'), (name) => /\.md$/i.test(name)).map(toRepoRel),
    ...walkFiles(enSiteRoot, (name) => /\.md$/i.test(name)).map(toRepoRel)
  ]
  const orphanEnMd = actualEnMd.filter((rel) => !declaredEnMdSet.has(rel))
  assert.deepEqual(
    orphanEnMd,
    [],
    `Orphan English Markdown files without a Chinese source pair: ${orphanEnMd.join(', ')}`
  )

  const expectedEnNavSet = new Set(
    zhSiteNavRels.map((rel) =>
      rel.replace(`${manifest.siteDocsPairRoot.zhDir}/`, `${manifest.siteDocsPairRoot.enDir}/`)
    )
  )
  const actualEnNav = walkFiles(enSiteRoot, (name) => name === '.navigation.yml').map(toRepoRel)
  const orphanEnNav = actualEnNav.filter((rel) => !expectedEnNavSet.has(rel))
  assert.deepEqual(orphanEnNav, [], `Orphan English .navigation.yml files: ${orphanEnNav.join(', ')}`)
})

test('4. Chinese controlled-language check (0 hard errors and 0 zh-nominalized-verb across all ZH docs and landing-zh.ts)', () => {
  const manifest = loadManifest()
  const zhSiteRoot = path.join(ROOT, manifest.siteDocsPairRoot.zhDir)

  const zhTargets = Array.from(
    new Set([
      ...manifest.tier1Pairs.map((p) => p.zh),
      ...walkFiles(zhSiteRoot, (name) => /\.md$/i.test(name) || name === '.navigation.yml').map(
        toRepoRel
      ),
      'site/app/data/landing-zh.ts'
    ])
  )

  const hardViolations = []
  const nominalizedViolations = []
  const unlocalizedTargets = []

  for (const rel of zhTargets) {
    const abs = path.join(ROOT, rel)
    assert.equal(isExistingFile(abs), true, `Missing Chinese target file: ${rel}`)
    const raw = readFileSync(abs, 'utf8')
    // Ensure every Chinese Tier 1 doc actually contains Chinese prose (not an untranslated English leftover)
    if (!/[\u4e00-\u9fff]/.test(raw)) {
      unlocalizedTargets.push(rel)
    }
    const res = checkChineseText(raw, rel)
    hardViolations.push(...res.hard)
    nominalizedViolations.push(...res.advisory.filter((f) => f.rule === 'zh-nominalized-verb'))
  }

  assert.deepEqual(
    unlocalizedTargets,
    [],
    `Chinese document path still contains English-only text without Chinese translation: ${unlocalizedTargets.join(', ')}`
  )
  assert.deepEqual(formatFindings(hardViolations), [])
  assert.equal(
    nominalizedViolations.length <= manifest.zhNominalizedVerbBaseline,
    true,
    `zh-nominalized-verb count (${nominalizedViolations.length}) exceeds baseline (${manifest.zhNominalizedVerbBaseline}):\n${formatFindings(nominalizedViolations).join('\n')}`
  )
})

test('5. English ASD-STE100 check (en-strict on contracts/**/*.md, en-flavored on docs/en/**, site/content/en/docs/**, and landing-en.ts)', () => {
  const manifest = loadManifest()
  const enSiteRoot = path.join(ROOT, manifest.siteDocsPairRoot.enDir)

  const contractStrictTargets = Array.from(
    new Set([
      ...manifest.enStrictFiles,
      ...walkFiles(path.join(ROOT, 'contracts'), (name) => /\.md$/i.test(name)).map(toRepoRel)
    ])
  ).sort()

  assert.equal(
    contractStrictTargets.length >= 3,
    true,
    'Expected at least 3 contracts/**/*.md files for en-strict check'
  )

  const flavoredTargets = Array.from(
    new Set([
      ...manifest.tier1Pairs.map((p) => p.en),
      ...walkFiles(enSiteRoot, (name) => /\.md$/i.test(name) || name === '.navigation.yml').map(
        toRepoRel
      ),
      'site/app/data/landing-en.ts'
    ])
  ).sort()

  const hardViolations = []

  for (const rel of contractStrictTargets) {
    const abs = path.join(ROOT, rel)
    assert.equal(isExistingFile(abs), true, `Missing strict contract Markdown file: ${rel}`)
    const res = checkEnglishText(readFileSync(abs, 'utf8'), rel, 'en-strict')
    hardViolations.push(...res.hard)
  }

  for (const rel of flavoredTargets) {
    const abs = path.join(ROOT, rel)
    assert.equal(isExistingFile(abs), true, `Missing English target file: ${rel}`)
    const res = checkEnglishText(readFileSync(abs, 'utf8'), rel, 'en-flavored')
    hardViolations.push(...res.hard)
  }

  assert.deepEqual(formatFindings(hardViolations), [])
})

test('6. Markdown relative links and /docs/... & /en/docs/... routes exist, never target gitignored paths, and never cross language boundaries', () => {
  const manifest = loadManifest()
  const zhSiteRoot = path.join(ROOT, manifest.siteDocsPairRoot.zhDir)
  const enSiteRoot = path.join(ROOT, manifest.siteDocsPairRoot.enDir)

  const zhToEnMap = new Map(manifest.tier1Pairs.map((p) => [p.zh, p.en]))
  const enToZhMap = new Map(manifest.tier1Pairs.map((p) => [p.en, p.zh]))
  const zhSiteRoutes = buildSiteDocRouteSet(ROOT, 'zh', '/docs')
  const enSiteRoutes = buildSiteDocRouteSet(ROOT, 'en', '/en/docs')

  const linkTargets = Array.from(
    new Set([
      ...manifest.tier1Pairs.flatMap((p) => [p.zh, p.en]),
      ...walkFiles(zhSiteRoot, (name) => /\.md$/i.test(name)).map(toRepoRel),
      ...walkFiles(enSiteRoot, (name) => /\.md$/i.test(name)).map(toRepoRel),
      ...walkFiles(path.join(ROOT, 'contracts'), (name) => /\.md$/i.test(name)).map(toRepoRel),
      'docs/ota-release-readiness.md'
    ])
  ).sort()

  const linkViolations = []
  for (const rel of linkTargets) {
    const abs = path.join(ROOT, rel)
    assert.equal(isExistingFile(abs), true, `Missing link-check target file: ${rel}`)
    const raw = readFileSync(abs, 'utf8')
    linkViolations.push(
      ...checkMarkdownLinks(raw, rel, {
        repoRoot: ROOT,
        zhToEnMap,
        enToZhMap,
        zhSiteRoutes,
        enSiteRoutes
      })
    )
  }

  assert.deepEqual(formatFindings(linkViolations), [])
})

test('7. Live repository source-path existence guard across all 134 paired docs, contracts/**/*.md, and docs/ota-release-readiness.md', () => {
  const manifest = loadManifest()
  const zhSiteRoot = path.join(ROOT, manifest.siteDocsPairRoot.zhDir)
  const enSiteRoot = path.join(ROOT, manifest.siteDocsPairRoot.enDir)

  const pairedDocs = [
    ...manifest.tier1Pairs.flatMap((p) => [p.zh, p.en]),
    ...walkFiles(zhSiteRoot, (name) => /\.md$/i.test(name)).map(toRepoRel),
    ...walkFiles(enSiteRoot, (name) => /\.md$/i.test(name)).map(toRepoRel)
  ]
  assert.equal(
    pairedDocs.length,
    134,
    `Expected 134 paired Markdown files (67 pairs), got ${pairedDocs.length}`
  )

  const targets = Array.from(
    new Set([
      ...pairedDocs,
      ...walkFiles(path.join(ROOT, 'contracts'), (name) => /\.md$/i.test(name)).map(toRepoRel),
      'docs/ota-release-readiness.md'
    ])
  ).sort()

  const pathExistsOnDisk = (candidate) => existsSync(path.join(ROOT, candidate))
  const stalePathFindings = []

  for (const rel of targets) {
    const abs = path.join(ROOT, rel)
    assert.equal(isExistingFile(abs), true, `Missing repo-path-check target file: ${rel}`)
    const raw = readFileSync(abs, 'utf8')
    stalePathFindings.push(...checkRepoPathCitations(raw, rel, pathExistsOnDisk))
  }

  assert.deepEqual(formatFindings(stalePathFindings), [])
})
