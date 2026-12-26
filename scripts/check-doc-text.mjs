#!/usr/bin/env node
/**
 * RodakOS 中英双语文档受控语言、链接闭环与仓库路径检查器（零外部依赖，供 node:test 守卫与 CLI 预检共用）。
 *
 * 规则来源：
 * - 中文：ste-zh 文档化规则 + RodakOS 英式隐喻直译禁用表 + 零虚化动词（.agents/skills/rodakos-bilingual-docs/）
 * - 英文：ASD-STE100 结构规则（en-strict <= 25 词 + 零同义动词轮换；en-flavored <= 30 词；永不拦截 may/might/could 情态词）
 * - 路径与链接：检查行内代码仓库路径真实存在性（拦截陈旧 main/phone_os/* 等路径）及 Markdown 链接同语种闭环
 *
 * CLI 用法：
 *   node scripts/check-doc-text.mjs [--mode auto|zh|en-strict|en-flavored|exempt] [--strict-links] [--json] <file-or-dir...>
 */

import fs from 'node:fs'
import path from 'node:path'
import { fileURLToPath } from 'node:url'

const SCRIPT_DIR = path.dirname(fileURLToPath(import.meta.url))
const DEFAULT_REPO_ROOT = path.resolve(SCRIPT_DIR, '..')

const CODE_FENCE_RE = /^ {0,3}(`{3,}|~{3,})/
const INLINE_CODE_RE = /`[^`]*`/g
const INLINE_CODE_SPAN_RE = /(`+)(?!`)(.+?)(?<!`)\1(?!`)/g
const HTML_COMMENT_RE = /<!--[\s\S]*?-->/g

const REPO_DIR_NAMES =
  'main|components|rodakos_modules|products|contracts|docs|site|tests|tools|patches|cmake|recovery|images|scripts|\\.github|\\.agents|\\.arch-gov'
const REPO_DIR_PREFIX_RE = new RegExp(`^(?:${REPO_DIR_NAMES})/[A-Za-z0-9_./-]+`)
const REPO_DIR_FULL_RE = new RegExp(`^(?:${REPO_DIR_NAMES})/[A-Za-z0-9_./-]+$`)
const REPO_ROOT_FILE_FULL_RE =
  /^(?:CMakeLists\.txt|README(?:_CN|_EN)?\.md|TROUBLESHOOTING\.md|AGENTS\.md|CLAUDE\.md|dependencies\.lock|ruff\.toml|partitions_[A-Za-z0-9_.-]+\.csv|sdkconfig(?:\.defaults(?:\.(?!board$|user$)[A-Za-z0-9_.-]+)?)?|[A-Za-z0-9_-]+\.ps1)$/

const REPO_PATH_PLACEHOLDER_RE = /[*<>{}[\]$]|\.\.\./
const GENERATED_OUTPUT_PATH_RE =
  /^(?:build(?:-[A-Za-z0-9_.-]+)?|components\/gen_bmgr_codes|components\/esp_board_manager\/boards\/rymcu_bigsmart|host-check-results|managed_components|site\/\.(?:output|nuxt|data|cache)|site\/(?:dist|node_modules)|tests\/[^/]+\/build[^/]*)(?:\/|$)/

const RETIRED_OR_NONEXISTENT_LINE_RE =
  /已退役|已移除|已删除|已下线|已迁出|已迁移|已将原|不再保留|不再存在|不存在|禁止新增|勿新增|请勿新增|不得新增|在该仓库|上游仓库|\b(?:retired|removed|deleted|legacy|former|migrated\s+from|moved\s+from|no\s+parallel|do\s+not\s+add|do\s+not\s+create|never\s+add|does\s+not\s+exist|non-existent)\b|espressif\/[A-Za-z0-9_.-]+/i

const EXTERNAL_IDF_TOOLS_LINE_RE = /\b(?:esp-idf|idf|xtensa|risc-v)\b/i
const PRODUCT_REL_APP_MAIN_LINE_RE = /产品|\bproduct(?:'s|s)?\b/i

const HTML_ENTITY_RE = /&[a-zA-Z0-9#]+;/g
const IMAGE_LINK_RE = /!\[([^\]]*)\]\(([^)]+)\)/g
const MD_LINK_RE = /\[([^\]]*)\]\(([^)]+)\)/g
const HEADING_RE = /^(#{1,6})\s+(.+?)\s*$/
const LIST_ITEM_START_RE = /^(?<indent> {0,3})(?<marker>[-*+]|[0-9]+[.)])(?<gap> +)(?<body>.*)$/
const TABLE_SEP_CELL_RE = /^:?-{3,}:?$/
const CJK_RE = /[\u4e00-\u9fff]/
const EXTERNAL_SCHEME_RE = /^(?:https?:|mailto:|tel:|javascript:|data:)/i

const ALLOWED_LANG_SWITCH_LABELS = new Set([
  '中文',
  '简体中文',
  '切换为中文',
  'Switch to Chinese',
  'English',
  '英文',
  'Switch to English'
])

