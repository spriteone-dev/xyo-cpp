import { describe, expect, test } from 'bun:test'
import * as Blockly from 'blockly/core'
import { registerScratchBlocklyBlocks } from '../src/lib/blockly-adapter'

describe('key event menu', () => {
  test('uses Scratch key choices and preserves their values', () => {
    registerScratchBlocklyBlocks()
    const workspace = new Blockly.Workspace()
    try {
      const block = workspace.newBlock('event_whenkeypressed')
      const field = block.getField('KEY_OPTION') as Blockly.FieldDropdown
      expect(field).toBeInstanceOf(Blockly.FieldDropdown)
      expect(field.getValue()).toBe('space')
      expect(field.getText()).toBe('スペース')
      const options = field.getOptions(false)
      expect(options.slice(0, 6)).toEqual([
        ['スペース', 'space'], ['上向き矢印', 'up arrow'], ['下向き矢印', 'down arrow'],
        ['右向き矢印', 'right arrow'], ['左向き矢印', 'left arrow'], ['どれかの', 'any'],
      ])
      expect(options.slice(6).map((option) => option[1]).join('')).toBe('abcdefghijklmnopqrstuvwxyz0123456789')
      field.setValue('up arrow')
      expect(field.getText()).toBe('上向き矢印')
      expect(Blockly.serialization.blocks.save(block)?.fields?.KEY_OPTION).toBe('up arrow')
      field.setValue('legacy key')
      expect(field.getValue()).toBe('legacy key')
    } finally {
      workspace.dispose()
    }
  })
})
