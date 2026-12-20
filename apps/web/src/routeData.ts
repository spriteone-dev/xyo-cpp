import { defineRouteMiddleware } from '@astrojs/starlight/route-data'
import type { StarlightRouteData } from '@astrojs/starlight/route-data'

type SidebarEntry = StarlightRouteData['sidebar'][number]
type SidebarLink = Extract<SidebarEntry, { type: 'link' }>

function productOf(path: string): string {
  return path.match(/(?:^|\/)(blocks|editor|fmt|lint|mir|optimizer|plus|vm)(?:\/|$)/)?.[1] ?? 'vm'
}

function filterEntries(entries: SidebarEntry[], product: string): SidebarEntry[] {
  const result: SidebarEntry[] = []
  for (const entry of entries) {
    if (entry.type === 'link') {
      if (productOf(entry.href) === product) result.push(entry)
    } else {
      const filtered = filterEntries(entry.entries, product)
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
  const filtered = filterEntries(route.sidebar, productOf(route.id))
  const sidebar =
    filtered.length === 1 && filtered[0].type === 'group' ? filtered[0].entries : filtered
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
