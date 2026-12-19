---
title: Embedding API
description: Mount xyo-editor or its standalone Player into any web application.
---

`xyo-editor` is published as an ES module (`xyo-editor`) with a companion stylesheet (`xyo-editor/style.css`).

## Mounting the editor

```ts
import 'xyo-editor/style.css'
import { createEditorContext, pluginHost, renderEditor } from 'xyo-editor'

const container = document.getElementById('editor')!
const context = createEditorContext({
  plugins: pluginHost,
})

const instance = renderEditor(container, context)
```

`renderEditor(target, context?)` mounts `Editor.svelte` into `target` and returns the Svelte component instance.

## Mounting the standalone player

If you only need the stage and controls (with an optional "See Inside" button):

```ts
import 'xyo-editor/style.css'
import { createEditorContext, renderPlayer } from 'xyo-editor'

const container = document.getElementById('player')!
const player = renderPlayer(container, createEditorContext(), {
  // PlayerOptions
})

// Later, to clean up:
player.unmount()
```

## Runtime backends

Register or select runtime backends via the exported `runtimeBackends` registry:

```ts
import {
  DEFAULT_RUNTIME_BACKEND_ID,
  RuntimeBackendRegistry,
  runtimeBackends,
} from 'xyo-editor'
```

## Plugins

Initialize built-in plugins or restore external plugins with `pluginHost`:

```ts
import {
  initializeBuiltinPlugins,
  pluginHost,
  restoreExternalPlugins,
} from 'xyo-editor'

initializeBuiltinPlugins()
await restoreExternalPlugins()
```

## Key exports

| Export | Description |
| --- | --- |
| `renderEditor` | Mount the full Scratch editor into a DOM element. |
| `renderPlayer` | Mount the standalone player and return `{ context, unmount }`. |
| `createEditorContext` | Create an `EditorContext` with header slots, tabs, and plugin host bindings. |
| `Editor`, `Player` | Raw Svelte 5 components for direct use in Svelte applications. |
| `runtimeBackends`, `RuntimeBackendRegistry` | Registry for pluggable Scratch runtime backends. |
| `pluginHost`, `PluginHost`, `builtinPlugins` | Plugin lifecycle and extension host. |