// 仅允许显式加引号包裹的固件唤醒词与语音身份字面量在英文文档中作为协议/UI 示例出现
const QUOTED_WAKE_LITERAL_RE =
  /(?:["'“‘])(?:你好[，,]?\s*小容|小容|你好[，,]?\s*达克|罗达克)(?:["'”’])/g

const WALK_SKIPPED_DIRS = new Set([
  '.git',
  'node_modules',
  '.nuxt',
  '.output',
  '.data',
  'dist',
  'build',
  'managed_components',
  'gen_bmgr_codes'
])

export const ZH_HARD_RULES = [
  {
    id: 'zh-calque-north-star',
    pattern: /北极星/g,
    message: '禁用英式隐喻直译「北极星」（North Star），请改写为「核心目标」或「核心验收标准」。'
  },
  {
    id: 'zh-calque-pulse-bar',
    pattern: /脉搏条/g,
    message: '禁用英式直译「脉搏条」（pulse bar），请改写为「状态栏」或「状态摘要栏」。'
  },
  {
    id: 'zh-calque-escape-hatch',
    pattern: /逃生舱/g,
    message:
      '禁用英式隐喻直译「逃生舱」（escape hatch），请改写为「源码编辑入口」或「应急兜底入口」。'
  },
  {
    id: 'zh-calque-ssot',
    pattern: /(?:单一|唯一)(?:事实|真值)(?:来源|源)/g,
    message:
      '禁用英式直译「单一/唯一事实（或真值）来源」（single source of truth），请改写为「唯一权威配置」或「唯一数据源」。'
  },
  {
    id: 'zh-calque-first-class',
    pattern: /一等公民/g,
    message: '禁用英式直译「一等公民」（first-class citizen），请改写为「原生支持」。'
  },
  {
    id: 'zh-calque-mental-load',
    pattern: /心智负担/g,
    message: '禁用英式直译「心智负担」（mental load），请改写为「理解成本」。'
  },
  {
    id: 'zh-calque-happy-path',
    pattern: /黄金路径|快乐路径/g,
    message: '禁用英式直译「黄金路径/快乐路径」，请改写为「推荐主流程」或「正常执行路径」。'
  },
  {
    id: 'zh-calque-fake-physical',
    pattern: /物理(?:正交|槽位|屏蔽|隔离槽|分层|解耦)/g,
    message:
      '软件内存结构或代码层过滤不得使用「物理正交/物理槽位/物理屏蔽/物理分层/物理耦合」，请改写为「结构独立」「独立槽位」或「代码层过滤」。'
  },
  {
    id: 'zh-calque-guardrail',
    pattern: /护栏/g,
    message:
      '禁用英式隐喻直译「护栏」（guardrail），请改写为「回归门禁」「编译期校验」或「安全上限」。'
  },
  {
    id: 'zh-marketing-seamless',
    pattern: /无缝(?:切换|衔接|融合|并入|集成|对接|迁移|流转|协同)/g,
    message: '禁用营销修饰词「无缝…」（seamlessly），请直接写出具体的状态切换或衔接机制。'
  },
  {
    id: 'zh-calque-robust',
    pattern: /鲁棒/g,
    message: '禁用音译词「鲁棒」（robust），请改写为「稳定」「抗干扰」或「容错」。'
  },
  {
    id: 'zh-empty-buzzword',
    pattern: /赋能|抓手|颗粒度/g,
    message: '禁用空洞黑话「赋能/抓手/颗粒度」，请改用具体动词与对象（或写作「粒度」）。'
  }
]

export const ZH_ADVISORY_RULES = [
  {
    id: 'zh-nominalized-verb',
    pattern:
      /(?:对|基于)[^\s，。；：！？（）|]{1,14}进行(?:了)?[\u4e00-\u9fff]{2,4}|通过[^\s，。；：！？（）|]{1,14}的方式/g,
    message:
      '虚化动词/冗余介词结构（ste-zh R3）：禁止「对/基于 X 进行 Y」或「通过 X 的方式」，请直接用具体动词或「用 X」。'
  }
]

const IRREGULAR_PARTICIPLES =
  'given|taken|made|done|found|seen|known|shown|written|built|sent|set|run|read|kept|held|left|put|cut|hit|let|shut|split|spread|begun|become|come|gone|got|gotten|lost|met|paid|said|sold|told|thought|brought|bought|caught|taught|won|worn|torn|born|drawn|grown|thrown|flown|driven|risen|chosen|broken|spoken|frozen|hidden|ridden|forgotten|fallen|eaten|beaten|understood|stood|struck|stuck|swung|hung|led|fed|bled|fled|sped|bound|wound|dug|spun|slid|bit|lit|quit'
const PASSIVE_PARTICIPLES =
  'given|taken|made|done|found|seen|known|shown|written|built|sent|set|run|read|kept|held|left|put'

export const EN_HARD_RULES = [
  {
    id: 'en-semicolon',
    pattern: /;/g,
    message: 'ASD-STE100 Rule 8.1 bans semicolons (;). Split into separate sentences.'
  },
  {
    id: 'en-phrasal-verb',
    pattern:
      /\b(spin(?:ning|s)? up|spun up|reach(?:ing|es|ed)? out|div(?:e|es|ing|ed) into|dove into|kick(?:ing|s|ed)? off|circl(?:e|es|ing|ed) back|touch(?:ing|es|ed)? base|wir(?:e|es|ing|ed) up|hook(?:ing|s|ed)? up)\b/gi,
    message:
      'Colloquial phrasal verb (ASD-STE100 Rule 9.3). Use a single plain verb (start, contact, inspect, begin, connect).'
  },
  {
    id: 'en-marketing-adjective',
    pattern:
      /\b(seamless(?:ly)?|robust(?:ly)?|cutting-edge|effortless(?:ly)?|blazing[- ]fast|world-class|state-of-the-art|game-chang(?:ing|er)|out-of-the-box|first-class)\b/gi,
    message: 'Marketing adjective. Delete it or replace it with a verifiable technical fact.'
  },
  {
    id: 'en-nominalization',
    pattern:
      /\b(perform|performs|performed|conduct|conducts|conducted|carry out|carries out|carried out)\s+(?:a|an|the)\s+\w+(?:tion|sion|ment|ance|ence|ysis)\b/gi,
    message: 'Frozen action noun (ASD-STE100 Rule 3.7). Use the direct verb instead.'
  }
]

export const EN_ADVISORY_RULES = [
  {
    id: 'en-passive-voice',
    pattern: new RegExp(
      `\\b(is|are|was|were|been|being)\\s+(\\w+ed|${PASSIVE_PARTICIPLES})\\b(?!\\s+(?:to|for|by)\\s+\\w+ing)`,
      'gi'
    ),
    message: 'Possible passive voice. Name the actor and use an active verb where practical.'
  },
  {
    id: 'en-present-perfect',
    pattern: new RegExp(
      `(?<!\\bmay )(?<!\\bmight )(?<!\\bcould )(?<!\\bshould )(?<!\\bwould )(?<!\\bmust )\\b(has|have|had)\\s+(?:been\\s+)?(?:\\w+(?:ed|en)|${IRREGULAR_PARTICIPLES})\\b`,
      'gi'
    ),
    message:
      'Compound tense. Prefer simple present or simple past unless current relevance is essential.'
  }
]

const EN_SYNONYM_GROUPS = [
  ['check', 'verify', 'confirm', 'validate'],
  ['delete', 'remove', 'erase'],
  ['start', 'launch', 'begin', 'initiate'],
  ['stop', 'halt', 'terminate'],
  ['show', 'display'],
  ['use', 'utilize', 'employ'],
  ['fix', 'repair', 'correct'],
  ['send', 'transmit'],
  ['get', 'retrieve', 'fetch', 'obtain'],
  ['change', 'modify', 'alter']
]

function splitTableRow(line) {
  const trimmed = line.trim()
  if (!trimmed.includes('|')) return null
  const inner = trimmed.replace(/^\|/, '').replace(/\|$/, '')
  const cells = inner.split(/(?<!\\)\|/).map((c) => c.trim())
  return cells.length >= 2 ? cells : null
}

function detectTableRows(lines) {
  const tableLines = new Map()
  let i = 1
  while (i < lines.length) {
    const sep = splitTableRow(lines[i])
    const hdr = splitTableRow(lines[i - 1])
    if (
      !sep ||
      !hdr ||
      sep.length !== hdr.length ||
      !sep.every((cell) => TABLE_SEP_CELL_RE.test(cell))
    ) {
      i += 1
      continue
    }
    tableLines.set(i - 1, hdr)
    tableLines.set(i, [])
    i += 1
    while (i < lines.length) {
      const row = splitTableRow(lines[i])
      if (!row || row.length !== sep.length) break
      tableLines.set(i, row)
      i += 1
    }
  }
  return tableLines
}

function sanitizeInlineMarkdown(rawLine, lineNumber, links, langSwitchTexts) {
  let clean = rawLine.replace(INLINE_CODE_RE, 'CODE')
  clean = clean.replace(HTML_ENTITY_RE, ' ')
  clean = clean.replace(IMAGE_LINK_RE, (_m, alt, url) => {
    links.push({ line: lineNumber, label: alt, url: url.trim(), isImage: true })
    return alt
  })
  clean = clean.replace(MD_LINK_RE, (_m, label, url) => {
    const trimmedLabel = label.trim()
    const trimmedUrl = url.trim()
    links.push({ line: lineNumber, label: trimmedLabel, url: trimmedUrl, isImage: false })
    if (ALLOWED_LANG_SWITCH_LABELS.has(trimmedLabel)) {
      langSwitchTexts.add(lineNumber)
      return 'LANGSWITCH'
    }
    return label
  })
  // Strip inline HTML tags (such as <a id="..."></a> or <kbd>...</kbd> wrappers) and bare URLs
  clean = clean.replace(/<https?:\/\/[^>]+>/g, 'URL')
  clean = clean.replace(/<\/?[a-zA-Z][^>]*>/g, ' ')
  clean = clean.replace(/https?:\/\/\S+/g, 'URL')
  return clean
}

/**
 * 解析 Markdown 文档的章节结构、代码块计数、链接与可扫描纯文本行。
 */
export function parseMarkdownStructure(rawText) {
  const normalized = rawText
    .replace(/\r\n/g, '\n')
    .replace(HTML_COMMENT_RE, (comment) => '\n'.repeat((comment.match(/\n/g) ?? []).length))
  const lines = normalized.split('\n')
  const links = []
  const langSwitchLines = new Set()
  const proseLines = []

  let h1Count = 0
  let h2Count = 0
  let h3Count = 0
  let codeFenceCount = 0
  let index = 0

  if (lines[0]?.trim() === '---') {
    index = 1
    while (index < lines.length && lines[index].trim() !== '---') {
      const fmMatch = lines[index].match(/^\s*(?:title|description|category|badge)\s*:\s*(.+)$/)
      if (fmMatch) {
        const val = fmMatch[1].trim().replace(/^['"]|['"]$/g, '')
        if (val && val !== '>' && val !== '|') {
          proseLines.push({
            line: index + 1,
            text: sanitizeInlineMarkdown(val, index + 1, links, langSwitchLines),
            isHeading: false,
            isTable: false,
            cells: null
          })
        }
      }
      index += 1
    }
    if (index < lines.length) index += 1
  }

  let activeFence = null
  const nonFenceIndices = new Set()
  for (let i = index; i < lines.length; i += 1) {
    const line = lines[i]
    const fenceMatch = line.match(CODE_FENCE_RE)
    if (!activeFence && fenceMatch) {
      activeFence = fenceMatch[1]
      codeFenceCount += 1
      continue
    }
    if (activeFence) {
      const closeRe = new RegExp(`^ {0,3}${activeFence[0]}{${activeFence.length},}\\s*$`)
      if (closeRe.test(line)) {
        activeFence = null
      }
      continue
    }
    nonFenceIndices.add(i)
  }

  const maskedLines = lines.map((line, idx) => (nonFenceIndices.has(idx) ? line : ''))
  const tableMap = detectTableRows(maskedLines)

  for (let i = index; i < lines.length; i += 1) {
    if (!nonFenceIndices.has(i)) continue
    const rawLine = lines[i]
    const lineNo = i + 1
    const headingMatch = rawLine.match(HEADING_RE)
    if (headingMatch) {
      const level = headingMatch[1].length
      if (level === 1) h1Count += 1
      else if (level === 2) h2Count += 1
      else if (level === 3) h3Count += 1
      proseLines.push({
        line: lineNo,
        text: sanitizeInlineMarkdown(headingMatch[2], lineNo, links, langSwitchLines),
        isHeading: true,
        isTable: false,
        cells: null
      })
      continue
    }

    if (tableMap.has(i)) {
      const rawCells = tableMap.get(i) ?? []
      if (rawCells.length === 0) continue
      const cleanCells = rawCells.map((cell) =>
        sanitizeInlineMarkdown(cell, lineNo, links, langSwitchLines)
      )
      proseLines.push({
        line: lineNo,
        text: cleanCells.join(' | '),
        isHeading: false,
        isTable: true,
        cells: cleanCells
      })
      continue
    }

    const trimmed = rawLine.trim()
    if (!trimmed || /^[-*_]{3,}$/.test(trimmed)) continue

    const withoutQuote = rawLine.replace(
      /^\s*>\s?(?:\[!(?:NOTE|TIP|IMPORTANT|WARNING|CAUTION|TIP)\]\s*)?/i,
      ''
    )
    const withoutList = withoutQuote.replace(/^\s*(?:[-*+]|\d+[.)])\s+(?:\[[ xX]\]\s+)?/, '')
    const cleanText = sanitizeInlineMarkdown(withoutList, lineNo, links, langSwitchLines)
    if (!cleanText.trim()) continue

    proseLines.push({
      line: lineNo,
      text: cleanText,
      rawLine: sanitizeInlineMarkdown(rawLine, lineNo, [], new Set()),
      isHeading: false,
      isTable: false,
      cells: null
    })
  }

  return {
    h1Count,
    h2Count,
    h3Count,
    codeFenceCount,
    proseLines,
    links,
    nonFenceLines: maskedLines
  }
}

export const extractMarkdownStructure = parseMarkdownStructure

function normalizeCandidateToken(rawSpan) {
  const withoutDotSource = rawSpan.replace(/^\.\s+/, '').trim()
  const leadingToken = (withoutDotSource.split(/\s+/)[0] ?? '').replace(/^['"(]+|[)'",.;:]+$/g, '')
  const withoutLeadingDot = leadingToken.replace(/^\.[\\/]/, '')
  const posixToken = withoutLeadingDot.replace(/\\/g, '/')
  return posixToken
    .replace(/(?::\d+(?:-\d+)?(?::\d+)?|#L\d+(?:-L?\d+)?|#[A-Za-z0-9_-]+)$/i, '')
    .replace(/\/+$/, '')
}

function isRepoRootPathCandidate(candidate) {
  return REPO_DIR_FULL_RE.test(candidate) || REPO_ROOT_FILE_FULL_RE.test(candidate)
}

/**
 * 提取 Markdown 非围栏代码块中的 RodakOS 仓库路径行内代码引用。
 *
 * 自动跳过：
 * - 通配符 / 模板占位符（`*`, `<board>`, `...`）
 * - `.gitignore` 忽略的构建或 Board Manager 生成产物（`build/...`, `components/gen_bmgr_codes/...`, `site/.output/...` 等）
 * - 同一行已显式标注已退役/已移除/禁止新增（如 `Do not add a hand-written main/board/`、`已退役`、`removed`）的历史路径说明
 * - ESP-IDF 上游自身的 `tools/tools.json` 与产品子目录相对路径 `main/app_main.cc`
 */
export function extractRepoPathCitations(rawText) {
  const normalized = rawText
    .replace(/\r\n/g, '\n')
    .replace(HTML_COMMENT_RE, (comment) => '\n'.repeat((comment.match(/\n/g) ?? []).length))
  const lines = normalized.split('\n')
  const citations = []
  let activeFence = null

  for (let i = 0; i < lines.length; i += 1) {
    const line = lines[i]
    const fenceMatch = line.match(CODE_FENCE_RE)
    if (!activeFence && fenceMatch) {
      activeFence = fenceMatch[1]
      continue
    }
    if (activeFence) {
      const closeRe = new RegExp(`^ {0,3}${activeFence[0]}{${activeFence.length},}\\s*$`)
      if (closeRe.test(line)) {
        activeFence = null
      }
      continue
    }

    INLINE_CODE_SPAN_RE.lastIndex = 0
    let match = INLINE_CODE_SPAN_RE.exec(line)
    while (match) {
      const rawSpan = match[2].trim()
      if (!REPO_PATH_PLACEHOLDER_RE.test(rawSpan)) {
        const candidate = normalizeCandidateToken(rawSpan)
        if (
          candidate &&
          !REPO_PATH_PLACEHOLDER_RE.test(candidate) &&
          !GENERATED_OUTPUT_PATH_RE.test(candidate) &&
          (REPO_DIR_PREFIX_RE.test(candidate) || isRepoRootPathCandidate(candidate)) &&
          isRepoRootPathCandidate(candidate)
        ) {
          const surroundingLine = `${line.slice(0, match.index)} ${line.slice(match.index + match[0].length)}`
          const isExternalIdfTools =
            candidate === 'tools/tools.json' && EXTERNAL_IDF_TOOLS_LINE_RE.test(surroundingLine)
          const isProductRelativeAppMain =
            candidate === 'main/app_main.cc' && PRODUCT_REL_APP_MAIN_LINE_RE.test(surroundingLine)

          if (
            !isExternalIdfTools &&
            !isProductRelativeAppMain &&
            !RETIRED_OR_NONEXISTENT_LINE_RE.test(surroundingLine)
          ) {
            citations.push({ line: i + 1, rawSpan, candidate })
          }
        }
      }
      match = INLINE_CODE_SPAN_RE.exec(line)
    }
  }

  return citations
}

/**
 * 校验 Markdown 文档中引用的仓库源码路径是否真实存在。
 */
export function checkRepoPathCitations(rawText, filename, pathExists) {
  const existsFn =
    typeof pathExists === 'function'
      ? pathExists
      : (candidate) => fs.existsSync(path.join(DEFAULT_REPO_ROOT, candidate))
  const findings = []
  for (const citation of extractRepoPathCitations(rawText)) {
    if (!existsFn(citation.candidate)) {
      findings.push({
        file: filename,
        line: citation.line,
        rule: 'doc-stale-repo-path',
        severity: 'hard',
        match: citation.candidate,
        message: `引用的仓库源码路径不存在: ${citation.candidate}`
      })
    }
  }
  return findings
}

function decodeLinkPath(rawPath) {
  try {
    return decodeURIComponent(rawPath)
  } catch {
    return rawPath
  }
}

export function toSiteDocRoute(relUnderDocsDir, routePrefix = '/docs') {
  const withoutExt = relUnderDocsDir.replace(/\\/g, '/').replace(/\.md$/i, '')
  const segments = withoutExt.split('/').map((segment) => segment.replace(/^\d+\./, ''))
  if (segments.at(-1) === 'index') {
    segments.pop()
  }
  return segments.length > 0 ? `${routePrefix}/${segments.join('/')}` : routePrefix
}

function walkFilesByExt(dirAbs, extRe) {
  if (!fs.existsSync(dirAbs)) return []
  return fs.readdirSync(dirAbs, { withFileTypes: true }).flatMap((entry) => {
    const full = path.join(dirAbs, entry.name)
    if (entry.isDirectory()) {
      return WALK_SKIPPED_DIRS.has(entry.name) ? [] : walkFilesByExt(full, extRe)
    }
    return extRe.test(entry.name) ? [full] : []
  })
}

export function buildSiteDocRouteSet(repoRoot, locale, routePrefix) {
  const baseDir = path.join(repoRoot, 'site', 'content', locale, 'docs')
  const routes = new Set()
  if (!fs.existsSync(baseDir)) return routes
  routes.add(routePrefix)
  for (const abs of walkFilesByExt(baseDir, /\.md$/i)) {
    const relUnderDocs = path.relative(baseDir, abs).replace(/\\/g, '/')
    routes.add(toSiteDocRoute(relUnderDocs, routePrefix))
  }
  return routes
}

/**
 * 校验 Markdown 文档中的相对链接、`/docs/...` 与 `/en/docs/...` 路由链接、`.gitignore` 路径禁令及语种边界。
 */
export function checkMarkdownLinks(rawText, filename, options = {}) {
  const repoRoot = options.repoRoot ? path.resolve(options.repoRoot) : DEFAULT_REPO_ROOT
  const zhToEnMap = options.zhToEnMap ?? new Map()
  const enToZhMap = options.enToZhMap ?? new Map()
  const zhSiteRoutes = options.zhSiteRoutes ?? buildSiteDocRouteSet(repoRoot, 'zh', '/docs')
  const enSiteRoutes = options.enSiteRoutes ?? buildSiteDocRouteSet(repoRoot, 'en', '/en/docs')

  const relNorm = filename.replace(/\\/g, '/')
  const fileAbs = path.isAbsolute(filename) ? filename : path.join(repoRoot, relNorm)
  const relFromRoot = path.relative(repoRoot, fileAbs).replace(/\\/g, '/')
  const isEnglishDoc =
    relFromRoot.startsWith('docs/en/') ||
    relFromRoot.startsWith('site/content/en/') ||
    relFromRoot.startsWith('contracts/')
  const isSiteDoc =
    relFromRoot.startsWith('site/content/zh/docs/') ||
    relFromRoot.startsWith('site/content/en/docs/')

  const parsed = parseMarkdownStructure(rawText)
  const findings = []

  for (const link of parsed.links) {
    if (EXTERNAL_SCHEME_RE.test(link.url) || link.url.startsWith('#')) {
      continue
    }
    const rawTarget = link.url.split('#')[0]?.split('?')[0]?.trim() ?? ''
    const cleanPath = decodeLinkPath(rawTarget).replace(/\\/g, '/')
    if (!cleanPath) continue

    // 1. 官网路由链接 `/docs/...` 与 `/en/docs/...`（须先于磁盘路径解析，避免 `/build-and-flash` 误中 `build-*`）
    if (!link.isImage) {
      const isZhDocsRoute = cleanPath === '/docs' || cleanPath.startsWith('/docs/')
      const isEnDocsRoute = cleanPath === '/en/docs' || cleanPath.startsWith('/en/docs/')
      if (isZhDocsRoute || isEnDocsRoute) {
        const normalizedRoute = cleanPath.replace(/\/+$/, '') || '/'
        if (!ALLOWED_LANG_SWITCH_LABELS.has(link.label)) {
          if (isEnglishDoc && isZhDocsRoute) {
            findings.push({
              file: filename,
              line: link.line,
              rule: 'site-cross-lang-route',
              severity: 'hard',
              match: link.url,
              message: '英文文档内部路由链接跨语种指向中文 /docs/...，应指向 /en/docs/...。'
            })
            continue
          }
          if (!isEnglishDoc && isSiteDoc && isEnDocsRoute) {
            findings.push({
              file: filename,
              line: link.line,
              rule: 'site-cross-lang-route',
              severity: 'hard',
              match: link.url,
              message: '中文官网手册内部路由链接跨语种指向英文 /en/docs/...，应指向 /docs/...。'
            })
            continue
          }
        }

        const routeSet = isEnDocsRoute ? enSiteRoutes : zhSiteRoutes
        if (routeSet.size > 0 && !routeSet.has(normalizedRoute)) {
          findings.push({
            file: filename,
            line: link.line,
            rule: 'broken-site-route',
            severity: 'hard',
            match: link.url,
            message: `未找到官网手册路由对应的源文件: ${normalizedRoute}`
          })
        }
        continue
      }

      // 官网其他页面路由（如 `/protocols/...`）跳过磁盘 .md 文件解析
      if (isSiteDoc && cleanPath.startsWith('/protocols')) {
        continue
      }
    }

    // 2. 相对文件路径与 `.gitignore` 生成产物路径禁令（build/, components/gen_bmgr_codes/ 等）
    const targetAbs = cleanPath.startsWith('/')
      ? path.join(repoRoot, cleanPath.slice(1))
      : path.resolve(path.dirname(fileAbs), cleanPath)
    const targetRel = path.relative(repoRoot, targetAbs).replace(/\\/g, '/')

    if (
      GENERATED_OUTPUT_PATH_RE.test(targetRel) ||
      /(?:^|\/)(?:gen_bmgr_codes|managed_components|host-check-results|\.output|\.nuxt|node_modules)(?:\/|$)/.test(
        cleanPath
      )
    ) {
      findings.push({
        file: filename,
        line: link.line,
        rule: 'md-gitignored-link',
        severity: 'hard',
        match: link.url,
        message: `Markdown 链接不得指向 gitignored 生成产物路径（${targetRel}），请改用行内代码反引号。`
      })
      continue
    }

    if (link.isImage) continue

    if (!ALLOWED_LANG_SWITCH_LABELS.has(link.label)) {
      if (relFromRoot.startsWith('docs/en/') && zhToEnMap.has(targetRel)) {
        findings.push({
          file: filename,
          line: link.line,
          rule: 'en-cross-lang-link',
          severity: 'hard',
          match: link.url,
          message: `英文文档内部链接指向了中文源文档 ${targetRel}，应指向英文版 ${zhToEnMap.get(targetRel)}`
        })
        continue
      }
      if (
        !isEnglishDoc &&
        !relFromRoot.startsWith('docs/en/') &&
        enToZhMap.has(targetRel) &&
        targetRel.startsWith('docs/en/')
      ) {
        findings.push({
          file: filename,
          line: link.line,
          rule: 'zh-cross-lang-link',
          severity: 'hard',
          match: link.url,
          message: `中文文档内部链接指向了英文镜像 ${targetRel}，应指向中文源文档 ${enToZhMap.get(targetRel)}`
        })
        continue
      }
    }

    if (!fs.existsSync(targetAbs)) {
      findings.push({
        file: filename,
        line: link.line,
        rule: 'broken-md-link',
        severity: 'hard',
        match: link.url,
        message: `链接目标文件不存在: ${targetRel}`
      })
    }
  }

  return findings
}

function parseTypeScriptStringLines(rawText) {
  const lines = rawText.replace(/\r\n/g, '\n').split('\n')
  const proseLines = []
  const literalRe = /(['"`])((?:\\.|(?!\1).)*)\1/g
  for (let i = 0; i < lines.length; i += 1) {
    const trimmed = lines[i].trim()
    if (trimmed.startsWith('//') || trimmed.startsWith('*') || trimmed.startsWith('import ')) {
      continue
    }
    const matches = [...lines[i].matchAll(literalRe)]
      .map((m) => m[2].replace(/\\(['"`])/g, '$1'))
      .filter(Boolean)
    if (matches.length > 0) {
      proseLines.push({
        line: i + 1,
        text: matches.join('. '),
        isHeading: false,
        isTable: false,
        cells: null
      })
    }
  }
  return {
    h1Count: 0,
    h2Count: 0,
    h3Count: 0,
    codeFenceCount: 0,
    proseLines,
    links: [],
    nonFenceLines: []
  }
}

function parseYamlStringLines(rawText) {
  const lines = rawText.replace(/\r\n/g, '\n').split('\n')
  const proseLines = []
  for (let i = 0; i < lines.length; i += 1) {
    const trimmed = lines[i].trim()
    if (!trimmed || trimmed.startsWith('#')) continue
    const kv = trimmed.match(/^[A-Za-z0-9_.-]+\s*:\s*(.+)$/)
    if (kv) {
      const val = kv[1].trim().replace(/^['"]|['"]$/g, '')
      if (val && !val.startsWith('i-lucide-') && !val.startsWith('i-simple-icons-')) {
        proseLines.push({
          line: i + 1,
          text: val,
          isHeading: true,
          isTable: false,
          cells: null
        })
      }
    }
  }
  return {
    h1Count: 0,
    h2Count: 0,
    h3Count: 0,
    codeFenceCount: 0,
    proseLines,
    links: [],
    nonFenceLines: []
  }
}

function parseDocument(rawText, filename) {
  if (/\.(?:ts|mts|js|mjs)$/.test(filename)) {
    return parseTypeScriptStringLines(rawText)
  }
  if (/\.(?:yml|yaml)$/.test(filename)) {
    return parseYamlStringLines(rawText)
  }
  return parseMarkdownStructure(rawText)
}

/**
 * 检查中文文本（返回 { hard: Finding[], advisory: Finding[], structure }）。
 */
export function checkChineseText(rawText, filename) {
  const parsed = parseDocument(rawText, filename)
  const hard = []
  const advisory = []

  for (const entry of parsed.proseLines) {
    const segments = entry.cells ?? [entry.text]
    for (const seg of segments) {
      for (const rule of ZH_HARD_RULES) {
        rule.pattern.lastIndex = 0
        let match = rule.pattern.exec(seg)
        while (match) {
          hard.push({
            file: filename,
            line: entry.line,
            rule: rule.id,
            severity: 'hard',
            match: match[0],
            message: rule.message
          })
          match = rule.pattern.exec(seg)
        }
      }
      for (const rule of ZH_ADVISORY_RULES) {
        rule.pattern.lastIndex = 0
        let match = rule.pattern.exec(seg)
        while (match) {
          advisory.push({
            file: filename,
            line: entry.line,
            rule: rule.id,
            severity: 'advisory',
            match: match[0],
            message: rule.message
          })
          match = rule.pattern.exec(seg)
        }
      }
    }
  }

  return { hard, advisory, structure: parsed }
}

function findDanglingConjunctions(nonFenceLines, filename) {
  const findings = []
  let i = 0
  while (i < nonFenceLines.length) {
    const line = nonFenceLines[i]
    const start = line.match(LIST_ITEM_START_RE)
    if (!start?.groups) {
      i += 1
      continue
    }
    const contentIndent =
      start.groups.indent.length + start.groups.marker.length + start.groups.gap.length
    let lastNonEmptyIdx = i
    let lastBody = start.groups.body
    let j = i + 1
    while (j < nonFenceLines.length) {
      const next = nonFenceLines[j]
      if (!next.trim()) {
        j += 1
        continue
      }
      if (LIST_ITEM_START_RE.test(next)) break
      const leading = next.length - next.trimStart().length
      if (leading < contentIndent) break
      lastNonEmptyIdx = j
      lastBody = next.trim()
      j += 1
    }
    const cleanBody = lastBody
      .replace(INLINE_CODE_RE, 'CODE')
      .replace(/<!--[\s\S]*?-->/g, '')
      .trim()
    if (/\b(?:and|or)\s*$/i.test(cleanBody)) {
      findings.push({
        file: filename,
        line: lastNonEmptyIdx + 1,
        rule: 'en-dangling-conjunction',
        severity: 'hard',
        match: cleanBody.split(/\s+/).slice(-1)[0],
        message:
          'List item ends with a dangling conjunction ("and" / "or"). Remove the trailing conjunction.'
      })
    }
    i = j
  }
  return findings
}

function countEnglishWords(sentence) {
  const stripped = sentence
    .replace(/\*\*|__|[*_~]/g, ' ')
    .replace(/(?<=[A-Za-z0-9])\.(?=[A-Za-z0-9])/g, '')
    .replace(/[^A-Za-z0-9'-]+/g, ' ')
    .trim()
  if (!stripped) return 0
  return stripped.split(/\s+/).filter((token) => /[A-Za-z0-9]/.test(token)).length
}

function stripAllowedEnglishCjkLiterals(seg, isTsFile) {
  let cleaned = seg.replace(QUOTED_WAKE_LITERAL_RE, 'WAKELITERAL')
  if (isTsFile) {
    cleaned = cleaned.replace(/^(?:简体中文|中文)$/, 'ZHLABEL')
  }
  return cleaned
}

/**
 * 检查英文文本（mode: 'en-strict' <= 25 words + synonym lock | 'en-flavored' <= 30 words）。
 */
export function checkEnglishText(rawText, filename, mode = 'en-flavored') {
  const parsed = parseDocument(rawText, filename)
  const hard = []
  const advisory = []
  const isStrict = mode === 'en-strict'
  const wordCap = isStrict ? 25 : 30
  const isTsFile = /\.(?:ts|mts|js|mjs)$/.test(filename)

  for (const entry of parsed.proseLines) {
    const segments = entry.cells ?? [entry.text]
    for (const seg of segments) {
      const segForCjkCheck = stripAllowedEnglishCjkLiterals(seg, isTsFile)
      if (CJK_RE.test(segForCjkCheck)) {
        const match = segForCjkCheck.match(/[\u4e00-\u9fff]+/)
        hard.push({
          file: filename,
          line: entry.line,
          rule: 'en-cjk-leak',
          severity: 'hard',
          match: match ? match[0] : 'CJK',
          message:
            'English document contains unquoted or untranslated Chinese characters (only quoted wake-word literals like "你好，小容", "小容", "你好达克", "罗达克" are allowed).'
        })
      }

      for (const rule of EN_HARD_RULES) {
        rule.pattern.lastIndex = 0
        let match = rule.pattern.exec(seg)
        while (match) {
          hard.push({
            file: filename,
            line: entry.line,
            rule: rule.id,
            severity: 'hard',
            match: match[0],
            message: rule.message
          })
          match = rule.pattern.exec(seg)
        }
      }

      for (const rule of EN_ADVISORY_RULES) {
        rule.pattern.lastIndex = 0
        let match = rule.pattern.exec(seg)
        while (match) {
          advisory.push({
            file: filename,
            line: entry.line,
            rule: rule.id,
            severity: 'advisory',
            match: match[0],
            message: rule.message
          })
          match = rule.pattern.exec(seg)
        }
      }

      if (!entry.isTable && !entry.isHeading) {
        const sentences = seg.split(/(?<=[.!?])\s+/)
        for (const sentence of sentences) {
          const words = countEnglishWords(sentence)
          if (words > wordCap) {
            hard.push({
              file: filename,
              line: entry.line,
              rule: 'en-long-sentence',
              severity: 'hard',
              match: `${words} words (cap ${wordCap})`,
              message: `Sentence has ${words} words (ASD-STE100 cap ${wordCap}). Split into shorter sentences.`
            })
          }
        }
      }
    }
  }

  if (parsed.nonFenceLines.length > 0) {
    hard.push(...findDanglingConjunctions(parsed.nonFenceLines, filename))
  }

  for (const link of parsed.links) {
    if (link.isImage || EXTERNAL_SCHEME_RE.test(link.url)) continue
    const decodedUrl = decodeLinkPath(link.url)
    if (CJK_RE.test(decodedUrl)) {
      hard.push({
        file: filename,
        line: link.line,
        rule: 'en-cross-lang-anchor',
        severity: 'hard',
        match: decodedUrl,
        message: 'English document link points to a Chinese heading anchor or Chinese filename.'
      })
    }
  }

  const fullProse = parsed.proseLines.map((p) => p.text).join('\n')
  for (const group of EN_SYNONYM_GROUPS) {
    const used = []
    for (const base of group) {
      const re = new RegExp(`\\b${base}(?:s|es|ed|d|ing)?\\b`, 'i')
      const m = fullProse.match(re)
      if (m) used.push({ base, surface: m[0] })
    }
    if (used.length >= 2) {
      const finding = {
        file: filename,
        line: 1,
        rule: 'en-synonym-rotation',
        severity: isStrict ? 'hard' : 'advisory',
        match: used.map((u) => u.base).join(' / '),
        message: `One word, one meaning: '${used.map((u) => u.base).join("', '")}' rotate for the same action. Pick one.`
      }
      if (isStrict) hard.push(finding)
      else advisory.push(finding)
    }
  }

  return { hard, advisory, structure: parsed }
}

export function inferCheckMode(filePath) {
  const abs = path.isAbsolute(filePath) ? filePath : path.resolve(filePath)
  const relFromRepo = path.relative(DEFAULT_REPO_ROOT, abs).replace(/\\/g, '/')
  const norm = relFromRepo.startsWith('..') ? filePath.replace(/\\/g, '/') : relFromRepo

  if ((norm.startsWith('contracts/') || norm.includes('/contracts/')) && norm.endsWith('.md')) {
    return 'en-strict'
  }
  if (
    norm.startsWith('docs/en/') ||
    norm.includes('/docs/en/') ||
    norm.startsWith('site/content/en/') ||
    norm.includes('/site/content/en/') ||
    norm.endsWith('landing-en.ts') ||
    norm.includes('/locales/en/')
  ) {
    return 'en-flavored'
  }
  if (
    norm === 'docs/ota-release-readiness.md' ||
    norm.endsWith('/docs/ota-release-readiness.md') ||
    norm.startsWith('docs/archive/') ||
    norm.includes('/docs/archive/') ||
    norm.startsWith('patches/') ||
    norm.startsWith('tests/') ||
    norm === 'AGENTS.md' ||
    norm === 'CLAUDE.md' ||
    norm.endsWith('/NOTICE.md')
  ) {
    return 'exempt'
  }
  return 'zh'
}

function expandCliTargets(rawTargets) {
  const expanded = []
  for (const target of rawTargets) {
    const abs = path.resolve(target)
    if (!fs.existsSync(abs)) {
      expanded.push({ display: target, abs })
      continue
    }
    const stat = fs.statSync(abs)
    if (stat.isDirectory()) {
      for (const fileAbs of walkFilesByExt(abs, /\.(?:md|ts|yml|yaml)$/i)) {
        expanded.push({
          display: path.relative(process.cwd(), fileAbs).replace(/\\/g, '/'),
          abs: fileAbs
        })
      }
    } else {
      expanded.push({ display: target, abs })
    }
  }
  return expanded
}

function loadManifestPairMaps() {
  const manifestPath = path.join(DEFAULT_REPO_ROOT, 'docs', 'bilingual-manifest.json')
  const zhToEnMap = new Map()
  const enToZhMap = new Map()
  if (!fs.existsSync(manifestPath)) return { zhToEnMap, enToZhMap }
  try {
    const manifest = JSON.parse(fs.readFileSync(manifestPath, 'utf8'))
    for (const pair of manifest.tier1Pairs ?? []) {
      zhToEnMap.set(pair.zh, pair.en)
      enToZhMap.set(pair.en, pair.zh)
    }
  } catch {
    // ignore malformed manifest during bootstrap
  }
  return { zhToEnMap, enToZhMap }
}

function runCli() {
  const args = process.argv.slice(2)
  let mode = 'auto'
  let asJson = false
  let strictLinks = false
  const rawTargets = []

  for (let i = 0; i < args.length; i += 1) {
    if (args[i] === '--mode' && args[i + 1]) {
      mode = args[i + 1]
      i += 1
    } else if (args[i] === '--json') {
      asJson = true
    } else if (args[i] === '--strict-links') {
      strictLinks = true
    } else if (args[i] === '-h' || args[i] === '--help') {
      console.log(
        'Usage: node scripts/check-doc-text.mjs [--mode auto|zh|en-strict|en-flavored|exempt] [--strict-links] [--json] <file-or-dir...>'
      )
      process.exit(0)
    } else {
      rawTargets.push(args[i])
    }
  }

  if (rawTargets.length === 0) {
    console.error('Error: Provide at least one file or directory path.')
    process.exit(2)
  }

  const targets = expandCliTargets(rawTargets)
  const { zhToEnMap, enToZhMap } = loadManifestPairMaps()
  const zhSiteRoutes = buildSiteDocRouteSet(DEFAULT_REPO_ROOT, 'zh', '/docs')
  const enSiteRoutes = buildSiteDocRouteSet(DEFAULT_REPO_ROOT, 'en', '/en/docs')

  const allHard = []
  const allAdvisory = []

  for (const { display, abs } of targets) {
    const raw = fs.readFileSync(abs, 'utf8')
    const effectiveMode = mode === 'auto' ? inferCheckMode(abs) : mode

    if (effectiveMode === 'zh') {
      const res = checkChineseText(raw, display)
      allHard.push(...res.hard)
      allAdvisory.push(...res.advisory)
    } else if (effectiveMode === 'en-strict' || effectiveMode === 'en-flavored') {
      const res = checkEnglishText(raw, display, effectiveMode)
      allHard.push(...res.hard)
      allAdvisory.push(...res.advisory)
    }

    // 对位于本仓内的 Markdown 文档同步校验仓库路径引用与链接规范
    const relToRepo = path.relative(DEFAULT_REPO_ROOT, abs).replace(/\\/g, '/')
    if (/\.md$/i.test(abs) && !relToRepo.startsWith('..') && !relToRepo.startsWith('.agents/')) {
      allHard.push(
        ...checkRepoPathCitations(raw, display, (candidate) =>
          fs.existsSync(path.join(DEFAULT_REPO_ROOT, candidate))
        )
      )
      const linkFindings = checkMarkdownLinks(raw, display, {
        repoRoot: DEFAULT_REPO_ROOT,
        zhToEnMap,
        enToZhMap,
        zhSiteRoutes,
        enSiteRoutes
      })
      for (const lf of linkFindings) {
        if (
          !strictLinks &&
          (lf.rule === 'broken-md-link' || lf.rule === 'broken-site-route')
        ) {
          allAdvisory.push({ ...lf, severity: 'advisory' })
        } else {
          allHard.push(lf)
        }
      }
    }
  }

  const zhNomVerbCount = allAdvisory.filter((f) => f.rule === 'zh-nominalized-verb').length

  if (asJson) {
    console.log(JSON.stringify({ hard: allHard, advisory: allAdvisory }, null, 2))
  } else {
    for (const f of allHard) {
      console.log(`[HARD] ${f.file}:${f.line} (${f.rule}) [${f.match}] ${f.message}`)
    }
    for (const f of allAdvisory) {
      console.log(`[ADVISORY] ${f.file}:${f.line} (${f.rule}) [${f.match}] ${f.message}`)
    }
    console.log(
      `Summary: ${allHard.length} hard violation(s), ${allAdvisory.length} advisory finding(s) (${zhNomVerbCount} zh-nominalized-verb, baseline 0).`
    )
  }

  process.exit(allHard.length > 0 || zhNomVerbCount > 0 ? 1 : 0)
}

const isMain = process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)
if (isMain) {
  runCli()
}
