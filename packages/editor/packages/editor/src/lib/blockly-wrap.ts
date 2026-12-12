/**
 * Adapted from scratchfoundation/scratch-blocks f64a047e, scratch_c_block_wrap.ts,
 * scratch_connection_checker.ts and scratch_insertion_marker_previewer.ts.
 * Modified to scope the connection rules and preview cleanup to editor workspaces.
 * Copyright 2026 Scratch Foundation
 * Copyright 2024-2025 Google LLC
 * SPDX-License-Identifier: Apache-2.0
 */
import * as Blockly from 'blockly/core'

const { NEXT_STATEMENT, PREVIOUS_STATEMENT } = Blockly.ConnectionType

class ScratchConnectionChecker extends Blockly.ConnectionChecker {
  override doDragChecks(a: Blockly.RenderedConnection, b: Blockly.RenderedConnection, distance: number) {
    const block = a.getSourceBlock()
    // A terminal block like forever has no next connection, but can still
    // accept the displaced stack inside a statement input.
    if (b.type === NEXT_STATEMENT && b.isConnected() && !block.nextConnection) {
      const displaced = b.targetBlock()
      if (displaced?.previousConnection && !displaced.isShadow() &&
          Blockly.Connection.getConnectionForOrphanedConnection(block, displaced.previousConnection)) {
        return a.distanceFrom(b) <= distance && !b.getSourceBlock().isInsertionMarker() &&
          !Blockly.common.draggingConnections.includes(b)
      }
    }
    return super.doDragChecks(a, b, distance)
  }
}

class ScratchPreviewer extends Blockly.InsertionMarkerPreviewer {
  protected override serializeBlockToInsertionMarker(block: Blockly.BlockSvg) {
    const state = Blockly.serialization.blocks.save(block, {
      addCoordinates: false, addInputBlocks: true, addNextBlocks: false, doFullSerialization: false,
    })
    if (!state) throw new Error('Cannot serialize insertion marker')
    return state
  }
}

// Blockly uses this static method for both preview and drop.
const originalDestination = Blockly.Connection.getConnectionForOrphanedConnection.bind(Blockly.Connection)
Blockly.Connection.getConnectionForOrphanedConnection = (block, orphan) => {
  const checker = orphan.getConnectionChecker()
  if (orphan.type === PREVIOUS_STATEMENT && checker instanceof ScratchConnectionChecker) {
    for (const { connection } of block.inputList) {
      if (connection?.type === NEXT_STATEMENT && !connection.isConnected() &&
          checker.canConnect(orphan, connection, false)) return connection
    }
  }
  return originalDestination(block, orphan)
}

// Blockly 12's private cleanup calls unplug(true), which only heals through
// nextConnection. Move the wrapped stack back before the marker is disposed.
const hideMarker = Reflect.get(Blockly.InsertionMarkerPreviewer.prototype, 'hideInsertionMarker')
if (typeof hideMarker !== 'function') throw new Error('Unsupported Blockly insertion marker API')
Reflect.set(ScratchPreviewer.prototype, 'hideInsertionMarker', function (
  this: ScratchPreviewer, markerConnection: Blockly.Connection,
) {
  const marker = markerConnection.getSourceBlock()
  const top = marker.previousConnection
  const above = top?.targetConnection
  if (top && above && !marker.nextConnection?.isConnected()) {
    for (const { connection } of marker.inputList) {
      if (connection?.type !== NEXT_STATEMENT) continue
      const child = connection.targetBlock()
      if (!child?.previousConnection || child.isInsertionMarker()) continue
      child.previousConnection.disconnect()
      if (marker.nextConnection) marker.nextConnection.connect(child.previousConnection)
      else {
        top.disconnect()
        above.connect(child.previousConnection)
      }
      break
    }
  }
  hideMarker.call(this, markerConnection)
})

// Flyout clones are queued for rendering. Blockly caches connection positions
// at drag start, so measure the clone before the first pointer movement.
class ScratchDragger extends Blockly.dragging.Dragger {
  override onDragStart(event: PointerEvent) {
    const block = this.draggable
    if (block instanceof Blockly.BlockSvg && !block.height) block.render()
    super.onDragStart(event)
  }
}

export function scratchDragPlugins() {
  Object.assign(Blockly.config, {
    dragRadius: 3, snapRadius: 48, connectingSnapRadius: 68, currentConnectionPreference: 20, bumpDelay: 0,
  })
  return { blockDragger: ScratchDragger, connectionChecker: ScratchConnectionChecker, connectionPreviewer: ScratchPreviewer }
}
