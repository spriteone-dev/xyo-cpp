/**
 * SVG XSS browser regression — hardened VM sanitizer stays fixed.
 *
 * What this proves, with actually runnable (harmless) payloads:
 * - The editor costume preview renders stored SVG bytes through Svelte
 *   `{@html}` (see `currentCostumePreviewSvg` in Editor.svelte), i.e. a live
 *   `innerHTML` sink. The raw positive control below (NO sanitizer) still
 *   fires, proving the sink — and therefore this test — is live.
 * - The hardened `sanitizeSvgText` in @hikkaku/vm (htmlparser2 XML-mode
 *   tokenizer + strict allowlist) structurally removes every event-handler
 *   attribute — including the old "/"-before-attribute trick, the
 *   entity-encoded-href variant, the SMIL `onbegin` variant, and the
 *   unclosed-`foreignObject` smuggling variant — so the sanitized bytes stay
 *   silent through the REAL `innerHTML` sink with no `on*` attributes left
 *   in the live DOM.
 * - Paper.js `importSVG` (used by the vector tools) neither executes handlers
 *   at import time nor re-arms them on re-export, for the raw payload and for
 *   every sanitized payload.
 * - Legitimate content (embedded PNG, gradients, internal refs) stays silent
 *   and intact through the same path.
 *
 * Safety: every payload below can only ever assign a plain string to
 * `window.__xyoSvgProbe`. No network access, no navigation, no exfiltration,
 * no credential or DOM access beyond the probe container itself.
 */
import { afterAll, beforeAll, describe, expect, it } from 'bun:test'
import { spawn, type ChildProcess } from 'node:child_process'
import { join } from 'node:path'
import type { Browser, Page } from 'playwright-core'
import { sanitizeSvgText } from '@hikkaku/vm'
import { launchBrowser } from './browser-launcher'

const MARK = '__xyoSvgProbe'

const RAW_IMAGE_ONERROR =
  `<svg xmlns="http://www.w3.org/2000/svg"><image href="invalid-probe" onerror="window.${MARK}='raw-image-onerror'"/></svg>`

const SLASH_IMAGE_ONERROR =
  `<svg xmlns="http://www.w3.org/2000/svg"><image href="invalid-probe"/onerror="window.${MARK}='slash-image-onerror'"/></svg>`

const SLASH_ANIMATE_ONBEGIN =
  `<svg xmlns="http://www.w3.org/2000/svg"><rect width="10" height="10"><animate attributeName="opacity" from="1" to="0" dur="0.01s"/onbegin="window.${MARK}='slash-animate-onbegin'"/></rect></svg>`

const ENTITY_HREF_SLASH_ONERROR =
  `<svg xmlns="http://www.w3.org/2000/svg"><image href="&#105;nvalid-probe"/onerror="window.${MARK}='entity-href-slash-onerror'"/></svg>`

const PLAIN_QUOTED_ONERROR =
  `<svg xmlns="http://www.w3.org/2000/svg"><image href="invalid-probe" onerror="window.${MARK}='plain-quoted-onerror'"/></svg>`

const UNCLOSED_FOREIGN_SLASH_IMG =
  `<svg xmlns="http://www.w3.org/2000/svg"><foreignObject><div xmlns="http://www.w3.org/1999/xhtml"><img/src="invalid-probe"/onerror="window.${MARK}='ufo-img'"></div>`

const BENIGN_PNG =
  `<svg xmlns="http://www.w3.org/2000/svg"><image href="data:image/png;base64,iVBORw0KGgo=" x="1" y="2" width="4" height="4"/></svg>`

const BENIGN_GRADIENT =
  `<svg xmlns="http://www.w3.org/2000/svg"><defs><linearGradient id="probe-g"><stop offset="0" stop-color="red"/></linearGradient></defs><rect fill="url(#probe-g)" width="10" height="10"/></svg>`

const BENIGN_USE =
  `<svg xmlns="http://www.w3.org/2000/svg"><defs><rect id="probe-r" width="10" height="10"/></defs><use href="#probe-r"/></svg>`

