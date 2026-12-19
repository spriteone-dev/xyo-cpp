import { defineRouteMiddleware } from '@astrojs/starlight/route-data'
import type { StarlightRouteData } from '@astrojs/starlight/route-data'

type SidebarEntry = StarlightRouteData['sidebar'][number]
type SidebarLink = Extract<SidebarEntry, { type: 'link' }>

function isBlocksHref(href: string): boolean {
  return /(?:^|\/)blocks(?:\/|$)/.test(href)
}

function filterEntries(entries: SidebarEntry[], wantBlocks: boolean): SidebarEntry[] {
  const result: SidebarEntry[] = []
  for (const entry of entries) {
    if (entry.type === 'link') {
      if (isBlocksHref(entry.href) === wantBlocks) result.push(entry)
    } else {
      const filtered = filterEntries(entry.entries, wantBlocks)
      if (filtered.length > 0) result.push({ ...entry, entries: filtered })
    }
  }
  return result
}

function flattenLinks(entries: SidebarEntry[]): SidebarLink[] {
  const links: SidebarLink[] = []
  for (const entry of entries) {
    if (entry.type === 'link') links.push(entry)
    else links.push(...flattenLinks(entry.entries))
  }
  return links
}

export const onRequest = defineRouteMiddleware((context) => {
  const route = context.locals.starlightRoute
  const wantBlocks = route.id === 'blocks' || route.id.startsWith('blocks/')
  const sidebar = filterEntries(route.sidebar, wantBlocks)
  route.sidebar = sidebar

  const links = flattenLinks(sidebar)
  const currentIndex = links.findIndex((link) => link.isCurrent)
  route.pagination =
    currentIndex === -1
      ? { prev: undefined, next: undefined }
      : {
          prev: links[currentIndex - 1],
          next: links[currentIndex + 1],
        }
})
