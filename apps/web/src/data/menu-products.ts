// Products shown in the header menu, in display order. This list is the
// single source for the menu and for the header logo: the logo follows
// the product whose href prefixes the current path (longest match).
// To add or enable a product, add an entry / give it an href (an internal
// path starting with "/" or an absolute URL). No href means disabled.
export interface MenuProduct {
  id: string
  label: string
  logo: string
  href?: string
  /** Render the logo monochrome (white on dark headers). */
  mono?: boolean
}

export const menuProducts: MenuProduct[] = [
  { id: 'xyo', label: 'xyo', logo: 'paw', href: '/', mono: true },
  { id: 'plus', label: 'xyo+', logo: 'xyo-plus', href: '/plus' },
  { id: 'editor', label: 'editor', logo: 'editor', href: '/editor' },
  { id: 'cpp', label: 'cpp', logo: 'vm', href: '/vm' },
  { id: 'blocks', label: 'blocks', logo: 'blocks', href: '/blocks' },
  { id: 'mir', label: 'mir', logo: 'analyzer', href: '/mir' },
  { id: 'optimizer', label: 'optimizer', logo: 'optimizer', href: '/optimizer' },
  { id: 'lint', label: 'lint', logo: 'lint', href: '/lint' },
  { id: 'fmt', label: 'fmt', logo: 'fmt', href: '/fmt' },
]
