---
title: Architecture
description: How the standalone xyo-mir C++20 library is layered, from JSON/ZIP foundations through two structured IRs to external runtimes.
---

`xyo-mir` (`packages/xyo-mir`) is a standalone C++20 library (CMake target `xyo::mir`, library `xyo_mir`) and CLI (`xyo-mir`). The parser, both structured IRs, and all optimization passes were extracted from `xyo-cpp` into this library. It has **zero LLVM, GC, or runtime dependency**: it never includes `xyo-cpp` headers, and an external runtime depends on it — never the other way around. The only external dependency is zlib (`ZLIB::ZLIB`; Emscripten uses `-sUSE_ZLIB=1`).

By default it builds with `-fno-exceptions -fno-rtti` (`XYO_MIR_NO_EXCEPTIONS=ON`; MSVC: `/EHs-c- /GR-`). Errors are reported as `std::optional` / `std::string*` out-parameters, not exceptions.

## Layers

```text
.sb3 / .sb2 / project.json
   │
   ▼  Foundation: JSON · ZIP · Scratch casts · NaN-boxed value bits
   │
   ▼  Parsers: SB3 & SB2  →  typed Sb3Project AST (no IR yet)
   │
   ▼  Lowering: Sb3Project → high-level MIR v2 structured SSA IR
   │       ▲
   │       │  IR → IR on the same schema (every pass composes)
   ▼  MIR v2 optimizations · verifier · printer · dependency graph
   │
   ▼  Low-level Dialect IR (xyo::mir::dialect): MLIR-style SSA + EvalHooks
   │       + standard optimization pipeline
   │
   ▼  External runtimes (e.g. xyo-cpp) link xyo::mir and lower further
       to LLVM/native code. xyo-mir never depends back on them.
```

### 1. Foundation

- **JSON** (`xyo_mir/json.hpp`) — a minimal JSON DOM: `JsonValue`, `jsonParse`, `jsonStringify`, `jsonStringifyPretty`.
- **ZIP** (`xyo_mir/zip.hpp`) — a minimal stored/deflate ZIP reader/writer (`ZipReader`, `ZipWriter`, `zipShouldCompress`) for `.sb3` containers, on top of zlib.
- **Scratch casts** (`xyo_mir/cast.hpp`, namespace `xyo::mir::cast`) — pure ECMAScript/Scratch conversion and arithmetic semantics: `ScratchVal`, `parseEsNumber`, `toNumber`, `toNumberOrNaN`, `toBoolean`, `numberToString`, `compare`, `scratchMod`, `scratchSin/Cos/Tan`, `jsRound`, `intExactOk`.
- **Value bits** (`xyo_mir/value_bits.hpp`, namespace `xyo::mir::val`) — the NaN-boxed `Value` bit layout (`kTagStr`, `kNan`, `kTrue`, `kEmptyStr`, …) and bit helpers such as `numBits`, `numCanonicalBits`, and `isNumberBits`. GC- and runtime-independent.

### 2. Parsers: SB3 & SB2

- **SB3** (`xyo_mir/sb3_parser.hpp`) parses zip containers and raw `project.json` into a typed `Sb3Project` AST (`Sb3Target`, `Sb3Block`, `Sb3Variable`, `Sb3List`, costumes, sounds, monitors): `parseSb3File`, `parseSb3Bytes`, `parseSb3Json`, `parseSb3JsonText`, and `extractProjectJsonFromBytes`. TurboWarp `_twconfig_` project options are captured in `Sb3TwOptions`. The parser builds no IR and executes nothing.
- **SB2** (`xyo_mir/sb2_parser.hpp`) converts Scratch 2.0 `project.json` into the same standardized `Sb3Project`: `parseSb2Json`, `parseSb2Project`. `isSb2Json` detects the format, and the SB3 entry points delegate to it. The opcode translation table lives in `xyo_mir/sb2_specmap.hpp` (`sb2SpecMap()`, `Sb2BlockSpec`, `Sb2ArgSpec`).

### 3. High-level MIR v2

The structured SSA IR (`xyo_mir/mir.hpp`, namespace `xyo::mir`) mirrors the block tree: a `Module` (`schemaVersion = 2`) holds `Target`s with variables, lists, procedures, and `Script`s; each script body is a `Region` of `OpNode`s, and control structures (`CtrlIf`, `CtrlRepeat`, `CtrlForEach`, `CtrlWhile`, `CtrlForever`, …) nest regions. `OpKind` covers 89 op kinds. Values are explicit SSA ids; `Op` factories (`Op::constF64`, `Op::scAdd`, `Op::varGet`, `Op::ctrlRepeat`, …) build nodes.

Supporting pieces:

- **Types** (`xyo_mir/types.hpp`) — `ValType`, the 14-bit `TypeMask` lattice, `EffectMask` side-effect classification, `IntRange`, `VarFacts`, and `ListFacts`.
- **Host ops** (`xyo_mir/host_ops.hpp`) — the 90-entry standard + Pen host-operation catalog (`HostOp`, `kHostOpCount = 90`, `hostOpName`, `hostOpMayYield`, `hostOpEffects`, `hostOpResultType`). Execution of host ops is the runtime's job.
- **Extensions** (`xyo_mir/ext.hpp`) — `ExtBlockSpec` and `ExtensionRegistry` describe plugin/extension blocks for `ExtCall` ops.
- **Lowering** (`xyo_mir/lower_sb3.hpp`) — `lowerProject` / `lowerProjectWithExtensions` turn an `Sb3Project` into a `Module`.
- **JSON round-trip** — `moduleToJson` / `moduleFromJson`. JSON is the canonical form handed between backends; the text printer is one-way only (there is no text IR parser).

