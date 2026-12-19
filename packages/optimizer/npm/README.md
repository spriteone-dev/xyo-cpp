# @spriteone-dev/xyo-optimizer

Static Scratch/TurboWarp SB3 optimizer, rewriter, and minifier powered by C++ (`xyo-optimizer`), distributed as a hybrid **N-API + WebAssembly** package.

- In Node.js on supported platforms, automatically uses the native N-API addon (`optionalDependencies`).
- In browsers or unsupported platforms, automatically falls back to the bundled WebAssembly build.

## Usage

```js
import { optimizeSb3, rewriteSb3, minifySb3 } from '@spriteone-dev/xyo-optimizer';

const opt = await optimizeSb3(sb3Bytes);
const min = await minifySb3(sb3Bytes, { dropUnusedVariables: true });
```
