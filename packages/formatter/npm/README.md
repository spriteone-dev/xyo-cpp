# @spriteone-dev/xyo-fmt

Fast Scratch/TurboWarp SB3 and `project.json` block formatter powered by C++ (`xyo-fmt`), distributed as a hybrid **N-API + WebAssembly** package.

- In Node.js on supported platforms, automatically uses the native N-API addon (`optionalDependencies`).
- In browsers or unsupported platforms, automatically falls back to the bundled WebAssembly build.

## Usage

```js
import { formatProjectJson, formatSb3 } from '@spriteone-dev/xyo-fmt';

const res = await formatProjectJson(projectJsonString, { mode: 'columns' });
if (res.ok) {
  console.log(res.stats.scriptsMoved);
}

const sb3Res = await formatSb3(sb3Bytes, { deleteOrphans: true });
```
