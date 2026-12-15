import assert from 'node:assert/strict'
import { readFileSync } from 'node:fs'
import test from 'node:test'
import { parseFlowchart } from '../app/utils/flowchart.ts'

const url = new URL('../content/docs/3.hardware/2.custom-peripherals.md', import.meta.url)
const chart = readFileSync(url, 'utf8').match(/```mermaid[^\n]*\n([\s\S]+?)```/)[1]
const lines = chart.trim().split(/\r?\n/).map(line => line.trim()).filter(Boolean)

test('the peripheral guide connects every pair of nodes in adjacent layers', () => {
  const groups = parseFlowchart(lines)
  assert.deepEqual(groups.map(group => group.id), ['HW', 'RUNTIME', 'CLOUD'])
  const columns = groups.flatMap(group => group.columns)
  assert.deepEqual(columns.map(column => column.nodes.map(node => node.id)), [
    ['BASE', 'AMEND'], ['BTN', 'OLED'], ['ACTOR'], ['TELE', 'SHAD', 'CMD']
  ])
  const edges = columns.flatMap(column => column.incoming)
  assert.deepEqual(edges.map(({ from, to }) => from.id + '>' + to.id), [
    'BASE>BTN', 'BASE>OLED', 'AMEND>BTN', 'AMEND>OLED',
    'BTN>ACTOR', 'OLED>ACTOR', 'ACTOR>TELE', 'ACTOR>SHAD', 'ACTOR>CMD'
  ])
})

test('operators inside quoted labels are text', () => {
  const label = 'shadow[] <-> shadow/desired & shadow/report (< 50 ms)'
  const groups = parseFlowchart([
    'flowchart LR', 'subgraph G["Group"]', 'A["A"]', `B["${label}"]`, 'end', 'A --> B'
  ])
  assert.equal(groups[0].columns[1].nodes[0].label, label)
})

test('unsupported or incomplete input falls back to source', () => {
  assert.equal(parseFlowchart([...lines, 'CMD --> ACTOR']), null)
  assert.equal(parseFlowchart([...lines.slice(0, -1), 'BASE --> MISSING']), null)
  assert.equal(parseFlowchart(lines.filter(line => line !== 'end')), null)
})
