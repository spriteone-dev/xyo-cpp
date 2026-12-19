// @ts-check
import { defineConfig } from 'astro/config'
import starlight from '@astrojs/starlight'
import tailwindcss from '@tailwindcss/vite'

export default defineConfig({
  site: 'https://xyo.j9.si',
  base: '/',
  vite: {
    plugins: [tailwindcss()],
  },
  integrations: [
    starlight({
      title: 'xyo',
      description: 'Scratch 3 ランタイム（C++20 / LLVM JIT）',
      customCss: ['./src/styles/geometric.css', './src/styles/motion.css'],
      components: { Header: './src/components/DocHeader.astro' },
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
          items: [
            { slug: 'editor', label: 'Overview' },
            'editor/getting-started',
            'editor/architecture',
            'editor/api',
          ],
        },
        {
          label: 'xyo-fmt',
          items: [{ slug: 'fmt', label: 'Overview' }, 'fmt/getting-started'],
        },
        {
          label: 'xyo-optimizer',
          items: [
            { slug: 'optimizer', label: 'Overview' },
            'optimizer/getting-started',
            'optimizer/passes',
            'optimizer/api',
            'optimizer/cli',
          ],
        },
        {
          label: 'xyo+',
          items: [{ slug: 'plus', label: 'Overview' }, 'plus/getting-started', 'plus/cli', 'plus/launcher'],
        },
        {
          label: 'xyo-mir',
          items: [
            { slug: 'mir', label: 'Overview' },
            'mir/getting-started',
            'mir/architecture',
            'mir/api',
          ],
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
