// @ts-check
import { defineConfig } from 'astro/config'
import starlight from '@astrojs/starlight'
import tailwindcss from '@tailwindcss/vite'

export default defineConfig({
  site: 'https://xyo.j9.si',
  base: '/',
  prefetch: {
    prefetchAll: true,
    defaultStrategy: 'viewport',
  },
  redirects: {
    '/blocks': '/blocks/getting-started/',
    '/editor': '/editor/getting-started/',
    '/fmt': '/fmt/getting-started/',
    '/lint': '/lint/getting-started/',
    '/mir': '/mir/getting-started/',
    '/optimizer': '/optimizer/getting-started/',
    '/plus': '/plus/getting-started/',
  },
  vite: {
    plugins: [tailwindcss()],
  },
  integrations: [
    starlight({
      title: 'xyo',
      description: 'Scratch 3 ランタイム（C++20 / LLVM JIT）',
      customCss: ['./src/styles/geometric.css', './src/styles/motion.css'],
      components: {
        Header: './src/components/DocHeader.astro',
        Head: './src/components/Head.astro',
      },
      routeMiddleware: './src/routeData.ts',
      head: [
        { tag: 'link', attrs: { rel: 'preconnect', href: 'https://fonts.googleapis.com' } },
        {
          tag: 'link',
          attrs: { rel: 'preconnect', href: 'https://fonts.gstatic.com', crossorigin: 'anonymous' },
        },
        {
          tag: 'link',
          attrs: {
            rel: 'stylesheet',
            href: 'https://fonts.googleapis.com/css2?family=Geist:wght@400;500;550;600;650;700&family=Geist+Mono:wght@400;500&family=Noto+Sans+JP:wght@400;500;600;700&display=swap',
          },
        },
      ],
      defaultLocale: 'root',
      locales: { root: { label: 'English', lang: 'en' } },
      social: [{ icon: 'github', label: 'GitHub', href: 'https://github.com/pnsk-lab/vm' }],
      sidebar: [
        {
          label: 'xyo-editor',
          items: ['editor/getting-started', 'editor/architecture', 'editor/api'],
        },
        {
          label: 'xyo-fmt',
          items: ['fmt/getting-started'],
        },
        {
          label: 'xyo-optimizer',
          items: [
            'optimizer/getting-started',
            'optimizer/passes',
            'optimizer/api',
            'optimizer/cli',
          ],
        },
        {
          label: 'xyo-lint',
          items: [
            'lint/getting-started',
            'lint/cli',
            'lint/rules',
            'lint/metrics',
            'lint/api',
          ],
        },
        {
          label: 'xyo+',
          items: [
            'plus/getting-started',
            {
              label: 'Commands',
              items: [
                'plus/xyo-run',
                'plus/xyo-test',
                'plus/xyo-aot',
                'plus/xyo-wasm',
                'plus/xyo-analyze',
                'plus/xyo-lint',
                'plus/xyo-dump',
                'plus/xyo-optimize',
                'plus/xyo-rewrite',
                'plus/xyo-minify',
                'plus/xyo-gui',
              ],
            },
            'plus/runtime-flags',
          ],
        },
        {
          label: 'xyo-mir',
          items: ['mir/getting-started', 'mir/architecture', 'mir/api'],
        },
        { label: 'はじめに', items: ['vm/getting-started', 'vm/installation', 'vm/benchmarks'] },
        { label: 'Playground', link: '/vm/playground/' },
        {
          label: 'ユーザーガイド',
          items: [
            'vm/guide/cli',
            'vm/guide/execution',
            'vm/guide/aot',
            'vm/guide/optimizations',
            'vm/guide/optimization',
            'vm/guide/scratch-blocks',
            'vm/reference/running',
          ],
        },
        {
          label: '内部構造',
          items: ['vm/architecture/overview', 'vm/architecture/wasm', 'vm/reference/design'],
        },
        {
          label: '開発者向け',
          items: [
            'vm/development/testing',
            'vm/reference/scratch-bench',
            'vm/reference/scratch-divergences',
            'vm/reference/wasm',
          ],
        },
        {
          label: '研究・実験記録',
          collapsed: true,
          items: [{ autogenerate: { directory: 'vm/research' } }],
        },
        {
          label: 'xyo-blocks',
          items: ['blocks/getting-started', 'blocks/overview', 'blocks/api'],
        },
      ],
    }),
  ],
})
