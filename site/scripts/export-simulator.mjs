// Bundle the site's actual SFC, LVGL module and GLB into one self-contained file.
import { mkdirSync, readFileSync, writeFileSync } from 'node:fs'
import { dirname, join, resolve } from 'node:path'
import { fileURLToPath } from 'node:url'
import { build } from 'esbuild'
import { compile } from 'tailwindcss'
import { compileScript, compileStyle, parse } from 'vue/compiler-sfc'

const root = fileURLToPath(new URL('..', import.meta.url))
const read = path => readFileSync(join(root, path), 'utf8')
const output = resolve(root, process.argv[2] || '../build/simulator/BigSmart-LVGL.html')
const viewer = 'app/components/landing/Enclosure3DViewer.vue'
const source = read(viewer)
const id = 'data-v-bigsmart'
const { descriptor, errors } = parse(source, { filename: viewer })
if (errors.length) throw errors[0]
const script = compileScript(descriptor, { id, inlineTemplate: true, genDefaultAs: 'Viewer' })
const styles = descriptor.styles.map(({ content, scoped }) => {
  const style = compileStyle({ source: content, id, filename: viewer, scoped })
  if (style.errors.length) throw style.errors[0]
  return style.code
})
const tw = await compile([
  read('node_modules/tailwindcss/theme.css'),
  read('node_modules/tailwindcss/preflight.css'),
  `@theme {
    --color-primary: #38bdf8;
    --background-color-default: #0e182b;
    --text-color-default: #e4edf8;
    --border-color-default: #263750;
    --color-elevated: #152238;
    --color-muted: #667990;
    --color-highlighted: #ffffff;
    --color-toned: #c0cee0;
    --color-dimmed: #677b99;
    --color-error: #fb7185;
  }`,
  '@tailwind utilities;'
].join('\n'))
const utilities = tw.build([...new Set(source.split(/[\s"'<>]+/))])

const js = await build({
  absWorkingDir: root,
  entryPoints: ['scripts/offline/main.js'],
  inject: ['scripts/offline/context.js'],
  bundle: true,
  write: false,
  format: 'iife',
  platform: 'browser',
  minify: true,
  target: 'es2022',
  alias: { '~': join(root, 'app') },
  define: {
    'process.env.NODE_ENV': '"production"',
    'import.meta.dev': 'false',
    __VUE_OPTIONS_API__: 'true',
    __VUE_PROD_DEVTOOLS__: 'false',
    __VUE_PROD_HYDRATION_MISMATCH_DETAILS__: 'false'
  },
  plugins: [{
    name: 'bigsmart-viewer',
    setup(ctx) {
      ctx.onLoad({ filter: /Enclosure3DViewer\.vue$/ }, () => ({
        contents: script.content + '\nViewer.__scopeId = "' + id + '"; export default Viewer',
        loader: 'ts'
      }))
    }
  }]
})

const glyphs = JSON.parse(read('node_modules/@iconify-json/lucide/icons.json'))
const icons = {}
for (const name of new Set(source.match(/i-lucide-[a-z0-9-]+/g))) {
  const key = name.slice('i-lucide-'.length)
  const icon = glyphs.icons[key] ?? glyphs.icons[glyphs.aliases?.[key]?.parent]
  if (!icon) throw Error('Missing icon ' + name)
  icons[name] = icon.body
}

const files = {}
for (const [name, type] of [
  ['hardware/bigsmart-v6.glb', 'model/gltf-binary'],
  ['simulator/version.json', 'application/json'],
  ['simulator/rodakos_simulator.mjs', 'text/javascript'],
  ['simulator/rodakos_simulator.wasm', 'application/wasm']
]) files[name] = [type, readFileSync(join(root, 'public', name)).toString('base64')]

const version = JSON.parse(read('public/simulator/version.json')).build.slice(0, 8)
const notices = [
  read('public/simulator/NOTICES.txt'),
  ...['three/LICENSE', 'meshoptimizer/LICENSE.md', 'fflate/LICENSE', 'vue/LICENSE', 'tailwindcss/LICENSE']
    .map(path => path.split('/')[0] + '\n' + read('node_modules/' + path)),
  'Lucide icons\n' + read('node_modules/@iconify-json/lucide/info.json')
].join('\n\n')
const embed = text => text.replace(/<\/script/gi, '<\\/script')
const html = read('scripts/offline/index.html')
  .replace('/* styles */', () => [utilities, ...styles].join('\n'))
  .replace('__BUILD__', version)
  .replace('__ICONS__', () => embed(JSON.stringify(icons)))
  .replace('__FILES__', () => JSON.stringify(files))
  .replace('__NOTICES__', () => embed(notices))
  .replace('/* bundle */', () => embed(js.outputFiles[0].text))
mkdirSync(dirname(output), { recursive: true })
writeFileSync(output, html)
console.log('Offline BigSmart ' + version + ' (' + Buffer.byteLength(html) + ' bytes) ' + output)