#### Optimization passes

`xyo::mir::opt::optimizeModule` runs the pipeline in place and returns `OptStats`. It is organized as 11 pass modules (`src/opt/*.cpp`, orchestrated by `opt.cpp`), exposing 12 `run*` entry points in `xyo_mir/opt.hpp`:

| Pass | Entry point | What it does |
| --- | --- | --- |
| Procedure summaries | `runProcSummary` | Inter-procedural effect & yield summaries |
| Type flow | `runTypeFlow` | 14-bit `TypeMask` propagation, variable type inference |
| Integer ranges | `runIntRange` | Integer interval analysis |
| Specialize | `runSpecialize` | Numeric specialization from type facts |
| Fuse list numeric | `runFuseListNumeric` | Fuses numeric list reads to plain numbers |
| Constant fold | `runConstFold` | Pre-computes constant expressions |
| CSE | `runCse` | Common subexpression elimination |
| DCE | `runDce` | Dead-code / unreachable-op removal |
| Loop promote | `runLoopPromote` | Promotes loop variables to SSA-carried values |
| Constant loop fold | `runConstLoopFold` | Closed-form folding of constant warp loops |
| If hoist | `runIfHoist` | Hoists duplicated pure expressions out of `if` branches |
| List vectorize | `runListVec` | Lifts eligible loops to `ListZip` / `ListMapScalar` ops |

Const-fold/CSE/DCE run to a fixed point, and every pass is `Module -> Module` on the same schema, so high-level and optimized IR share one representation and passes compose freely.

#### Verifier, printer, and dependency graph

- **Verifier** (`xyo_mir/verifier.hpp`) — `verifyModule` checks the whole module (schema version, duplicate/undefined values, types, variable/list/string validity, arity, unexpected yields) and accumulates `VerifyError`s in order.
- **Printer** (`xyo_mir/printer.hpp`) — `printModule` renders the human-readable text form with variable, list, and string names resolved.
- **Dependency graph** (`xyo_mir/deps.hpp`, namespace `xyo::mir::analysis`) — `analyzeDependencies` summarizes each script's memory reads/writes (transitively through procedure calls), reports Bernstein conflicts, parallel execution groups, and spawn edges (broadcast / backdrop switch / clone), and serializes to JSON (`dependencyGraphToJson`) or Graphviz DOT (`DependencyGraph::toDot`).
- **Flow graph & type hints** (`xyo_mir/flow_graph.hpp`, `xyo_mir/cfg_type_hint.hpp`, namespace `xyo::mir::analysis`) — a conservative control-flow graph (`buildFlowGraphFromLookup`, `FlowGraph::dominates`) and the CFG numeric-shadow profitability hint used by type analysis.

### 4. Low-level Dialect IR

`xyo_mir/dialect_ir.hpp` (namespace `xyo::mir::dialect`) is a minimal, self-implemented MLIR-style IR: `Module`, `Function`, `Block`, `Region`, `Op`, and SSA `Value`s, with types `!xyo.value` (NaN-boxed), `!xyo.f64`, `!xyo.bool`, `!xyo.i64`, `!xyo.i32`, `!xyo.ptr`, and `!xyo.ctx`. Structured control flow (`xyo.if` / `xyo.while` / `xyo.repeat` / `xyo.forever`) uses regions and block arguments. `Module::print()` emits MLIR generic syntax.

Its passes are `canonicalize`, `cse`, `hoistIfDuplicates`, `dce`, `promoteNumericLoopVars`, and `inlineSmallProcedures`, composed by `runStandardPipeline`; `verify` checks SSA definition order, region nesting, terminators, and type consistency. Op properties are queried by name (`isPure`, `isReadOnly`, `isRegionOp`, `isTerminator`, `regionCount`, also under `dialect::opinfo`).

To stay runtime-independent, constant-folding evaluation is decoupled behind `EvalHooks` (a table of plain function pointers). The built-in default implementation handles numbers, booleans, and the empty string exactly and treats heap strings conservatively. A host runtime such as `xyo-cpp` registers its real evaluator once with `setEvalHooks`; until then, no runtime code is linked. The dialect also has no LLVM dependency — lowering `!xyo.ctx` (`JitCtx*`) functions to LLVM IR remains the host's job.

## Design principles

1. **JSON is canonical; text is one-way.** There is no string-IR parser. The printer resolves names for humans; backends exchange the JSON schema.
2. **One schema for high-level and optimized IR.** Every MIR pass is `Module -> Module`.
3. **Runtime- and backend-independent.** Value ABI details, yield implementation (state machine vs fiber), and CPU/GPU execution are external backends' responsibilities. Host and extension ops are classified (`EffectMask`, `hostOpMayYield`), not executed, here.
4. **Semantic list operations.** `runListVec` lifts eligible `CtrlForEach` loops to `ListZip` / `ListMapScalar` ops.

See the [API Reference](/mir/api/) for every public header and CLI subcommand, and `packages/xyo-mir/docs/SPEC.md` for the Japanese specification.
