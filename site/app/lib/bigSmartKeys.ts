// IO0 and IO10 use the same thresholds in rymcu_bigsmart/board_devices.yaml.
const DOUBLE_MS = 300
const HOLD_MS = 2000

type Gesture = 0 | 1 | 2 // single click, double click, long-press start

// One recognizer per physical key, shared by its mesh and toolbar button.
export function createBoardKey(send: (gesture: Gesture) => void) {
  let held: { pointer: number, target: HTMLElement, start: number, fired: boolean } | undefined
  let timer: ReturnType<typeof setTimeout> | undefined
  let clicks = 0
  let lastUp = 0

  function flushClicks() {
    const count = clicks
    clicks = 0
    if (count === 1 || count === 2) send(count === 1 ? 0 : 1)
  }

  function down(event: PointerEvent) {
    if (held || !event.isPrimary || event.button !== 0) return
    clearTimeout(timer)
    if (clicks && event.timeStamp - lastUp > DOUBLE_MS) flushClicks()
    const target = event.currentTarget as HTMLElement
    target.setPointerCapture(event.pointerId)
    held = { pointer: event.pointerId, target, start: event.timeStamp, fired: false }
    if (!clicks) {
      timer = setTimeout(() => {
        if (!held) return
        held.fired = true
        send(2)
      }, HOLD_MS)
    }
  }

  function up(event: PointerEvent) {
    if (!held || held.pointer !== event.pointerId) return
    clearTimeout(timer)
    const { start, fired } = held
    held = undefined
    if (fired) return
    const elapsed = event.timeStamp - start
    if (!clicks && elapsed >= HOLD_MS) {
      // The event loop may have delayed the timeout until after pointerup.
      send(2)
      return
    }
    // Like the board driver, only a short repeat completes a double-click.
    if (clicks && elapsed >= DOUBLE_MS) {
      clicks = 0
      return
    }
    clicks++
    lastUp = event.timeStamp
    timer = setTimeout(flushClicks, DOUBLE_MS)
  }

  function reset() {
    clearTimeout(timer)
    clicks = 0
    const previous = held
    held = undefined
    if (previous?.target.hasPointerCapture(previous.pointer)) {
      previous.target.releasePointerCapture(previous.pointer)
    }
  }

  function cancel(event: PointerEvent) {
    if (held?.pointer === event.pointerId) reset()
  }

  const button = {
    onPointerdown: down,
    onPointerup: up,
    onPointercancel: cancel,
    onLostpointercapture: cancel,
    // A pointer click follows pointerup. Accept just keyboard and assistive activation here.
    onClick: (event: MouseEvent) => { if (event.detail === 0) send(0) }
  }
  return { down, up, reset, button }
}

export type BoardKeys = Record<'boot' | 'io10', ReturnType<typeof createBoardKey>>
