---
title: API Reference
description: C++20 public headers and CLI reference for the standalone xyo-mir library (packages/xyo-mir).
---

`xyo-mir` is a C++20 static library (CMake targets `xyo_mir` / `xyo::mir`) plus a standalone CLI (`xyo-mir`). All public headers live under `packages/xyo-mir/include/xyo_mir/` and are included as `"xyo_mir/<name>.hpp"`. The main namespaces are `xyo::mir`, `xyo::mir::opt`, `xyo::mir::analysis`, `xyo::mir::dialect`, `xyo::mir::cast`, and `xyo::mir::val`.

## Linking

```cmake
add_subdirectory(path/to/packages/xyo-mir)
target_link_libraries(my_app PRIVATE xyo::mir)
```

CMake options (all in `packages/xyo-mir/CMakeLists.txt`):

| Option | Default | Meaning |
| --- | --- | --- |
| `XYO_MIR_BUILD_CLI` | `ON` | Build the `xyo-mir` CLI executable |
| `XYO_MIR_BUILD_TESTS` | `ON` | Build `xyo-mir-tests` and register the `xyo-mir-unit` CTest |
| `XYO_MIR_NO_EXCEPTIONS` | `ON` | Build with `-fno-exceptions -fno-rtti` (MSVC: `/EHs-c- /GR-`) |
| `XYO_MIR_JSON_YYJSON` | `OFF` | Use system yyjson (`yyjson.h`) for JSON parsing instead of the built-in parser |

The only required external dependency is zlib (`ZLIB::ZLIB`); under Emscripten it uses `-sUSE_ZLIB=1` instead.

## Foundation

### `xyo_mir/json.hpp`

Minimal JSON DOM (UTF-8; numbers are `double`):

- `JsonValue` — null / bool / number / string / `JsonArray` / `JsonObject` variant, with `isNull()`, `isBool()`, `isNumber()`, `isString()`, `isArray()`, `isObject()`, `asNumber()`, `asString()`, `get(key)`, `has(key)`, and `at(i)` accessors.
- `jsonParse(std::string_view)` → `JsonValue` (null on failure), `jsonStringify(const JsonValue&)`, `jsonStringifyPretty(const JsonValue&, int indent = 2)`.

### `xyo_mir/zip.hpp`

Minimal ZIP reader/writer for `.sb3` containers (stored/deflate, via zlib):

- `ZipEntry` — entry name, method, sizes, local-header offset.
- `ZipReader` — `static bool open(const uint8_t* data, size_t size, ZipReader& out)`, `entries()`, `find(name)`, `extract(entry, out)`. The input buffer must outlive `extract()` calls.
- `ZipWriter` — `addFile` (stored), `addFileCompressed(name, data, level = 6)` (deflate with stored fallback), `entryCount()`, `compressedCount()`, `finish()` → ZIP bytes.
- `zipShouldCompress(name)` — whether an entry name suits deflate (`.json`/`.svg`/`.wav`/`.ttf`/`.otf`).

### `xyo_mir/cast.hpp` — `xyo::mir::cast`

Pure Scratch/ECMAScript cast and arithmetic semantics (no GC):

- `ScratchVal` — `number` / `string` / `boolean` tagged value.
- `parseEsNumber(std::string_view)` (NaN on failure), `toNumberOrNaN` (keeps NaN), `toNumber` (NaN → 0.0), `toBoolean`, `numberToString`, `toString`.
- `compare(a, b)` → `<0` / `0` / `>0` (numeric when both sides are numeric or numeric-looking non-blank strings, else case-insensitive lexicographic).
- `scratchMod`, `scratchSin` / `scratchCos` / `scratchTan` (degrees), `jsRound`, `intExactOk`.

### `xyo_mir/value_bits.hpp` — `xyo::mir::val`

NaN-boxed `Value` bit layout: `kTagBase`, `kTagStr`, `kTagColor`, `kPtrMask`, `kNan`, `kFalse`, `kTrue`, `kEmptyStr`, `kUndefined`; predicates `isNumberBits`, `isStringBits`, `isBoolBits`, `isColorBits`, `isNaNBits`; conversions `numBits`, `numCanonicalBits`, `bitsToDoubleUnchecked`.

## Parsers

### `xyo_mir/sb3_parser.hpp` — `xyo::mir`

SB3 (`.sb3` zip or raw `project.json`) → typed AST, IR-free:

