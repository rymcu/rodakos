interface FlowNode {
  id: string
  label: string
  group: string
}

interface FlowColumn {
  nodes: FlowNode[]
  incoming: { from: FlowNode, to: FlowNode, start: number, end: number }[]
}

export interface FlowGroup {
  id: string
  label: string
  columns: FlowColumn[]
}

// The static renderer supports flat subgraphs and one chain of parallel layers.
// Reject unsupported input as a whole so the source fallback never shows a partial graph.
export function parseFlowchart(lines: string[]): FlowGroup[] | null {
  if (!/^flowchart\s+LR$/.test(lines[0] ?? '')) return null
  const groups = new Map<string, FlowGroup>()
  const nodes = new Map<string, FlowNode>()
  let current: FlowGroup | undefined
  let chain: string[] | undefined

  for (const line of lines.slice(1)) {
    if (line.startsWith('%%')) continue
    if (line === 'end' && current) {
      current = undefined
      continue
    }
    const match = /^(subgraph\s+)?(\w+)\s*\["([^"]+)"\]$/.exec(line)
    if (match) {
      const id = match[2]!
      const label = match[3]!.replace(/<br\s*\/?>/gi, '\n')
      if (groups.has(id) || nodes.has(id)) return null
      if (match[1] && !current) {
        current = { id, label, columns: [] }
        groups.set(id, current)
      } else if (!match[1] && current) {
        nodes.set(id, { id, label, group: current.id })
      } else return null
    } else if (!current && !chain && line.includes('-->')) {
      chain = line.split('-->')
    } else return null
  }
  if (current || !chain) return null

  const result: FlowGroup[] = []
  let previous: FlowNode[] = []
  for (const layer of chain) {
    const column: FlowColumn = { nodes: [], incoming: [] }
    for (const name of layer.split('&')) {
      const node = nodes.get(name.trim())
      if (!node || (column.nodes.length && column.nodes[0]!.group !== node.group)) return null
      nodes.delete(node.id)
      column.nodes.push(node)
    }

    const group = groups.get(column.nodes[0]!.group)!
    if (!group.columns.length) result.push(group)
    else if (result.at(-1) !== group) return null
    group.columns.push(column)

    // Coordinates are percentages of the gutter, independent of line wrapping in the nodes.
    previous.forEach((from, i) => {
      column.nodes.forEach((to, j) => {
        column.incoming.push({
          from, to,
          start: (i + 0.5) * 100 / previous.length,
          end: (j + 0.5) * 100 / column.nodes.length
        })
      })
    })
    previous = column.nodes
  }
  return nodes.size === 0 && result.length === groups.size ? result : null
}
