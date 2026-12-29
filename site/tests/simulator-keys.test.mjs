import assert from 'node:assert/strict'
import { test } from 'node:test'
import { createBoardKey } from '../app/lib/bigSmartKeys.ts'

function setup(t) {
  const timers = t.mock.timers
  timers.enable({ apis: ['setTimeout', 'Date'] })
  const sent = []
  const key = createBoardKey(gesture => sent.push(gesture))
  let capture
  const target = {
    setPointerCapture(id) { capture = id },
    releasePointerCapture() { capture = undefined },
    hasPointerCapture(id) { return capture === id }
  }
  const event = () => ({
    isPrimary: true, button: 0, pointerId: 7, currentTarget: target, timeStamp: Date.now()
  })
  const down = () => key.down(event())
  const up = () => {
    key.up(event())
    key.button.onLostpointercapture(event())
    key.button.onClick({ detail: 1 })
  }
  return { key, sent, down, up, event, target, tick: ms => timers.tick(ms) }
}

test('an 820 ms press is a single click, never a long press', t => {
  const { sent, down, up, tick } = setup(t)
  down()
  tick(820)
  up()
  tick(299)
  assert.deepEqual(sent, [])
  tick(1)
  assert.deepEqual(sent, [0])
})

test('the mesh and toolbar can complete one double-click together', t => {
  const { key, sent, down, up, event, tick } = setup(t)
  down()
  up()
  tick(280)
  key.button.onPointerdown(event())
  tick(50)
  key.button.onPointerup(event())
  key.button.onClick({ detail: 2 })
  tick(300)
  assert.deepEqual(sent, [1])
})

test('long-press start fires once while still held at two seconds', t => {
  const { sent, down, up, tick } = setup(t)
  down()
  tick(1999)
  assert.deepEqual(sent, [])
  tick(1)
  assert.deepEqual(sent, [2])
  tick(2000)
  up()
  tick(300)
  assert.deepEqual(sent, [2])
})

test('cancel, lost capture and view changes discard delayed gestures', t => {
  const { key, sent, down, up, event, target, tick } = setup(t)
  for (const cancel of [key.button.onPointercancel, key.button.onLostpointercapture, key.reset]) {
    down()
    tick(1700)
    cancel(event())
    assert.equal(target.hasPointerCapture(7), false)
    up()
    tick(2200)
  }
  down()
  up()
  key.reset()
  tick(500)
  assert.deepEqual(sent, [])
  key.button.onClick({ detail: 0 })
  assert.deepEqual(sent, [0], 'keyboard activation')
})
