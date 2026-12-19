export interface Sb3RewriteOptions {
  warp?: boolean;
  warpMinBlocks?: number;
  inlineTemps?: boolean;
  inlineProcedures?: boolean;
  unrollLoops?: boolean;
  foldConstants?: boolean;
  optimizeRecurrences?: boolean;
  unrollLimit?: number;
  unrollBodyLimit?: number;
  unrollNonWarp?: boolean;
  inlineLimitBlocks?: number;
  maxBlocks?: number;
  minify?: boolean;
  minifyAggressive?: boolean;
}

export interface Sb3RewriteStats {
  procsScanned: number;
  procsWarped: number;
  procsInlined: number;
  loopsUnrolled: number;
  foldOps: number;
  recurrencesOptimized: number;
  tempsInlined: number;
  blocksBefore: number;
  blocksAfter: number;
  projectJsonIn: number;
  projectJsonOut: number;
  outputBytes: number;
  log: string[];
}

export interface Sb3RewriteResult {
  ok: boolean;
  error: string;
  data: Uint8Array;
  stats: Sb3RewriteStats;
}

export interface Sb3MinifyOptions {
  compress?: boolean;
  level?: number;
  compactIds?: boolean;
  dropUnusedAssets?: boolean;
  dropOrphanBlocks?: boolean;
  dropUnusedVariables?: boolean;
  stripComments?: boolean;
}

export interface Sb3MinifyStats {
  inputBytes: number;
  outputBytes: number;
  projectJsonIn: number;
  projectJsonOut: number;
  blocksBefore: number;
  blocksAfter: number;
  commentsBefore: number;
  commentsAfter: number;
  variablesBefore: number;
  variablesAfter: number;
  assetsBefore: number;
  assetsAfter: number;
  assetsDropped: number;
  assetsDeduped: number;
  zipCompressed: number;
  zipStored: number;
}

export interface Sb3MinifyResult {
  ok: boolean;
  error: string;
  data: Uint8Array;
  stats: Sb3MinifyStats;
}

export interface InitOptions {
  backend?: 'auto' | 'napi' | 'wasm';
  wasm?: Record<string, unknown>;
}

export type BackendKind = 'napi' | 'wasm' | 'uninitialized';

export function init(options?: InitOptions): Promise<'napi' | 'wasm'>;
export function getBackend(): BackendKind;
export function rewriteSb3(
  data: Uint8Array,
  options?: Sb3RewriteOptions
): Promise<Sb3RewriteResult>;
export function optimizeSb3(
  data: Uint8Array,
  options?: Sb3RewriteOptions
): Promise<Sb3RewriteResult>;
export function minifySb3(
  data: Uint8Array,
  options?: Sb3MinifyOptions
): Promise<Sb3MinifyResult>;
