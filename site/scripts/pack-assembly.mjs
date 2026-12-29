// Pack Blender's evaluated geometry into one locally decodable, losslessly compressed GLB.
import { readFileSync, writeFileSync } from 'node:fs'
import { MeshoptEncoder } from 'meshoptimizer'

const input = new URL('../../build/simulator/assembly/', import.meta.url)
const output = new URL('../public/hardware/bigsmart-v6.glb', import.meta.url)
const { layers, ...source } = JSON.parse(readFileSync(new URL('assembly.json', input), 'utf8'))
const geometry = readFileSync(new URL('meshes.bin', input))
const extension = 'EXT_meshopt_compression'
const required = [extension, 'KHR_mesh_quantization']
const gltf = {
  asset: { version: '2.0', generator: 'RodakOS V6', extras: source },
  extensionsUsed: required,
  extensionsRequired: required,
  scene: 0,
  scenes: [{ nodes: [], extras: source }],
  nodes: [], meshes: [], materials: [], accessors: [], bufferViews: [], buffers: []
}
await MeshoptEncoder.ready

const chunks = []
let length = 0
let unpacked = 0
let triangles = 0

function append(bytes) {
  const padding = (4 - (bytes.byteLength % 4)) % 4
  chunks.push(bytes, Buffer.alloc(padding))
  length += bytes.byteLength + padding
}

function view(data, count, stride, mode) {
  const offset = length
  const encoded = MeshoptEncoder.encodeGltfBuffer(data, count, stride, mode)
  append(encoded)
  const description = {
    buffer: 1, byteOffset: unpacked, byteLength: data.byteLength,
    ...(mode === 'ATTRIBUTES' ? { target: 34962, byteStride: stride } : { target: 34963 }),
    extensions: {
      [extension]: {
        buffer: 0, byteOffset: offset, byteLength: encoded.byteLength,
        byteStride: stride, mode, count
      }
    }
  }
  unpacked += Math.ceil(data.byteLength / 4) * 4
  return gltf.bufferViews.push(description) - 1
}

function mesh(part) {
  const { name, count, stride, offset, min, max } = part
  const end = offset + count * stride
  const indices = new Uint32Array(geometry.buffer, geometry.byteOffset + end, part.indices)
  const [remap, used] = MeshoptEncoder.reorderMesh(indices, true, true)
  if (used !== count) throw Error(`Unreferenced vertices on ${name}`)
  const vertices = Buffer.alloc(count * stride)
  for (let i = 0; i < count; i++) {
    const start = offset + i * stride
    geometry.copy(vertices, remap[i] * stride, start, start + stride)
  }
  const bufferView = view(vertices, count, stride, 'ATTRIBUTES')
  const attr = (type, componentType, byteOffset, extra = {}) => gltf.accessors.push({
    bufferView, componentType, count, type, byteOffset, normalized: true, ...extra
  }) - 1
  const attributes = {
    POSITION: attr('VEC3', 5122, 0, { min, max }),
    NORMAL: attr('VEC3', 5120, 8)
  }
  if (stride === 16) attributes.TEXCOORD_0 = attr('VEC2', 5123, 12)
  const small = count < 65536
  const order = small ? Uint16Array.from(indices) : indices
  const bytes = new Uint8Array(order.buffer, order.byteOffset, order.byteLength)
  const index = gltf.accessors.push({
    bufferView: view(bytes, order.length, order.BYTES_PER_ELEMENT, 'TRIANGLES'),
    type: 'SCALAR', componentType: small ? 5123 : 5125, count: order.length
  }) - 1
  triangles += order.length / 3
  let material = gltf.materials.findIndex(m => m.name === part.material.name)
  if (material < 0) material = gltf.materials.push(part.material) - 1
  return gltf.meshes.push({ name, primitives: [{ attributes, indices: index, material }] }) - 1
}

for (const { name, explodeZ, parts } of layers) {
  const layer = { name, children: [], extras: { explodeZ } }
  gltf.scenes[0].nodes.push(gltf.nodes.push(layer) - 1)
  for (const part of parts) {
    layer.children.push(gltf.nodes.push({
      name: part.name, mesh: mesh(part),
      extras: { source: part.name, hideExploded: part.hideExploded }
    }) - 1)
  }
}
gltf.buffers = [
  { byteLength: length },
  { byteLength: unpacked, extensions: { [extension]: { fallback: true } } }
]

const json = Buffer.from(JSON.stringify(gltf))
const padded = Buffer.alloc(Math.ceil(json.length / 4) * 4, 0x20)
json.copy(padded)
const words = (...values) => Buffer.from(Uint32Array.from(values).buffer)
const file = Buffer.concat([
  words(0x46546c67, 2, 28 + padded.length + length, padded.length, 0x4e4f534a),
  padded, words(length, 0x004e4942), ...chunks
])
writeFileSync(output, file)
console.log(`${gltf.meshes.length} meshes, ${triangles} triangles, ${file.length} bytes`)