- AST types: `Sb3Project`, `Sb3Target`, `Sb3Block`, `Sb3Variable`, `Sb3List`, `Sb3Costume`, `Sb3Sound`, `Sb3Mutation`, `Sb3TwOptions` (TurboWarp `_twconfig_` options).
- `parseSb3File(path, err)`, `parseSb3Bytes(data, size, name, outZip, err)`, `parseSb3Json(root, name, err)`, `parseSb3JsonText(text, name, err)` — all return `std::optional<Sb3Project>`; `name` defaults to `"project"`.
- `extractProjectJsonFromBytes(data, size, outJsonText, wasZip, err)` — extracts `project.json` from a zip or passes raw JSON through.
- SB2 input is detected (`isSb2Json`) and delegated to the SB2 parser.

### `xyo_mir/sb2_parser.hpp` — `xyo::mir`

Scratch 2.0 `project.json` → standardized `Sb3Project` (SB3-shaped inputs/fields):

- `isSb2Json(const JsonValue&)` — true when the root has `objName`/`children` and no `targets`.
- `parseSb2Json(root, name, err)` → `std::optional<Sb3Project>`; `parseSb2Project(root, name, err)` → `std::optional<Sb2Project>` (wraps the project with the raw JSON).
- `normalizeSb2OpSpec(oldOpcode, block)`, `parseSb2ProcedureArgMap(procCode)`, `sb2ProcedureArgIds(procCode)`, `sb2ProcedureArgIdsJson(procCode)`, `sb2FieldValue(v)`.

### `xyo_mir/sb2_specmap.hpp` — `xyo::mir`

The generated Scratch 2 → 3 opcode translation table: `sb2SpecMap()` → `const std::unordered_map<std::string, Sb2BlockSpec>&`, with `Sb2BlockSpec { opcode, argMap }` and `Sb2ArgSpec { type, inputOp, inputName, fieldName, variableType }`.

## High-level MIR v2

### `xyo_mir/mir.hpp` — `xyo::mir`

Structured SSA IR, schema version 2:

- Ids: `ValueId`, `VarId`, `ListId`, `ProcId`, `StrId`/`StringId`, `BroadcastId` (all `uint32_t`).
- `Module` — `schemaVersion` (2), `name`, `features`, interned `strings`, `broadcasts`, `targets`, optional `scratchMeta`; helpers `empty(name)`, `internString(s)`, `stringAt(id)`, `addFeature(f)`.
- `Target` (`TargetKind::Stage`/`Sprite`) holds `VarDecl`s, `ListDecl`s, `Procedure`s, and `Script`s (`HatKind`, `warp`, `mayYield`, `restartExisting`, `edgeActivated`, `singleSpawn`, body `Region`, optional `SourceRef`).
- `Op` — tagged flat payload (`kind` + operands/regions/host-op fields) with factories such as `Op::constF64`, `Op::constI64`, `Op::constBool`, `Op::constStr`, `Op::castToNum`, `Op::scAdd`, `Op::scJoin`, `Op::f64Sin`, `Op::i64Add`, `Op::varGet`, `Op::listPush`, `Op::ctrlIf`, `Op::ctrlRepeat`, `Op::ctrlForEach`, `Op::ctrlWhile`, `Op::ctrlForever`, `Op::ctrlCall`, `Op::ctrlReturn`, `Op::ctrlStop`, `Op::host`, `Op::extCall`, `Op::hostCall`. `OpKind` has 89 kinds (`kOpKindCount = 89`).
- `OpNode` (op + `OpResult`s + `EffectMask` + optional source), `Region` (`BlockParam`s + `OpNode`s), `Box<T>` deep-copying smart pointer for nested regions.
- Enums/structs: `VariableScope`, `StopKind`, `ListBinOp`, `PollOp`, `HatKind`, `YieldKind`, `BroadcastDecl`, `ScratchMetadata`.
- Serialization & utilities: `moduleToJson(module)`, `moduleFromJson(json, err)` (both `std::optional<Module>` and `bool` out-param forms), `toJson(module)`; `opDefaultEffects`, `regionEffects`, `opDirectUses`, `opUses`, `regionUses`, `remapOpUses`, `remapRegionUses`.

### `xyo_mir/types.hpp` — `xyo::mir`

- `ValType` (`Any`, `F64`, `I64`, `Bool`, `Str`, `Color`) with `valTypeName` / `valTypeFromName`.
- `TypeMask` — the 14-bit lattice (`NUMBER`, `NUMBER_OR_NAN`, `STRING`, `BOOLEAN`, `COLOR`, `ANY`, …) with `unionWith` / `intersect` / `fromF64` / `fromValType`.
- `EffectMask` — `PURE`, `READS_VAR`, `WRITES_VAR`, `READS_LIST`, `WRITES_LIST`, `READS_HOST`, `WRITES_HOST`, `MAY_YIELD`, `SPAWNS_OR_STOPS`, `ALL`, with `readsMemory()`, `writesMemory()`, `mayYield()`.
- `IntRange` (closed `[min, max]`), `VarFacts`, `ListFacts`.

