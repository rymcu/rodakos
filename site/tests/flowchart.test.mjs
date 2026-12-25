import assert from 'node:assert/strict'
import { readFileSync } from 'node:fs'
import test from 'node:test'
import { parseFlowchart } from '../app/utils/flowchart.ts'

function extractFlowchartLines(relativePath) {
  const url = new URL(relativePath, import.meta.url)
  const match = readFileSync(url, 'utf8').match(/```mermaid[^\n]*\n([\s\S]+?)```/)
  assert.ok(match, `Missing mermaid flowchart block in ${relativePath}`)
  return match[1]
    .trim()
    .split(/\r?\n/)
    .map((line) => line.trim())
    .filter(Boolean)
}

const zhLines = extractFlowchartLines('../content/zh/docs/3.hardware/2.custom-peripherals.md')
const enLines = extractFlowchartLines('../content/en/docs/3.hardware/2.custom-peripherals.md')

for (const [locale, lines] of [
  ['zh', zhLines],
  ['en', enLines]
]) {
  test(`the ${locale} peripheral guide connects every pair of nodes in adjacent layers`, () => {
    const groups = parseFlowchart(lines)
    assert.ok(groups, `Expected valid flowchart in ${locale} peripheral guide`)
    assert.deepEqual(
      groups.map((group) => group.id),
      ['HW', 'RUNTIME', 'CLOUD']
    )
    const columns = groups.flatMap((group) => group.columns)
    assert.deepEqual(
      columns.map((column) => column.nodes.map((node) => node.id)),
      [['BASE', 'AMEND'], ['BTN', 'OLED'], ['ACTOR'], ['TELE', 'SHAD', 'CMD']]
    )
    const edges = columns.flatMap((column) => column.incoming)
    assert.deepEqual(
      edges.map(({ from, to }) => `${from.id}>${to.id}`),
      [
        'BASE>BTN',
        'BASE>OLED',
        'AMEND>BTN',
        'AMEND>OLED',
        'BTN>ACTOR',
        'OLED>ACTOR',
        'ACTOR>TELE',
        'ACTOR>SHAD',
        'ACTOR>CMD'
      ]
    )
  })
}

test('operators inside quoted labels are text', () => {
  const label = 'shadow[] <-> shadow/desired & shadow/report (< 50 ms)'
  const groups = parseFlowchart([
    'flowchart LR',
    'subgraph G["Group"]',
    'A["A"]',
    `B["${label}"]`,
    'end',
    'A --> B'
  ])
  assert.equal(groups[0].columns[1].nodes[0].label, label)
})

test('unsupported or incomplete input falls back to source', () => {
  assert.equal(parseFlowchart([...zhLines, 'CMD --> ACTOR']), null)
  assert.equal(parseFlowchart([...zhLines.slice(0, -1), 'BASE --> MISSING']), null)
  assert.equal(parseFlowchart(zhLines.filter((line) => line !== 'end')), null)
})
