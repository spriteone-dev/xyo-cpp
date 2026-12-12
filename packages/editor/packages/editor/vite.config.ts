import { defineConfig } from 'vite-plus'
import { resolveConfig } from 'vite'
import { svelte } from '@sveltejs/vite-plugin-svelte'
import tailwindcss from '@tailwindcss/vite'
import { compile } from 'svelte/compiler'

function tailwindPackPlugin() {
  const tailwindPlugins = tailwindcss()
  const scanPlugin = tailwindPlugins.find((plugin) => plugin.name === '@tailwindcss/vite:scan')
  const generatePlugin = tailwindPlugins.find((plugin) => plugin.name === '@tailwindcss/vite:generate:build')
  let ready: Promise<void> | undefined

  return {
    name: 'hikkaku:tailwind-pack',
    buildStart() {
      ready ??= (async () => {
        const config = await resolveConfig({ configFile: false, build: { cssMinify: false } }, 'build')
        const hook = scanPlugin?.configResolved
        if (typeof hook === 'function') await hook.call({} as never, config)
        else if (hook && typeof hook === 'object' && 'handler' in hook) await hook.handler.call({} as never, config)
      })()
      return ready
    },
    transform: {
      filter: {
        id: /\.css(?:\?.*)?$/,
      },
      async handler(this: unknown, code: string, id: string) {
        await ready
        const hook = generatePlugin?.transform
        const fn = typeof hook === 'function' ? hook : hook?.handler
        if (!fn) return
        return fn.call(this as never, code, id)
      },
    },
  }
}

function sveltePackPlugin() {
  return {
    name: 'hikkaku:svelte-pack',
    transform: {
      filter: {
        id: /\.svelte$/,
      },
      handler(code: string, id: string) {
        const compiled = compile(code, {
          filename: id,
          generate: 'client',
          css: 'injected',
        })
        return {
          code: compiled.js.code,
          map: compiled.js.map,
        }
      },
    },
  }
}

// https://vite.dev/config/
export default defineConfig({
  plugins: [tailwindcss(), svelte()],
  pack: {
    entry: ['src/editor.ts'],
    dts: {
      eager: true,
    },
    tsconfig: 'tsconfig.app.json',
    platform: 'browser',
    clean: false,
    css: {
      inject: true,
    },
    plugins: [tailwindPackPlugin(), sveltePackPlugin()],
  },
  build: {
    chunkSizeWarningLimit: 800,
    rollupOptions: {
      output: {
        manualChunks(id) {
          if (id.includes('node_modules/blockly')) return 'blockly'
          if (id.includes('node_modules/svelte') || id.includes('node_modules/lucide-svelte')) return 'svelte-ui'
        },
      },
    },
  },
})
