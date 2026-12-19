import { defineConfig } from 'vite-plus';

export default defineConfig({
  fmt: {
    ignorePatterns: ['packages/xyo-cpp/third_party/**', 'packages/xyo-cpp/tests/**'],
    semi: false,
    singleQuote: true,
  },
  lint: {
    ignorePatterns: ['packages/xyo-cpp/third_party/**', 'packages/xyo-cpp/tests/**'],
  },
});