### `xyo_mir/host_ops.hpp` — `xyo::mir`

The standard + Pen host-operation catalog: `HostOp` (motion, looks, sound, event, control, sensing, data-UI, and pen ops), `kHostOpCount = 90`, `hostOpName` (dotted, e.g. `"motion.move_steps"`), `hostOpSerdeName` (snake_case), `hostOpFromName` (accepts both), `hostOpResultType`, `hostOpMayYield`, `hostOpEffects`, `allHostOps()`.

### `xyo_mir/ext.hpp` — `xyo::mir`

Extension block specs: `ExtBlockSpec { opcode, inputNames, fieldNames, resultType, effects }` and `ExtensionRegistry` (`registerSpec`/`addSpec`, `get`/`lookup`/`find`, `contains`, `clear`, `specs()`).

### `xyo_mir/lower_sb3.hpp` — `xyo::mir`

- `lowerProject(const Sb3Project&, std::string* err = nullptr)` → `std::optional<Module>`
- `lowerProjectWithExtensions(const Sb3Project&, const ExtensionRegistry&, std::string* err = nullptr)` → `std::optional<Module>`

### `xyo_mir/opt.hpp` — `xyo::mir::opt`

In-place `Module -> Module` optimization. `optimizeModule(Module&)` runs the full pipeline and returns `OptStats` (counts: `proc_summaries`, `refined_masks`, `int_ranges`, `specialized_ops`, `folded_constants`, `folded_loops`, `cse_eliminated`, `removed_dce`, `promoted_loop_vars`, `hoisted_if_ops`, `fused_list_ops`, `lifted_list_ops`); `formatOptStats` renders the `opt stats: …` diagnostic line. Individual passes, each returning the number of rewrites:

| Function | Pass |
| --- | --- |
| `runProcSummary` | Inter-procedural effect/yield summaries |
| `runTypeFlow` | 14-bit `TypeMask` propagation |
| `runIntRange` | Integer interval analysis |
| `runSpecialize` | Numeric specialization |
| `runFuseListNumeric` | Fuses numeric list reads to plain numbers |
| `runConstFold` | Constant folding |
| `runCse` | Common subexpression elimination |
| `runDce` | Dead-code elimination |
| `runLoopPromote` | Loop-variable SSA promotion |
| `runConstLoopFold` | Constant warp-loop closed-form folding |
| `runIfHoist` | Hoists duplicated pure expressions out of branches |
| `runListVec` | Lifts loops to `ListZip` / `ListMapScalar` |

### `xyo_mir/verifier.hpp` — `xyo::mir`

- `verifyModule(const Module&)` → `VerifyResult` (`ok()`, `errors`).
- `VerifyError { VerifyErrorKind kind, std::string message }`; kinds: `UnsupportedVersion`, `DuplicateValue`, `UndefinedValue`, `TypeMismatch`, `InvalidVar`, `InvalidList`, `InvalidString`, `ArityMismatch`, `UnexpectedYield`.

### `xyo_mir/printer.hpp` — `xyo::mir`

- `printModule(const Module&)` → human-readable text (one-way; there is no text-IR parser).

### `xyo_mir/deps.hpp` — `xyo::mir::analysis`

Script memory-dependency analysis:

- `analyzeDependencies(const Module&)` → `DependencyGraph` (`scripts`, `conflicts`, `parallel_groups`, `spawn_edges`); `DependencyGraph::toDot()` → Graphviz DOT; `dependencyGraphToJson(graph)`, `memKeyToJson(key)`, `spawnKindToJson(kind)`.
- `ScriptSummary` — per-script `reads`/`writes` (`MemKey` sets: variable, list, target field, or global), `hat`, `spawnsOrStops`, `hasUnknown`, `varDynamic`, `mainThread`, `notes`; `workerSafe()` and the Bernstein `conflictsMemory(other)` test.
- Supporting types: `MemKey` (`MemKey::Var/List/Field/Global`), `TargetField`, `GlobalKey`, `AccessNote`/`AccessNoteKind`, `SpawnKind`/`SpawnEdge`, `ConflictEdge`, plus reusable helpers `UnionFind`, `ConflictGraph`, `buildConflictGraph`, `conflictGraphToDot`.

### `xyo_mir/flow_graph.hpp` — `xyo::mir::analysis`

