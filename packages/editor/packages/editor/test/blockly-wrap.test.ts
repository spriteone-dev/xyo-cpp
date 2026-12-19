import { afterEach, beforeEach, expect, test } from 'bun:test'
import * as Blockly from 'blockly/core'
import { scratchDragPlugins } from '../src/lib/blockly-wrap'

let workspace: Blockly.Workspace
const plugins = scratchDragPlugins()

beforeEach(() => {
  workspace = new Blockly.Workspace(new Blockly.Options({ plugins }))
})

afterEach(() => workspace.dispose())

function statement(terminal = false) {
  const block = workspace.newBlock('')
  block.setPreviousStatement(true)
  if (!terminal) block.setNextStatement(true)
  return block
}

for (const terminal of [true, false]) {
  const name = terminal ? 'forever' : 'repeat'
  test(name + ' wraps the remaining stack and keeps the event connected', () => {
    const event = statement()
    const turn = statement()
    const step = statement()
    event.nextConnection!.connect(turn.previousConnection!)
    turn.nextConnection!.connect(step.previousConnection!)
    const wrapper = statement(terminal)
    const body = wrapper.appendStatementInput('SUBSTACK').connection!
    event.nextConnection!.connect(wrapper.previousConnection!)
    expect(event.getNextBlock()).toBe(wrapper)
    expect(body.targetBlock()).toBe(turn)
    expect(turn.getNextBlock()).toBe(step)
    expect(wrapper.getNextBlock()).toBeNull()
  })

  test(name + ' preview restores a nested stack when dragged away', () => {
    const parent = statement().appendStatementInput('SUBSTACK').connection!
    const marker = statement(terminal)
    marker.setInsertionMarker(true)
    const body = marker.appendStatementInput('SUBSTACK').connection!
    const child = statement()
    parent.connect(marker.previousConnection!)
    body.connect(child.previousConnection!)
    Blockly.Events.disable()
    try {
      Reflect.get(plugins.connectionPreviewer.prototype, "hideInsertionMarker").call({}, marker.previousConnection)
    } finally {
      Blockly.Events.enable()
    }
    expect(parent.targetBlock()).toBe(child)
  })
}

test('if-else uses the first empty branch and preserves the occupied branch', () => {
  const parent = statement()
  const child = statement()
  parent.nextConnection!.connect(child.previousConnection!)
  const wrapper = statement()
  const first = wrapper.appendStatementInput('SUBSTACK').connection!
  const second = wrapper.appendStatementInput('SUBSTACK2').connection!
  const existing = statement()
  first.connect(existing.previousConnection!)
  parent.nextConnection!.connect(wrapper.previousConnection!)
  expect(first.targetBlock()).toBe(existing)
  expect(second.targetBlock()).toBe(child)
})
