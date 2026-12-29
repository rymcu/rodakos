import assert from 'node:assert/strict'
import { execFileSync } from 'node:child_process'
import { mkdtempSync, readFileSync, rmdirSync, rmSync } from 'node:fs'
import { tmpdir } from 'node:os'
import { join } from 'node:path'
import { test } from 'node:test'
import { fileURLToPath } from 'node:url'

function luminance(hex) {
  const [r, g, b] = hex.match(/../g).map(channel => {
    const value = parseInt(channel, 16) / 255
    return value <= 0.04045 ? value / 12.92 : ((value + 0.055) / 1.055) ** 2.4
  })
  return 0.2126 * r + 0.7152 * g + 0.0722 * b
}

test('offline controls have readable default text on the bundled background', t => {
  const folder = mkdtempSync(join(tmpdir(), 'rodakos-offline-'))
  const output = join(folder, 'simulator.html')
  t.after(() => {
    rmSync(output, { force: true })
    rmdirSync(folder)
  })
  const pack = fileURLToPath(new URL('../scripts/export-simulator.mjs', import.meta.url))
  execFileSync(process.execPath, [pack, output])
  const css = readFileSync(output, 'utf8').split('</style>', 1)[0]
  // Check the generated rules. A single --color-default can silently feed both utilities.
  const tokens = new Map(Array.from(css.matchAll(/(--[\w-]+):\s*#([0-9a-f]{6});/gi), m => [m[1], m[2]]))
  const text = css.match(/\.text-default\s*\{\s*color:\s*var\((--[\w-]+)\)/)?.[1]
  const bg = css.match(/\.bg-default\s*\{\s*background-color:\s*var\((--[\w-]+)\)/)?.[1]
  assert.ok(tokens.has(text) && tokens.has(bg), 'missing offline text or background utility')
  const contrast = (luminance(tokens.get(text)) + 0.05) / (luminance(tokens.get(bg)) + 0.05)
  assert.ok(contrast >= 4.5, 'offline text contrast is ' + contrast)
})
