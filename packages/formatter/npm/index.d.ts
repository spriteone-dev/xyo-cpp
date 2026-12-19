export type LayoutMode = 'columns' | 'single-column' | 'by-category';

export interface FormatOptions {
  mode?: LayoutMode;
  gridSize?: number;
  columnGap?: number;
  rowGap?: number;
  startX?: number;
  startY?: number;
  columnOverlapTolerance?: number;
  deleteOrphans?: boolean;
  deleteUnusedProcedures?: boolean;
  shiftAttachedComments?: boolean;
  alignFloatingComments?: boolean;
  compress?: boolean;
  compressLevel?: number;
}

export interface TargetFormatStats {
  targetName: string;
  scriptsTotal: number;
  scriptsMoved: number;
  columnsCreated: number;
  orphansFound: number;
  orphansDeleted: number;
  unusedProcsFound: number;
  unusedProcsDeleted: number;
  commentsShifted: number;
}

export interface FormatStats {
  targetsProcessed: number;
  scriptsTotal: number;
  scriptsMoved: number;
  columnsTotal: number;
  orphansFound: number;
  orphansDeleted: number;
  unusedProcsFound: number;
  unusedProcsDeleted: number;
  commentsShifted: number;
  changed: boolean;
  targets: TargetFormatStats[];
}

export interface FormatJsonResult {
  ok: boolean;
  error: string;
  json: string;
  stats: FormatStats;
}

export interface FormatResult {
  ok: boolean;
  error: string;
  data: Uint8Array;
  stats: FormatStats;
}

export interface InitOptions {
  backend?: 'auto' | 'napi' | 'wasm';
  wasm?: Record<string, unknown>;
}

export type BackendKind = 'napi' | 'wasm' | 'uninitialized';

export function init(options?: InitOptions): Promise<'napi' | 'wasm'>;
export function getBackend(): BackendKind;
export function formatProjectJson(
  jsonText: string,
  options?: FormatOptions
): Promise<FormatJsonResult>;
export function formatSb3(
  data: Uint8Array,
  options?: FormatOptions
): Promise<FormatResult>;
