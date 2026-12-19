import { assetUrl } from './asset-url'
import type { RuntimeBackendRegistry } from './runtime-backends'
import { createXyoCppBackend } from './xyo-cpp-backend'

export const XYO_BACKEND_ID = 'xyo-cpp'

const ARTIFACT_BASE = assetUrl('xyo-cpp')

/** Cheap same-origin probe used to hide the backend when xyo-cpp WASM artifacts are absent. */
async function probeArtifacts(): Promise<void> {
  const response = await fetch(`${ARTIFACT_BASE}/xyo_browser_unified.wasm`, { method: 'HEAD' })
  if (!response.ok) throw new Error(`xyo-cpp WASM artifacts are not served (HTTP ${response.status})`)
}

/**
 * Registers the pnsk-lab/xyo-cpp WebAssembly runtime backend.
 * Artifacts are packed from pnsk-lab/xyo-cpp into public/xyo-cpp via
 * `pnpm --filter xyo-editor run pack:xyo-cpp`.
 */
export function registerXyoBackend(registry: RuntimeBackendRegistry): void {
  registry.register({
    id: XYO_BACKEND_ID,
    label: 'xyo-cpp (WASM)',
    probe: probeArtifacts,
    unavailableReason: 'このビルドには xyo-cpp の WASM アーティファクトが同梱されていません',
    load: async () => {
      await probeArtifacts().catch((error: unknown) => {
        if (import.meta.env.DEV) {
          console.warn(
            'xyo-cpp WASM を読み込めません。`pnpm --filter xyo-editor run pack:xyo-cpp` で pnsk-lab/xyo-cpp のアーティファクトを配置してください。',
            error,
          )
        }
        throw new Error(
          'このビルドには xyo-cpp の WASM アーティファクトが同梱されていないため、xyo-cpp 実行環境を利用できません。',
        )
      })
      return () =>
        createXyoCppBackend({
          module: `${ARTIFACT_BASE}/xyo_browser_unified.mjs`,
          wasm: `${ARTIFACT_BASE}/xyo_browser_unified.wasm`,
        })
    },
  })
}