/** Every attack payload must be neutralized by the hardened sanitizer. */
const ATTACK_PAYLOADS = {
  'slash-image-onerror': SLASH_IMAGE_ONERROR,
  'slash-animate-onbegin': SLASH_ANIMATE_ONBEGIN,
  'entity-href-slash-onerror': ENTITY_HREF_SLASH_ONERROR,
  'plain-quoted-onerror': PLAIN_QUOTED_ONERROR,
  'unclosed-foreignobject-img': UNCLOSED_FOREIGN_SLASH_IMG,
  'raw-image-onerror': RAW_IMAGE_ONERROR,
} as const

const root = join(import.meta.dir, '..')
const base = 'http://127.0.0.1:4231'
let server: ChildProcess | undefined
let browser: Browser | undefined
let page: Page

async function firesViaInnerHTML(payload: string): Promise<{ fired: unknown; html: string }> {
  return page.evaluate(async ({ svg, mark }: { svg: string; mark: string }) => {
    const w = window as unknown as Record<string, unknown>
    w[mark] = null
    const host = document.createElement('div')
    host.setAttribute('data-probe', 'svg-xss')
    document.body.appendChild(host)
    host.innerHTML = svg
    await new Promise((resolve) => setTimeout(resolve, 400))
    const fired = w[mark]
    const html = host.innerHTML
    host.remove()
    w[mark] = null
    return { fired, html }
  }, { svg: payload, mark: MARK })
}

interface SanitizedProbe {
  fired: unknown
  html: string
  handlerAttrCount: number
  dangerousTagFound: string | null
}

/**
 * Render sanitized SVG through the real `innerHTML` sink and inspect the LIVE
 * DOM (not just the string): any surviving `on*` attribute or dangerous
 * element would be caught here even if string matching missed it.
 */
async function probeSanitizedInLiveDom(sanitized: string): Promise<SanitizedProbe> {
  return page.evaluate(async ({ svg, mark }: { svg: string; mark: string }) => {
    const w = window as unknown as Record<string, unknown>
    w[mark] = null
    const host = document.createElement('div')
    host.setAttribute('data-probe', 'svg-xss-sanitized')
    document.body.appendChild(host)
    host.innerHTML = svg
    await new Promise((resolve) => setTimeout(resolve, 400))
    const fired = w[mark]
    const html = host.innerHTML
    let handlerAttrCount = 0
    let dangerousTagFound: string | null = null
    for (const el of host.querySelectorAll('*')) {
      const tag = el.tagName.toLowerCase()
      if (tag === 'script' || tag === 'iframe' || tag === 'object' || tag === 'embed' || tag === 'foreignobject') {
        dangerousTagFound = tag
      }
      for (const name of el.getAttributeNames()) {
        if (name.toLowerCase().startsWith('on')) handlerAttrCount += 1
      }
    }
    host.remove()
    w[mark] = null
    return { fired, html, handlerAttrCount, dangerousTagFound }
  }, { svg: sanitized, mark: MARK })
}

/**
 * Strict regression assertion: the hardened sanitizer must strip every
 * event-handler attribute (no weakening allowed) AND the sanitized bytes must
 * stay silent through the real `innerHTML` sink with a clean live DOM.
 */
async function expectSanitizedHarmless(payload: string) {
  const sanitized = sanitizeSvgText(payload)
  const lower = sanitized.toLowerCase()
  // No event-handler attribute may survive in any lexical form.
  expect(sanitized).not.toMatch(/on[a-z]+\s*=/i)
  expect(lower).not.toContain('onerror')
  expect(lower).not.toContain('onbegin')
  expect(lower).not.toContain('onload')
  // No dangerous subtree or scheme may survive either.
  expect(lower).not.toContain('<script')
  expect(lower).not.toContain('foreignobject')
  expect(lower).not.toContain('javascript:')
  // The sanitizer must still emit a well-formed SVG shell, never an empty string.
  expect(lower).toContain('<svg')
  // And the REAL innerHTML sink must stay silent with a handler-free live DOM.
  const probe = await probeSanitizedInLiveDom(sanitized)
  expect(probe.fired).toBeNull()
  expect(probe.html.toLowerCase()).not.toContain('onerror')
  expect(probe.html.toLowerCase()).not.toContain('onbegin')
  expect(probe.handlerAttrCount).toBe(0)
  expect(probe.dangerousTagFound).toBeNull()
  return sanitized
}

