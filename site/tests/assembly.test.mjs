import assert from 'node:assert/strict'
import { readFileSync, existsSync } from 'node:fs'
import { Box3, Raycaster, Vector3 } from 'three'
import { GLTFLoader } from 'three/examples/jsm/loaders/GLTFLoader.js'
import { MeshoptDecoder } from 'three/examples/jsm/libs/meshopt_decoder.module.js'

const path = new URL('../public/hardware/bigsmart-v6.glb', import.meta.url)
const reference = new URL('../../build/simulator/assembly/assembly.json', import.meta.url)
const bytes = readFileSync(path)
const glb = bytes.buffer.slice(bytes.byteOffset, bytes.byteOffset + bytes.byteLength)
const { scene } = await new GLTFLoader().setMeshoptDecoder(MeshoptDecoder).parseAsync(glb, '')
scene.updateMatrixWorld(true)
const parts = new Map()
let triangles = 0
scene.traverse(mesh => {
  if (!mesh.isMesh) return
  const name = mesh.userData.source
  assert.ok(name && !parts.has(name))
  parts.set(name, mesh)
  triangles += mesh.geometry.index.count / 3
})

assert.equal(scene.children.length, 16)
assert.equal(parts.size, 81)
assert.equal(triangles, 339550)
assert.equal(scene.getObjectByName('Layer_MainBoard').children.length, 42)
assert.equal(scene.getObjectByName('Layer_MicsKeys').children.length, 17)
assert.equal(scene.getObjectByName('Layer_Peripherals').children.length, 7)
assert.ok(Math.abs(scene.userData.tilt + Math.PI / 12) < 1e-6)
for (const name of ['MainBoard_PCB_Substrate_Blue', 'Battery_104050_Pouch', 'Speaker_3525_Gasket',
  'Camera_GC0308_Body', 'Rear_Retainer', 'Desktop_Cradle', 'LED1_Chip_Glow']) assert.ok(parts.has(name))

function firstHit(x, y, face = 1) {
  const ray = new Raycaster(new Vector3(x, y, 2 * face), new Vector3(0, 0, -face))
  return ray.intersectObject(scene)[0]
}
for (const [x, key] of [[-0.21, 'SW2'], [-0.09, 'SW1'], [0.03, 'SW3']]) {
  assert.ok(firstHit(x, 0.115).object.name.startsWith('MicsKeys_' + key))
}
assert.equal(firstHit(0.07, 0.775, -1).object.name, 'Camera_GC0308_Lens')
assert.equal(firstHit(0.357, 0.41, -1).object.name, 'Speaker_3525_Cone')
for (const x of [4, 160, 316]) for (const y of [4, 120, 236]) {
  const hit = firstHit((x - 160) * 0.0018, 0.475 + (120 - y) * 0.0018)
  assert.equal(hit.object.name, 'Screen_Display_Plane')
  assert.ok(Math.abs(hit.uv.x * 320 - x) < 0.03)
  assert.ok(Math.abs((1 - hit.uv.y) * 240 - y) < 0.03)
}
console.log(`OK: ${parts.size} Blender meshes, ${triangles} triangles, case openings and LCD UV`)

if (existsSync(reference)) {
  let maxError = 0
  const { layers } = JSON.parse(readFileSync(reference, 'utf8'))
  for (const layer of layers) {
    assert.equal(scene.getObjectByName(layer.name).userData.explodeZ, layer.explodeZ)
    for (const part of layer.parts) {
      const mesh = parts.get(part.name)
      assert.equal(mesh.parent.name, layer.name)
      assert.equal(mesh.material.name, part.material.name)
      assert.equal(mesh.geometry.index.count, part.indices)
      const box = new Box3().setFromObject(mesh, true)
      for (const [i, corner] of [box.min, box.max].entries()) {
        corner.toArray().forEach((coord, j) => {
          maxError = Math.max(maxError, Math.abs(coord - part.bounds[i][j]) * 100)
        })
      }
    }
  }
  assert.ok(maxError < 0.0016, `Bounding box discrepancy ${maxError} mm`)
  console.log(`Max assembly bounds difference from Blender = ${maxError.toFixed(6)} mm`)
}
