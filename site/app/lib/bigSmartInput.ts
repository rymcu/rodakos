import { Mesh, Plane, Raycaster, Vector2, Vector3 } from 'three'
import type { PerspectiveCamera } from 'three'
import { HEIGHT, OP, WIDTH } from './simulator'
import type { BoardKeys } from './bigSmartKeys'

export type Key = 'boot' | 'power' | 'io10'
export type Target = Key | 'display'
export interface Controls {
  boardKeys: BoardKeys
  send: (op: number, x?: number, y?: number) => void
  hover: (hit?: Target) => void
  enabled: () => boolean
  redraw: () => void
}

type Hit = { id: Target, mesh: Mesh }
type Capture = Hit & { pointer: number, x: number, y: number }
const forward = new Vector3(0, 0, 1)

export function attachInput(canvas: HTMLCanvasElement, camera: PerspectiveCamera, lcd: Mesh,
  keys: Record<Key, Mesh>, controls: Controls) {
  const ray = new Raycaster()
  const normal = new Vector3()
  const plane = new Plane()
  const position = new Vector3()
  const xy = new Vector2()
  const targets = new Map<Mesh, Target>([[lcd, 'display'], [keys.boot, 'boot'], [keys.power, 'power'], [keys.io10, 'io10']])
  const meshes = Array.from(targets.keys())
  let capture: Capture | undefined
  const abort = new AbortController()
  const options = { capture: true, signal: abort.signal }
  const bounds = lcd.geometry.boundingBox!

  function aim(event: PointerEvent) {
    const rect = canvas.getBoundingClientRect()
    xy.set((event.clientX - rect.left) * 2 / rect.width - 1, 1 - (event.clientY - rect.top) * 2 / rect.height)
    ray.setFromCamera(xy, camera)
  }

  function pick(event: PointerEvent): Hit | undefined {
    if (!controls.enabled()) return
    aim(event)
    normal.copy(forward).transformDirection(lcd.matrixWorld)
    if (ray.ray.direction.dot(normal) > -0.22) return
    const first = ray.intersectObjects(meshes, false)[0]
    if (first) {
      const mesh = first.object as Mesh
      return { id: targets.get(mesh)!, mesh }
    }
    // Keep the tiny mechanical caps operable on a touch screen.
    if (event.pointerType !== 'touch') return
    const rect = canvas.getBoundingClientRect()
    let nearest: Hit | undefined
    let radius = 15
    for (const id of ['power', 'boot', 'io10'] as const) {
      const mesh = keys[id]
      const box = mesh.geometry.boundingBox!
      box.getCenter(position)
      position.z = box.max.z
      position.applyMatrix4(mesh.matrixWorld).project(camera)
      const d = Math.hypot((xy.x - position.x) * rect.width, (xy.y - position.y) * rect.height) / 2
      if (d < radius) {
        radius = d
        nearest = { id, mesh }
      }
    }
    return nearest
  }

  function touch(event: PointerEvent, down: boolean) {
    if (!capture) return
    aim(event)
    // A captured drag may leave the glass. Continue on its plane, clamped to the last LCD pixel.
    position.copy(bounds.min).applyMatrix4(lcd.matrixWorld)
    normal.copy(forward).transformDirection(lcd.matrixWorld)
    plane.setFromNormalAndCoplanarPoint(normal, position)
    if (ray.ray.intersectPlane(plane, position)) {
      lcd.worldToLocal(position)
      capture.x = Math.max(0, Math.min(WIDTH - 1,
        Math.floor(WIDTH * (position.x - bounds.min.x) / (bounds.max.x - bounds.min.x))))
      capture.y = Math.max(0, Math.min(HEIGHT - 1,
        Math.floor(HEIGHT * (bounds.max.y - position.y) / (bounds.max.y - bounds.min.y))))
    }
    controls.send(down ? OP.down : OP.up, capture.x, capture.y)
  }

  function reset() {
    if (capture) {
      const previous = capture
      capture = undefined
      if (previous.id === 'display') controls.send(OP.up, previous.x, previous.y)
      else previous.mesh.position.z = 0
      if (canvas.hasPointerCapture(previous.pointer)) canvas.releasePointerCapture(previous.pointer)
      controls.redraw()
    }
    controls.hover()
    controls.boardKeys.boot.reset()
    controls.boardKeys.io10.reset()
  }

  canvas.addEventListener('pointerdown', event => {
    if (capture) { event.stopImmediatePropagation(); return }
    if (!event.isPrimary || event.button !== 0) return
    const hit = pick(event)
    if (!hit) return
    event.stopImmediatePropagation()
    event.preventDefault()
    if (hit.id === 'boot' || hit.id === 'io10') controls.boardKeys[hit.id].down(event)
    else canvas.setPointerCapture(event.pointerId)
    capture = { ...hit, pointer: event.pointerId, x: 0, y: 0 }
    if (hit.id === 'display') touch(event, true)
    else { hit.mesh.position.z = -0.008; controls.redraw() }
    controls.hover(hit.id)
  }, options)

  canvas.addEventListener('pointermove', event => {
    if (capture) {
      event.stopImmediatePropagation()
      if (event.pointerId === capture.pointer && capture.id === 'display') touch(event, true)
    } else if (!event.buttons && event.pointerType === 'mouse') controls.hover(pick(event)?.id)
  }, options)

  canvas.addEventListener('pointerup', event => {
    if (!capture || capture.pointer !== event.pointerId) return
    event.stopImmediatePropagation()
    if (capture.id === 'display') touch(event, false)
    else {
      capture.mesh.position.z = 0
      controls.redraw()
      if (capture.id === 'power') controls.send(OP.power)
      else controls.boardKeys[capture.id].up(event)
    }
    capture = undefined
    if (canvas.hasPointerCapture(event.pointerId)) canvas.releasePointerCapture(event.pointerId)
    controls.hover()
  }, options)

  function cancel(event: PointerEvent) {
    if (capture?.pointer === event.pointerId) reset()
  }
  canvas.addEventListener('lostpointercapture', cancel, options)
  canvas.addEventListener('pointercancel', cancel, options)
  canvas.addEventListener('pointerleave', () => { if (!capture) controls.hover() }, options)
  window.addEventListener('blur', reset, { signal: abort.signal })
  return { reset, dispose() { reset(); abort.abort() } }
}