describe('svg xss browser reproduction (harmless window marker only)', () => {
  beforeAll(async () => {
    server = spawn('bun', ['x', 'vite', '--host', '127.0.0.1', '--port', '4231', '--strictPort'], {
      cwd: root,
      stdio: 'pipe',
    })
    let ready = false
    for (let i = 0; i < 100; i++) {
      if (server.exitCode !== null) throw new Error(`Vite exited ${server.exitCode}`)
      try {
        if ((await fetch(base)).ok) {
          ready = true
          break
        }
      } catch {}
      await new Promise((resolve) => setTimeout(resolve, 100))
    }
    if (!ready) throw new Error('Vite failed to start')
    browser = await launchBrowser({ args: ['--no-sandbox', '--disable-dev-shm-usage'] })
    page = await browser.newPage()
    await page.goto(base)
  }, 30_000)

  afterAll(async () => {
    await browser?.close()
    server?.kill()
  })

  it('the {@html}-equivalent innerHTML sink is live (raw image onerror fires)', async () => {
    const { fired } = await firesViaInnerHTML(RAW_IMAGE_ONERROR)
    expect(fired).toBe('raw-image-onerror')
  }, 30_000)

  it('hardened sanitize strips the "/"-trick image payload and it stays silent', async () => {
    const sanitized = sanitizeSvgText(SLASH_IMAGE_ONERROR)
    // The old regex bypass (no whitespace before `onerror`) is now parsed
    // structurally, so the handler must be gone — never weakened back.
    expect(sanitized).not.toContain('onerror')
    await expectSanitizedHarmless(SLASH_IMAGE_ONERROR)
  }, 30_000)

  it('hardened sanitize strips the "/"-trick animate payload and it stays silent', async () => {
    const sanitized = sanitizeSvgText(SLASH_ANIMATE_ONBEGIN)
    expect(sanitized).not.toContain('onbegin')
    await expectSanitizedHarmless(SLASH_ANIMATE_ONBEGIN)
  }, 30_000)

  it('entity-encoded href plus "/"-trick onerror is stripped and stays silent', async () => {
    const sanitized = sanitizeSvgText(ENTITY_HREF_SLASH_ONERROR)
    expect(sanitized).not.toContain('onerror')
    await expectSanitizedHarmless(ENTITY_HREF_SLASH_ONERROR)
  }, 30_000)

  it('plain quoted onerror IS stripped by shipped sanitize and stays silent', async () => {
    const sanitized = sanitizeSvgText(PLAIN_QUOTED_ONERROR)
    expect(sanitized).not.toContain('onerror')
    await expectSanitizedHarmless(PLAIN_QUOTED_ONERROR)
  }, 30_000)

  it('legitimate PNG / gradient / use content stays silent and intact', async () => {
    for (const [name, svg, needle] of [
      ['png', BENIGN_PNG, 'data:image/png;base64'],
      ['gradient', BENIGN_GRADIENT, 'lineargradient'],
      ['use', BENIGN_USE, 'href="#probe-r"'],
    ] as const) {
      const sanitized = sanitizeSvgText(svg)
      expect(sanitized.toLowerCase()).toContain(needle)
      const { fired, html } = await firesViaInnerHTML(sanitized)
      expect(fired).toBeNull()
      expect(html.toLowerCase()).toContain(name === 'png' ? 'image' : name === 'gradient' ? 'lineargradient' : 'use')
    }
  }, 30_000)

  it('unclosed foreignObject smuggling is dropped wholesale and stays silent', async () => {
    const sanitized = sanitizeSvgText(UNCLOSED_FOREIGN_SLASH_IMG)
    // The hardened sanitizer drops the non-allowlisted foreignObject subtree
    // instead of needing a paired-tag strip, and the "/"-hidden handler goes
    // with it.
    expect(sanitized.toLowerCase()).not.toContain('foreignobject')
    expect(sanitized).not.toContain('onerror')
    await expectSanitizedHarmless(UNCLOSED_FOREIGN_SLASH_IMG)
  }, 30_000)

  it('Paper.js importSVG neutralizes event handlers (drops them on re-export)', async () => {
    const result = await page.evaluate(async ({ svg, mark }: { svg: string; mark: string }) => {
      const w = window as unknown as Record<string, unknown>
      const { ensureVectorPaperScope } = await import(/* @vite-ignore */ '/src/features/costumes/paper-vector.ts')
      const scope = await ensureVectorPaperScope()
      scope.project.clear()
      w[mark] = null
      const item = scope.project.importSVG(svg, { insert: false }) as unknown as {
        exportSVG: (options: unknown) => string
        remove: () => void
      }
      const atImport = w[mark]
      const exported = item.exportSVG({ asString: true }) as string
      item.remove()
      scope.project.clear()
      return { exported, atImport }
    }, { svg: RAW_IMAGE_ONERROR, mark: MARK })
    // Importing alone does not execute the handler while detached...
    expect(result.atImport).toBeNull()
    // ...and Paper keeps geometry only: no event handler of any kind survives...
    expect(result.exported).not.toMatch(/on[a-z]+\s*=/i)
    expect(result.exported.toLowerCase()).not.toContain('onerror')
    expect(result.exported.toLowerCase()).not.toContain('foreignobject')
    // ...so re-rendering the exported SVG stays silent with a clean live DOM.
    const probe = await probeSanitizedInLiveDom(result.exported)
    expect(probe.fired).toBeNull()
    expect(probe.handlerAttrCount).toBe(0)
    expect(probe.dangerousTagFound).toBeNull()
  }, 30_000)

  it('Paper.js importSVG path is safe for every sanitized attack payload', async () => {
    for (const [name, payload] of Object.entries(ATTACK_PAYLOADS)) {
      const sanitized = sanitizeSvgText(payload)
      const result = await page.evaluate(async ({ svg, mark }: { svg: string; mark: string }) => {
        const w = window as unknown as Record<string, unknown>
        const { ensureVectorPaperScope } = await import(/* @vite-ignore */ '/src/features/costumes/paper-vector.ts')
        const scope = await ensureVectorPaperScope()
        scope.project.clear()
        w[mark] = null
        let item: unknown = null
        try {
          item = scope.project.importSVG(svg, { insert: false }) as unknown
        } catch {
          item = null
        }
        const atImport = w[mark]
        let exported: string | null = null
        if (item !== null && item !== undefined) {
          try {
            exported = (item as { exportSVG: (options: unknown) => string }).exportSVG({ asString: true }) as string
            ;(item as { remove: () => void }).remove()
          } catch {
            exported = null
          }
        }
        scope.project.clear()
        w[mark] = null
        return { exported, atImport, isNull: item === null || item === undefined }
      }, { svg: sanitized, mark: MARK })
      // Importing a sanitized payload must never execute anything...
      expect(result.atImport).toBeNull()
      if (result.isNull || result.exported === null) {
        // ...fail-closed (reject) is safe.
        continue
      }
      // ...and whatever Paper round-trips must carry no handler or dangerous
      // subtree, re-rendering silently with a clean live DOM.
      expect(result.exported).not.toMatch(/on[a-z]+\s*=/i)
      expect(result.exported.toLowerCase()).not.toContain('onerror')
      expect(result.exported.toLowerCase()).not.toContain('onbegin')
      expect(result.exported.toLowerCase()).not.toContain('<script')
      expect(result.exported.toLowerCase()).not.toContain('foreignobject')
      const probe = await probeSanitizedInLiveDom(result.exported)
      expect(probe.fired).toBeNull()
      expect(probe.handlerAttrCount).toBe(0)
      expect(probe.dangerousTagFound).toBeNull()
    }
  }, 60_000)
})
