import * as T from 'three'
import { GLTFLoader } from 'three/examples/jsm/loaders/GLTFLoader.js'
import { MeshoptDecoder } from 'three/examples/jsm/libs/meshopt_decoder.module.js'
import { OrbitControls } from 'three/examples/jsm/controls/OrbitControls.js'
import { RoomEnvironment } from 'three/examples/jsm/environments/RoomEnvironment.js'
import { attachInput } from './bigSmartInput'
import type { Controls, Key } from './bigSmartInput'

export type View = 'docked' | 'front' | 'screen' | 'left' | 'rear' | 'open' | 'exploded'
export type Part = 'board' | 'keys' | 'camera' | 'battery' | 'speaker'
export type Finish = 'orange' | 'graphite' | 'ceramic' | 'blue'

const partNames: Record<Part, string> = {
  board: 'MainBoard_', keys: 'MicsKeys_', camera: 'Camera_GC0308_',
  battery: 'Battery_104050_', speaker: 'Speaker_3525_'
}
const viewDirections: Record<View | Part, [number, number, number]> = {
  docked: [0.46, 0.26, 1.65], front: [0, 0, 1], screen: [0, 0, 1],
  rear: [0.28, 0.16, -1.6], left: [-1.5, 0.3, 0.45], open: [0.15, 0.24, -1.8],
  exploded: [1.8, 0.68, -0.86],
  board: [-0.45, 0.26, -1.4], keys: [0.24, 0.42, 1.15], camera: [-0.55, 0.36, -1.35],
  battery: [0.6, 0.24, -1.2], speaker: [0.52, 0.25, -1.2]
}
const finishColors: Record<Exclude<Finish, 'orange'>, [number, number, number, number]> = {
  graphite: [0x394657, 0x253046, 0x111a2b, 0x64748b],
  ceramic: [0xe1e7ef, 0xcbd5e1, 0x3b4758, 0xa1afbf],
  blue: [0x2563eb, 0x32466b, 0x172036, 0xd88422]
}
const skin = ['Front_Shell', 'Rear_Shell', 'Desktop_Cradle', 'Mid_Frame']
type PartMesh = T.Mesh<T.BufferGeometry, T.MeshStandardMaterial>
interface SceneControls extends Omit<Controls, 'redraw'> {
  inspect: (part: Part) => void
  attitude: (roll: number, pitch: number) => void
  lost: () => void
}

function floorShadow() {
  const image = document.createElement('canvas')
  image.width = image.height = 128
  const ctx = image.getContext('2d')!
  const gradient = ctx.createRadialGradient(64, 64, 12, 64, 64, 64)
  gradient.addColorStop(0, 'rgba(0,0,0,0.52)')
  gradient.addColorStop(0.6, 'rgba(0,0,0,0.2)')
  gradient.addColorStop(1, 'rgba(0,0,0,0)')
  ctx.fillStyle = gradient
  ctx.fillRect(0, 0, 128, 128)
  const mesh = new T.Mesh(new T.PlaneGeometry(1.9, 1.3),
    new T.MeshBasicMaterial({ map: new T.CanvasTexture(image), transparent: true, depthWrite: false }))
  mesh.rotation.x = -Math.PI / 2
  mesh.position.set(0, -0.033, 0.05)
  return mesh
}

