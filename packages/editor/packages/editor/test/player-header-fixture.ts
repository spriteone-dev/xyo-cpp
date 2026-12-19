import { unmount } from 'svelte'
import { createDefaultProject } from '@hikkaku/vm'
import { createEditorContext, renderEditor, renderPlayer } from '../src/editor'

const mountNode = document.getElementById('mount')!

const events: string[] = []
let seeInsideClicks = 0

declare global {
  interface Window {
    __playerHeaderTest?: {
      events: string[]
      seeInsideClicks: () => number
      mountPlayer: () => void
      loadSampleProject: () => Promise<void>
      unmountPlayer: () => void
      mountEditorWithSlots: () => void
      updateHeaderActions: () => void
      unmountEditor: () => void
    }
  }
}

let activePlayer: ReturnType<typeof renderPlayer> | undefined
let activeEditor: ReturnType<typeof renderEditor> | undefined
let activeContext: ReturnType<typeof createEditorContext> | undefined

window.__playerHeaderTest = {
  events,
  seeInsideClicks: () => seeInsideClicks,
  mountPlayer() {
    mountNode.replaceChildren()
    activeContext = createEditorContext()
    activePlayer = renderPlayer(mountNode, activeContext, {
      seeInside: {
        label: 'See Inside',
        onClick: () => {
          seeInsideClicks += 1
          events.push('see-inside-click')
        },
      },
      headerRight: (container) => {
        events.push('player-headerRight-mount')
        const badge = document.createElement('span')
        badge.dataset.testid = 'custom-player-right'
        badge.textContent = 'CustomRight'
        container.replaceChildren(badge)
        return () => {
          events.push('player-headerRight-cleanup')
        }
      },
    })
  },
  async loadSampleProject() {
    if (!activeContext) throw new Error('Player context missing')
    const project = createDefaultProject()
    project.monitors = [
      {
        id: 'sample-var',
        mode: 'default',
        opcode: 'data_variable',
        params: { VARIABLE: 'score' },
        spriteName: null,
        value: 42,
        x: 10,
        y: 10,
        visible: true,
      },
    ]
    await activeContext.vm.loadProject(JSON.stringify(project))
  },
  unmountPlayer() {
    activePlayer?.unmount()
    activePlayer = undefined
  },
  mountEditorWithSlots() {
    mountNode.replaceChildren()
    activeContext = createEditorContext({
      header: {
        signUp: { hidden: true },
        signIn: { hidden: true },
        center: (container) => {
          events.push('center-mount')
          const input = document.createElement('input')
          input.dataset.testid = 'host-title-input'
          input.value = 'My Project'
          container.replaceChildren(input)
          return () => {
            events.push('center-cleanup')
          }
        },
        actions: (container) => {
          events.push('actions-v1-mount')
          const button = document.createElement('button')
          button.dataset.testid = 'host-save-btn'
          button.textContent = 'Save'
          container.replaceChildren(button)
          return () => {
            events.push('actions-v1-cleanup')
          }
        },
      },
    })
    activeEditor = renderEditor(mountNode, activeContext)
  },
  updateHeaderActions() {
    activeContext?.updateHeader?.({
      actions: (container) => {
        events.push('actions-v2-mount')
        const button = document.createElement('button')
        button.dataset.testid = 'host-share-btn'
        button.textContent = 'Shared'
        container.replaceChildren(button)
        return () => {
          events.push('actions-v2-cleanup')
        }
      },
    })
  },
  unmountEditor() {
    if (activeEditor) {
      void unmount(activeEditor)
      activeEditor = undefined
    }
  },
}
