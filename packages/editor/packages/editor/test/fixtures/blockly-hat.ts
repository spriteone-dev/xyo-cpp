import * as Blockly from 'blockly/core'
import { scratchDragPlugins } from '../../src/lib/blockly-wrap'

Blockly.common.defineBlocksWithJsonArray([
  { type: 'hat', message0: 'when green flag clicked', nextStatement: null, colour: '#ffbf00' },
  { type: 'step', message0: 'move step', previousStatement: null, nextStatement: null, colour: '#4488ff' },
])

const workspace = Blockly.inject('host', {
  renderer: 'zelos',
  plugins: scratchDragPlugins(),
  zoom: { startScale: Number(document.body.dataset.scale) },
  toolbox: { kind: 'flyoutToolbox', contents: [{ kind: 'block', type: 'hat' }] },
})
const flyout = workspace.getFlyout()!.getWorkspace()
flyout.setScale(0.9)
const step = workspace.newBlock('step')
step.initSvg()
step.render()
step.moveBy(350, 300)

Object.assign(window, {
  dragPoints() {
    const hat = flyout.getTopBlocks(false)[0]
    const start = hat.getSvgRoot().getBoundingClientRect()
    const end = step.getSvgRoot().getBoundingClientRect()
    const height = hat.nextConnection!.getOffsetInBlock().y * workspace.scale
    return [start.x + 35, start.y + 25, end.x + 35, end.y + 25 - height]
  },
  connected: () => step.getPreviousBlock()?.type === 'hat',
})
