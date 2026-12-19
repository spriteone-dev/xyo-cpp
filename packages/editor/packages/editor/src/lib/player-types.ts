import type { DomSlot } from './dom-slot'
import type { EditorContext } from './editor-context'

export type PlayerHeaderSlot = DomSlot

export type PlayerSeeInsideOption = {
  label?: string
  ariaLabel?: string
  href?: string
  target?: string
  rel?: string
  onClick?: (event: MouseEvent) => void
}

export type PlayerOptions = {
  headerRight?: PlayerHeaderSlot | null
  seeInside?: PlayerSeeInsideOption | null
  colorScheme?: 'light' | 'dark' | 'system'
  autoplay?: boolean
  onInitializationError?: (error: unknown) => void
}

export type PlayerMount = {
  unmount: () => void
  context: EditorContext
}