export async function createBigSmart(host: HTMLElement, display: HTMLCanvasElement, url: string,
  handlers: SceneControls) {
  const { scene: model } = await new GLTFLoader().setMeshoptDecoder(MeshoptDecoder).loadAsync(url)
  const parts = new Map<string, PartMesh>()
  const materials = new Set<T.Material>()
  model.traverse(object => {
    if (!(object instanceof T.Mesh)) return
    const mesh = object as PartMesh
    parts.set(mesh.userData.source, mesh)
    materials.add(mesh.material)
    mesh.geometry.computeBoundingBox()
  })
  function part(prefix: string) {
    for (const [name, mesh] of parts) if (name.startsWith(prefix)) return mesh
    throw Error(`Missing Blender object ${prefix}`)
  }
  const lcd: T.Mesh = part('Screen_Display_Plane')
  const keys: Record<Key, T.Mesh> = {
    power: part('MicsKeys_SW2~'), boot: part('MicsKeys_SW1~'), io10: part('MicsKeys_SW3~')
  }
  const ledParts = [part('LED1_Chip_Glow'), part('MicsKeys_LED1~')]
  const front = part('Front_Shell')
  const colors = skin.map(name => part(name).material.color.clone())
  const texture = new T.CanvasTexture(display)
  texture.colorSpace = T.SRGBColorSpace
  texture.anisotropy = 4
  const lcdMaterial = new T.MeshBasicMaterial({ map: texture, toneMapped: false })
  lcd.material = lcdMaterial

  // In Blender the RGB chip shines through the printed shell. Keep the illumination
  // in the shell shader so the glow is occluded by the same solid geometry.
  const glow = { value: new T.Color(0) }
  front.material.onBeforeCompile = shader => {
    shader.uniforms.uLed = glow
    shader.vertexShader = 'varying vec3 vShell;\n' + shader.vertexShader.replace(
      '#include <begin_vertex>', '#include <begin_vertex>\nvShell = position;')
    shader.fragmentShader = 'varying vec3 vShell; uniform vec3 uLed;\n' + shader.fragmentShader.replace(
      '#include <opaque_fragment>', `
        vec3 delta = vShell - vec3(0.37, 0.115, 0.332);
        float halo = exp(-1400.0 * dot(delta, delta));
        outgoingLight += uLed * (halo * 1.6 + pow(halo, 6.0) * 6.0);
        #include <opaque_fragment>`)
  }

  const renderer = new T.WebGLRenderer({ alpha: true, antialias: true })
  renderer.outputColorSpace = T.SRGBColorSpace
  renderer.toneMapping = T.NoToneMapping
  const canvas = renderer.domElement
  canvas.style.cssText = 'width:100%;height:100%;display:block;touch-action:none;'
  canvas.addEventListener('webglcontextlost', handlers.lost)
  host.append(canvas)
  const scene = new T.Scene()
  const shadow = floorShadow()
  scene.add(model, shadow)
  const room = new RoomEnvironment()
  const pmrem = new T.PMREMGenerator(renderer)
  const environment = pmrem.fromScene(room, 0.04, 0.1, 20)
  scene.environment = environment.texture
  scene.environmentIntensity = 0.34
  room.dispose()
  pmrem.dispose()
  const key = new T.DirectionalLight(0xfff4e9, 1.85)
  key.position.set(-2, 3, 4)
  const rim = new T.DirectionalLight(0xd7ebff, 2.1)
  rim.position.set(2, 1.5, -3)
  scene.add(key, rim, new T.HemisphereLight(0xf2f7ff, 0x8397b9, 0.45))

  const camera = new T.PerspectiveCamera(32, 1, 0.004, 32)
  camera.position.set(0, 0.43, 2)
  const orbit = new OrbitControls(camera, canvas)
  orbit.target.set(0, 0.43, 0.14)
  orbit.enablePan = false
  orbit.enableDamping = true
  orbit.dampingFactor = 0.13
  orbit.minPolarAngle = 0.012
  orbit.maxPolarAngle = Math.PI - 0.012
  orbit.zoomSpeed = 0.68
  let dirty = true
  let preset: View = 'docked'
  let detail: Part | undefined
  let lastLed = -1
  let amount = 0
  let targetAmount = 0
  let tilt = Number(model.userData.tilt)
  let targetTilt = tilt
  let tween = false
  let lastRoll = 1000
  let lastPitch = 1000
  const target = new T.Vector3()
  const direction = new T.Vector3()
  const goal = new T.Vector3()
  const up = new T.Vector3(0, 1, 0)
  const reduce = window.matchMedia('(prefers-reduced-motion: reduce)').matches
  const input = attachInput(canvas, camera, lcd, keys, {
    ...handlers, redraw: () => { dirty = true },
    enabled: () => !detail && preset !== 'open' && amount < 0.03 && !tween && handlers.enabled()
  })
  orbit.addEventListener('change', () => { dirty = true })
  orbit.addEventListener('start', () => { tween = false; handlers.hover() })

  // Let OrbitControls keep drag and pinch. Only resolve a stationary tap on an exposed part.
  const taps = new AbortController()
  const options = { signal: taps.signal }
  let tap: PointerEvent | undefined
  canvas.addEventListener('pointerdown', event => {
    const exposed = preset === 'open' || amount > 0.05
    tap = event.isPrimary && !event.button && !detail && !tween && exposed ? event : undefined
  }, options)
  canvas.addEventListener('pointermove', event => {
    if (tap && Math.hypot(event.clientX - tap.clientX, event.clientY - tap.clientY) > 5) tap = undefined
  }, options)
  canvas.addEventListener('pointercancel', () => { tap = undefined }, options)
  canvas.addEventListener('pointerup', event => {
    const candidate = tap
    tap = undefined
    if (!candidate || candidate.pointerId !== event.pointerId || detail) return
    const rect = canvas.getBoundingClientRect()
    const ray = new T.Raycaster()
    ray.setFromCamera(new T.Vector2(
      (event.clientX - rect.left) * 2 / rect.width - 1,
      1 - (event.clientY - rect.top) * 2 / rect.height
    ), camera)
    const visible = [...parts.values()].filter(mesh => mesh.visible && mesh.parent!.visible)
    const hit = ray.intersectObjects(visible, false)[0]
    const source: string = hit?.object.userData.source ?? ''
    const key = (Object.keys(partNames) as Part[]).find(id => source.startsWith(partNames[id]))
    if (key) handlers.inspect(key)
    else if (source === 'LED1_Chip_Glow') handlers.inspect('keys')
  }, options)

  function positionModel(explode: number, angle: number) {
    model.rotation.x = angle
    const docked = preset === 'docked' && !detail && explode === 0
    shadow.visible = docked
    for (const group of model.children) {
      group.visible = group.name !== 'Desktop_Cradle_Group' || docked
      group.position.z = group.userData.explodeZ * explode
    }
    for (const [name, mesh] of parts) {
      if (detail) {
        mesh.visible = name.startsWith(partNames[detail]) || (detail === 'keys' && name === 'LED1_Chip_Glow')
      } else if (preset === 'open') {
        mesh.visible = name !== 'Rear_Shell' && name !== 'Screws_m3_shell'
      } else {
        mesh.visible = !(mesh.userData.hideExploded && explode > 0.005)
      }
    }
    glow.value.copy(ledParts[0]!.material.emissive).multiplyScalar(1 - Math.min(1, explode * 6))
    model.updateMatrixWorld(true)
  }

  function fit(animated: boolean) {
    positionModel(targetAmount, targetTilt)
    const box = new T.Box3()
    const bounds: T.Box3[] = []
    for (const mesh of parts.values()) {
      if (!mesh.visible || !mesh.parent!.visible || (preset === 'screen' && !detail && mesh !== lcd)) continue
      const b = mesh.geometry.boundingBox!.clone().applyMatrix4(mesh.matrixWorld)
      bounds.push(b)
      box.union(b)
    }
    box.getCenter(target)
    direction.set(...viewDirections[detail ?? preset]).normalize()
    const right = new T.Vector3().crossVectors(up, direction).normalize()
    const vertical = new T.Vector3().crossVectors(direction, right)
    const tan = Math.tan(T.MathUtils.degToRad(camera.fov / 2))
    let margin = 1.14
    if (detail) margin = 1.22
    else if (preset === 'screen') margin = 1.1
    else if (preset === 'docked' || preset === 'exploded') margin = 1.07
    let distance = 0
    const v = new T.Vector3()
    for (const b of bounds) for (let corner = 0; corner < 8; ++corner) {
      v.set(corner & 1 ? b.max.x : b.min.x, corner & 2 ? b.max.y : b.min.y,
        corner & 4 ? b.max.z : b.min.z).sub(target)
      distance = Math.max(distance, v.dot(direction) + margin / tan *
        Math.max(Math.abs(v.dot(right)) / camera.aspect, Math.abs(v.dot(vertical))))
    }
    goal.copy(target).addScaledVector(direction, distance)
    orbit.minDistance = detail ? box.getSize(v).length() * 0.64 : preset === 'exploded' ? 1.05 : 0.65
    orbit.maxDistance = Math.max(1, distance * 2.6)
    tween = animated && !reduce
    if (!tween) {
      amount = targetAmount
      tilt = targetTilt
      orbit.target.copy(target)
      camera.position.copy(goal)
      orbit.update()
    }
    positionModel(amount, tilt)
    dirty = true
  }

  function resize() {
    const width = host.clientWidth
    const height = host.clientHeight
    if (!width || !height) return
    renderer.setPixelRatio(Math.min(2, window.devicePixelRatio || 1))
    renderer.setSize(width, height, false)
    camera.aspect = width / height
    camera.updateProjectionMatrix()
    fit(false)
  }
  const observer = new ResizeObserver(resize)
  observer.observe(host)
  resize()

  function view(next: View, selected?: Part, percent = next === 'exploded' ? 100 : 0) {
    input.reset()
    detail = selected
    preset = next
    targetTilt = next === 'docked' && !detail ? Number(model.userData.tilt) : 0
    targetAmount = selected ? 0 : percent / 100
    fit(true)
  }

  function finish(id: Finish) {
    skin.forEach((name, i) => {
      const color = part(name).material.color
      if (id === 'orange') color.copy(colors[i]!)
      else color.setHex(finishColors[id][i]!)
    })
    dirty = true
  }

  function draw(lcdDirty: boolean, led: number, dt: number) {
    if (lcdDirty) texture.needsUpdate = true
    if (led !== lastLed) {
      lastLed = led
      for (const mesh of ledParts) {
        mesh.material.emissive.setHex(led)
        mesh.material.emissiveIntensity = 4
      }
      positionModel(amount, tilt)
      dirty = true
    }
    const factor = 1 - Math.exp(-Math.max(1, Math.min(dt, 80)) / 86)
    if (tween) {
      const distance = camera.position.distanceTo(orbit.target)
      const current = camera.position.clone().sub(orbit.target).normalize()
      const rotation = new T.Quaternion().setFromUnitVectors(current, direction)
      current.applyQuaternion(new T.Quaternion().slerp(rotation, factor))
      orbit.target.lerp(target, factor)
      camera.position.copy(orbit.target).addScaledVector(current,
        T.MathUtils.lerp(distance, goal.distanceTo(target), factor))
      if (camera.position.distanceTo(goal) < 0.003 && orbit.target.distanceTo(target) < 0.003) {
        tween = false
        camera.position.copy(goal)
        orbit.target.copy(target)
      }
      dirty = true
    }
    if (amount !== targetAmount || tilt !== targetTilt) {
      amount = T.MathUtils.lerp(amount, targetAmount, factor)
      tilt = T.MathUtils.lerp(tilt, targetTilt, factor)
      if (Math.abs(amount - targetAmount) < 0.001) amount = targetAmount
      if (Math.abs(tilt - targetTilt) < 0.001) tilt = targetTilt
      positionModel(amount, tilt)
      dirty = true
    }
    orbit.update()
    if (!dirty && !lcdDirty) return
    const roll = Math.round(T.MathUtils.radToDeg(orbit.getAzimuthalAngle()))
    const pitch = Math.round(T.MathUtils.radToDeg(Math.PI / 2 - orbit.getPolarAngle() + tilt))
    if (roll !== lastRoll || pitch !== lastPitch) {
      lastRoll = roll
      lastPitch = T.MathUtils.clamp(pitch, -90, 90)
      handlers.attitude(lastRoll, lastPitch)
    }
    renderer.render(scene, camera)
    dirty = false
  }

  function dispose() {
    taps.abort()
    observer.disconnect()
    input.dispose()
    orbit.dispose()
    canvas.removeEventListener('webglcontextlost', handlers.lost)
    canvas.remove()
    for (const mesh of parts.values()) mesh.geometry.dispose()
    for (const material of materials) material.dispose()
    lcdMaterial.dispose()
    texture.dispose()
    shadow.geometry.dispose()
    shadow.material.map?.dispose()
    shadow.material.dispose()
    environment.dispose()
    renderer.dispose()
  }

  return { view, finish, draw, resize, resetInput: () => input.reset(), dispose }
}
