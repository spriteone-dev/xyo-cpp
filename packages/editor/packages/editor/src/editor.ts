import { mount, unmount } from 'svelte'
import './app.css'
import Editor from './Editor.svelte'
import Player from './Player.svelte'
import {
  createEditorContext,
  type EditorContext,
  type EditorContextTab,
  type EditorHeaderButton,
  type EditorHeaderConfig,
  type EditorHeaderLogo,
  type EditorHeaderSlot,
} from './lib/editor-context'
import type {
  PlayerHeaderSlot,
  PlayerMount,
  PlayerOptions,
  PlayerSeeInsideOption,
} from './lib/player-types'
import { initializeBuiltinPlugins, pluginHost, restoreExternalPlugins } from './lib/plugins'

export { createEditorContext, Editor, Player }
export type {
  EditorContext,
  EditorContextTab,
  EditorHeaderButton,
  EditorHeaderConfig,
  EditorHeaderLogo,
  EditorHeaderSlot,
  PlayerHeaderSlot,
  PlayerMount,
  PlayerOptions,
  PlayerSeeInsideOption,
}
export { DEFAULT_RUNTIME_BACKEND_ID, RUNTIME_BACKEND_STORAGE_KEY, RuntimeBackendRegistry, runtimeBackends } from './lib/runtime-backends'
export type { RuntimeBackend, RuntimeBackendFactory, RuntimeBackendInfo, RuntimeBackendRegistration, RuntimeBackendStorage, RuntimeRenderer, RuntimeVM } from './lib/runtime-backends'
export { builtinPlugins, initializeBuiltinPlugins, installBuiltinPlugins, PluginHost, pluginHost, restoreExternalPlugins } from './lib/plugins'
export type {
  PluginContext,
  PluginEditorState,
  PluginHostBindings,
  PluginHostOptions,
  PluginManifest,
  PluginNotificationKind,
  PluginRecordInfo,
  PluginSource,
  PluginStageState,
  PluginStatus,
  PluginStorage,
  PluginTab,
  PluginTabEntry,
  PluginTheme,
  PluginViewContext,
  XyoPlugin,
} from './lib/plugins'

export function renderEditor(target: HTMLElement, context: EditorContext = createEditorContext({ plugins: pluginHost })) {
  return mount(Editor, {
    target,
    props: {
      context,
    },
  })
}

export function renderPlayer(
  target: HTMLElement,
  context: EditorContext = createEditorContext(),
  options: PlayerOptions = {},
): PlayerMount {
  const component = mount(Player, {
    target,
    props: {
      context,
      options,
    },
  })
  return {
    context,
    unmount: () => {
      void unmount(component)
    },
  }
}
