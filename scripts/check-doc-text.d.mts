export interface DocLinkInfo {
  line: number
  label: string
  url: string
  isImage: boolean
}

export interface DocProseLine {
  line: number
  text: string
  rawLine?: string
  isHeading: boolean
  isTable: boolean
  cells: string[] | null
}

export interface ParsedMarkdownStructure {
  h1Count: number
  h2Count: number
  h3Count: number
  codeFenceCount: number
  proseLines: DocProseLine[]
  links: DocLinkInfo[]
  nonFenceLines: string[]
}

export interface DocLintFinding {
  file: string
  line: number
  rule: string
  severity: 'hard' | 'advisory'
  match: string
  message: string
}

export interface DocLintResult {
  hard: DocLintFinding[]
  advisory: DocLintFinding[]
  structure: ParsedMarkdownStructure
}

export type EnglishCheckMode = 'en-strict' | 'en-flavored'
export type DocCheckMode = 'zh' | EnglishCheckMode | 'exempt'

export interface RepoPathCitation {
  line: number
  rawSpan: string
  candidate: string
}

export interface MarkdownLinkCheckOptions {
  repoRoot?: string
  zhToEnMap?: Map<string, string>
  enToZhMap?: Map<string, string>
  zhSiteRoutes?: Set<string>
  enSiteRoutes?: Set<string>
}

export function parseMarkdownStructure(rawText: string): ParsedMarkdownStructure
export function extractMarkdownStructure(rawText: string): ParsedMarkdownStructure
export function extractRepoPathCitations(rawText: string): RepoPathCitation[]
export function checkRepoPathCitations(
  rawText: string,
  filename: string,
  pathExists?: (candidate: string) => boolean
): DocLintFinding[]
export function toSiteDocRoute(relUnderDocsDir: string, routePrefix?: '/docs' | '/en/docs'): string
export function buildSiteDocRouteSet(
  repoRoot: string,
  locale: 'zh' | 'en',
  routePrefix: '/docs' | '/en/docs'
): Set<string>
export function checkMarkdownLinks(
  rawText: string,
  filename: string,
  options?: MarkdownLinkCheckOptions
): DocLintFinding[]
export function checkChineseText(rawText: string, filename: string): DocLintResult
export function checkEnglishText(
  rawText: string,
  filename: string,
  mode?: EnglishCheckMode
): DocLintResult
export function inferCheckMode(filePath: string): DocCheckMode