Conservative control-flow graph for scalar type analysis:

- `FlowNodeKind` (`Entry`, `Statement`, `LoopLatch`, `Exit`, `Barrier`), `FlowNode`, `BlockNavInfo`, `BlockLookupFn`.
- `buildFlowGraphFromLookup(lookup, firstBlockId, maxNodes = 16384)` → `FlowGraph` with immediate dominators; `FlowGraph::dominates(a, b)`.

### `xyo_mir/cfg_type_hint.hpp` — `xyo::mir::analysis`

Header-only profitability hint for CFG-guided numeric shadows:

- `cfgNumericShadowWorthAnalyzing(numericUses, unknownWrites)` — true when `unknownWrites > 0`, `numericUses >= 3`, and `numericUses / unknownWrites >= 2`. A hint only, never a proof.
- `CfgTypeHintTelemetry` — opt-in cost counters, reported when `XYO_JIT_CFG_TYPE_STATS=1`.

## Low-level Dialect IR

### `xyo_mir/dialect_ir.hpp` — `xyo::mir::dialect`

Minimal MLIR-style SSA IR (no MLIR/LLVM dependency):

- Types: `Type` / `TypeKind` — `value()` (`!xyo.value`, NaN-boxed), `f64()` (`!xyo.f64`), `boolean()` (`!xyo.bool`), `i64()`, `i32()`, `ptr()`, `ctx()` (`!xyo.ctx`); attributes via `Attr` (`integer` / `real` / `str`) and `AttrMap`.
- Structure: `Module` (arena `alloc()`/`create`, `createFunction`, `functions()`, `function(name)`, `forEachOp`, `opCount()`, `print()`), inner `Module::Function` (`warp()`), `Block`, `Region`, `Op`, SSA `Value`.
- `Builder` — `setBlock`, `create`, `createTerminator`, `unary`, `binary`, `cst` / `cstNum` / `cstF64`, `getVar` / `setVar`, and `xyo.add`/`sub`/`mul`/`div`/`mod`, `xyo.lt`/`gt`/`eq`, `truthy`, `toNum` helpers.
- Op queries by name: `isTerminator`, `isPure`, `isReadOnly`, `isRegionOp`, `regionCount` (also re-exported under `dialect::opinfo`).
- Verification: `verify(Module&, std::vector<Diagnostic>*)` and `verify(Module&, VerifyResult&)` (`Diagnostic`, `VerifyResult`).
- Evaluation hooks: `EvalHooks` (function pointers `add`, `sub`, `mul`, `div`, `mod`, `lt`, `gt`, `eq`, `truthy`, `to_num`, `int_exact_ok`, `num`, `round`, `join`, `int_literal_bits`), registered with `setEvalHooks(const EvalHooks&)` and read with `getEvalHooks()`. Without a host hook, the pure default implementation handles numbers/booleans/empty string and is conservative about heap strings.
- Passes (each takes `PassStats*`): `canonicalize`, `cse`, `hoistIfDuplicates`, `dce`, `promoteNumericLoopVars`, `runStandardPipeline`, plus `inlineSmallProcedures(Module&)` → count inlined, and `intLiteralBits(bits, out)`.

## CLI

```text
xyo-mir <COMMAND>

Commands:
  lower   Parse .sb3 / project.json and lower to IR (JSON or human-readable text).
  opt     Run optimization layers on a MIR JSON (or .sb3 / project.json).
  print   Pretty-print a MIR JSON (or .sb3 / project.json) in human-readable form.
  verify  Verify a MIR JSON (or .sb3 / project.json).
  deps    Analyze script memory dependencies & parallel execution groups (JSON or Graphviz DOT).
  help    Print this message or the help of the given subcommand(s)

Usage:
  xyo-mir lower  <INPUT> [-o|--output <PATH>] [--format json|text] [--opt]
  xyo-mir opt    <INPUT> [-o|--output <PATH>] [--format json|text]
  xyo-mir print  <INPUT> [--opt]
  xyo-mir verify <INPUT>
  xyo-mir deps   <INPUT> [--dot]

Options:
  -h, --help  Print help
```

Notes:

- `lower` defaults to `--format text`; `opt` defaults to `--format json` and prints `opt stats: …` to stderr. `--opt` on `lower`/`print` runs `optimizeModule` first. `deps` optimizes, then prints JSON (or DOT with `--dot`). All commands verify before printing results.
- Non-`.sb3` inputs are tried as MIR JSON first, then parsed and lowered as a project.
- Exit codes: `0` success (including `--help`), `1` runtime error, `2` usage error.
