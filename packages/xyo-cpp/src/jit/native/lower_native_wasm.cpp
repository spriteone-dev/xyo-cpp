// xyo-cpp: xyo dialect → WebAssembly lowering。
//
// これは src/jit/native/lower_native* の x86-64 直接 lowering と同じ
// 「xyo dialect を最終命令へ直接下ろす」系統の WASM 版。既存の
// src/wasm/wasm_compile.cpp（Scratch 専用 AST）ではなく mlir::Module を
// 入力にする。実行 ABI は browser WASM HotSpot と同じで、生成関数は
//   f(i32 slots) -> i32    0=completed / 1=rollback
// slots[0,n) に scalar variable の exact tagged Value を置く。
// すべての変数書き込みは private slots への書き込みなので、bail した
// 場合はホスト側トランザクションが自動的に破棄する。
#include "lower_native_wasm.hpp"
#include "lower_native_wasm_icall.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <map>
#include <set>
#include <tuple>
#include <unordered_map>
#include <utility>

#include "../../core/cast.hpp"
#include "../../core/slist.hpp"
#include "../../core/sstr.hpp"
#include "../../core/value.hpp"
#include "../../mlir/ir.hpp"
#include "../../wasm/wasm_emit.hpp"
#include "../../wasm/list_direct_abi.hpp"
#include "../../wasm/matpow_host_bridge.hpp"

namespace xyo::native {
namespace {

constexpr uint32_t kSlotBytes = 8;
int32_t maxWarpIterations() {
    static const int32_t value = [] {
        const char* env = std::getenv("XYO_NATIVE_WASM_FUEL");
        if (!env || !*env) return 100000000;
        const long long parsed = std::strtoll(env, nullptr, 10);
        if (parsed < 1) return 1;
        return parsed > INT32_MAX ? INT32_MAX : static_cast<int32_t>(parsed);
    }();
    return value;
}

bool integerCallsEnabled() {
    static const bool enabled = [] {
        const char* wasmEnv = std::getenv("XYO_NATIVE_WASM_INTEGER_CALLS");
        if (wasmEnv && wasmEnv[0] == '0' && wasmEnv[1] == '\0') return false;
        const char* nativeEnv = std::getenv("XYO_NATIVE_INTEGER_CALLS");
        return !(nativeEnv && nativeEnv[0] == '0' && nativeEnv[1] == '\0');
    }();
    return enabled;
}

using mlir::Block;
using mlir::Op;
using mlir::Type;
using mlir::TypeKind;
using mlir::Value;

std::string valueTypeName(const Value& v) {
    return std::string(v.type.name());
}

struct Scan {
    std::vector<std::string> slotIds;
    std::unordered_map<std::string, uint32_t> index;
    std::vector<std::string> listIds;
    std::unordered_map<std::string, uint32_t> listIndex;
    std::set<uint32_t> written;
    uint32_t procedureArgCount = 0;
    bool procedureReporter = false;
    bool usesDays2000 = false;
    bool usesMod = false;
    bool usesMathop = false;
    bool usesMathTable = false;
    bool usesLetterEq = false;
    bool usesAsciiCache = false;
    uint32_t jsMathMask = 0;

    void variableId(const std::string& id, bool write) {
        if (id.empty()) return;
        auto it = index.find(id);
        uint32_t slot;
        if (it == index.end()) {
            slot = static_cast<uint32_t>(slotIds.size());
            index[id] = slot;
            slotIds.push_back(id);
        } else {
            slot = it->second;
        }
        if (write) written.insert(slot);
    }

    void variable(const Op& op, bool write) {
        variableId(std::string(op.attrStr("id")), write);
    }

    void matpowVariables(const Op& op) {
        const std::string raw(op.attrStr("vars"));
        const std::string writ(op.attrStr("writ"));
        size_t pos = 0;
        size_t varIndex = 0;
        while (pos < raw.size()) {
            const size_t sep = raw.find('\x1e', pos);
            const std::string part = raw.substr(
                pos, sep == std::string::npos ? std::string::npos
                                              : sep - pos);
            if (part.empty()) break;
            const size_t mid = part.find('\x1f');
            if (mid != std::string::npos)
                variableId(part.substr(0, mid),
                           varIndex < writ.size() && writ[varIndex] == '1');
            ++varIndex;
            if (sep == std::string::npos) break;
            pos = sep + 1;
        }
    }

    void list(const Op& op) {
        const std::string id(op.attrStr("id"));
        if (id.empty() || listIndex.count(id)) return;
        listIndex[id] = static_cast<uint32_t>(listIds.size());
        listIds.push_back(id);
    }

    void block(Block* b) {
        if (!b) return;
        for (Op* op : b->ops) {
            if (op->name == "xyo.getvar") variable(*op, false);
            else if (op->name == "xyo.setvar") variable(*op, true);
            // for_each writes its induction variable directly, without a
            // xyo.setvar op in the loop body.
            else if (op->name == "xyo.for_each") variable(*op, true);
            else if (op->name == "xyo.matpow.try") matpowVariables(*op);
            else if (op->name == "xyo.list.ptr") list(*op);
            else if (op->name == "xyo.days2000" ||
                     op->name == "xyo.days2000.f64")
                usesDays2000 = true;
            else if (op->name == "xyo.mod" || op->name == "xyo.mod.f")
                usesMod = true;
            else if (op->name == "xyo.mathop" || op->name == "xyo.mathop.f") {
                usesMathop = true;
                const int64_t fn = op->attrInt("op", -1);
                if (fn == 10 || fn == 12 || fn == 13) usesMathTable = true;
                if (fn == 4) jsMathMask |= 1;
                if (fn == 5) jsMathMask |= 2;
                if (fn == 9) jsMathMask |= 4;
            }
            else if (op->name == "xyo.cmp.guarded")
                usesLetterEq = true;
            else if (op->name == "xyo.letterof")
                usesAsciiCache = true;
            else if (op->name == "xyo.hostarg") {
                procedureArgCount = std::max(procedureArgCount,
                    static_cast<uint32_t>(op->attrInt("index") + 1));
            } else if (op->name == "xyo.hostret") {
                procedureReporter = true;
            }
            for (const auto& r : op->regions)
                if (r) block(r->entry());
        }
    }
};

class Gen {
public:
    struct FuncInfo {
        mlir::Module::Function* ir = nullptr;
        uint32_t wasmIndex = 0;
        bool entry = false;
        bool reporter = false;
        uint32_t argCount = 0;
    };

    Gen(mlir::Module& source, mlir::Module::Function& fn,
        std::vector<std::string> slots, const std::set<uint32_t>& written,
        std::vector<std::string> lists,
        uint32_t procedureArgs, bool procedureReporter, bool useDaysNow,
        bool useMod, bool useMathop, bool useMathTable,
        bool useLetterEq, bool useAsciiCache, uint32_t jsMathMask)
        : source_(source), fn_(fn), slotIds_(std::move(slots)),
          listIds_(std::move(lists)),
          procedureArgCount_(procedureArgs),
          procedureReporter_(procedureReporter),
          useDaysNow_(useDaysNow), useMod_(useMod), useMathop_(useMathop),
          useLetterEq_(useLetterEq), useAsciiCache_(useAsciiCache),
          jsMathMask_(jsMathMask) {
        for (uint32_t i = 0; i < slotIds_.size(); ++i)
            slotIndex_[slotIds_[i]] = i;
        for (uint32_t i = 0; i < listIds_.size(); ++i)
            listIndex_[listIds_[i]] = i;
        writableSlots_.assign(slotIds_.size(), 0);
        for (uint32_t slot : written)
            if (slot < writableSlots_.size()) writableSlots_[slot] = 2;

        // x86 native integerCall と同じ適格形状の自己再帰 command は、
        // tagged generic ABI とは別に raw integer checked kernel を作る。
        // kernel は失敗時に変数を publish しないので、呼出し側は generic
        // procedure へそのまま fallback できる。
        for (auto& f : source.functions()) {
            if (!f.op || f.op->attrInt("proc") == 0) continue;
            if (!integerCallsEnabled()) break;
            if (auto plan = wasm_icall::analyze(f, slotIndex_)) {
                if (const char* dbg = std::getenv("XYO_NATIVE_VERBOSE");
                    dbg && dbg[0] == '1')
                    std::fprintf(stderr,
                                 "[native-wasm-icall] plan %s arity=%u vars=%zu\n",
                                 f.name.c_str(), plan->arity,
                                 plan->variableIds.size());
                integerCallIndex_[f.name] = integerCalls_.size();
                integerCalls_.push_back(std::move(*plan));
            }
        }

        const uint32_t helperType = out_.type(
            {wasm::ValType::I32, wasm::ValType::I32, wasm::ValType::I32},
            {wasm::ValType::I32});
        out_.importMemory("env", "memory", 1);
        hostHelper_ = out_.importFunc("env", "h", helperType);
        if (useDaysNow_) {
            nowHelper_ = out_.importFunc("env", "now",
                out_.type({}, {wasm::ValType::F64}));
        }
        if (useMod_) {
            modHelper_ = out_.importFunc("env", "mod",
                out_.type({wasm::ValType::F64, wasm::ValType::F64},
                          {wasm::ValType::F64}));
        }
        if (useMathop_) {
            mathopHelper_ = out_.importFunc("env", "mathop",
                out_.type({wasm::ValType::I32, wasm::ValType::F64},
                          {wasm::ValType::F64}));
            if (useMathTable)
                mathTableHelper_ = out_.importFunc("env", "mathtable",
                    out_.type({wasm::ValType::I32}, {wasm::ValType::I32}));
            const uint32_t unaryMathType =
                out_.type({wasm::ValType::F64}, {wasm::ValType::F64});
            if (jsMathMask_ & 1)
                jsSinHelper_ = out_.importFunc("env", "jssin", unaryMathType);
            if (jsMathMask_ & 2)
                jsCosHelper_ = out_.importFunc("env", "jscos", unaryMathType);
            if (jsMathMask_ & 4)
                jsAtanHelper_ = out_.importFunc("env", "jsatan", unaryMathType);
        }
        if (useLetterEq_) {
            letterEqHelper_ = out_.importFunc("env", "lettereq",
                out_.type({wasm::ValType::I64, wasm::ValType::I64,
                           wasm::ValType::I32}, {wasm::ValType::I32}));
        }
        if (useAsciiCache_) {
            asciiCacheHelper_ = out_.importFunc("env", "asciicache",
                out_.type({}, {wasm::ValType::I32}));
        }
        if (!integerCalls_.empty()) {
            icallIntHelper_ = out_.importFunc("env", "icallint",
                out_.type({wasm::ValType::I64}, {wasm::ValType::I64}));
        }
        // loop/recursion fuel は全関数で共有する。個別関数 local だと
        // 再帰呼出しごとに上限が復活し、atomic warp の boundedness が失われる。
        fuelGlobal_ = out_.addGlobalI32(maxWarpIterations(), true);
        statusGlobal_ = out_.addGlobalI32(0, true);
        if (!integerCalls_.empty())
            icallFuelGlobal_ = out_.addGlobalI32(wasm_icall::kMaxVisits, true);
        asciiCacheGlobal_ = out_.addGlobalI32(0, true);
        if (useMathTable) {
            mathLnTableGlobal_ = out_.addGlobalI32(0, true);
            mathExpTableGlobal_ = out_.addGlobalI32(0, true);
            mathPow10TableGlobal_ = out_.addGlobalI32(0, true);
        }
        if (useDaysNow_) {
            clockBatchGlobal_ = out_.addGlobalI32(1, true);
            clockRemainingGlobal_ = out_.addGlobalI32(0, true);
            clockCachedGlobal_ = out_.addGlobalF64(0.0, true);
            clockLastFreshGlobal_ = out_.addGlobalF64(0.0, true);
        }

        // 先に全関数を登録する。Scratch 手続きは相互/自己再帰し得るため、
        // body の lowering 前に callee の function index が必要。
        for (auto& f : source.functions()) {
            const bool entry = f.name == fn_.name;
            const bool proc = f.op && f.op->attrInt("proc") != 0;
            if (!entry && !proc) continue;
            FuncInfo info;
            info.ir = &f;
            info.entry = entry;
            info.reporter = !entry && f.op && f.op->attrInt("ret") != 0;
            if (!entry) {
                const size_t base = info.reporter ? 2 : 1;
                if (f.argTypes.size() < base ||
                    f.argTypes.size() - base > 32) {
                    error_ = "procedure ABI arity is unsupported";
                    return;
                }
                info.argCount = static_cast<uint32_t>(f.argTypes.size() - base);
            }
            std::vector<wasm::ValType> params{wasm::ValType::I32};
            for (uint32_t i = 0; i < info.argCount; ++i)
                params.push_back(wasm::ValType::I64);
            std::vector<wasm::ValType> results;
            if (entry) results.push_back(wasm::ValType::I32);
            else if (info.reporter) results.push_back(wasm::ValType::I64);
            const uint32_t type = out_.type(params, results);
            info.wasmIndex = out_.addFunc(type);
            if (entry) {
                entryFunc_ = info.wasmIndex;
                out_.exportFunc("f", entryFunc_);
            }
            funcs_.push_back(info);
            funcIndex_[f.name] = funcs_.size() - 1;
        }
        for (auto& plan : integerCalls_) {
            std::vector<wasm::ValType> params{wasm::ValType::I32};
            for (uint32_t i = 0; i < plan.arity; ++i)
                params.push_back(wasm::ValType::I64);
            params.push_back(wasm::ValType::I32); // depth
            const uint32_t type = out_.type(params, {wasm::ValType::I32});
            plan.wasmIndex = out_.addFunc(type);
            // Optional export lets the small differential harness distinguish
            // checked-kernel success from a correct generic fallback without
            // exposing the internal ABI in normal runtime modules.
            if (std::getenv("XYO_NATIVE_WASM_ICALL_EXPORT"))
                out_.exportFunc("icall_" + plan.fn->name, plan.wasmIndex);
        }
        if (!entryFunc_) error_ = "entry function was not registered";

        // Numeric boxes feeding cmp.guarded are only needed in the rare
        // non-numeric fallback: the fast numeric path can use the paired raw
        // f64 operand directly. Count every SSA use and mark boxes lazy only
        // when all uses are that exact cmp.guarded tagged/numeric pairing.
        std::unordered_map<Op*, size_t> boxUses, lazyUses;
        source_.forEachOp([&](Op& user) {
            for (size_t i = 0; i < user.operands.size(); ++i) {
                Op* producer = user.operands[i].op;
                if (!producer ||
                    (producer->name != "xyo.box.f" &&
                     producer->name != "xyo.from_num") ||
                    producer->operands.empty())
                    continue;
                ++boxUses[producer];
                if (user.name == "xyo.cmp.guarded" && i < 2 &&
                    user.operands.size() >= 4 &&
                    sameValue(user.operands[i + 2], producer->operands[0]))
                    ++lazyUses[producer];
            }
        });
        for (const auto& [producer, uses] : boxUses)
            if (uses && lazyUses[producer] == uses)
                lazyNumericBoxes_.insert(producer);

        // `from_int` followed only by numeric uses is fully covered by the
        // emitNumber peephole above, so the tagged box itself is dead. This
        // occurs constantly in integer loops: arithmetic needs the number,
        // while the tagged value exists only for a possible warp yield.
        std::unordered_map<Op*, size_t> intUses, numericIntUses;
        source_.forEachOp([&](Op& user) {
            for (const Value& operand : user.operands) {
                Op* producer = operand.op;
                if (!producer || producer->name != "xyo.from_int") continue;
                ++intUses[producer];
                if (user.name == "xyo.to_num" || user.name == "xyo.to_num.d")
                    ++numericIntUses[producer];
            }
        });
        for (const auto& [producer, uses] : intUses)
            if (uses && numericIntUses[producer] == uses)
                numericOnlyIntBoxes_.insert(producer);
    }

    NativeWasmLowered run() {
        NativeWasmLowered out;
        if (error_.empty()) {
            for (FuncInfo& info : funcs_) {
                emitFunction(info);
                if (!error_.empty()) break;
            }
        }
        if (error_.empty()) {
            for (auto& plan : integerCalls_) {
                if (!wasm_icall::compile(plan, out_.code(plan.wasmIndex),
                                         icallIntHelper_, icallFuelGlobal_)) {
                    error_ = "integer recursive kernel lowering failed";
                    break;
                }
            }
        }
        if (!error_.empty()) {
            out.error = std::move(error_);
            return out;
        }
        out.ok = true;
        out.bytes = out_.finish();
        out.slotIds = slotIds_;
        out.listIds = listIds_;
        out.writableSlots = std::move(writableSlots_);
        out.usesStringHost = usedHost_;
        out.usesDirectListAccess = usesDirectListAccess_;
        out.procedureArgCount = procedureArgCount_;
        out.procedureReporter = procedureReporter_;
        return out;
    }

private:
    using Key = std::tuple<uint8_t, uintptr_t, uint32_t>;

    mlir::Module& source_;
    mlir::Module::Function& fn_;
    wasm::Module out_;
    wasm::Code* code_ = nullptr;
    uint32_t hostHelper_ = 0;
    uint32_t nowHelper_ = 0;
    uint32_t modHelper_ = 0;
    uint32_t mathopHelper_ = 0;
    uint32_t jsSinHelper_ = 0;
    uint32_t jsCosHelper_ = 0;
    uint32_t jsAtanHelper_ = 0;
    uint32_t jsMathMask_ = 0;
    uint32_t mathTableHelper_ = 0;
    uint32_t letterEqHelper_ = 0;
    uint32_t asciiCacheHelper_ = 0;
    uint32_t icallIntHelper_ = UINT32_MAX;
    uint32_t icallFuelGlobal_ = UINT32_MAX;
    uint32_t asciiCacheGlobal_ = 0;
    uint32_t mathLnTableGlobal_ = 0;
    uint32_t mathExpTableGlobal_ = 0;
    uint32_t mathPow10TableGlobal_ = 0;
    uint32_t clockBatchGlobal_ = 0;
    uint32_t clockRemainingGlobal_ = 0;
    uint32_t clockCachedGlobal_ = 0;
    uint32_t clockLastFreshGlobal_ = 0;
    uint32_t clockOutLocal_ = 0;
    uint32_t clockElapsedLocal_ = 0;
    uint32_t entryFunc_ = 0;
    uint32_t nextLocalIndex_ = 1;
    uint32_t bitsLocal_ = 0;
    uint32_t numLocal_ = 0;
    uint32_t tmpLocal_ = 0;
    uint32_t strPtrLocal_ = 0;
    uint32_t strStateLocal_ = 0;
    uint32_t cmpOperandLocal_ = 0;
    uint32_t intGuardLocal_ = 0;
    uint32_t fuelGlobal_ = 0;
    uint32_t statusGlobal_ = 0;
    std::vector<FuncInfo> funcs_;
    std::unordered_map<std::string, size_t> funcIndex_;
    std::vector<wasm_icall::Plan> integerCalls_;
    std::unordered_map<std::string, size_t> integerCallIndex_;
    FuncInfo* current_ = nullptr;
    uint32_t procedureArgCount_ = 0;
    bool procedureReporter_ = false;
    bool useDaysNow_ = false;
    bool useMod_ = false;
    bool useMathop_ = false;
    bool useLetterEq_ = false;
    bool useAsciiCache_ = false;
    std::vector<std::string> slotIds_;
    std::unordered_map<std::string, uint32_t> slotIndex_;
    std::vector<std::string> listIds_;
    std::unordered_map<std::string, uint32_t> listIndex_;
    std::vector<uint8_t> writableSlots_;
    std::map<Key, uint32_t> locals_;
    std::map<Key, wasm::ValType> localTypes_;
    std::map<const Op*, uint32_t> repeatRemaining_;
    std::map<const Op*, uint32_t> numericResultLocals_;
    std::vector<uint32_t> copyTempsI64_;
    std::vector<uint32_t> copyTempsF64_;
    std::vector<uint32_t> copyTempsI32_;
    std::set<Op*> lazyNumericBoxes_;
    std::set<Op*> numericOnlyIntBoxes_;
    std::set<const Op*> hoistedConstants_;
    std::set<const Op*> rematerializedLoopBoxes_;
    std::set<const Op*> fusedLetterEq_;
    std::set<const Op*> elidedLetterOf_;
    std::set<const Op*> elidedLetterShadows_;
    std::set<const Op*> elidedLetterFromInts_;
    std::map<const Op*, uint32_t> fusedInsertErase_;
    std::set<const Op*> elidedListDelete_;
    std::string error_;
    bool usedHost_ = false;
    bool usesDirectListAccess_ = false;

    struct ActiveParFor {
        bool active = false;
        uint32_t iter = 0;
        uint32_t init = 0;
        double delta = 1.0;
        std::vector<uint32_t> items;
        std::vector<uint32_t> bases;
    };
    ActiveParFor parFor_;

    wasm::Code& c() { return *code_; }

    uint32_t nextLocal(wasm::ValType type) {
        c().local(type);
        return nextLocalIndex_++;
    }

    void fail(const Op& op, const std::string& why) {
        if (error_.empty())
            error_ = op.name + ": " + why;
    }

    void fail(const std::string& why) {
        if (error_.empty()) error_ = why;
    }

    void bail() {
        // entry の ABI だけが i32 status を返す。手続き内部では status
        // global を立てて早期 return し、caller が呼出し直後に伝播させる。
        if (!current_ || current_->entry) {
            c().i32Const(1);
        } else {
            c().i32Const(1);
            c().globalSet(statusGlobal_);
            if (current_->reporter)
                c().i64Const(static_cast<int64_t>(val::kUndefined));
        }
        c().return_();
    }

    void propagateCallBail() {
        c().globalGet(statusGlobal_);
        c().if_();
        bail();
        c().end();
    }

    void consumeFuel() {
        c().globalGet(fuelGlobal_);
        c().i32Eqz();
        c().if_();
        bail();
        c().end();
        c().globalGet(fuelGlobal_);
        c().i32Const(1);
        c().i32Sub();
        c().globalSet(fuelGlobal_);
    }

    // Dynamic while/until trip counts are unknown, but loop fuel is only an
    // implementation bound inside one atomic transaction. Prepay a small
    // batch into a local countdown and refund the unused portion at the
    // normal loop exit. This keeps exact net fuel accounting while moving
    // the hot per-iteration counter update out of mutable wasm globals.
    void consumeBatchedLoopFuel(uint32_t countdown) {
        constexpr int32_t kBatch = 32;
        c().localGet(countdown);
        c().i32Eqz();
        c().if_();
        c().globalGet(fuelGlobal_);
        c().i32Const(kBatch);
        c().i32LtU();
        c().if_();
        bail();
        c().end();
        c().globalGet(fuelGlobal_);
        c().i32Const(kBatch);
        c().i32Sub();
        c().globalSet(fuelGlobal_);
        c().i32Const(kBatch);
        c().localSet(countdown);
        c().end();
        c().localGet(countdown);
        c().i32Const(1);
        c().i32Sub();
        c().localSet(countdown);
    }

    void refundBatchedLoopFuel(uint32_t countdown) {
        c().globalGet(fuelGlobal_);
        c().localGet(countdown);
        c().i32Add();
        c().globalSet(fuelGlobal_);
    }

    // A repeat's iteration count is known before the loop starts. Charge its
    // worst-case fuel once instead of executing a global read/update in every
    // iteration. Oversized or non-finite counts conservatively bail out; the
    // transactional interpreter fallback preserves exact Scratch behavior.
    void consumeRepeatFuel(uint32_t remaining) {
        const uint32_t count = nextLocal(wasm::ValType::F64);
        const uint32_t amount = nextLocal(wasm::ValType::I32);
        c().localGet(remaining);
        c().f64Const(0.5);
        c().f64Add();
        c().f64Floor();
        c().f64Const(0.0);
        c().f64Max();
        c().localSet(count);

        c().localGet(count);
        c().localGet(count);
        c().f64Eq();
        c().localGet(count);
        c().f64Const(static_cast<double>(maxWarpIterations()));
        c().f64Le();
        c().i32And();
        c().i32Eqz();
        c().if_();
        bail();
        c().end();

        c().localGet(count);
        c().i32TruncF64U();
        c().localSet(amount);
        c().globalGet(fuelGlobal_);
        c().localGet(amount);
        c().i32LtU();
        c().if_();
        bail();
        c().end();
        c().globalGet(fuelGlobal_);
        c().localGet(amount);
        c().i32Sub();
        c().globalSet(fuelGlobal_);
    }

    void emitFunction(FuncInfo& info) {
        current_ = &info;
        code_ = &out_.code(info.wasmIndex);
        // ローカル index は wasm parameter 数から始まる。SSA ローカルと
        // copy temp は関数ごとに独立なので lowering state も全て破棄する。
        locals_.clear();
        localTypes_.clear();
        repeatRemaining_.clear();
        copyTempsI64_.clear();
        copyTempsF64_.clear();
        copyTempsI32_.clear();
        hoistedConstants_.clear();
        rematerializedLoopBoxes_.clear();
        clockOutLocal_ = 0;
        clockElapsedLocal_ = 0;
        strPtrLocal_ = 0;
        strStateLocal_ = 0;
        cmpOperandLocal_ = 0;
        intGuardLocal_ = 0;
        nextLocalIndex_ = 1 + info.argCount;
        bitsLocal_ = nextLocal(wasm::ValType::I64);
        numLocal_ = nextLocal(wasm::ValType::F64);
        tmpLocal_ = nextLocal(wasm::ValType::F64);

        if (info.entry) {
            c().i32Const(maxWarpIterations());
            c().globalSet(fuelGlobal_);
            c().i32Const(0);
            c().globalSet(statusGlobal_);
            if (useDaysNow_) {
                // A cached clock sample must never survive a host invocation.
                // Otherwise a suspended/resumed slice could observe time frozen
                // across an arbitrarily long scheduler gap.
                c().i32Const(0);
                c().globalSet(clockRemainingGlobal_);
            }
        } else {
            // 手続き entry でも 1 消費し、無限/深い直接再帰を rollback で
            // interpreter へ戻す。warp 再帰の意味論は変えず、上限超過だけを
            // transactional bailout とする。
            consumeFuel();
        }
        planLetterEqFusions();
        planListEditFusions();
        lowerBlock(*info.ir->body);
        if (!error_.empty()) return;
        if (info.entry) {
            c().globalGet(statusGlobal_);
        } else if (info.reporter) {
            // Scratch procedure reporters return the empty string when the
            // body ends without procedures_return (interpreter initializes
            // StackFrame::returnValue the same way).
            c().i64Const(static_cast<int64_t>(val::kEmptyStr));
        }
        c().end();
        current_ = nullptr;
    }

    static bool sameValue(const Value& a, const Value& b) {
        return a.op == b.op && a.index == b.index &&
               a.block == b.block && a.argIndex == b.argIndex;
    }

    static Key keyOf(const Value& v) {
        if (v.op)
            return {1, reinterpret_cast<uintptr_t>(v.op), v.index};
        return {2, reinterpret_cast<uintptr_t>(v.block), v.argIndex};
    }

    static wasm::ValType wasmType(Type t) {
        switch (t.kind) {
        case TypeKind::F64: return wasm::ValType::F64;
        case TypeKind::Bool:
        case TypeKind::I32: return wasm::ValType::I32;
        default: return wasm::ValType::I64;
        }
    }

    // Loop rewrites can change a producer's result type without rewriting the
    // type snapshot stored in every operand Value. The producer result type is
    // authoritative; block arguments already carry their current type.
    static Type typeOf(const Value& v) {
        if (v.op && v.index < v.op->resultTypes.size())
            return v.op->resultTypes[v.index];
        return v.type;
    }

    static bool oneCharConstant(const Value& v, int32_t* ch) {
        uint64_t bits = 0;
        if (!v.op || v.op->name != "xyo.const") return false;
        const mlir::Attr* a = v.op->attr("bits");
        if (!a || !a->isInt()) return false;
        bits = static_cast<uint64_t>(a->i);
        const xyo::Value constant{bits};
        if (!constant.isString()) return false;
        double numeric = 0.0;
        if (cast::numericCompareOperand(constant, numeric)) return false;
        const SStr* str = constant.asStrPtr();
        if (!str || str->len != 1) return false;
        *ch = static_cast<int32_t>(str->unitAt(0));
        return true;
    }

    bool positiveIntegerConstant(const Value& value, int64_t& out) const {
        const Op* op = value.op;
        if (!op) return false;
        int64_t parsed = 0;
        bool constant = false;
        if (op->name == "xyo.const" && typeOf(value) == Type::i32()) {
            parsed = op->attrInt("bits");
            constant = true;
        } else if (op->name == "xyo.const") {
            constant = mlir::intLiteralBits(op->attrInt("bits"), &parsed);
        } else if (op->name == "xyo.const.i") {
            parsed = op->attrInt("v");
            constant = true;
        }
        if (!constant || parsed < 1 || parsed > INT32_MAX) return false;
        out = parsed;
        return true;
    }

    // x86 native lowering already fuses `insert list x` followed by a
    // literal-index delete of the same list. Port that proof to the MIR
    // lowering: only pure list.ptr/constant ops may separate the two effects,
    // so no observer can see the intermediate inserted state. The delete operand
    // must be a positive integer constant because its post-insertion index
    // is passed to the fused host helper as raw data.
    void planListEditFusions() {
        fusedInsertErase_.clear();
        elidedListDelete_.clear();
        std::function<void(Block*)> scanBlock = [&](Block* block) {
            if (!block) return;
            const Op* pendingInsert = nullptr;
            for (Op* op : block->ops) {
                if (pendingInsert && op->name == "xyo.list.delete" &&
                    op->operands.size() == 2 && op->regions.empty()) {
                    uint32_t insertBinding = 0, deleteBinding = 0;
                    const Op* index = op->operands[1].op;
                    int64_t oneBased = 0;
                    bool constant = false;
                    if (listBinding(pendingInsert->operands[0], insertBinding) &&
                        listBinding(op->operands[0], deleteBinding) &&
                        insertBinding == deleteBinding &&
                        insertBinding <=
                            wasm::list_direct::kInsertEraseMaxBinding &&
                        index)
                        constant = positiveIntegerConstant(
                            op->operands[1], oneBased);
                    if (constant && oneBased >= 1 && oneBased <= INT32_MAX &&
                        uint64_t(oneBased - 1) <=
                            wasm::list_direct::kInsertEraseMaxIndex) {
                        fusedInsertErase_.emplace(
                            pendingInsert, uint32_t(oneBased - 1));
                        elidedListDelete_.insert(op);
                    }
                }
                const bool pureSpacer =
                    op->regions.empty() &&
                    (op->name == "xyo.list.ptr" ||
                     op->name == "xyo.const" ||
                     op->name == "xyo.const.i" ||
                     op->name == "xyo.const.f64");
                if (!pureSpacer)
                    pendingInsert =
                        op->name == "xyo.list.insert" &&
                            op->operands.size() == 3 && op->regions.empty()
                            ? op : nullptr;
                for (const auto& region : op->regions)
                    if (region)
                        for (const auto& nested : region->blocks)
                            scanBlock(nested.get());
            }
        };
        scanBlock(current_->ir->body);
    }

    // `letterof(i,s) == <ASCII 1文字>` では、x86 native と同じく letterof
    // 自体を emission 対象から外し、比較側で index/string を直接読む。
    // letterof は純粋なので、単一使用で値そのものが残らないなら省略できる。
    void planLetterEqFusions() {
        fusedLetterEq_.clear();
        elidedLetterOf_.clear();
        elidedLetterShadows_.clear();
        elidedLetterFromInts_.clear();
        std::map<const Op*, uint32_t> uses;
        std::function<void(Block*)> countBlock = [&](Block* block) {
            if (!block) return;
            for (Op* op : block->ops) {
                for (const Value& operand : op->operands)
                    if (operand.op) ++uses[operand.op];
                for (const auto& region : op->regions)
                    if (region)
                        for (const auto& nested : region->blocks)
                            countBlock(nested.get());
            }
        };
        countBlock(current_->ir->body);

        std::function<void(Block*)> scanBlock = [&](Block* block) {
            if (!block) return;
            for (Op* op : block->ops) {
                const bool simpleEq =
                    op->name == "xyo.eq" && op->operands.size() == 2;
                const bool guardedEq =
                    op->name == "xyo.cmp.guarded" &&
                    op->operands.size() >= 4 && op->attrInt("pred") == 4;
                if (simpleEq || guardedEq) {
                    for (int side = 0; side < 2; ++side) {
                        const Value& letterResult = op->operands[side];
                        const Value& constant = op->operands[1 - side];
                        if (!letterResult.op ||
                            letterResult.op->name != "xyo.letterof" ||
                            letterResult.op->operands.size() != 2)
                            continue;
                        int32_t ch = 0;
                        if (!oneCharConstant(constant, &ch) ||
                            ch < 0 || ch >= 128)
                            continue;
                        uint32_t accountedUses = 0;
                        for (const Value& operand : op->operands)
                            if (operand.op == letterResult.op)
                                ++accountedUses;
                        std::vector<Op*> shadows;
                        bool shadowMismatch = false;
                        if (guardedEq) {
                            for (int shadowSide = 0; shadowSide < 2; ++shadowSide) {
                                const Value& shadow = op->operands[2 + shadowSide];
                                if (!shadow.op ||
                                    (shadow.op->name != "xyo.to_num" &&
                                     shadow.op->name != "xyo.to_num.d") ||
                                    shadow.op->operands.size() != 1 ||
                                    shadow.op->operands[0].op != letterResult.op)
                                    continue;
                                if (uses[shadow.op] != 1) {
                                    shadowMismatch = true;
                                    break;
                                }
                                ++accountedUses;
                                shadows.push_back(shadow.op);
                            }
                        }
                        if (shadowMismatch ||
                            uses[letterResult.op] != accountedUses)
                            continue;
                        fusedLetterEq_.insert(op);
                        elidedLetterOf_.insert(letterResult.op);
                        for (Op* shadow : shadows)
                            elidedLetterShadows_.insert(shadow);
                        const Value& index = letterResult.op->operands[0];
                        if (index.op && index.op->name == "xyo.from_int" &&
                            index.op->operands.size() == 1 &&
                            typeOf(index.op->operands[0]) == Type::i32() &&
                            uses[index.op] == 1)
                            elidedLetterFromInts_.insert(index.op);
                        break;
                    }
                }
                for (const auto& region : op->regions)
                    if (region)
                        for (const auto& nested : region->blocks)
                            scanBlock(nested.get());
            }
        };
        scanBlock(current_->ir->body);
    }

    uint32_t localFor(const Value& v) {
        const Key key = keyOf(v);
        auto it = locals_.find(key);
        if (it != locals_.end()) return it->second;
        const uint32_t local = nextLocal(wasmType(typeOf(v)));
        locals_[key] = local;
        localTypes_[key] = wasmType(typeOf(v));
        return local;
    }

    wasm::ValType localType(const Value& v) {
        return wasmType(typeOf(v));
    }

    bool unsupportedValue(const Value& v) {
        if (!v.valid()) {
            fail("invalid SSA value");
            return true;
        }
        if (v.isBlockArg() && current_ && v.block == current_->ir->body &&
            current_->entry) {
            fail("JitCtx argument is not available in the WASM slot ABI");
            return true;
        }
        return false;
    }

    // SSA value をその型のままスタックへ載せる。
    void emitValue(const Value& input) {
        const Value v = stripWarpYieldIdentity(input);
        if (unsupportedValue(v)) {
            neutralValue(typeOf(v));
            return;
        }
        if (v.isBlockArg() && current_ && !current_->entry &&
            v.block == current_->ir->body) {
            const uint32_t base = current_->reporter ? 2 : 1;
            if (v.argIndex >= base &&
                v.argIndex - base < current_->argCount) {
                c().localGet(1 + (v.argIndex - base));
                return;
            }
        }
        c().localGet(localFor(v));
    }

    void neutralValue(Type type) {
        switch (type.kind) {
        case TypeKind::F64: c().f64Const(0.0); break;
        case TypeKind::Bool:
        case TypeKind::I32: c().i32Const(0); break;
        default: c().i64Const(0); break;
        }
    }

    void storeResult(const Value& v) {
        if (unsupportedValue(v)) {
            c().drop();
            return;
        }
        c().localSet(localFor(v));
    }

    uint32_t scratchOffset() const {
        // [slotIds.size()] は repeat capture、さらに 2 語が host scratch。
        // hot_jit.cpp は slotIds+3 語を確保する。
        return static_cast<uint32_t>((slotIds_.size() + 1) * kSlotBytes);
    }

    void hostCall(int32_t id, int32_t mode = 0) {
        usedHost_ = true;
        const uint32_t scratch = scratchOffset();
        c().i32Const(id);
        c().localGet(0);
        c().i32Const(static_cast<int32_t>(scratch));
        c().i32Add();
        c().i32Const(mode);
        c().call(hostHelper_);
        // env.h は 0=success、非 0=failure。failure ならトランザクションを
        // 丸ごと rollback し、interpreter が同じ場所から実行し直す。
        c().if_();
        bail();
        c().end();
    }

    void emitNumericBitsGuard() {
        // NaN-box bits are signed-ordered: every canonical Scratch number,
        // including negative doubles, is <= kNan; immediate/heap tags are
        // larger positive values. This is the same fast classifier as the
        // native runtime helper. Non-canonical NaN bit patterns are outside
        // the Value representation invariant.
        c().localGet(bitsLocal_);
        c().i64Const(static_cast<int64_t>(val::kNan));
        c().i64GtS();
        c().if_();
        bail();
        c().end();
    }

    // f64 入力を 1 つ消費し、NaN を 0 にする（Scratch Cast.toNumber）。
    void nanToZero() {
        c().localSet(tmpLocal_);
        c().localGet(tmpLocal_);
        c().f64Const(0.0);
        c().localGet(tmpLocal_);
        c().localGet(tmpLocal_);
        c().f64Eq();
        c().select();
    }

    // f64 入力を 1 つ消費し、canonical NaN に正規化した tagged bits を返す。
    void canonicalBoxedFromF64() {
        c().localSet(tmpLocal_);
        c().i64Const(static_cast<int64_t>(val::kNan));
        c().localGet(tmpLocal_);
        c().i64ReinterpretF64();
        c().localGet(tmpLocal_);
        c().localGet(tmpLocal_);
        c().f64Ne();
        c().select();
    }

    // bitsLocal_ の tagged value を Scratch ToNumber する。heap string は
    // 正確さのため env.h id=5 のホスト UTF-16 parser を使う。
    void ensureStringCacheLocals() {
        if (!strPtrLocal_) {
            strPtrLocal_ = nextLocal(wasm::ValType::I32);
            strStateLocal_ = nextLocal(wasm::ValType::I32);
        }
    }

    void emitImmediateToNumber() {
        // Hot Scratch arithmetic is numeric. Test the NaN-boxed numeric
        // representation before the long string/bool/color cascade.
        c().localGet(bitsLocal_);
        c().i64Const(static_cast<int64_t>(val::kNan));
        c().i64LeS();
        c().if_();
        c().localGet(bitsLocal_);
        c().f64ReinterpretI64();
        nanToZero();
        c().localSet(numLocal_);
        c().else_();
        c().localGet(bitsLocal_);
        c().i64Const(static_cast<int64_t>(val::kTrue));
        c().i64Eq();
        c().if_();
        c().f64Const(1.0);
        c().localSet(numLocal_);
        c().else_();

        c().localGet(bitsLocal_);
        c().i64Const(static_cast<int64_t>(val::kFalse));
        c().i64Eq();
        c().localGet(bitsLocal_);
        c().i64Const(static_cast<int64_t>(val::kEmptyStr));
        c().i64Eq();
        c().i32Or();
        c().localGet(bitsLocal_);
        c().i64Const(static_cast<int64_t>(val::kUndefined));
        c().i64Eq();
        c().i32Or();
        c().localGet(bitsLocal_);
        c().i64Const(48);
        c().i64ShrU();
        c().i64Const(0x7FFA);
        c().i64Eq();
        c().i32Or();
        c().if_();
        c().f64Const(0.0);
        c().localSet(numLocal_);
        c().else_();

        c().localGet(bitsLocal_);
        c().i64Const(48);
        c().i64ShrU();
        c().i64Const(0x7FF9);
        c().i64Eq();
        c().if_();
        if (!strPtrLocal_) {
            strPtrLocal_ = nextLocal(wasm::ValType::I32);
            strStateLocal_ = nextLocal(wasm::ValType::I32);
        }
        // SStr keeps the exact ECMAScript parse result in numCache. Once the
        // host parser has published numState, repeated numeric-string uses in
        // hot loops can read that immutable-string memo directly and avoid a
        // host import boundary for every conversion. state 2 is the cached
        // NaN parse, which Scratch Cast.toNumber observes as +0.
        c().localGet(bitsLocal_);
        c().i64Const(static_cast<int64_t>(val::kPtrMask));
        c().i64And();
        c().i32WrapI64();
        c().localSet(strPtrLocal_);
        c().localGet(strPtrLocal_);
        c().i32Load(2, uint32_t(offsetof(SStr, numState)));
        c().localSet(strStateLocal_);
        c().localGet(strStateLocal_);
        c().i32Eqz();
        c().if_();
        const uint32_t scratch = scratchOffset();
        c().localGet(0);
        c().localGet(bitsLocal_);
        c().i64Store(3, scratch);
        hostCall(5);
        c().localGet(0);
        c().f64Load(3, scratch);
        c().localSet(numLocal_);
        c().else_();
        c().localGet(strStateLocal_);
        c().i32Const(2);
        c().i32Eq();
        c().if_();
        c().f64Const(0.0);
        c().localSet(numLocal_);
        c().else_();
        c().localGet(strPtrLocal_);
        c().f64Load(3, uint32_t(offsetof(SStr, numCache)));
        c().localSet(numLocal_);
        c().end();
        c().end();
        c().else_();
        emitNumericBitsGuard();
        c().localGet(bitsLocal_);
        c().f64ReinterpretI64();
        nanToZero();
        c().localSet(numLocal_);
        c().end();
        c().end();
        c().end();
        c().end();
        c().localGet(numLocal_);
    }

    bool constBits(const Value& v, uint64_t* bits) const {
        if (!v.op || v.op->name != "xyo.const") return false;
        const mlir::Attr* a = v.op->attr("bits");
        if (!a || !a->isInt()) return false;
        *bits = static_cast<uint64_t>(a->i);
        return true;
    }

    bool guaranteedNumericValue(const Value& v) const {
        if (typeOf(v) != Type::value() || !v.op) return false;
        const std::string& n = v.op->name;
        return n == "xyo.add" || n == "xyo.sub" || n == "xyo.mul" ||
               n == "xyo.div" || n == "xyo.mod" || n == "xyo.round" ||
               n == "xyo.mathop" || n == "xyo.random" ||
               n == "xyo.timer" || n == "xyo.days2000" ||
               n == "xyo.from_num" || n == "xyo.box.f" ||
               n == "xyo.strlen" || n == "xyo.list.length" ||
               n == "xyo.list.len" || n == "xyo.list.itemnum" ||
               n == "xyo.list.itemnum.i" || n == "xyo.list.item.num" ||
               n == "xyo.list.item.num.i";
    }

    bool constF64(const Value& v, double* number) const {
        if (!v.op) return false;
        if (v.op->name == "xyo.const.f64") {
            const mlir::Attr* d = v.op->attr("d");
            if (!d) return false;
            *number = d->isDouble() ? d->d : d->isInt() ? double(d->i) : 0.0;
            return true;
        }
        uint64_t bits = 0;
        if (!constBits(v, &bits)) return false;
        const xyo::Value constant{bits};
        if (!constant.isNumber()) return false;
        *number = constant.asNumberUnchecked();
        return true;
    }

    // Positive-constant modulo of a proven i32 input. This skips the f64
    // integer/range classification but keeps Scratch's signed-zero result
    // for exact negative multiples.
    bool emitProvenIntegerModuloConstant(const Op& op) {
        if (op.operands.size() < 2) return false;
        Value integerInput;
        int32_t divisor = 0;
        if (!integerNumericInput(op.operands[0], integerInput) ||
            !positiveI32Constant(op.operands[1], divisor))
            return false;
        const uint32_t x = nextLocal(wasm::ValType::I32);
        const uint32_t q = nextLocal(wasm::ValType::I32);
        const uint32_t rem = nextLocal(wasm::ValType::I32);
        const uint32_t result = nextLocal(wasm::ValType::F64);
        emitValue(integerInput);
        c().localSet(x);

        int64_t inputLo = 0, inputHi = -1;
        const bool nonnegative =
            intValueRange(integerInput, inputLo, inputHi) && inputLo >= 0;
        const bool powerOfTwo = (divisor & (divisor - 1)) == 0;
        if (powerOfTwo) {
            // Two's-complement low bits are exactly the floor remainder for
            // a positive power-of-two divisor, including negative dividends.
            c().localGet(x);
            c().i32Const(divisor - 1);
            c().i32And();
            c().localSet(rem);
        } else {
            emitConstantFloorRemI32(x, q, rem, divisor, nonnegative);
        }

        if (nonnegative) {
            c().localGet(rem);
            c().f64ConvertI32S();
            return true;
        }
        c().localGet(rem);
        c().i32Eqz();
        c().if_();
        c().localGet(x);
        c().i32Const(0);
        c().i32LtS();
        c().if_();
        c().f64Const(-0.0);
        c().localSet(result);
        c().else_();
        c().f64Const(0.0);
        c().localSet(result);
        c().end();
        c().else_();
        c().localGet(rem);
        c().f64ConvertI32S();
        c().localSet(result);
        c().end();
        c().localGet(result);
        return true;
    }

    static bool satIntGuardEnabled() {
        static const bool enabled = [] {
            const char* env = std::getenv("XYO_WASM_SAT_INT_GUARD");
            return !env || env[0] != '0';
        }();
        return enabled;
    }

    // Leave Scratch floor-modulo as f64. left/right are already evaluated
    // exactly once in locals. Positive i32 constant divisors use the same
    // integer fast path as the x86 MLIR lowering; fractional/out-of-range
    // dividends keep the exact host implementation.
    void emitModuloLocals(uint32_t left, uint32_t right, double rightConst) {
        const int32_t divisor = static_cast<int32_t>(rightConst);
        if (!(rightConst > 0 && rightConst <= 2147483647.0 &&
              rightConst == std::floor(rightConst))) {
            c().localGet(left);
            c().localGet(right);
            c().call(modHelper_);
            return;
        }
        const uint32_t possible = nextLocal(wasm::ValType::I32);
        const uint32_t result = nextLocal(wasm::ValType::F64);
        const uint32_t lhs32 = nextLocal(wasm::ValType::I32);
        const uint32_t quotient32 = nextLocal(wasm::ValType::I32);
        const uint32_t rem = nextLocal(wasm::ValType::I32);
        const bool satGuard = satIntGuardEnabled();
        if (satGuard) {
            // A saturating conversion followed by exact round-trip equality
            // is a compact integer/range proof. NaN converts to 0 and
            // compares false; in-range fractions do not round-trip;
            // out-of-range values saturate and compare false. +0/-0 are both
            // accepted, matching the trunc+range guard.
            c().localGet(left);
            c().i32TruncSatF64S();
            c().localSet(lhs32);
            c().localGet(lhs32);
            c().f64ConvertI32S();
            c().localGet(left);
            c().f64Eq();
        } else {
            c().localGet(left);
            c().localGet(left);
            c().f64Trunc();
            c().f64Eq();
            c().localGet(left);
            c().f64Const(-2147483648.0);
            c().f64Ge();
            c().i32And();
            c().localGet(left);
            c().f64Const(2147483647.0);
            c().f64Le();
            c().i32And();
        }
        c().localSet(possible);

        c().localGet(possible);
        c().if_();
        if (!satGuard) {
            c().localGet(left);
            c().i32TruncF64S();
            c().localSet(lhs32);
        }
        if ((divisor & (divisor - 1)) == 0) {
            c().localGet(lhs32);
            c().i32Const(divisor - 1);
            c().i32And();
            c().localSet(rem);
        } else {
            emitConstantFloorRemI32(lhs32, quotient32, rem, divisor, false);
        }
        c().localGet(rem);
        c().i32Eqz();
        c().if_();
        // rem==0 must preserve copysign(0, lhs), including -0.
        c().localGet(left);
        c().i64ReinterpretF64();
        c().i64Const(63);
        c().i64ShrU();
        c().i64Const(63);
        c().i64Shl();
        c().f64ReinterpretI64();
        c().localSet(result);
        c().else_();
        c().localGet(rem);
        c().f64ConvertI32S();
        c().localSet(result);
        c().end();
        c().else_();
        // LCG-style seeds often exceed i32 but stay far below 2^52. They
        // are exact binary64 integers, so an i64 remainder is bit-exact and
        // still avoids the host crossing. Keep the same signed-zero rule.
        const uint32_t possible64 = nextLocal(wasm::ValType::I32);
        const uint32_t lhs64 = nextLocal(wasm::ValType::I64);
        const uint32_t rem64 = nextLocal(wasm::ValType::I64);
        if (satGuard) {
            // The same round-trip proof works for i64. Beyond 2^52 every
            // finite binary64 value is already integral, so a successful
            // round trip is still exact; saturation rejects NaN/Inf and
            // out-of-range values.
            c().localGet(left);
            c().i64TruncSatF64S();
            c().localSet(lhs64);
            c().localGet(lhs64);
            c().f64ConvertI64S();
            c().localGet(left);
            c().f64Eq();
        } else {
            c().localGet(left);
            c().localGet(left);
            c().f64Trunc();
            c().f64Eq();
            c().localGet(left);
            c().f64Const(-4503599627370496.0);
            c().f64Ge();
            c().i32And();
            c().localGet(left);
            c().f64Const(4503599627370496.0);
            c().f64Le();
            c().i32And();
        }
        c().localSet(possible64);
        c().localGet(possible64);
        c().if_();
        if (!satGuard) {
            c().localGet(left);
            c().i64TruncF64S();
            c().localSet(lhs64);
        }
        if ((divisor & (divisor - 1)) == 0) {
            c().localGet(lhs64);
            c().i64Const(divisor - 1);
            c().i64And();
            c().localSet(rem64);
        } else {
            c().localGet(lhs64);
            c().i64Const(divisor);
            c().i64RemS();
            c().localSet(rem64);
            c().localGet(rem64);
            c().i64Const(0);
            c().i64LtS();
            c().if_();
            c().localGet(rem64);
            c().i64Const(divisor);
            c().i64Add();
            c().localSet(rem64);
            c().end();
        }
        c().localGet(rem64);
        c().i64Eqz();
        c().if_();
        c().localGet(left);
        c().i64ReinterpretF64();
        c().i64Const(63);
        c().i64ShrU();
        c().i64Const(63);
        c().i64Shl();
        c().f64ReinterpretI64();
        c().localSet(result);
        c().else_();
        c().localGet(rem64);
        c().f64ConvertI64S();
        c().localSet(result);
        c().end();
        c().else_();
        c().localGet(left);
        c().localGet(right);
        c().call(modHelper_);
        c().localSet(result);
        c().end();
        c().end();
        c().localGet(result);
    }

    // Positive-integer dynamic divisors use the same exact i32 remainder fast
    // path as constant divisors. Fractional, negative, zero, or out-of-range
    // operands retain the host floor-modulo implementation.
    void emitDynamicModuloLocals(uint32_t left, uint32_t right) {
        const uint32_t possible = nextLocal(wasm::ValType::I32);
        const uint32_t result = nextLocal(wasm::ValType::F64);
        const uint32_t lhs32 = nextLocal(wasm::ValType::I32);
        const uint32_t rhs32 = nextLocal(wasm::ValType::I32);
        const uint32_t rem = nextLocal(wasm::ValType::I32);
        const auto emitI32Range = [&](uint32_t value) {
            c().localGet(value);
            c().localGet(value);
            c().f64Trunc();
            c().f64Eq();
            c().localGet(value);
            c().f64Const(-2147483648.0);
            c().f64Ge();
            c().i32And();
            c().localGet(value);
            c().f64Const(2147483647.0);
            c().f64Le();
            c().i32And();
        };
        emitI32Range(left);
        emitI32Range(right);
        c().i32And();
        c().localGet(right);
        c().f64Const(1.0);
        c().f64Ge();
        c().i32And();
        c().localSet(possible);

        c().localGet(possible);
        c().if_();
        c().localGet(left);
        c().i32TruncF64S();
        c().localSet(lhs32);
        c().localGet(right);
        c().i32TruncF64S();
        c().localSet(rhs32);
        c().localGet(lhs32);
        c().localGet(rhs32);
        c().i32RemS();
        c().localSet(rem);
        c().localGet(left);
        c().f64Const(0.0);
        c().f64Gt();
        c().if_();
        c().localGet(rem);
        c().f64ConvertI32S();
        c().localSet(result);
        c().else_();
        c().localGet(rem);
        c().i32Const(0);
        c().i32LtS();
        c().if_();
        c().localGet(rem);
        c().localGet(rhs32);
        c().i32Add();
        c().localSet(rem);
        c().end();
        c().localGet(rem);
        c().i32Eqz();
        c().if_();
        c().localGet(left);
        c().i64ReinterpretF64();
        c().i64Const(63);
        c().i64ShrU();
        c().i64Const(63);
        c().i64Shl();
        c().f64ReinterpretI64();
        c().localSet(result);
        c().else_();
        c().localGet(rem);
        c().f64ConvertI32S();
        c().localSet(result);
        c().end();
        c().end();
        c().else_();
        c().localGet(left);
        c().localGet(right);
        c().call(modHelper_);
        c().localSet(result);
        c().end();
        c().localGet(result);
    }

    // SStr は表現（flat/rope/append）に関係なく先頭に論理 length を持つ。
    // 文字列なら host を呼ばず直接読み、数値などの coercion が必要な入力
    // だけ既存の厳密な host strlen へ落とす。
    void emitStringLength(const Value& v) {
        const uint32_t bits = nextLocal(wasm::ValType::I64);
        const uint32_t ptr = nextLocal(wasm::ValType::I32);
        const uint32_t result = nextLocal(wasm::ValType::F64);
        emitTagged(v);
        c().localSet(bits);
        c().f64Const(0.0);
        c().localSet(result);
        c().localGet(bits);
        c().i64Const(static_cast<int64_t>(val::kEmptyStr));
        c().i64Ne();
        c().if_();
        c().localGet(bits);
        c().i64Const(48);
        c().i64ShrU();
        c().i64Const(0x7FF9);
        c().i64Eq();
        c().if_();
        c().localGet(bits);
        c().i64Const(static_cast<int64_t>(val::kPtrMask));
        c().i64And();
        c().i32WrapI64();
        c().localSet(ptr);
        c().localGet(ptr);
        c().i32Load(2, 0);
        c().f64ConvertI32U();
        c().localSet(result);
        c().else_();
        c().localGet(bits);
        c().localSet(bitsLocal_);
        c().localGet(0);
        c().localGet(bitsLocal_);
        c().i64Store(3, scratchOffset());
        hostCall(16);
        c().localGet(0);
        c().f64Load(3, scratchOffset());
        c().localSet(result);
        c().end();
        c().end();
        c().localGet(result);
    }

    // letterof の結果は空文字列か 1 文字文字列に限定される。ES/Scratch
    // numeric grammar では 1 文字で数値になるのは ASCII digit だけなので、
    // 通常のタグ cascade や host parse を使わず char16 から直接返せる。
    void emitLetterOfNumber(const Value& v) {
        constexpr uint32_t kStrBodyOffset = 48;
        const uint32_t bits = nextLocal(wasm::ValType::I64);
        const uint32_t ptr = nextLocal(wasm::ValType::I32);
        const uint32_t length = nextLocal(wasm::ValType::I32);
        const uint32_t flags = nextLocal(wasm::ValType::I32);
        const uint32_t ch = nextLocal(wasm::ValType::I32);
        const uint32_t result = nextLocal(wasm::ValType::F64);
        emitTagged(v);
        c().localSet(bits);
        c().f64Const(0.0);
        c().localSet(result);

        c().localGet(bits);
        c().i64Const(static_cast<int64_t>(val::kEmptyStr));
        c().i64Ne();
        c().if_();
        c().localGet(bits);
        c().i64Const(48);
        c().i64ShrU();
        c().i64Const(0x7FF9);
        c().i64Eq();
        c().if_();
        c().localGet(bits);
        c().i64Const(static_cast<int64_t>(val::kPtrMask));
        c().i64And();
        c().i32WrapI64();
        c().localSet(ptr);
        c().localGet(ptr);
        c().i32Load(2, 0);
        c().localSet(length);
        c().localGet(length);
        c().i32Const(1);
        c().i32Eq();
        c().if_();
        c().localGet(ptr);
        c().i32Load(2, 28);
        c().localSet(flags);
        c().localGet(flags);
        c().i32Const(static_cast<int32_t>(
            SStr::kConsFlag | SStr::kAppendFlag));
        c().i32And();
        c().i32Eqz();
        c().if_();
        c().localGet(flags);
        c().i32Const(static_cast<int32_t>(SStr::kLatin1Flag));
        c().i32And();
        c().if_();
        c().localGet(ptr);
        c().i32Load8U(0, kStrBodyOffset);
        c().localSet(ch);
        c().else_();
        c().localGet(ptr);
        c().i32Load16U(1, kStrBodyOffset);
        c().localSet(ch);
        c().end();
        c().localGet(ch);
        c().i32Const(48);
        c().i32GeU();
        c().localGet(ch);
        c().i32Const(57);
        c().i32LeU();
        c().i32And();
        c().if_();
        c().localGet(ch);
        c().i32Const(48);
        c().i32Sub();
        c().f64ConvertI32S();
        c().localSet(result);
        c().end();
        c().else_();
        // letterof は常に leaf を返すが、将来の表現変更でも誤変換しない。
        c().localGet(bits);
        c().localSet(bitsLocal_);
        emitImmediateToNumber();
        c().localSet(result);
        c().end();
        c().end();
        c().end();
        c().end();
        c().localGet(result);
    }

    // Value を Scratch ToNumber した f64 を返す。
    void emitNumber(const Value& v) {
        if (!error_.empty()) {
            c().f64Const(0.0);
            return;
        }
        if (typeOf(v) == Type::f64()) {
            // f64 SSA is already in numeric domain. Scratch's NaN→0 rule is
            // part of the tagged Value→number conversion, not something to
            // reapply to every raw arithmetic/loop-carried f64 use.
            emitValue(v);
            return;
        }
        if (typeOf(v) == Type::boolean()) {
            emitValue(v);
            c().if_();
            c().f64Const(1.0);
            c().localSet(numLocal_);
            c().else_();
            c().f64Const(0.0);
            c().localSet(numLocal_);
            c().end();
            c().localGet(numLocal_);
            return;
        }
        if (typeOf(v) == Type::i32()) {
            emitValue(v);
            c().f64ConvertI32S();
            return;
        }
        if (typeOf(v) == Type::i64()) {
            emitValue(v);
            c().f64ConvertI64S();
            return;
        }
        uint64_t bits = 0;
        if (constBits(v, &bits)) {
            const xyo::Value constant{bits};
            c().f64Const(cast::toNumber(constant));
            return;
        }
        if (v.op && v.op->name == "xyo.from_int" &&
            !v.op->operands.empty()) {
            // from_int always produces an exact integral tagged number, so a
            // following numeric use does not need the generic tagged-value
            // classifier. This pattern is emitted explicitly by optimized
            // integer loops as `from_int` -> `to_num`.
            emitNumber(v.op->operands[0]);
            return;
        }
        if (v.op && v.op->name == "xyo.letterof") {
            emitLetterOfNumber(v);
            return;
        }
        if (v.op && v.op->name == "xyo.getvar") {
            const std::string id(v.op->attrStr("id"));
            const auto slotIt = slotIndex_.find(id);
            if (slotIt != slotIndex_.end()) {
                if (const LoopVarCacheEntry* cached =
                        findLoopVarCache(slotIt->second)) {
                    c().localGet(cached->number);
                    return;
                }
            }
        }
        if (v.op && (v.op->name == "xyo.from_num" ||
                     v.op->name == "xyo.box.f") &&
            !v.op->operands.empty()) {
            // Numeric boxing round-trips through tagged bits. Keep the raw
            // f64 in a register and only preserve the box's NaN canonicalization.
            emitNumber(v.op->operands[0]);
            nanToZero();
            return;
        }
        if (guaranteedNumericValue(v)) {
            if (const auto raw = numericResultLocals_.find(v.op);
                raw != numericResultLocals_.end()) {
                c().localGet(raw->second);
                nanToZero();
                return;
            }
            emitValue(v);
            c().f64ReinterpretI64();
            nanToZero();
            return;
        }
        emitTagged(v);
        c().localSet(bitsLocal_);
        emitImmediateToNumber();
    }

    // 任意の SSA value を exact tagged Scratch bits (i64) へ変換する。
    void emitTagged(const Value& v) {
        if (typeOf(v) == Type::value()) {
            emitValue(v);
            return;
        }
        if (typeOf(v) == Type::f64()) {
            emitValue(v);
            canonicalBoxedFromF64();
            return;
        }
        if (typeOf(v) == Type::boolean()) {
            c().i64Const(static_cast<int64_t>(val::kTrue));
            c().i64Const(static_cast<int64_t>(val::kFalse));
            emitValue(v);
            c().select();
            return;
        }
        if (typeOf(v) == Type::i32()) {
            emitValue(v);
            c().f64ConvertI32S();
            canonicalBoxedFromF64();
            return;
        }
        if (typeOf(v) == Type::i64()) {
            emitValue(v);
            c().f64ConvertI64S();
            canonicalBoxedFromF64();
            return;
        }
        fail("unsupported SSA type for tagged conversion: " + valueTypeName(v));
        c().i64Const(static_cast<int64_t>(val::kUndefined));
    }

    void emitBool(const Value& v) {
        if (typeOf(v) == Type::boolean()) {
            emitValue(v);
            return;
        }
        if (typeOf(v) == Type::i32()) {
            emitValue(v);
            return;
        }
        if (typeOf(v) == Type::f64()) {
            // JS Boolean(number): 0/-0/NaN は false。f64Ne だけだと
            // NaN != 0 が true になるため、ordered 検査も必要。
            const uint32_t number = nextLocal(wasm::ValType::F64);
            emitValue(v);
            c().localSet(number);
            c().localGet(number);
            c().f64Const(0.0);
            c().f64Ne();
            c().localGet(number);
            c().localGet(number);
            c().f64Eq();
            c().i32And();
            return;
        }
        uint64_t bits = 0;
        if (constBits(v, &bits)) {
            const xyo::Value constant{bits};
            c().i32Const(cast::toBoolean(constant) ? 1 : 0);
            return;
        }
        const uint32_t scratch = scratchOffset();
        const uint32_t result = nextLocal(wasm::ValType::I32);
        emitTagged(v);
        c().localSet(bitsLocal_);
        // Scratch boolean literals and numbers cover nearly every hot
        // conditional. Resolve them locally and reserve the host Truthy
        // cascade for strings, colors, and other objects.
        c().localGet(bitsLocal_);
        c().i64Const(static_cast<int64_t>(val::kTrue));
        c().i64Eq();
        c().if_();
        c().i32Const(1);
        c().localSet(result);
        c().else_();
        c().localGet(bitsLocal_);
        c().i64Const(static_cast<int64_t>(val::kFalse));
        c().i64Eq();
        c().if_();
        c().i32Const(0);
        c().localSet(result);
        c().else_();
        emitIsNumberBits(bitsLocal_);
        c().if_();
        c().localGet(bitsLocal_);
        c().f64ReinterpretI64();
        c().localSet(numLocal_);
        c().localGet(numLocal_);
        c().f64Const(0.0);
        c().f64Ne();
        c().localGet(numLocal_);
        c().localGet(numLocal_);
        c().f64Eq();
        c().i32And();
        c().localSet(result);
        c().else_();
        c().localGet(0);
        c().localGet(bitsLocal_);
        c().i64Store(3, scratch);
        hostCall(22);
        c().localGet(0);
        c().f64Load(3, scratch);
        c().f64Const(0.0);
        c().f64Ne();
        c().localSet(result);
        c().end();
        c().end();
        c().end();
        c().localGet(result);
    }

    void emitRawSlotLoad(uint32_t slot) {
        c().localGet(0);
        c().i64Load(3, slot * kSlotBytes);
    }

    void emitRawSlotStore(uint32_t slot) {
        // 先行して bitsLocal_ に入れた exact tagged bits を書く。
        c().localGet(0);
        c().localGet(bitsLocal_);
        c().i64Store(3, slot * kSlotBytes);
    }

    uint32_t slotFor(const Op& op) {
        const std::string id(op.attrStr("id"));
        auto it = slotIndex_.find(id);
        if (it == slotIndex_.end()) {
            fail(op, "variable was not present in the pre-scan");
            return 0;
        }
        return it->second;
    }

    void emitTaggedBinaryHost(const Op& op, int32_t helper, int32_t mode,
                              bool returnsFloat) {
        if (op.operands.size() < 2) {
            fail(op, "binary host op needs two operands");
            neutralValue(op.resultTypes.empty() ? Type::value()
                                                : op.resultTypes[0]);
            return;
        }
        const uint32_t left = nextLocal(wasm::ValType::I64);
        const uint32_t right = nextLocal(wasm::ValType::I64);
        emitTagged(op.operands[0]);
        c().localSet(left);
        emitTagged(op.operands[1]);
        c().localSet(right);
        const uint32_t scratch = scratchOffset();
        c().localGet(0);
        c().localGet(left);
        c().i64Store(3, scratch);
        c().localGet(0);
        c().localGet(right);
        c().i64Store(3, scratch + 8);
        hostCall(helper, mode);
        c().localGet(0);
        if (returnsFloat) c().f64Load(3, scratch);
        else c().i64Load(3, scratch);
    }

    static bool powerOfTwoDivEnabled() {
        static const bool enabled = [] {
            const char* env = std::getenv("XYO_WASM_POW2_DIV");
            return !env || env[0] != '0';
        }();
        return enabled;
    }

    static bool powerOfTwoReciprocal(double divisor, double& reciprocal) {
        if (!std::isfinite(divisor) || divisor == 0.0) return false;
        int exponent = 0;
        const double fraction = std::frexp(divisor, &exponent);
        if (std::abs(fraction) != 0.5) return false;
        reciprocal = 1.0 / divisor;
        // Division by an exact power of two is the same correctly-rounded
        // scaling as multiplication by its reciprocal. If the reciprocal is
        // not representable this identity is unavailable.
        return std::isfinite(reciprocal);
    }

    void emitBoxedArithmetic(const Op& op) {
        if (op.operands.size() < 2) {
            fail(op, "arithmetic needs two operands");
            c().i64Const(0);
            return;
        }
        const uint32_t raw = nextLocal(wasm::ValType::F64);
        double divisor = 0.0, reciprocal = 0.0;
        const bool reciprocalDivision = op.name == "xyo.div" &&
            powerOfTwoDivEnabled() && constF64(op.operands[1], &divisor) &&
            powerOfTwoReciprocal(divisor, reciprocal);
        emitNumber(op.operands[0]);
        if (reciprocalDivision) {
            c().f64Const(reciprocal);
            c().f64Mul();
        } else {
            emitNumber(op.operands[1]);
            if (op.name == "xyo.add") c().f64Add();
            else if (op.name == "xyo.sub") c().f64Sub();
            else if (op.name == "xyo.mul") c().f64Mul();
            else c().f64Div();
        }
        c().localSet(raw);
        numericResultLocals_[&op] = raw;
        c().localGet(raw);
        canonicalBoxedFromF64();
    }

    void emitF64Arithmetic(const Op& op) {
        if (op.operands.size() < 2) {
            fail(op, "f64 arithmetic needs two operands");
            c().f64Const(0.0);
            return;
        }
        double divisor = 0.0, reciprocal = 0.0;
        const bool reciprocalDivision = op.name == "xyo.div.f" &&
            powerOfTwoDivEnabled() && constF64(op.operands[1], &divisor) &&
            powerOfTwoReciprocal(divisor, reciprocal);
        emitNumber(op.operands[0]);
        if (reciprocalDivision) {
            c().f64Const(reciprocal);
            c().f64Mul();
        } else {
            emitNumber(op.operands[1]);
            if (op.name == "xyo.add.f") c().f64Add();
            else if (op.name == "xyo.sub.f") c().f64Sub();
            else if (op.name == "xyo.mul.f") c().f64Mul();
            else c().f64Div();
        }
    }

    void emitRoundedJsTrig(uint32_t xLocal, uint32_t helper) {
        constexpr double kPi = 3.14159265358979323846;
        c().localGet(xLocal);
        c().f64Const(kPi);
        c().f64Mul();
        c().f64Const(180.0);
        c().f64Div();
        c().call(helper);
        c().f64Const(1e10);
        c().f64Mul();
        emitRoundF64();
        c().f64Const(1e10);
        c().f64Div();
    }

    static bool jsTrigEnabled() {
        static const bool enabled = [] {
            const char* env = std::getenv("XYO_WASM_JS_TRIG");
            return !env || env[0] != '0';
        }();
        return enabled;
    }

    bool emitJsTrigMathop(const Op& op, int64_t fn) {
        if (!jsTrigEnabled()) return false;
        uint32_t helper = 0;
        if (fn == 4) helper = jsSinHelper_;
        else if (fn == 5) helper = jsCosHelper_;
        else if (fn == 9) helper = jsAtanHelper_;
        if (!helper) return false;
        const uint32_t x = nextLocal(wasm::ValType::F64);
        emitNumber(op.operands[0]);
        c().localSet(x);
        if (fn == 4) {
            const uint32_t result = nextLocal(wasm::ValType::F64);
            // Scratch sin explicitly returns +0 for both signed zeros.
            c().localGet(x);
            c().f64Const(0.0);
            c().f64Eq();
            c().if_();
            c().f64Const(0.0);
            c().localSet(result);
            c().else_();
            emitRoundedJsTrig(x, helper);
            c().localSet(result);
            c().end();
            c().localGet(result);
        } else if (fn == 5) {
            emitRoundedJsTrig(x, helper);
        } else {
            constexpr double kPi = 3.14159265358979323846;
            c().localGet(x);
            c().call(helper);
            c().f64Const(180.0);
            c().f64Mul();
            c().f64Const(kPi);
            c().f64Div();
        }
        return true;
    }

    void emitBoxedModulo(const Op& op) {
        if (op.operands.size() < 2) {
            fail(op, "xyo.mod needs two operands");
            c().i64Const(0);
            return;
        }
        const uint32_t left = nextLocal(wasm::ValType::F64);
        const uint32_t right = nextLocal(wasm::ValType::F64);
        emitNumber(op.operands[0]);
        c().localSet(left);
        emitNumber(op.operands[1]);
        c().localSet(right);
        double rightConst = 0.0;
        const bool hasRightConst = constF64(op.operands[1], &rightConst);
        if (hasRightConst) emitModuloLocals(left, right, rightConst);
        else emitDynamicModuloLocals(left, right);
        canonicalBoxedFromF64();
    }

    void emitMathOp(const Op& op, bool boxed) {
        if (op.operands.empty()) {
            fail(op, "mathop needs one operand");
            neutralValue(op.resultTypes.empty() ? Type::value()
                                                : op.resultTypes[0]);
            return;
        }
        const int64_t fn = op.attrInt("op", -1);
        if (fn < 0 || fn > 13) {
            fail(op, "bad mathop selector");
            neutralValue(op.resultTypes.empty() ? Type::value()
                                                : op.resultTypes[0]);
            return;
        }
        if (fn == 1 && emitIntegerDivFloorOrRound(op, false)) {
            if (boxed) canonicalBoxedFromF64();
            return;
        }
        if ((fn == 4 || fn == 5 || fn == 9) &&
            emitJsTrigMathop(op, fn)) {
            if (boxed) canonicalBoxedFromF64();
            return;
        }
        // abs/floor/ceil/sqrt are exact IEEE operations shared with the x86
        // intrinsic lowering. They need no temporary input/result locals;
        // keeping them off the generated stack machine matters for the
        // baseline wasm tier used for short-lived hot modules.
        if (fn >= 0 && fn <= 3) {
            emitNumber(op.operands[0]);
            if (fn == 0) c().f64Abs();
            else if (fn == 1) c().f64Floor();
            else if (fn == 2) c().f64Ceil();
            else c().f64Sqrt();
            if (boxed) canonicalBoxedFromF64();
            return;
        }
        const uint32_t input = nextLocal(wasm::ValType::F64);
        const uint32_t result = nextLocal(wasm::ValType::F64);
        emitNumber(op.operands[0]);
        c().localSet(input);
        if (fn == 10 || fn == 12 || fn == 13) {
            // x86 native の table fast path と同じ格子判定。table 自体は
            // fallback と同じ runtime helper で初期化される immutable な
            // f64 配列なので、hit 時の bit 結果は host call と一致する。
            const double lo = fn == 10 ? 1.0 : 0.0;
            const double hi = fn == 10 ? 8192.0 : fn == 12 ? 5.0 : 2.5;
            const double scale = fn == 10 ? 1.0 : fn == 12 ? 10.0 : 20.0;
            const uint32_t tableGlobal = fn == 10 ? mathLnTableGlobal_ :
                fn == 12 ? mathExpTableGlobal_ : mathPow10TableGlobal_;
            const uint32_t scaled = nextLocal(wasm::ValType::F64);
            const uint32_t lattice = nextLocal(wasm::ValType::F64);
            const uint32_t index = nextLocal(wasm::ValType::I32);
            auto hostMath = [&] {
                c().i32Const(static_cast<int32_t>(fn));
                c().localGet(input);
                c().call(mathopHelper_);
                c().localSet(result);
            };

            c().localGet(input);
            c().f64Const(lo);
            c().f64Ge();
            c().localGet(input);
            c().f64Const(hi);
            c().f64Le();
            c().i32And();
            c().if_();
            c().localGet(input);
            if (scale != 1.0) {
                c().f64Const(scale);
                c().f64Mul();
            }
            c().localSet(scaled);
            c().localGet(scaled);
            c().i32TruncF64U();
            c().localSet(index);
            c().localGet(index);
            c().f64ConvertI32U();
            if (scale != 1.0) {
                c().f64Const(scale);
                c().f64Div();
            }
            c().localSet(lattice);
            c().localGet(input);
            c().localGet(lattice);
            c().f64Eq();
            c().if_();
            c().globalGet(tableGlobal);
            c().i32Eqz();
            c().if_();
            c().i32Const(static_cast<int32_t>(fn));
            c().call(mathTableHelper_);
            c().globalSet(tableGlobal);
            c().end();
            c().globalGet(tableGlobal);
            c().localGet(index);
            c().i32Const(3);
            c().i32Shl();
            c().i32Add();
            c().f64Load(3, 0);
            c().localSet(result);
            c().else_();
            hostMath();
            c().end();
            c().else_();
            hostMath();
            c().end();
        } else {
            c().i32Const(static_cast<int32_t>(fn));
            c().localGet(input);
            c().call(mathopHelper_);
            c().localSet(result);
        }
        c().localGet(result);
        if (boxed) canonicalBoxedFromF64();
    }

    bool positiveI32Constant(const Value& value, int32_t& out) const {
        int64_t integer = 0;
        if (positiveIntegerConstant(value, integer) &&
            integer <= INT32_MAX) {
            out = static_cast<int32_t>(integer);
            return true;
        }
        double number = 0.0;
        if (!constF64(value, &number) || number < 1.0 ||
            number > 2147483647.0 || std::floor(number) != number)
            return false;
        out = static_cast<int32_t>(number);
        return true;
    }

    bool integerNumericInput(const Value& value, Value& out) const {
        const Value stripped = stripWarpYieldIdentity(value);
        if (!stripped.op) return false;
        if (stripped.op->name == "xyo.from_int" &&
            stripped.op->operands.size() == 1 &&
            typeOf(stripped.op->operands[0]) == Type::i32()) {
            out = stripped.op->operands[0];
            return true;
        }
        if ((stripped.op->name == "xyo.to_num" ||
             stripped.op->name == "xyo.to_num.d") &&
            stripped.op->operands.size() == 1)
            return integerNumericInput(stripped.op->operands[0], out);
        return false;
    }

    bool matchIntegerDivConstant(const Value& value, Value& integerInput,
                                 int32_t& divisor) const {
        const Value stripped = stripWarpYieldIdentity(value);
        if (!stripped.op || stripped.op->name != "xyo.div.f" ||
            stripped.op->operands.size() != 2)
            return false;
        return integerNumericInput(stripped.op->operands[0], integerInput) &&
               positiveI32Constant(stripped.op->operands[1], divisor);
    }

    static bool nonnegativeMagicI32(int32_t divisor, int64_t hi,
                                    uint64_t& magic) {
        if (divisor < 3 || (divisor & (divisor - 1)) == 0 || hi < 0)
            return false;
        const uint64_t d = static_cast<uint32_t>(divisor);
        const uint64_t scale = uint64_t{1} << 32;
        magic = (scale + d - 1) / d;
        const uint64_t error = magic * d - scale;
        return static_cast<uint64_t>(hi) * error < scale;
    }

    void emitMagicQuotientI32(uint32_t xLocal, uint32_t qLocal,
                              int32_t divisor, uint64_t magic) {
        (void)divisor;
        c().localGet(xLocal);
        c().i64ExtendI32U();
        c().i64Const(static_cast<int64_t>(magic));
        c().i64Mul();
        c().i64Const(32);
        c().i64ShrU();
        c().i32WrapI64();
        c().localSet(qLocal);
    }

    void emitSignedFloorRemI32(uint32_t xLocal, uint32_t remLocal,
                               int32_t divisor) {
        c().localGet(xLocal);
        c().i32Const(divisor);
        c().i32RemS();
        c().localSet(remLocal);
        c().localGet(remLocal);
        c().i32Const(0);
        c().i32LtS();
        c().if_();
        c().localGet(remLocal);
        c().i32Const(divisor);
        c().i32Add();
        c().localSet(remLocal);
        c().end();
    }

    void emitMagicFloorRemI32(uint32_t xLocal, uint32_t qLocal,
                              uint32_t remLocal, int32_t divisor) {
        const uint64_t d = static_cast<uint32_t>(divisor);
        const uint64_t scale = uint64_t{1} << 32;
        const uint64_t magic = (scale + d - 1) / d;
        emitMagicQuotientI32(xLocal, qLocal, divisor, magic);
        c().localGet(xLocal);
        c().localGet(qLocal);
        c().i32Const(divisor);
        c().i32Mul();
        c().i32Sub();
        c().localSet(remLocal);
        // ceil division error is positive and below 0.5 for every non-negative
        // i32 dividend, so q is exact or one too high. Correcting the negative
        // remainder once therefore gives the exact floor remainder for the
        // full non-negative i32 range (no narrow upper-bound proof needed).
        c().localGet(remLocal);
        c().i32Const(0);
        c().i32LtS();
        c().if_();
        c().localGet(remLocal);
        c().i32Const(divisor);
        c().i32Add();
        c().localSet(remLocal);
        c().end();
    }

    static bool magicModEnabled() {
        static const bool enabled = [] {
            const char* env = std::getenv("XYO_WASM_MAGIC_MOD");
            return !env || env[0] != '0';
        }();
        return enabled;
    }

    void emitConstantFloorRemI32(uint32_t xLocal, uint32_t qLocal,
                                 uint32_t remLocal, int32_t divisor,
                                 bool nonnegativeInput) {
        if (!magicModEnabled()) {
            emitSignedFloorRemI32(xLocal, remLocal, divisor);
        } else if (nonnegativeInput) {
            emitMagicFloorRemI32(xLocal, qLocal, remLocal, divisor);
        } else {
            c().localGet(xLocal);
            c().i32Const(0);
            c().i32GeS();
            c().if_();
            emitMagicFloorRemI32(xLocal, qLocal, remLocal, divisor);
            c().else_();
            emitSignedFloorRemI32(xLocal, remLocal, divisor);
            c().end();
        }
    }

    // q=floor(x/n), r=x-q*n for an exact i32 x and positive i32 n.
    // wasm signed division truncates toward zero, so negative nonzero
    // remainders need one downward adjustment. n>0 makes division traps
    // impossible (including INT_MIN/-1).
    uint32_t emitFloorDivPartsI32(const Value& x, int32_t divisor,
                                  uint32_t qLocal, uint32_t rLocal,
                                  bool adjustedRemainder = true,
                                  bool nonnegativeInput = false,
                                  int64_t nonnegativeHi = -1) {
        const uint32_t xLocal = nextLocal(wasm::ValType::I32);
        emitValue(x);
        c().localSet(xLocal);

        if (nonnegativeInput) {
            if (divisor == 1) {
                c().localGet(xLocal);
                c().localSet(qLocal);
                if (adjustedRemainder) {
                    c().i32Const(0);
                    c().localSet(rLocal);
                }
                return xLocal;
            }
            if ((divisor & (divisor - 1)) == 0) {
                c().localGet(xLocal);
                c().i32Const(std::countr_zero(
                    static_cast<uint32_t>(divisor)));
                c().i32ShrU();
                c().localSet(qLocal);
                if (adjustedRemainder) {
                    c().localGet(xLocal);
                    c().i32Const(divisor - 1);
                    c().i32And();
                    c().localSet(rLocal);
                }
                return xLocal;
            }
            // For 0<=x<=hi, M=ceil(2^32/d) and e=M*d-2^32 give
            // floor(x*M/2^32)=floor(x/d) whenever hi*e<2^32: the error
            // term is too small to carry any remainder across the next
            // integer boundary. The product is below 2^63 for i32 x and
            // d>1, so the full 64-bit low multiply is exact.
            uint64_t magic = 0;
            if (nonnegativeMagicI32(divisor, nonnegativeHi, magic)) {
                emitMagicQuotientI32(xLocal, qLocal, divisor, magic);
                if (adjustedRemainder) {
                    c().localGet(xLocal);
                    c().localGet(qLocal);
                    c().i32Const(divisor);
                    c().i32Mul();
                    c().i32Sub();
                    c().localSet(rLocal);
                }
                return xLocal;
            }
        }

        c().localGet(xLocal);
        c().i32Const(divisor);
        c().i32DivS();
        c().localSet(qLocal);

        c().localGet(xLocal);
        c().localGet(qLocal);
        c().i32Const(divisor);
        c().i32Mul();
        c().i32Sub();
        c().localSet(rLocal);

        if (!nonnegativeInput) {
            c().localGet(qLocal);
            c().localGet(rLocal);
            c().i32Eqz();
            c().i32Eqz();
            c().localGet(xLocal);
            c().i32Const(0);
            c().i32LtS();
            c().i32And();
            c().i32Sub();
            c().localSet(qLocal);
        }

        if (!nonnegativeInput && adjustedRemainder) {
            // Recompute the remainder after the floor adjustment. It is small,
            // exact, and always in [0,n) for n>0. floor itself does not use it.
            c().localGet(xLocal);
            c().localGet(qLocal);
            c().i32Const(divisor);
            c().i32Mul();
            c().i32Sub();
            c().localSet(rLocal);
        }
        return xLocal;
    }

    bool integerDivFusionUser(const Op& user) const {
        if (user.name == "xyo.round" || user.name == "xyo.round.f")
            return true;
        return (user.name == "xyo.mathop" || user.name == "xyo.mathop.f") &&
               user.attrInt("op", -1) == 1;
    }

    bool integerDivisionFullyFused(const Op& op) const {
        Value integerInput;
        int32_t divisor = 0;
        if (op.operands.size() != 2 ||
            !integerNumericInput(op.operands[0], integerInput) ||
            !positiveI32Constant(op.operands[1], divisor))
            return false;
        const auto cached = fusedIntegerDivisions_.find(&op);
        if (cached != fusedIntegerDivisions_.end()) return cached->second;
        bool any = false;
        bool allFused = true;
        source_.forEachOp([&](Op& user) {
            for (const Value& operand : user.operands) {
                if (operand.op != &op) continue;
                any = true;
                if (!integerDivFusionUser(user)) allFused = false;
            }
        });
        const bool fused = any && allFused;
        fusedIntegerDivisions_[&op] = fused;
        return fused;
    }

    bool deadFusedDivisionInputConversion(const Op& op) const {
        if (op.name != "xyo.from_int" && op.name != "xyo.to_num" &&
            op.name != "xyo.to_num.d")
            return false;
        bool any = false;
        bool allDivisionInputs = true;
        source_.forEachOp([&](Op& user) {
            for (const Value& operand : user.operands) {
                if (operand.op != &op) continue;
                any = true;
                if (user.name != "xyo.div.f" ||
                    !integerDivisionFullyFused(user))
                    allDivisionInputs = false;
            }
        });
        return any && allDivisionInputs;
    }

    // Exactness note: the input is already a proven i32, so i/n is a small
    // rational. Adjacent rounding boundaries are at least 1/(2n) apart while
    // binary64 division/addition error at |i|<=2^31 is below roughly
    // 5e-7/n. Floating rounding therefore cannot move the value across a
    // floor/round boundary, and exact integer arithmetic agrees bit-for-bit.
    bool emitIntegerDivFloorOrRound(const Op& op, bool round) {
        if (op.operands.empty()) return false;
        Value integerInput;
        int32_t divisor = 0;
        if (!matchIntegerDivConstant(op.operands[0], integerInput, divisor))
            return false;
        const uint32_t q = nextLocal(wasm::ValType::I32);
        const uint32_t r = nextLocal(wasm::ValType::I32);
        int64_t inputLo = 0, inputHi = -1;
        const bool nonnegativeInput =
            intValueRange(integerInput, inputLo, inputHi) && inputLo >= 0;
        const uint32_t x = emitFloorDivPartsI32(
            integerInput, divisor, q, r, round, nonnegativeInput,
            nonnegativeInput ? inputHi : -1);
        c().localGet(q);
        if (round) {
            // round(i/n)=floor(i/n+1/2)=q+[2r>=n].  Avoid overflow by
            // comparing r with ceil(n/2) instead of doubling it.
            c().localGet(r);
            c().i32Const((divisor + 1) / 2);
            c().i32GeU();
            c().i32Add();
            c().f64ConvertI32S();
            // JS Math.round keeps -0 for quotients in [-0.5, 0). The integer
            // result is otherwise sign-correct because n>0. The dividend has
            // the same sign as the quotient (including the zero case), which
            // also lets the original floating division be eliminated when it
            // has no non-fused use.
            if (!nonnegativeInput) {
                c().localGet(x);
                c().f64ConvertI32S();
                c().f64Copysign();
            }
        } else {
            c().f64ConvertI32S();
        }
        return true;
    }

    // ES Math.round。xyo_round/jsRound と同じ境界処理。
    void emitRoundF64() {
        const uint32_t x = nextLocal(wasm::ValType::F64);
        const uint32_t base = nextLocal(wasm::ValType::F64);
        const uint32_t rounded = nextLocal(wasm::ValType::F64);
        c().localSet(x);

        // floor(x+0.5) is not exact just below +0.5 because the addition
        // itself rounds. Decompose instead: the fraction of floor(x) decides
        // the upward tie, then a zero result keeps the input sign (-0,
        // negative values in [-0.5, 0) and -0.5 itself). NaN/Inf flow through
        // floor unchanged; at |x|>=2^52 the fractional part is zero.
        c().localGet(x);
        c().f64Floor();
        c().localSet(base);
        c().localGet(base);
        c().f64Const(1.0);
        c().f64Add();
        c().localGet(base);
        c().localGet(x);
        c().localGet(base);
        c().f64Sub();
        c().f64Const(0.5);
        c().f64Ge();
        c().select();
        c().localSet(rounded);
        c().f64Const(0.0);
        c().localGet(x);
        c().f64Copysign();
        c().localGet(rounded);
        c().localGet(rounded);
        c().f64Const(0.0);
        c().f64Eq();
        c().select();
    }

    // Leave Value::isNumber(bitsLocal) on the wasm stack.
    void emitIsNumberBits(uint32_t bitsLocal) {
        c().localGet(bitsLocal);
        c().i64Const(static_cast<int64_t>(val::kNan));
        c().i64LeS();
    }

    // cast::numericCompareOperand の runtime 判定。cmp.guarded では paired
    // numeric operand が先に評価済みなので、heap string の numState は
    // 通常すでに host parser か direct cache read で確定している。未確定
    // (state 0) や lexical zero (state 3) は false で exact host compare へ
    // 落とす。boolean は Scratch compare では 0/1 の numeric operand。
    void emitNumericCompareOperandPossible(uint32_t bitsLocal) {
        ensureStringCacheLocals();
        if (!cmpOperandLocal_)
            cmpOperandLocal_ = nextLocal(wasm::ValType::I32);
        emitIsNumberBits(bitsLocal);
        // numericCompareOperand accepts numbers only when the original tagged
        // value is not NaN. The paired f64 shadow may already have healed a
        // canonical NaN to Scratch arithmetic's zero, so test the original
        // bits here rather than relying on that shadow.
        c().localGet(bitsLocal);
        c().f64ReinterpretI64();
        c().localGet(bitsLocal);
        c().f64ReinterpretI64();
        c().f64Eq();
        c().i32And();
        c().localSet(cmpOperandLocal_);
        c().localGet(bitsLocal);
        c().i64Const(static_cast<int64_t>(val::kTrue));
        c().i64Eq();
        c().localGet(bitsLocal);
        c().i64Const(static_cast<int64_t>(val::kFalse));
        c().i64Eq();
        c().i32Or();
        c().localGet(cmpOperandLocal_);
        c().i32Or();
        c().localSet(cmpOperandLocal_);

        c().localGet(bitsLocal);
        c().i64Const(48);
        c().i64ShrU();
        c().i64Const(0x7FF9);
        c().i64Eq();
        c().if_();
        c().localGet(bitsLocal);
        c().i64Const(static_cast<int64_t>(val::kPtrMask));
        c().i64And();
        c().i32WrapI64();
        c().localSet(strPtrLocal_);
        c().localGet(strPtrLocal_);
        c().i32Load(2, uint32_t(offsetof(SStr, numState)));
        c().localSet(strStateLocal_);
        c().localGet(strStateLocal_);
        c().i32Const(1);
        c().i32Eq();
        c().localGet(strStateLocal_);
        c().i32Const(4);
        c().i32Eq();
        c().i32Or();
        c().localGet(cmpOperandLocal_);
        c().i32Or();
        c().localSet(cmpOperandLocal_);
        c().end();
        c().localGet(cmpOperandLocal_);
    }

    // Runtime haystack + short constant ASCII needle. Use the immutable
    // string's already materialized UTF-16 body (append/rope snapshots publish
    // it after the first host access) and scan eight candidate positions per
    // SIMD iteration. Any representation or Unicode case-fold complication
    // falls back to the exact host comparator.
    bool emitConstNeedleContainsFast(const Op& op) {
        if (op.operands.size() < 2) return false;
        uint64_t constantBits = 0;
        if (!constBits(op.operands[1], &constantBits)) return false;
        const xyo::Value constant{constantBits};
        if (!constant.isString()) return false;
        const SStr* needleStr = constant.asStrPtr();
        if (!needleStr) {
            // A null SStr pointer is Scratch's empty string; contains(x, "")
            // is always true before any coercion can matter.
            c().i32Const(1);
            return true;
        }
        if (needleStr->len == 0) {
            c().i32Const(1);
            return true;
        }
        if (needleStr->len > 3) return false;
        const uint32_t needleLen = needleStr->len;
        int32_t needleUnits[3] = {};
        bool foldNeedle[3] = {};
        for (uint32_t i = 0; i < needleLen; ++i) {
            const char16_t unit = needleStr->unitAt(i);
            if (unit >= 128) return false;
            int32_t ch = static_cast<int32_t>(unit);
            if (ch >= 'A' && ch <= 'Z') ch += 32;
            foldNeedle[i] = ch >= 'a' && ch <= 'z';
            needleUnits[i] = ch;
        }

        constexpr uint32_t kStrFlagsOffset = 28;
        constexpr uint32_t kStrBodyPtrOffset = 40;
        constexpr uint32_t kStrInlineBodyOffset = 48;
        constexpr uint32_t kCompositeMask =
            SStr::kConsFlag | SStr::kAppendFlag | SStr::kLatin1Flag;
        const uint32_t hayBits = nextLocal(wasm::ValType::I64);
        const uint32_t needleBits = nextLocal(wasm::ValType::I64);
        const uint32_t ptr = nextLocal(wasm::ValType::I32);
        const uint32_t length = nextLocal(wasm::ValType::I32);
        const uint32_t flags = nextLocal(wasm::ValType::I32);
        const uint32_t dataPtr = nextLocal(wasm::ValType::I32);
        const uint32_t cached = nextLocal(wasm::ValType::I32);
        const uint32_t direct = nextLocal(wasm::ValType::I32);
        const uint32_t valid = nextLocal(wasm::ValType::I32);
        const uint32_t index = nextLocal(wasm::ValType::I32);
        const uint32_t end = nextLocal(wasm::ValType::I32);
        const uint32_t vectorEnd = nextLocal(wasm::ValType::I32);
        const uint32_t unit = nextLocal(wasm::ValType::I32);
        const uint32_t mask = nextLocal(wasm::ValType::I32);
        const uint32_t result = nextLocal(wasm::ValType::I32);
        emitTagged(op.operands[0]);
        c().localSet(hayBits);
        emitTagged(op.operands[1]);
        c().localSet(needleBits);

        auto hostContains = [&] {
            storeScratchBits(0, hayBits);
            storeScratchBits(1, needleBits);
            hostCall(20, 0);
            loadScratchF64();
            c().f64Const(0.0);
            c().f64Ne();
            c().localSet(result);
        };
        auto loadUnitAt = [&](uint32_t position, int32_t add = 0) {
            c().localGet(dataPtr);
            c().localGet(position);
            if (add) {
                c().i32Const(add);
                c().i32Add();
            }
            c().i32Const(1);
            c().i32Shl();
            c().i32Add();
            c().i32Load16U(1, 0);
        };
        auto scalarMatchAt = [&](int32_t add, int32_t needle, bool fold) {
            loadUnitAt(index, add);
            if (fold) {
                c().i32Const(32);
                c().i32Or();
            }
            c().i32Const(needle);
            c().i32Eq();
        };
        auto simdMatchLanes = [&](int32_t add, int32_t needle, bool fold) {
            c().localGet(dataPtr);
            c().localGet(index);
            if (add) {
                c().i32Const(add);
                c().i32Add();
            }
            c().i32Const(1);
            c().i32Shl();
            c().i32Add();
            c().v128Load(0, 0);
            if (fold) {
                c().i32Const(32);
                c().i16x8Splat();
                c().v128Or();
            }
            c().i32Const(needle);
            c().i16x8Splat();
            c().i16x8Eq();
        };

        c().i32Const(0);
        c().localSet(result);
        c().i32Const(0);
        c().localSet(direct);

        // Resolve a contiguous UTF-16 view without materializing it. Flat
        // strings use the inline body; immutable append/rope/Latin-1 values
        // may already have a published materialized body pointer.
        c().localGet(hayBits);
        c().i64Const(48);
        c().i64ShrU();
        c().i64Const(0x7FF9);
        c().i64Eq();
        c().if_();
        c().localGet(hayBits);
        c().i64Const(static_cast<int64_t>(val::kPtrMask));
        c().i64And();
        c().i32WrapI64();
        c().localSet(ptr);
        c().localGet(ptr);
        c().i32Load(2, 0);
        c().localSet(length);
        c().localGet(ptr);
        c().i32Load(2, kStrFlagsOffset);
        c().localSet(flags);
        c().localGet(flags);
        c().i32Const(static_cast<int32_t>(kCompositeMask));
        c().i32And();
        c().i32Eqz();
        c().if_();
        c().localGet(ptr);
        c().i32Const(static_cast<int32_t>(kStrInlineBodyOffset));
        c().i32Add();
        c().localSet(dataPtr);
        c().i32Const(1);
        c().localSet(direct);
        c().else_();
        c().localGet(ptr);
        c().i32Load(2, kStrBodyPtrOffset);
        c().localSet(cached);
        c().localGet(cached);
        c().if_();
        c().localGet(cached);
        c().localSet(dataPtr);
        c().i32Const(1);
        c().localSet(direct);
        c().end();
        c().end();
        c().end();

        c().localGet(direct);
        c().if_();
        // ASCII classification is cached in SStr flags for the hot append/rope
        // strings. Uncached strings get one conservative validation pass.
        c().localGet(flags);
        c().i32Const(static_cast<int32_t>(SStr::kAsciiKnown));
        c().i32And();
        c().if_();
        c().localGet(flags);
        c().i32Const(static_cast<int32_t>(SStr::kAsciiValue));
        c().i32And();
        c().localSet(valid);
        c().else_();
        c().i32Const(1);
        c().localSet(valid);
        c().i32Const(0);
        c().localSet(index);
        c().block();
        c().loop();
        c().localGet(index);
        c().localGet(length);
        c().i32GeU();
        c().brIf(1);
        loadUnitAt(index);
        c().localSet(unit);
        c().localGet(valid);
        c().localGet(unit);
        c().i32Const(128);
        c().i32LtU();
        c().i32And();
        c().localSet(valid);
        c().localGet(index);
        c().i32Const(1);
        c().i32Add();
        c().localSet(index);
        c().br(0);
        c().end();
        c().end();
        c().end();

        c().localGet(valid);
        c().if_();
        c().localGet(length);
        c().i32Const(static_cast<int32_t>(needleLen));
        c().i32GeU();
        c().if_();
        c().i32Const(0);
        c().localSet(index);
        // vectorEnd is the first start index where an 8-lane group would read
        // beyond the last UTF-16 unit needed by the shifted needle vectors.
        c().localGet(length);
        c().i32Const(static_cast<int32_t>(needleLen + 6));
        c().i32Sub();
        c().localSet(vectorEnd);

        c().block();
        c().loop();
        c().localGet(index);
        c().localGet(vectorEnd);
        c().i32GeS();
        c().brIf(1);
        simdMatchLanes(0, needleUnits[0], foldNeedle[0]);
        for (uint32_t lane = 1; lane < needleLen; ++lane) {
            simdMatchLanes(static_cast<int32_t>(lane), needleUnits[lane],
                           foldNeedle[lane]);
            c().v128And();
        }
        c().i16x8Bitmask();
        c().localSet(mask);
        c().localGet(mask);
        c().if_();
        c().i32Const(1);
        c().localSet(result);
        c().br(2);
        c().end();
        c().localGet(index);
        c().i32Const(8);
        c().i32Add();
        c().localSet(index);
        c().br(0);
        c().end();
        c().end();

        // Scalar tail. `index` continues exactly where vector scanning stopped.
        c().localGet(length);
        c().i32Const(static_cast<int32_t>(needleLen));
        c().i32Sub();
        c().i32Const(1);
        c().i32Add();
        c().localSet(end);
        c().block();
        c().loop();
        c().localGet(index);
        c().localGet(end);
        c().i32GeS();
        c().brIf(1);
        scalarMatchAt(0, needleUnits[0], foldNeedle[0]);
        for (uint32_t lane = 1; lane < needleLen; ++lane) {
            scalarMatchAt(static_cast<int32_t>(lane), needleUnits[lane],
                          foldNeedle[lane]);
            c().i32And();
        }
        c().if_();
        c().i32Const(1);
        c().localSet(result);
        c().br(2);
        c().end();
        c().localGet(index);
        c().i32Const(1);
        c().i32Add();
        c().localSet(index);
        c().br(0);
        c().end();
        c().end();
        c().end();
        c().else_();
        hostContains();
        c().end();
        c().else_();
        hostContains();
        c().end();
        c().localGet(result);
        return true;
    }

    // contains(<small constant ASCII set>, <dynamic one-character string>) is
    // a lexer hot path. Use two 64-bit ASCII masks instead of crossing into
    // the host for every character class test. Non-ASCII/composite/long
    // needles and non-string coercions keep the exact host implementation.
    bool emitConstAsciiContainsFast(const Op& op) {
        if (op.operands.size() < 2) return false;
        uint64_t constantBits = 0;
        if (!constBits(op.operands[0], &constantBits)) return false;
        const xyo::Value constant{constantBits};
        if (!constant.isString()) return false;
        const SStr* str = constant.asStrPtr();
        if (!str) return false;
        uint64_t maskLo = 0, maskHi = 0;
        for (uint32_t i = 0; i < str->len; ++i) {
            const char16_t unit = str->unitAt(i);
            if (unit >= 128) return false;
            uint32_t ch = unit;
            if (ch >= 'A' && ch <= 'Z') ch += 32;
            if (ch < 64) maskLo |= 1ull << ch;
            else maskHi |= 1ull << (ch - 64);
        }

        constexpr uint32_t kStrFlagsOffset = 28;
        constexpr uint32_t kStrBodyOffset = 48;
        constexpr uint32_t kCompositeMask =
            SStr::kConsFlag | SStr::kAppendFlag | SStr::kLatin1Flag;
        const uint32_t hayBits = nextLocal(wasm::ValType::I64);
        const uint32_t needleBits = nextLocal(wasm::ValType::I64);
        const uint32_t ptr = nextLocal(wasm::ValType::I32);
        const uint32_t length = nextLocal(wasm::ValType::I32);
        const uint32_t flags = nextLocal(wasm::ValType::I32);
        const uint32_t unit = nextLocal(wasm::ValType::I32);
        const uint32_t high = nextLocal(wasm::ValType::I32);
        const uint32_t result = nextLocal(wasm::ValType::I32);
        emitTagged(op.operands[0]);
        c().localSet(hayBits);
        emitTagged(op.operands[1]);
        c().localSet(needleBits);

        auto hostContains = [&] {
            storeScratchBits(0, hayBits);
            storeScratchBits(1, needleBits);
            hostCall(20, 0);
            loadScratchF64();
            c().f64Const(0.0);
            c().f64Ne();
            c().localSet(result);
        };

        c().i32Const(0);
        c().localSet(result);
        c().localGet(needleBits);
        c().i64Const(static_cast<int64_t>(val::kEmptyStr));
        c().i64Eq();
        c().if_();
        c().i32Const(1);
        c().localSet(result);
        c().else_();
        c().localGet(needleBits);
        c().i64Const(48);
        c().i64ShrU();
        c().i64Const(0x7FF9);
        c().i64Eq();
        c().if_();
        c().localGet(needleBits);
        c().i64Const(static_cast<int64_t>(val::kPtrMask));
        c().i64And();
        c().i32WrapI64();
        c().localSet(ptr);
        c().localGet(ptr);
        c().i32Load(2, 0);
        c().localSet(length);
        c().localGet(ptr);
        c().i32Load(2, kStrFlagsOffset);
        c().localSet(flags);
        c().localGet(flags);
        c().i32Const(static_cast<int32_t>(kCompositeMask));
        c().i32And();
        c().i32Eqz();
        c().if_();
        c().localGet(length);
        c().i32Const(1);
        c().i32Eq();
        c().if_();
        c().localGet(ptr);
        c().i32Load16U(1, kStrBodyOffset);
        c().localSet(unit);
        c().localGet(unit);
        c().i32Const(128);
        c().i32LtU();
        c().if_();
        c().localGet(unit);
        c().i32Const('A');
        c().i32GeU();
        c().localGet(unit);
        c().i32Const('Z');
        c().i32LeU();
        c().i32And();
        c().if_();
        c().localGet(unit);
        c().i32Const(32);
        c().i32Add();
        c().localSet(unit);
        c().end();
        c().localGet(unit);
        c().i32Const(64);
        c().i32GeU();
        c().localSet(high);
        // mask = high ? maskHi : maskLo; shift = high ? unit-64 : unit.
        c().i64Const(static_cast<int64_t>(maskHi));
        c().i64Const(static_cast<int64_t>(maskLo));
        c().localGet(high);
        c().select();
        c().i64Const(1);
        c().localGet(unit);
        c().i32Const(64);
        c().i32Sub();
        c().localGet(unit);
        c().localGet(high);
        c().select();
        c().i64ExtendI32U();
        c().i64Shl();
        c().i64And();
        c().i64Eqz();
        c().i32Eqz();
        c().localSet(result);
        c().else_();
        hostContains();
        c().end();
        c().else_();
        hostContains();
        c().end();
        c().else_();
        hostContains();
        c().end();
        c().else_();
        hostContains();
        c().end();
        c().end();
        c().localGet(result);
        return true;
    }

    // Direct equality against a nonnumeric one-character constant. Dispatcher
    // chains often store one letter in a variable; without this flat-string
    // fast path every arm crosses into the host comparator. Composite strings
    // and coercible non-strings keep the exact host comparison.
    bool emitSingleCharEqFast(const Op& op, uint32_t leftBits,
                              uint32_t rightBits) {
        auto oneChar = [&](const Value& v, int32_t* ch) -> bool {
            uint64_t bits = 0;
            if (!constBits(v, &bits)) return false;
            const xyo::Value constant{bits};
            if (!constant.isString()) return false;
            const SStr* str = constant.asStrPtr();
            if (!str || str->len != 1) return false;
            *ch = static_cast<int32_t>(str->unitAt(0));
            return true;
        };
        int32_t punctuation = 0;
        int constantSide = -1;
        for (int side = 0; side < 2; ++side) {
            int32_t ch = 0;
            if (!oneChar(op.operands[side], &ch)) continue;
            if (ch >= 128) continue;
            uint64_t constantBits = 0;
            if (!constBits(op.operands[side], &constantBits)) continue;
            double numeric = 0.0;
            if (cast::numericCompareOperand(
                    xyo::Value{constantBits}, numeric))
                continue;
            punctuation = ch;
            constantSide = side;
            break;
        }
        if (constantSide < 0) return false;

        constexpr uint32_t kStrFlagsOffset = 28;
        constexpr uint32_t kStrBodyOffset = 48;
        constexpr uint32_t kCompositeMask =
            SStr::kConsFlag | SStr::kAppendFlag | SStr::kLatin1Flag;
        const uint32_t otherBits =
            constantSide == 0 ? rightBits : leftBits;
        const uint32_t ptr = nextLocal(wasm::ValType::I32);
        const uint32_t length = nextLocal(wasm::ValType::I32);
        const uint32_t flags = nextLocal(wasm::ValType::I32);
        const uint32_t unit = nextLocal(wasm::ValType::I32);
        const uint32_t result = nextLocal(wasm::ValType::I32);

        auto hostCompare = [&] {
            storeScratchBits(0, leftBits);
            storeScratchBits(1, rightBits);
            hostCall(17, 2);
            loadScratchF64();
            c().f64Const(0.0);
            c().f64Ne();
            c().localSet(result);
        };

        c().localGet(otherBits);
        c().i64Const(48);
        c().i64ShrU();
        c().i64Const(0x7FF9);
        c().i64Eq();
        c().if_();
        c().localGet(otherBits);
        c().i64Const(static_cast<int64_t>(val::kPtrMask));
        c().i64And();
        c().i32WrapI64();
        c().localSet(ptr);
        c().localGet(ptr);
        c().i32Load(2, 0);
        c().localSet(length);
        c().localGet(ptr);
        c().i32Load(2, kStrFlagsOffset);
        c().localSet(flags);
        c().localGet(flags);
        c().i32Const(static_cast<int32_t>(kCompositeMask));
        c().i32And();
        c().i32Eqz();
        c().if_();
        c().localGet(length);
        c().i32Const(1);
        c().i32Eq();
        c().if_();
        c().localGet(ptr);
        c().i32Load16U(1, kStrBodyOffset);
        c().localSet(unit);
        c().localGet(unit);
        c().i32Const(128);
        c().i32LtU();
        c().if_();
        c().localGet(unit);
        c().i32Const('A');
        c().i32GeU();
        c().localGet(unit);
        c().i32Const('Z');
        c().i32LeU();
        c().i32And();
        c().if_();
        c().localGet(unit);
        c().i32Const(32);
        c().i32Add();
        c().localSet(unit);
        c().end();
        c().localGet(unit);
        c().i32Const(punctuation >= 'A' && punctuation <= 'Z'
            ? punctuation + 32 : punctuation);
        c().i32Eq();
        c().localSet(result);
        c().else_();
        hostCompare();
        c().end();
        c().else_();
        c().i32Const(0);
        c().localSet(result);
        c().end();
        c().else_();
        hostCompare();
        c().end();
        c().else_();
        hostCompare();
        c().end();
        c().localGet(result);
        return true;
    }

    void emitCompare(const Op& op) {
        int32_t mode = 0;
        if (op.name == "xyo.gt") mode = 1;
        else if (op.name == "xyo.eq") mode = 2;
        if (op.operands.size() < 2) {
            fail(op, "comparison needs two operands");
            c().i32Const(0);
            return;
        }
        if (mode == 2 && fusedLetterEq_.count(&op)) {
            for (int side = 0; side < 2; ++side) {
                const Value& letterResult = op.operands[side];
                const Value& constant = op.operands[1 - side];
                int32_t ch = 0;
                if (!letterResult.op || !oneCharConstant(constant, &ch) ||
                    ch < 0 || ch >= 128)
                    continue;
                emitLetterEqFast(letterResult.op->operands[0],
                                 letterResult.op->operands[1], ch, constant);
                return;
            }
        }
        const uint32_t leftBits = nextLocal(wasm::ValType::I64);
        const uint32_t rightBits = nextLocal(wasm::ValType::I64);
        const uint32_t leftNum = nextLocal(wasm::ValType::F64);
        const uint32_t rightNum = nextLocal(wasm::ValType::F64);
        const uint32_t possible = nextLocal(wasm::ValType::I32);
        const uint32_t result = nextLocal(wasm::ValType::I32);
        emitTagged(op.operands[0]);
        c().localSet(leftBits);
        emitTagged(op.operands[1]);
        c().localSet(rightBits);
        if (mode == 2 && emitSingleCharEqFast(op, leftBits, rightBits))
            return;

        // Scratch literal shadows are often strings such as "2". They are
        // not numeric NaN-box bits, but Cast.compare still treats a numeric
        // string as a numeric operand. Classifying that immutable constant at
        // compile time keeps the overwhelmingly common `x < 2` recursive
        // procedure out of the host compare helper.
        double leftConst = 0.0, rightConst = 0.0;
        bool leftKnownNumeric = false, rightKnownNumeric = false;
        uint64_t bits = 0;
        if (constBits(op.operands[0], &bits))
            leftKnownNumeric =
                cast::numericCompareOperand(xyo::Value{bits}, leftConst);
        if (constBits(op.operands[1], &bits))
            rightKnownNumeric =
                cast::numericCompareOperand(xyo::Value{bits}, rightConst);

        if (leftKnownNumeric) c().f64Const(leftConst);
        else {
            c().localGet(leftBits);
            c().f64ReinterpretI64();
        }
        c().localSet(leftNum);
        if (rightKnownNumeric) c().f64Const(rightConst);
        else {
            c().localGet(rightBits);
            c().f64ReinterpretI64();
        }
        c().localSet(rightNum);

        bool havePossible = false;
        const auto andPossible = [&](const auto& emit) {
            emit();
            if (havePossible) c().i32And();
            havePossible = true;
        };
        if (!leftKnownNumeric)
            andPossible([&] { emitIsNumberBits(leftBits); });
        if (!rightKnownNumeric)
            andPossible([&] { emitIsNumberBits(rightBits); });
        // compareLessThan fast path rejects NaN on the right, greaterThan on
        // the left, and equality on both. NaN inputs use the exact string/
        // coercion host path instead of wasm's always-false f64 comparison.
        if ((mode == 0 || mode == 2) && !rightKnownNumeric) {
            andPossible([&] {
                c().localGet(rightNum);
                c().localGet(rightNum);
                c().f64Eq();
            });
        }
        if ((mode == 1 || mode == 2) && !leftKnownNumeric) {
            andPossible([&] {
                c().localGet(leftNum);
                c().localGet(leftNum);
                c().f64Eq();
            });
        }
        if (!havePossible) c().i32Const(1);
        c().localSet(possible);

        c().localGet(possible);
        c().if_();
        c().localGet(leftNum);
        c().localGet(rightNum);
        if (mode == 0) c().f64Lt();
        else if (mode == 1) c().f64Gt();
        else c().f64Eq();
        c().localSet(result);
        c().else_();
        storeScratchBits(0, leftBits);
        storeScratchBits(1, rightBits);
        hostCall(17, mode);
        loadScratchF64();
        c().f64Const(0.0);
        c().f64Ne();
        c().localSet(result);
        c().end();
        c().localGet(result);
    }

    void emitExactComparePred(const Op& op, int64_t pred) {
        // env.h compare mode は lt/gt/eq の3種。le/ge/ne は純粋な host
        // compare の合成で落とす（間違った字句比較を WASM 側で複製しない）。
        auto one = [&](int32_t mode) {
            emitTaggedBinaryHost(op, 17, mode, true);
            c().f64Const(0.0);
            c().f64Ne();
        };
        switch (pred) {
        case 0: one(0); return;
        case 1: one(1); return;
        case 4: one(2); return;
        case 2: {
            const uint32_t lt = nextLocal(wasm::ValType::I32);
            one(0);
            c().localSet(lt);
            one(2);
            c().localGet(lt);
            c().i32Or();
            return;
        }
        case 3: {
            const uint32_t gt = nextLocal(wasm::ValType::I32);
            one(1);
            c().localSet(gt);
            one(2);
            c().localGet(gt);
            c().i32Or();
            return;
        }
        case 5:
            one(2);
            c().i32Eqz();
            return;
        default:
            fail(op, "bad comparison predicate");
            c().i32Const(0);
            return;
        }
    }

    // Compare already-evaluated tagged operands through the exact host path.
    // Used by cmp.guarded slow paths so SSA operands are never re-evaluated.
    void emitStoredComparePred(const Op& op, int64_t pred,
                               uint32_t leftBits, uint32_t rightBits) {
        auto one = [&](int32_t mode) {
            storeScratchBits(0, leftBits);
            storeScratchBits(1, rightBits);
            hostCall(17, mode);
            loadScratchF64();
            c().f64Const(0.0);
            c().f64Ne();
        };
        switch (pred) {
        case 0: one(0); return;
        case 1: one(1); return;
        case 4: one(2); return;
        case 2: {
            const uint32_t lt = nextLocal(wasm::ValType::I32);
            one(0);
            c().localSet(lt);
            one(2);
            c().localGet(lt);
            c().i32Or();
            return;
        }
        case 3: {
            const uint32_t gt = nextLocal(wasm::ValType::I32);
            one(1);
            c().localSet(gt);
            one(2);
            c().localGet(gt);
            c().i32Or();
            return;
        }
        case 5:
            one(2);
            c().i32Eqz();
            return;
        default:
            fail(op, "bad comparison predicate");
            c().i32Const(0);
            return;
        }
    }

    // Emit letterof with the same flat-string/ASCII-cache fast path as the
    // x86 MLIR lowering. Non-flat strings and nonnumeric Scratch indices use
    // the exact generic host effect path.
    void emitNowF64() {
        static const bool cacheEnabled = [] {
            const char* env = std::getenv("XYO_WASM_CLOCK_CACHE");
            return !env || env[0] != '0';
        }();
        if (!cacheEnabled) {
            c().call(nowHelper_);
            return;
        }
        if (!clockOutLocal_) {
            clockOutLocal_ = nextLocal(wasm::ValType::F64);
            clockElapsedLocal_ = nextLocal(wasm::ValType::F64);
        }
        c().globalGet(clockRemainingGlobal_);
        c().if_();
        c().globalGet(clockRemainingGlobal_);
        c().i32Const(1);
        c().i32Sub();
        c().globalSet(clockRemainingGlobal_);
        c().globalGet(clockCachedGlobal_);
        c().localSet(clockOutLocal_);
        c().else_();
        c().call(nowHelper_);
        c().localSet(clockOutLocal_);

        // Adapt the batch to the wall-clock interval between fresh samples.
        // Tight loops quickly reach 1024 cached accesses/sample; once a sample
        // spans more than 1 ms the batch shrinks again, so slow scripts return
        // to exact reads instead of observing a frozen clock.
        c().globalGet(clockLastFreshGlobal_);
        c().f64Const(0.0);
        c().f64Ne();
        c().if_();
        c().localGet(clockOutLocal_);
        c().globalGet(clockLastFreshGlobal_);
        c().f64Sub();
        c().f64Const(86400000.0);
        c().f64Mul();
        c().localSet(clockElapsedLocal_);

        c().localGet(clockElapsedLocal_);
        c().f64Const(0.0);
        c().f64Eq();
        c().if_();
        c().globalGet(clockBatchGlobal_);
        c().i32Const(2);
        c().i32Mul();
        c().i32Const(1024);
        c().globalGet(clockBatchGlobal_);
        c().i32Const(2);
        c().i32Mul();
        c().i32Const(1024);
        c().i32LtS();
        c().select();
        c().globalSet(clockBatchGlobal_);
        c().else_();
        c().localGet(clockElapsedLocal_);
        c().f64Const(1.0);
        c().f64Gt();
        c().if_();
        c().globalGet(clockBatchGlobal_);
        c().f64ConvertI32S();
        c().localGet(clockElapsedLocal_);
        c().f64Div();
        c().f64Trunc();
        c().i32TruncF64S();
        c().i32Const(1);
        c().globalGet(clockBatchGlobal_);
        c().f64ConvertI32S();
        c().localGet(clockElapsedLocal_);
        c().f64Div();
        c().f64Trunc();
        c().i32TruncF64S();
        c().i32Const(1);
        c().i32GtS();
        c().select();
        c().globalSet(clockBatchGlobal_);
        c().else_();
        c().localGet(clockElapsedLocal_);
        c().f64Const(0.0);
        c().f64Lt();
        c().if_();
        c().i32Const(1);
        c().globalSet(clockBatchGlobal_);
        c().end();
        c().end();
        c().end();
        c().end();

        c().localGet(clockOutLocal_);
        c().globalSet(clockLastFreshGlobal_);
        c().localGet(clockOutLocal_);
        c().globalSet(clockCachedGlobal_);
        c().globalGet(clockBatchGlobal_);
        c().i32Const(1);
        c().i32Sub();
        c().globalSet(clockRemainingGlobal_);
        c().end();
        c().localGet(clockOutLocal_);
    }

    const Value* directI32Value(const Value& v) const {
        if (typeOf(v) == Type::i32()) return &v;
        if (!v.op || v.op->name != "xyo.from_int" ||
            v.op->operands.size() != 1)
            return nullptr;
        const Value& inner = v.op->operands[0];
        return typeOf(inner) == Type::i32() ? &inner : nullptr;
    }

    void boxI32IndexBits(uint32_t index, uint32_t bits) {
        // xyo.from_int never produces NaN, so the IEEE bits of the converted
        // integer are already exact tagged number bits.
        c().localGet(index);
        c().f64ConvertI32S();
        c().i64ReinterpretF64();
        c().localSet(bits);
    }

    void emitLetterOf(const Op& op) {
        constexpr uint32_t kStrFlagsOffset = 28;
        constexpr uint32_t kStrBodyPtrOffset = 40;
        constexpr uint32_t kStrInlineBodyOffset = 48;
        constexpr uint32_t kCompositeMask =
            SStr::kConsFlag | SStr::kAppendFlag | SStr::kLatin1Flag;
        const uint32_t indexBits = nextLocal(wasm::ValType::I64);
        const uint32_t stringBits = nextLocal(wasm::ValType::I64);
        const uint32_t ptr = nextLocal(wasm::ValType::I32);
        const uint32_t length = nextLocal(wasm::ValType::I32);
        const uint32_t dataPtr = nextLocal(wasm::ValType::I32);
        const uint32_t cachedBody = nextLocal(wasm::ValType::I32);
        const uint32_t unitIndex = nextLocal(wasm::ValType::I32);
        const uint32_t unit = nextLocal(wasm::ValType::I32);
        const uint32_t possible = nextLocal(wasm::ValType::I32);
        const uint32_t resultBits = nextLocal(wasm::ValType::I64);
        const uint32_t indexI32 = nextLocal(wasm::ValType::I32);
        const Value* directIndex = directI32Value(op.operands[0]);
        if (directIndex) {
            emitValue(*directIndex);
            c().localSet(indexI32);
        } else {
            emitTagged(op.operands[0]);
            c().localSet(indexBits);
        }
        emitTagged(op.operands[1]);
        c().localSet(stringBits);

        auto hostLetter = [&] {
            if (directIndex) boxI32IndexBits(indexI32, indexBits);
            storeScratchBits(0, indexBits);
            storeScratchBits(1, stringBits);
            hostCall(19);
            loadScratchI64();
            c().localSet(resultBits);
        };

        c().localGet(stringBits);
        c().i64Const(48);
        c().i64ShrU();
        c().i64Const(0x7FF9);
        c().i64Eq();
        c().if_();
        c().localGet(stringBits);
        c().i64Const(static_cast<int64_t>(val::kPtrMask));
        c().i64And();
        c().i32WrapI64();
        c().localSet(ptr);
        c().localGet(ptr);
        c().i32Load(2, 0);
        c().localSet(length);

        if (directIndex) c().i32Const(1);
        else emitIsNumberBits(indexBits);
        c().localSet(possible);
        c().localGet(ptr);
        c().i32Load(2, kStrFlagsOffset);
        c().i32Const(static_cast<int32_t>(kCompositeMask));
        c().i32And();
        c().i32Eqz();
        c().if_();
        c().localGet(ptr);
        c().i32Const(static_cast<int32_t>(kStrInlineBodyOffset));
        c().i32Add();
        c().localSet(dataPtr);
        c().else_();
        // Repeated letter access usually follows one exact host access. That
        // access materializes deep ropes, so reuse the published immutable
        // UTF-16 body instead of crossing into the host for every character.
        c().localGet(ptr);
        c().i32Load(2, kStrBodyPtrOffset);
        c().localSet(cachedBody);
        c().localGet(cachedBody);
        c().if_();
        c().localGet(cachedBody);
        c().localSet(dataPtr);
        c().else_();
        c().i32Const(0);
        c().localSet(possible);
        c().end();
        c().end();

        if (directIndex) {
            c().localGet(possible);
            c().localGet(indexI32);
            c().i32Const(1);
            c().i32GeS();
            c().i32And();
            c().localGet(indexI32);
            c().localGet(length);
            c().i32LeS();
            c().i32And();
            c().localSet(possible);
        } else {
            c().localGet(indexBits);
            c().f64ReinterpretI64();
            c().f64Const(1.0);
            c().f64Sub();
            c().localSet(numLocal_);
            c().localGet(possible);
            c().localGet(numLocal_);
            c().f64Const(0.0);
            c().f64Ge();
            c().i32And();
            c().localGet(numLocal_);
            c().localGet(length);
            c().f64ConvertI32U();
            c().f64Lt();
            c().i32And();
            c().localSet(possible);
        }

        c().localGet(possible);
        c().if_();
        if (directIndex) {
            c().localGet(indexI32);
            c().i32Const(1);
            c().i32Sub();
            c().localSet(unitIndex);
        } else {
            c().localGet(numLocal_);
            c().i32TruncF64U();
            c().localSet(unitIndex);
        }
        c().localGet(dataPtr);
        c().localGet(unitIndex);
        c().i32Const(1);
        c().i32Shl();
        c().i32Add();
        c().i32Load16U(1, 0);
        c().localSet(unit);
        c().localGet(unit);
        c().i32Const(128);
        c().i32LtU();
        c().if_();
        // Lazily cache the host's shared ASCII singleton table in a module
        // global; table entries are immutable for the instance lifetime.
        c().globalGet(asciiCacheGlobal_);
        c().i32Eqz();
        c().if_();
        c().call(asciiCacheHelper_);
        c().globalSet(asciiCacheGlobal_);
        c().end();
        c().globalGet(asciiCacheGlobal_);
        c().localGet(unit);
        c().i32Const(2);
        c().i32Shl();
        c().i32Add();
        c().i32Load(2, 0);
        c().i64ExtendI32U();
        c().i64Const(static_cast<int64_t>(val::kTagStr));
        c().i64Or();
        c().localSet(resultBits);
        c().else_();
        hostLetter();
        c().end();
        c().else_();
        hostLetter();
        c().end();
        c().else_();
        hostLetter();
        c().end();
        c().localGet(resultBits);
    }

    // Inline the hot contiguous-string case of letterof(idx, str) == ch.
    // wasm32 SStr layout is fixed by the target ABI; rare uncached rope,
    // non-ASCII Unicode, or nonnumeric-index cases use exact host operations.
    // Pointer dereferences stay inside the heap-string tag branch so non-string
    // bit patterns can never become speculative memory addresses.
    static bool asciiCompareConstant(int32_t ch) {
        return ch >= 0 && ch < 128;
    }

    void emitLetterEqFast(const Value& indexValue, const Value& stringValue,
                          int32_t ch, const Value& constantValue) {
        constexpr uint32_t kStrFlagsOffset = 28;
        constexpr uint32_t kStrBodyPtrOffset = 40;
        constexpr uint32_t kStrInlineBodyOffset = 48;
        constexpr uint32_t kCompositeMask =
            SStr::kConsFlag | SStr::kAppendFlag | SStr::kLatin1Flag;
        const uint32_t indexBits = nextLocal(wasm::ValType::I64);
        const uint32_t stringBits = nextLocal(wasm::ValType::I64);
        const uint32_t ptr = nextLocal(wasm::ValType::I32);
        const uint32_t length = nextLocal(wasm::ValType::I32);
        const uint32_t dataPtr = nextLocal(wasm::ValType::I32);
        const uint32_t cachedBody = nextLocal(wasm::ValType::I32);
        const uint32_t unitIndex = nextLocal(wasm::ValType::I32);
        const uint32_t unit = nextLocal(wasm::ValType::I32);
        const uint32_t letterBits = nextLocal(wasm::ValType::I64);
        const uint32_t constantBits = nextLocal(wasm::ValType::I64);
        const uint32_t possible = nextLocal(wasm::ValType::I32);
        const uint32_t result = nextLocal(wasm::ValType::I32);
        const uint32_t indexI32 = nextLocal(wasm::ValType::I32);
        const Value* directIndex = directI32Value(indexValue);
        if (directIndex) {
            emitValue(*directIndex);
            c().localSet(indexI32);
        } else {
            emitTagged(indexValue);
            c().localSet(indexBits);
        }
        emitTagged(stringValue);
        c().localSet(stringBits);

        // Rare edge cases recompute letterof and use the exact generic Scratch
        // string comparison. The typed letterEq helper is only an exact-unit
        // shortcut, so it is not sufficient for ASCII letter constants whose
        // Unicode-aware comparison may involve non-ASCII input characters.
        auto hostCompare = [&] {
            if (directIndex) boxI32IndexBits(indexI32, indexBits);
            storeScratchBits(0, indexBits);
            storeScratchBits(1, stringBits);
            hostCall(19);
            loadScratchI64();
            c().localSet(letterBits);
            emitTagged(constantValue);
            c().localSet(constantBits);
            storeScratchBits(0, letterBits);
            storeScratchBits(1, constantBits);
            hostCall(17, 2);
            loadScratchF64();
            c().f64Const(0.0);
            c().f64Ne();
            c().localSet(result);
        };

        c().localGet(stringBits);
        c().i64Const(48);
        c().i64ShrU();
        c().i64Const(0x7FF9);
        c().i64Eq();
        c().if_();
        // ptr = stringBits & 48-bit pointer mask. Flat strings use the inline
        // char16 body; immutable rope/append/Latin-1 values may already have a
        // published materialized UTF-16 body. Reusing that cache avoids a host
        // crossing on every repeated letter comparison without changing the
        // uncached slow path.
        c().localGet(stringBits);
        c().i64Const(static_cast<int64_t>(val::kPtrMask));
        c().i64And();
        c().i32WrapI64();
        c().localSet(ptr);
        c().localGet(ptr);
        c().i32Load(2, 0);
        c().localSet(length);

        if (directIndex) c().i32Const(1);
        else emitIsNumberBits(indexBits);
        c().localSet(possible);
        c().localGet(ptr);
        c().i32Load(2, kStrFlagsOffset);
        c().i32Const(static_cast<int32_t>(kCompositeMask));
        c().i32And();
        c().i32Eqz();
        c().if_();
        c().localGet(ptr);
        c().i32Const(static_cast<int32_t>(kStrInlineBodyOffset));
        c().i32Add();
        c().localSet(dataPtr);
        c().else_();
        c().localGet(ptr);
        c().i32Load(2, kStrBodyPtrOffset);
        c().localSet(cachedBody);
        c().localGet(cachedBody);
        c().if_();
        c().localGet(cachedBody);
        c().localSet(dataPtr);
        c().else_();
        c().i32Const(0);
        c().localSet(possible);
        c().end();
        c().end();

        // unit index = trunc((number(index)-1)) after the exact half-open
        // range check. NaN/negative/overflow indices all fail the range test.
        if (directIndex) {
            c().localGet(possible);
            c().localGet(indexI32);
            c().i32Const(1);
            c().i32GeS();
            c().i32And();
            c().localGet(indexI32);
            c().localGet(length);
            c().i32LeS();
            c().i32And();
            c().localSet(possible);
        } else {
            c().localGet(indexBits);
            c().f64ReinterpretI64();
            c().f64Const(1.0);
            c().f64Sub();
            c().localSet(numLocal_);
            c().localGet(possible);
            c().localGet(numLocal_);
            c().f64Const(0.0);
            c().f64Ge();
            c().i32And();
            c().localGet(numLocal_);
            c().localGet(length);
            c().f64ConvertI32U();
            c().f64Lt();
            c().i32And();
            c().localSet(possible);
        }

        c().localGet(possible);
        c().if_();
        if (directIndex) {
            c().localGet(indexI32);
            c().i32Const(1);
            c().i32Sub();
            c().localSet(unitIndex);
        } else {
            c().localGet(numLocal_);
            c().i32TruncF64U();
            c().localSet(unitIndex);
        }
        c().localGet(dataPtr);
        c().localGet(unitIndex);
        c().i32Const(1);
        c().i32Shl();
        c().i32Add();
        c().i32Load16U(1, 0);
        c().localSet(unit);
        c().localGet(unit);
        c().i32Const(128);
        c().i32LtU();
        c().if_();
        c().localGet(unit);
        c().i32Const('A');
        c().i32GeU();
        c().localGet(unit);
        c().i32Const('Z');
        c().i32LeU();
        c().i32And();
        c().if_();
        c().localGet(unit);
        c().i32Const(32);
        c().i32Add();
        c().localSet(unit);
        c().end();
        c().localGet(unit);
        c().i32Const(ch >= 'A' && ch <= 'Z' ? ch + 32 : ch);
        c().i32Eq();
        c().localSet(result);
        c().else_();
        hostCompare();
        c().end();
        c().else_();
        hostCompare();
        c().end();
        c().else_();
        hostCompare();
        c().end();
        c().localGet(result);
    }

    // cmp.guarded carries exact tagged operands plus proven-corresponding
    // f64 numeric shadows. Use the shadows when both tagged values are real
    // numeric Values and both shadows are ordered; otherwise keep the full
    // Scratch string/coercion comparison in the host fallback.
    void emitCmpGuarded(const Op& op) {
        if (op.operands.size() < 4) {
            fail(op, "cmp.guarded needs tagged and numeric operands");
            c().i32Const(0);
            return;
        }
        const int64_t pred = op.attrInt("pred", -1);
        if (pred < 0 || pred > 5) {
            fail(op, "bad cmp.guarded predicate");
            c().i32Const(0);
            return;
        }
        auto oneChar = [&](const Value& v, int32_t* ch) -> bool {
            uint64_t bits = 0;
            if (!constBits(v, &bits)) return false;
            const xyo::Value constant{bits};
            if (!constant.isString()) return false;
            const SStr* str = constant.asStrPtr();
            if (!str || str->len != 1) return false;
            *ch = static_cast<int32_t>(str->unitAt(0));
            return true;
        };
        if (pred == 4 && fusedLetterEq_.count(&op)) {
            bool emitted = false;
            for (int side = 0; side < 2 && !emitted; ++side) {
                const Value& letterResult = op.operands[side];
                const Value& constant = op.operands[1 - side];
                if (!letterResult.op ||
                    letterResult.op->name != "xyo.letterof" ||
                    letterResult.op->operands.size() != 2)
                    continue;
                int32_t ch = 0;
                if (!oneChar(constant, &ch) || !asciiCompareConstant(ch)) continue;
                emitLetterEqFast(letterResult.op->operands[0],
                                 letterResult.op->operands[1], ch, constant);
                emitted = true;
            }
            if (emitted) return;
        }
        const uint32_t leftBits = nextLocal(wasm::ValType::I64);
        const uint32_t rightBits = nextLocal(wasm::ValType::I64);
        const uint32_t leftNum = nextLocal(wasm::ValType::F64);
        const uint32_t rightNum = nextLocal(wasm::ValType::F64);
        const uint32_t possible = nextLocal(wasm::ValType::I32);
        const uint32_t result = nextLocal(wasm::ValType::I32);
        const bool lazyLeftBox = op.operands[0].op &&
            lazyNumericBoxes_.count(op.operands[0].op) != 0;
        const bool lazyRightBox = op.operands[1].op &&
            lazyNumericBoxes_.count(op.operands[1].op) != 0;
        if (!lazyLeftBox) {
            emitTagged(op.operands[0]);
            c().localSet(leftBits);
        }
        if (!lazyRightBox) {
            emitTagged(op.operands[1]);
            c().localSet(rightBits);
        }

        if (pred == 4 && !lazyLeftBox && !lazyRightBox &&
            emitSingleCharEqFast(op, leftBits, rightBits))
            return;

        emitNumber(op.operands[2]);
        c().localSet(leftNum);
        emitNumber(op.operands[3]);
        c().localSet(rightNum);

        const auto knownNumericCompareOperand = [&](const Value& v) {
            if (guaranteedNumericValue(v)) return true;
            uint64_t constantBits = 0;
            if (!constBits(v, &constantBits)) return false;
            double number = 0.0;
            return cast::numericCompareOperand(
                xyo::Value{constantBits}, number);
        };
        const bool leftKnownNumeric = lazyLeftBox ||
            knownNumericCompareOperand(op.operands[0]);
        const bool rightKnownNumeric = lazyRightBox ||
            knownNumericCompareOperand(op.operands[1]);
        bool havePossible = false;
        const auto andPossible = [&](const auto& emit) {
            emit();
            if (havePossible) c().i32And();
            havePossible = true;
        };
        if (!leftKnownNumeric)
            andPossible([&] { emitNumericCompareOperandPossible(leftBits); });
        if (!rightKnownNumeric)
            andPossible([&] { emitNumericCompareOperandPossible(rightBits); });
        andPossible([&] {
            c().localGet(leftNum);
            c().localGet(leftNum);
            c().f64Eq();
        });
        andPossible([&] {
            c().localGet(rightNum);
            c().localGet(rightNum);
            c().f64Eq();
        });
        if (!havePossible) c().i32Const(1);
        c().localSet(possible);

        c().localGet(possible);
        c().if_();
        c().localGet(leftNum);
        c().localGet(rightNum);
        switch (pred) {
        case 0: c().f64Lt(); break;
        case 1: c().f64Gt(); break;
        case 2: c().f64Le(); break;
        case 3: c().f64Ge(); break;
        case 4: c().f64Eq(); break;
        default: c().f64Ne(); break;
        }
        c().localSet(result);
        c().else_();
        if (lazyLeftBox) {
            emitNumber(op.operands[2]);
            canonicalBoxedFromF64();
            c().localSet(leftBits);
        }
        if (lazyRightBox) {
            emitNumber(op.operands[3]);
            canonicalBoxedFromF64();
            c().localSet(rightBits);
        }
        emitStoredComparePred(op, pred, leftBits, rightBits);
        c().localSet(result);
        c().end();
        c().localGet(result);
    }

    void emitCmpF(const Op& op) {
        if (op.operands.size() < 2) {
            fail(op, "cmp.f needs two operands");
            c().i32Const(0);
            return;
        }
        emitNumber(op.operands[0]);
        emitNumber(op.operands[1]);
        switch (op.attrInt("pred", -1)) {
        case 0: c().f64Lt(); break;
        case 1: c().f64Gt(); break;
        case 2: c().f64Le(); break;
        case 3: c().f64Ge(); break;
        case 4: c().f64Eq(); break;
        case 5: c().f64Ne(); break;
        default:
            fail(op, "bad cmp.f predicate");
            c().drop();
            c().drop();
            c().i32Const(0);
            break;
        }
    }


    void emitCmpI(const Op& op) {
        if (op.operands.size() < 2 ||
            typeOf(op.operands[0]) != Type::i32() ||
            typeOf(op.operands[1]) != Type::i32()) {
            fail(op, "cmp.i currently supports i32 operands");
            c().i32Const(0);
            return;
        }
        emitValue(op.operands[0]);
        emitValue(op.operands[1]);
        switch (op.attrInt("pred", -1)) {
        case 0: c().i32LtS(); break;
        case 1: c().i32GtS(); break;
        case 2: c().i32LeS(); break;
        case 3: c().i32GeS(); break;
        case 4: c().i32Eq(); break;
        case 5: c().i32Ne(); break;
        // 6 is unsigned <=. The integer-promotion pass uses it for compact
        // [0, 2^20] box-range checks; negative signed values become large
        // unsigned values and naturally fail, matching the x86 lowering.
        case 6: c().i32LeU(); break;
        default:
            fail(op, "bad cmp.i predicate");
            c().drop();
            c().drop();
            c().i32Const(0);
            break;
        }
    }

    void emitIntArithmetic(const Op& op) {
        if (op.operands.size() < 2 ||
            typeOf(op.operands[0]) != Type::i32() ||
            typeOf(op.operands[1]) != Type::i32()) {
            fail(op, "integer arithmetic currently supports i32 operands");
            c().i32Const(0);
            return;
        }
        emitValue(op.operands[0]);
        emitValue(op.operands[1]);
        if (op.name == "xyo.add.i") c().i32Add();
        else if (op.name == "xyo.sub.i") c().i32Sub();
        else c().i32Mul();
    }

    void emitIntDivMod(const Op& op) {
        if (op.operands.size() < 2 ||
            typeOf(op.operands[0]) != Type::i32() ||
            typeOf(op.operands[1]) != Type::i32()) {
            fail(op, "integer div/mod currently supports i32 operands");
            c().i32Const(0);
            return;
        }
        if (op.name == "xyo.mod.i") {
            int32_t constDivisor = 0;
            if (positiveI32Constant(op.operands[1], constDivisor)) {
                int64_t inputLo = 0, inputHi = -1;
                const bool nonnegative =
                    intValueRange(op.operands[0], inputLo, inputHi) &&
                    inputLo >= 0;
                if ((constDivisor & (constDivisor - 1)) == 0) {
                    emitValue(op.operands[0]);
                    c().i32Const(constDivisor - 1);
                    c().i32And();
                    return;
                }
                if (magicModEnabled()) {
                    const uint32_t x = nextLocal(wasm::ValType::I32);
                    const uint32_t q = nextLocal(wasm::ValType::I32);
                    const uint32_t rem = nextLocal(wasm::ValType::I32);
                    emitValue(op.operands[0]);
                    c().localSet(x);
                    emitConstantFloorRemI32(x, q, rem, constDivisor,
                                            nonnegative);
                    c().localGet(rem);
                    return;
                }
            }
        }
        const uint32_t left = nextLocal(wasm::ValType::I32);
        const uint32_t right = nextLocal(wasm::ValType::I32);
        emitValue(op.operands[0]);
        c().localSet(left);
        emitValue(op.operands[1]);
        c().localSet(right);
        // WASM traps are process-visible exceptions, not HotCode rollback
        // statuses. Division by zero / signed INT_MIN / -1 is therefore a
        // guard failure and the interpreter retries exactly.
        const bool unsignedMod = op.name == "xyo.mod.i" &&
            op.attrInt("subk", -1) == -2;
        c().localGet(right);
        c().i32Eqz();
        if (!unsignedMod) {
            c().localGet(left);
            c().i32Const(static_cast<int32_t>(0x80000000u));
            c().i32Eq();
            c().localGet(right);
            c().i32Const(-1);
            c().i32Eq();
            c().i32And();
            c().i32Or();
        }
        c().if_();
        bail();
        c().end();
        c().localGet(left);
        c().localGet(right);
        if (op.name == "xyo.div.i") {
            c().i32DivS();
            return;
        }
        if (unsignedMod) {
            // promoter の区間証明付き unsigned remainder（LLVM URem と同じ）。
            c().i32RemU();
            return;
        }
        c().i32RemS();
        const uint32_t rem = nextLocal(wasm::ValType::I32);
        c().localSet(rem);
        // Scratch mod is floor remainder: negative signed remainder gets
        // the divisor added (same correction as native/LLVM lowering).
        c().localGet(rem);
        c().localGet(right);
        c().i32Add();
        c().localGet(rem);
        c().localGet(rem);
        c().i32Const(0);
        c().i32LtS();
        c().select();
    }

    uint32_t copyTemp(wasm::ValType type, size_t index) {
        auto allocate = [&](std::vector<uint32_t>& temps, wasm::ValType t) {
            while (temps.size() <= index) temps.push_back(nextLocal(t));
            return temps[index];
        };
        if (type == wasm::ValType::F64) return allocate(copyTempsF64_, type);
        if (type == wasm::ValType::I32) return allocate(copyTempsI32_, type);
        return allocate(copyTempsI64_, type);
    }

    uint32_t copySourceLocal(const Value& input) {
        const Value v = stripWarpYieldIdentity(input);
        if (v.isBlockArg() && current_ && !current_->entry &&
            v.block == current_->ir->body) {
            const uint32_t base = current_->reporter ? 2 : 1;
            if (v.argIndex >= base &&
                v.argIndex - base < current_->argCount)
                return 1 + (v.argIndex - base);
        }
        return localFor(v);
    }

    void parallelCopy(const std::vector<Value>& srcs,
                      const std::vector<Value>& dsts) {
        const size_t n = std::min(srcs.size(), dsts.size());
        for (size_t i = 0; i < n; ++i) {
            if (typeOf(srcs[i]) != typeOf(dsts[i])) {
                fail("parallel copy type mismatch");
                return;
            }
        }

        // Loop phi forwarding is overwhelmingly identity or acyclic. Avoid the
        // blanket temporary round-trip in that case; WASM engines can usually
        // coalesce direct local copies, while long temp chains obscure the
        // underlying dataflow. If any destination is also an input (for
        // example a genuine swap), keep the fully conservative parallel-copy
        // implementation below.
        bool conflict = false;
        bool anyCopy = false;
        std::vector<uint32_t> srcLocal(n), dstLocal(n);
        for (size_t i = 0; i < n; ++i) {
            srcLocal[i] = copySourceLocal(srcs[i]);
            dstLocal[i] = localFor(dsts[i]);
            if (srcLocal[i] != dstLocal[i]) anyCopy = true;
        }
        for (size_t i = 0; i < n && !conflict; ++i) {
            if (srcLocal[i] == dstLocal[i]) continue;
            for (size_t j = 0; j < n; ++j) {
                if (i != j && dstLocal[i] == srcLocal[j]) {
                    conflict = true;
                    break;
                }
            }
        }
        if (!conflict) {
            for (size_t i = 0; i < n; ++i) {
                if (srcLocal[i] == dstLocal[i]) continue;
                c().localGet(srcLocal[i]);
                c().localSet(dstLocal[i]);
            }
            return;
        }

        for (size_t i = 0; i < n; ++i) {
            emitValue(srcs[i]);
            c().localSet(copyTemp(localType(srcs[i]), i));
        }
        for (size_t i = 0; i < n; ++i) {
            const wasm::ValType t = localType(dsts[i]);
            uint32_t temp = 0;
            if (t == wasm::ValType::F64) temp = copyTempsF64_[i];
            else if (t == wasm::ValType::I32) temp = copyTempsI32_[i];
            else temp = copyTempsI64_[i];
            c().localGet(temp);
            c().localSet(localFor(dsts[i]));
        }
    }

    void lowerTerminatorCopies(Block* block, Op& owner) {
        Op* term = block && !block->ops.empty() ? block->ops.back() : nullptr;
        if (!term || term->name != "xyo.yield") return;
        std::vector<Value> dsts;
        for (size_t i = 0; i < owner.resultTypes.size(); ++i)
            dsts.push_back(owner.result(static_cast<uint32_t>(i)));
        parallelCopy(term->operands, dsts);
    }

    bool listBinding(const Value& ptr, uint32_t& binding) {
        if (!ptr.valid() || !ptr.op || ptr.op->name != "xyo.list.ptr")
            return false;
        const std::string id(ptr.op->attrStr("id"));
        const auto it = listIndex_.find(id);
        if (it == listIndex_.end()) return false;
        binding = it->second;
        return true;
    }

    uint32_t directListByteOffset(uint32_t binding, uint32_t word) const {
        const uint32_t base =
            (static_cast<uint32_t>(slotIds_.size()) + 3 +
             procedureArgCount_) * kSlotBytes;
        return base + binding * wasm::list_direct::kBytesPerBinding + word * 8;
    }


    void emitListDescriptorLoad(uint32_t binding, uint32_t flags,
                                uint32_t length, uint32_t items) {
        if (const LoopListCacheEntry* cached = findLoopListCache(binding)) {
            c().localGet(cached->flags);
            c().localSet(flags);
            c().localGet(cached->length);
            c().localSet(length);
            c().localGet(cached->items);
            c().localSet(items);
            return;
        }
        c().localGet(0);
        c().i32Load(2, directListByteOffset(
            binding, wasm::list_direct::kFlagsWord));
        c().localSet(flags);
        c().localGet(0);
        c().i32Load(2, directListByteOffset(
            binding, wasm::list_direct::kLengthWord));
        c().localSet(length);
        c().localGet(0);
        c().i32Load(2, directListByteOffset(
            binding, wasm::list_direct::kItemsWord));
        c().localSet(items);
    }

    // Emit contains/indexOf as a direct scan over the invocation's contiguous
    // transactional list view when the needle is known to be numeric SSA.
    // Nonzero numeric doubles have one bit representation. Zero, NaN, tagged
    // entries and non-contiguous journals use the exact host fallback.
    void emitListSearch(const Op& op, uint32_t binding, bool contains) {
        usesDirectListAccess_ = true;
        const uint32_t needleNum = nextLocal(wasm::ValType::F64);
        const uint32_t needleBits = nextLocal(wasm::ValType::I64);
        const uint32_t scanBits = nextLocal(wasm::ValType::I64);
        const uint32_t dataPtr = nextLocal(wasm::ValType::I32);
        const uint32_t length = nextLocal(wasm::ValType::I32);
        const uint32_t index = nextLocal(wasm::ValType::I32);
        const uint32_t tagged = nextLocal(wasm::ValType::I32);
        const uint32_t possible = nextLocal(wasm::ValType::I32);
        const uint32_t result = nextLocal(wasm::ValType::F64);
#if defined(__wasm_simd128__)
        const uint32_t needleVec = nextLocal(wasm::ValType::V128);
        const uint32_t tempVec = nextLocal(wasm::ValType::V128);
#endif

        // Keep the exact tagged needle. Runtime type inspection below accepts
        // only Scratch numbers; other tagged values use the host comparator
        // without being coerced prematurely. A constant non-number needle can
        // be converted at lowering time when its Scratch numeric value is a
        // nonzero non-NaN double (the direct-scan representation domain).
        double constantNeedle = 0.0;
        bool useConstantNeedle = false;
        if (uint64_t inputBits = 0; constBits(op.operands[1], &inputBits)) {
            const xyo::Value input{inputBits};
            if (!input.isNumber()) {
                const double converted = cast::toNumberOrNaN(input);
                useConstantNeedle = !std::isnan(converted) && converted != 0.0;
                constantNeedle = converted;
            }
        }
        if (useConstantNeedle) {
            c().f64Const(constantNeedle);
            c().localSet(needleNum);
            c().localGet(needleNum);
        } else {
            emitTagged(op.operands[1]);
            c().localSet(needleBits);
            c().localGet(needleBits);
            c().f64ReinterpretI64();
            c().localSet(needleNum);
            c().localGet(needleNum);
        }
        c().i64ReinterpretF64();
        c().localSet(needleBits);

        auto hostSearch = [&] {
            storeScratchBits(0, needleBits);
            hostCall(contains ? 24 : 25, static_cast<int32_t>(binding));
            loadScratchF64();
        };
        const bool numericList = op.operands[0].op &&
            op.operands[0].op->name == "xyo.list.ptr" &&
            op.operands[0].op->attrInt("numeric") != 0;

        emitListDescriptorLoad(binding, possible, length, dataPtr);

        // Numeric NaN and ±0 need the exact host comparator. Every other
        // numeric needle has a unique bit representation.
        c().localGet(possible);
        emitIsNumberBits(needleBits);
        c().i32And();
        c().localGet(needleNum);
        c().localGet(needleNum);
        c().f64Eq();
        c().i32And();
        c().localGet(needleNum);
        c().f64Const(0.0);
        c().f64Ne();
        c().i32And();
        c().localSet(possible);
#if defined(__wasm_simd128__)
        c().localGet(needleNum);
        c().f64x2Splat();
        c().localSet(needleVec);
#endif

        c().localGet(possible);
        c().if_();
        c().f64Const(0.0);
        c().localSet(result);
        c().i32Const(0);
        c().localSet(tagged);
        c().i32Const(0);
        c().localSet(index);

#if defined(__wasm_simd128__)
        // Scan eight Values per iteration with f64x2 comparisons. Tagged
        // entries are NaN bit patterns, so eq-or-unordered is a conservative
        // "interesting lane" mask. A hit or tag leaves index at the start of
        // that eight-value chunk; the exact scalar epilogue below decides it.
        auto eqOrUnordered = [&](uint32_t byteOffset) {
            c().localGet(dataPtr);
            c().localGet(index);
            c().i32Const(3);
            c().i32Shl();
            c().i32Add();
            c().v128Load(0, byteOffset);
            if (numericList) {
                // A proven numeric list cannot contain tagged strings or
                // booleans. Numeric NaN lanes simply compare false for the
                // nonzero non-NaN needle accepted by the direct scan, so no
                // unordered-lane fallback check is needed.
                c().localGet(needleVec);
                c().f64x2Eq();
                return;
            }
            c().localTee(tempVec);
            c().localGet(needleVec);
            c().f64x2Eq();
            c().localGet(tempVec);
            c().localGet(tempVec);
            c().f64x2Ne();
            c().v128Or();
        };
        c().block();
        c().loop();
        c().localGet(index);
        c().i32Const(8);
        c().i32Add();
        c().localGet(length);
        c().i32GtU();
        c().brIf(1);
        eqOrUnordered(0);
        eqOrUnordered(16);
        c().v128Or();
        eqOrUnordered(32);
        c().v128Or();
        eqOrUnordered(48);
        c().v128Or();
        c().v128AnyTrue();
        c().brIf(1);
        c().localGet(index);
        c().i32Const(8);
        c().i32Add();
        c().localSet(index);
        c().br(0);
        c().end();
        c().end();
#endif

        c().block();
        c().loop();
        c().localGet(index);
        c().localGet(length);
        c().i32GeU();
        c().brIf(1);

        c().localGet(dataPtr);
        c().localGet(index);
        c().i32Const(3);
        c().i32Shl();
        c().i32Add();
        c().i64Load(3, 0);
        c().localSet(scanBits);

        c().localGet(scanBits);
        c().localGet(needleBits);
        c().i64Eq();
        c().if_();
        if (contains) {
            c().f64Const(1.0);
        } else {
            c().localGet(index);
            c().f64ConvertI32U();
            c().f64Const(1.0);
            c().f64Add();
        }
        c().localSet(result);
        c().br(2);
        c().end();

        // A NaN-bitboxed non-number needs full Scratch equality (numeric
        // strings in particular). Rescan through the host rather than
        // duplicating Unicode/numeric coercion in the generated module.
        if (!numericList) {
            c().localGet(scanBits);
            c().i64Const(static_cast<int64_t>(val::kNan));
            c().i64GtS();
            c().if_();
            c().i32Const(1);
            c().localSet(tagged);
            c().br(2);
            c().end();
        }

        c().localGet(index);
        c().i32Const(1);
        c().i32Add();
        c().localSet(index);
        c().br(0);
        c().end();
        c().end();

        c().localGet(tagged);
        c().if_();
        hostSearch();
        c().localSet(result);
        c().end();
        c().else_();
        hostSearch();
        c().localSet(result);
        c().end();
        c().localGet(result);
    }

    // Emit list item load with a contiguous in-transaction fast path. Only a
    // plain finite numeric in-range index is direct; special Scratch index
    // syntax, random and out-of-range cases keep the exact host path.
    void emitListItem(const Op& op, uint32_t binding) {
        usesDirectListAccess_ = true;

        const uint32_t indexNum = nextLocal(wasm::ValType::F64);
        const uint32_t indexBits = nextLocal(wasm::ValType::I64);
        const uint32_t dataPtr = nextLocal(wasm::ValType::I32);
        const uint32_t length = nextLocal(wasm::ValType::I32);
        const uint32_t offset = nextLocal(wasm::ValType::I32);
        const uint32_t possible = nextLocal(wasm::ValType::I32);
        const uint32_t resultBits = nextLocal(wasm::ValType::I64);
        const uint32_t indexInt = nextLocal(wasm::ValType::I32);

        const bool integerIndex = typeOf(op.operands[1]) == Type::i32();
        const bool rawNumericIndex = integerIndex ||
            typeOf(op.operands[1]) == Type::f64() ||
            typeOf(op.operands[1]) == Type::i64() ||
            guaranteedNumericValue(op.operands[1]);
        if (integerIndex) {
            emitValue(op.operands[1]);
            c().localSet(indexInt);
        } else if (rawNumericIndex) {
            emitNumber(op.operands[1]);
            c().localSet(indexNum);
            c().localGet(indexNum);
            c().i64ReinterpretF64();
            c().localSet(indexBits);
        } else {
            emitTagged(op.operands[1]);
            c().localSet(indexBits);
            c().localGet(indexBits);
            c().f64ReinterpretI64();
            c().localSet(indexNum);
        }


        auto hostItem = [&] {
            storeScratchBits(0, indexBits);
            hostCall(23, static_cast<int32_t>(binding));
            loadScratchI64();
        };

        emitListDescriptorLoad(binding, possible, length, dataPtr);

        if (integerIndex) {
            // xyo.list.item.i の index は既に integer SSA。小数/有限性の
            // 検査と f64 往復を省き、unsigned offset で範囲だけ確認する。
            c().localGet(possible);
            c().localGet(indexInt);
            c().i32Const(1);
            c().i32Sub();
            c().localSet(offset);
            c().localGet(offset);
            c().localGet(length);
            c().i32LtU();
            c().i32And();
            c().localSet(possible);
        } else {
            // possible &= Value::isNumber(indexBits)
            if (!rawNumericIndex) {
                c().localGet(possible);
                emitIsNumberBits(indexBits);
                c().i32And();
            } else {
                c().localGet(possible);
            }
            // possible &= isfinite(indexNum) && 1 <= indexNum < length + 1
            c().localGet(indexNum);
            c().f64Abs();
            c().f64Const(1.7976931348623157e308);
            c().f64Le();
            c().i32And();
            c().localGet(indexNum);
            c().f64Const(1.0);
            c().f64Ge();
            c().i32And();
            c().localGet(indexNum);
            c().localGet(length);
            c().f64ConvertI32U();
            c().f64Const(1.0);
            c().f64Add();
            c().f64Lt();
            c().i32And();
            c().localSet(possible);
        }

        c().localGet(possible);
        c().if_();
        if (!integerIndex) {
            c().localGet(indexNum);
            c().i32TruncF64U();
            c().i32Const(1);
            c().i32Sub();
            c().localSet(offset);
        }
        c().localGet(dataPtr);
        c().localGet(offset);
        c().i32Const(3);
        c().i32Shl();
        c().i32Add();
        c().i64Load(3, 0);
        c().localSet(resultBits);
        c().else_();
        if (integerIndex) {
            c().localGet(indexInt);
            c().f64ConvertI32S();
            c().i64ReinterpretF64();
            c().localSet(indexBits);
        }
        hostItem();
        c().localSet(resultBits);
        c().end();
        c().localGet(resultBits);

    }

    void storeScratchF64(unsigned index) {
        const uint32_t scratch = scratchOffset() + index * kSlotBytes;
        c().localGet(0);
        c().localGet(numLocal_);
        c().f64Store(3, scratch);
    }

    void storeScratchBits(unsigned index, uint32_t bitsLocal) {
        const uint32_t scratch = scratchOffset() + index * kSlotBytes;
        c().localGet(0);
        c().localGet(bitsLocal);
        c().i64Store(3, scratch);
    }

    // tagged bits をひとつ生成して scratch[index] へ書く。
    void storeScratchTagged(unsigned index, const Value& v) {
        const uint32_t scratch = scratchOffset() + index * kSlotBytes;
        emitTagged(v);
        c().localSet(bitsLocal_);
        c().localGet(0);
        c().localGet(bitsLocal_);
        c().i64Store(3, scratch);
    }

    void loadScratchI64(unsigned index = 0) {
        const uint32_t scratch = scratchOffset() + index * kSlotBytes;
        c().localGet(0);
        c().i64Load(3, scratch);
    }

    void loadScratchF64(unsigned index = 0) {
        const uint32_t scratch = scratchOffset() + index * kSlotBytes;
        c().localGet(0);
        c().f64Load(3, scratch);
    }

    void boxCurrentF64ForResult(Type type) {
        if (type == Type::value()) canonicalBoxedFromF64();
    }

    bool emitListRead(Op& op) {
        const std::string& n = op.name;
        if (op.operands.empty()) {
            fail(op, "list op without ptr operand");
            return true;
        }
        uint32_t binding = 0;
        if (!listBinding(op.operands[0], binding)) {
            fail(op, "list operand is not a static xyo.list.ptr");
            return true;
        }
        const Type resultType = op.resultTypes.empty()
            ? Type::value() : op.resultTypes[0];

        if (n == "xyo.list.length" || n == "xyo.list.len" ||
            n == "xyo.list.len.i") {
            usesDirectListAccess_ = true;
            const uint32_t flags = nextLocal(wasm::ValType::I32);
            const uint32_t length = nextLocal(wasm::ValType::I32);
            const uint32_t items = nextLocal(wasm::ValType::I32);
            const uint32_t result = nextLocal(wasm::ValType::F64);
            emitListDescriptorLoad(binding, flags, length, items);
            c().localGet(flags);
            c().i32Const(static_cast<int32_t>(
                wasm::list_direct::kFlagContiguous));
            c().i32And();
            c().if_();
            c().localGet(length);
            c().f64ConvertI32U();
            c().localSet(result);
            c().else_();
            // Sparse journals need the host's exact speculative length. The
            // input is unused but the legacy ABI expects scratch[0] to exist.
            c().f64Const(0.0);
            c().localSet(numLocal_);
            storeScratchF64(0);
            hostCall(10, static_cast<int32_t>(binding));
            loadScratchF64();
            c().localSet(result);
            c().end();
            c().localGet(result);
            if (resultType == Type::i32()) {
                c().i32TruncF64U();
            } else if (resultType == Type::value()) {
                canonicalBoxedFromF64();
            }
            storeResult(op.result(0));
            return true;
        }
        if (n == "xyo.list.contents") {
            hostCall(26, static_cast<int32_t>(binding));
            loadScratchI64();
            storeResult(op.result(0));
            return true;
        }
        if (op.operands.size() < 2) {
            fail(op, "list reporter needs an index/item operand");
            neutralValue(resultType);
            storeResult(op.result(0));
            return true;
        }

        const bool item = n == "xyo.list.item" || n == "xyo.list.item.i";
        const bool numericItem = n == "xyo.list.item.num" ||
            n == "xyo.list.item.num.i";
        const bool indexOf = n == "xyo.list.itemnum" ||
            n == "xyo.list.itemnum.i";
        const bool contains = n == "xyo.list.contains";
        if (!item && !numericItem && !indexOf && !contains) return false;

        if (item || numericItem) {
            // tagged item load。index は cast::listIndex の full semantics を
            // host transaction 側で使う。random/OOB は failure ではなく
            // rollback → interpreter で同じ意味論を実行する。
            emitListItem(op, binding);
            if (numericItem) {
                c().localSet(bitsLocal_);
                emitImmediateToNumber();
                if (resultType == Type::value()) canonicalBoxedFromF64();
            }
        } else {
            // contains / item-number-of は tagged needle を入れ、f64 bool /
            // 1-based index を受け取る。連続した数値ビューでは生成コードが
            // 直接走査し、混合型だけ host の厳密比較へ落とす。
            emitListSearch(op, binding, contains);
            if (resultType == Type::boolean()) {
                c().f64Const(0.0);
                c().f64Ne();
            } else if (contains) {
                // base IR は tagged Scratch boolean を期待する。
                c().localSet(numLocal_);
                c().localGet(numLocal_);
                c().f64Const(0.0);
                c().f64Ne();
                c().if_();
                c().i64Const(static_cast<int64_t>(val::kTrue));
                c().localSet(bitsLocal_);
                c().else_();
                c().i64Const(static_cast<int64_t>(val::kFalse));
                c().localSet(bitsLocal_);
                c().end();
                c().localGet(bitsLocal_);
            } else if (resultType == Type::value()) {
                canonicalBoxedFromF64();
            } else if (resultType == Type::i32()) {
                c().i32TruncF64S();
            }
        }
        storeResult(op.result(0));
        return true;
    }

    // Replace an element directly only when the transaction has already
    // materialized its speculative vector (kFlagSpeculative). The first
    // structural/journal write therefore still goes through the host, while
    // subsequent dense replaces avoid the import boundary. Commit scans the
    // materialized vector, so numericOnly and rollback semantics are kept.
    void emitListReplace(const Op& op, uint32_t binding) {
        usesDirectListAccess_ = true;

        const uint32_t indexNum = nextLocal(wasm::ValType::F64);
        const uint32_t indexBits = nextLocal(wasm::ValType::I64);
        const uint32_t dataPtr = nextLocal(wasm::ValType::I32);
        const uint32_t length = nextLocal(wasm::ValType::I32);
        const uint32_t offset = nextLocal(wasm::ValType::I32);
        const uint32_t possible = nextLocal(wasm::ValType::I32);
        const uint32_t valueBits = nextLocal(wasm::ValType::I64);
        const uint32_t indexInt = nextLocal(wasm::ValType::I32);

        const bool integerIndex = typeOf(op.operands[1]) == Type::i32();
        int64_t constantIndexOneBased = 0;
        const bool constantPositiveIndex =
            !integerIndex && positiveIntegerConstant(
                op.operands[1], constantIndexOneBased);
        const bool rawNumericIndex = integerIndex ||
            typeOf(op.operands[1]) == Type::f64() ||
            typeOf(op.operands[1]) == Type::i64() ||
            guaranteedNumericValue(op.operands[1]);
        if (integerIndex) {
            emitValue(op.operands[1]);
            c().localSet(indexInt);
        } else if (constantPositiveIndex) {
            // A positive integer literal is already exact tagged data for the
            // host fallback; the direct path can compare it as an integer
            // without NaN/finite/sign/truncation checks.
            emitTagged(op.operands[1]);
            c().localSet(indexBits);
        } else if (rawNumericIndex) {
            emitNumber(op.operands[1]);
            c().localSet(indexNum);
            c().localGet(indexNum);
            c().i64ReinterpretF64();
            c().localSet(indexBits);
        } else {
            emitTagged(op.operands[1]);
            c().localSet(indexBits);
            c().localGet(indexBits);
            c().f64ReinterpretI64();
            c().localSet(indexNum);
        }

        emitTagged(op.operands[2]);
        c().localSet(valueBits);

        auto hostReplace = [&] {
            storeScratchBits(0, indexBits);
            storeScratchBits(1, valueBits);
            hostCall(8, static_cast<int32_t>(binding));
        };

        const uint32_t listFlags = nextLocal(wasm::ValType::I32);
        emitListDescriptorLoad(binding, listFlags, length, dataPtr);
        c().localGet(listFlags);
        c().i32Const(static_cast<int32_t>(
            wasm::list_direct::kFlagContiguous |
            wasm::list_direct::kFlagSpeculative));
        c().i32And();
        c().i32Const(static_cast<int32_t>(
            wasm::list_direct::kFlagContiguous |
            wasm::list_direct::kFlagSpeculative));
        c().i32Eq();
        c().localSet(possible);

        if (integerIndex) {
            c().localGet(possible);
            c().localGet(indexInt);
            c().i32Const(1);
            c().i32Sub();
            c().localSet(offset);
            c().localGet(offset);
            c().localGet(length);
            c().i32LtU();
            c().i32And();
            c().localSet(possible);
        } else if (constantPositiveIndex) {
            c().localGet(possible);
            c().localGet(length);
            c().i32Const(static_cast<int32_t>(constantIndexOneBased));
            c().i32GeU();
            c().i32And();
            c().localSet(possible);
        } else {
            if (!rawNumericIndex) {
                c().localGet(possible);
                emitIsNumberBits(indexBits);
                c().i32And();
            } else {
                c().localGet(possible);
            }
            c().localGet(indexNum);
            c().f64Abs();
            c().f64Const(1.7976931348623157e308);
            c().f64Le();
            c().i32And();
            c().localGet(indexNum);
            c().f64Const(1.0);
            c().f64Ge();
            c().i32And();
            c().localGet(indexNum);
            c().localGet(length);
            c().f64ConvertI32U();
            c().f64Const(1.0);
            c().f64Add();
            c().f64Lt();
            c().i32And();
            c().localSet(possible);
        }

        c().localGet(possible);
        c().if_();
        if (constantPositiveIndex) {
            c().i32Const(static_cast<int32_t>(constantIndexOneBased - 1));
            c().localSet(offset);
        } else if (!integerIndex) {
            c().localGet(indexNum);
            c().i32TruncF64U();
            c().i32Const(1);
            c().i32Sub();
            c().localSet(offset);
        }
        c().localGet(dataPtr);
        c().localGet(offset);
        c().i32Const(3);
        c().i32Shl();
        c().i32Add();
        c().localGet(valueBits);
        c().i64Store(3, 0);
        c().else_();
        if (integerIndex) {
            c().localGet(indexInt);
            c().f64ConvertI32S();
            c().i64ReinterpretF64();
            c().localSet(indexBits);
        }
        hostReplace();
        c().end();

    }

    // Append directly only into the transaction-owned speculative vector.
    // The vector length in the descriptor becomes the pending direct length;
    // every host bridge entry and final commit first folds those bytes back
    // into the vector with normal push_back calls. Growth itself remains a
    // host operation, preserving list limits and rollback ownership exactly.
    void emitListAppend(const Op& op, uint32_t binding) {
        usesDirectListAccess_ = true;
        const uint32_t flags = nextLocal(wasm::ValType::I32);
        const uint32_t length = nextLocal(wasm::ValType::I32);
        const uint32_t items = nextLocal(wasm::ValType::I32);
        const uint32_t capacity = nextLocal(wasm::ValType::I32);
        const uint32_t possible = nextLocal(wasm::ValType::I32);
        const uint32_t valueBits = nextLocal(wasm::ValType::I64);

        emitTagged(op.operands[1]);
        c().localSet(valueBits);
        // Append mutates the length word, so never reuse a loop-invariant
        // descriptor cache here even if a surrounding analysis missed the write.
        c().localGet(0);
        c().i32Load(2, directListByteOffset(
            binding, wasm::list_direct::kFlagsWord));
        c().localSet(flags);
        c().localGet(0);
        c().i32Load(2, directListByteOffset(
            binding, wasm::list_direct::kLengthWord));
        c().localSet(length);
        c().localGet(0);
        c().i32Load(2, directListByteOffset(
            binding, wasm::list_direct::kItemsWord));
        c().localSet(items);
        c().localGet(0);
        c().i32Load(2, directListByteOffset(
            binding, wasm::list_direct::kCapacityWord));
        c().localSet(capacity);

        c().localGet(flags);
        c().i32Const(static_cast<int32_t>(
            wasm::list_direct::kFlagContiguous |
            wasm::list_direct::kFlagSpeculative));
        c().i32And();
        c().i32Const(static_cast<int32_t>(
            wasm::list_direct::kFlagContiguous |
            wasm::list_direct::kFlagSpeculative));
        c().i32Eq();
        c().localGet(length);
        c().localGet(capacity);
        c().i32LtU();
        c().i32And();
        c().localSet(possible);

        c().localGet(possible);
        c().if_();
        c().localGet(items);
        c().localGet(length);
        c().i32Const(3);
        c().i32Shl();
        c().i32Add();
        c().localGet(valueBits);
        c().i64Store(3, 0);
        c().localGet(0);
        c().localGet(length);
        c().i32Const(1);
        c().i32Add();
        c().i64ExtendI32U();
        c().i64Store(3, directListByteOffset(
            binding, wasm::list_direct::kLengthWord));
        c().else_();
        // edit ABI: scratch[0] is the unused append index and scratch[1] the
        // exact tagged Value. The host append also performs the growth path
        // and republishes capacity for later direct writes.
        c().localGet(0);
        c().i64Const(0);
        c().i64Store(3, scratchOffset());
        storeScratchBits(1, valueBits);
        hostCall(7, static_cast<int32_t>(binding));
        c().end();
    }

    bool emitListWrite(Op& op) {
        const std::string& n = op.name;
        if (n != "xyo.list.add" && n != "xyo.list.replace" &&
            n != "xyo.list.replace.i" && n != "xyo.list.delete" &&
            n != "xyo.list.deleteall" && n != "xyo.list.insert")
            return false;
        if (op.operands.empty()) {
            fail(op, "list write without ptr operand");
            return true;
        }
        uint32_t binding = 0;
        if (!listBinding(op.operands[0], binding)) {
            fail(op, "list write operand is not a static xyo.list.ptr");
            return true;
        }
        int32_t helper = 13;
        bool hasIndex = false;
        bool hasValue = false;
        size_t indexOperand = 1;
        size_t valueOperand = 2;
        if (n == "xyo.list.add") {
            helper = 7;
            hasValue = true;
            valueOperand = 1;
        } else if (n == "xyo.list.replace" || n == "xyo.list.replace.i") {
            helper = 8;
            hasIndex = true;
            hasValue = true;
        } else if (n == "xyo.list.delete") {
            helper = 9;
            hasIndex = true;
        } else if (n == "xyo.list.insert") {
            helper = 14;
            hasIndex = true;
            hasValue = true;
        }
        if ((hasIndex && op.operands.size() <= indexOperand) ||
            (hasValue && op.operands.size() <= valueOperand)) {
            fail(op, "list write arity mismatch");
            return true;
        }
        if (n == "xyo.list.replace" || n == "xyo.list.replace.i") {
            emitListReplace(op, binding);
            return true;
        }
        if (n == "xyo.list.add") {
            static const bool directAppendEnabled = [] {
                const char* value = std::getenv("XYO_WASM_DIRECT_APPEND");
                return !value || value[0] != '0';
            }();
            if (directAppendEnabled) {
                emitListAppend(op, binding);
                return true;
            }
        }
        if (n == "xyo.list.insert") {
            const auto fused = fusedInsertErase_.find(&op);
            if (fused != fusedInsertErase_.end()) {
                auto fusedHost = [&] {
                    storeScratchTagged(0, op.operands[indexOperand]);
                    storeScratchTagged(1, op.operands[valueOperand]);
                    const uint32_t packed =
                        binding |
                        (fused->second <<
                         wasm::list_direct::kInsertEraseBindingBits);
                    hostCall(46, static_cast<int32_t>(packed));
                };
                int64_t insertOneBased = 0;
                if (positiveIntegerConstant(
                        op.operands[indexOperand], insertOneBased) &&
                    fused->second == uint32_t(insertOneBased)) {
                    // insert(p,x); delete(p+1) is replace(p,x) only when
                    // position p already exists. At p=len+1 the net effect
                    // is an append instead, so keep the exact fused helper
                    // on that boundary. In the common in-range case reuse
                    // the direct transactional replace fast path.
                    const uint32_t flags = nextLocal(wasm::ValType::I32);
                    const uint32_t length = nextLocal(wasm::ValType::I32);
                    const uint32_t items = nextLocal(wasm::ValType::I32);
                    emitListDescriptorLoad(binding, flags, length, items);
                    c().localGet(length);
                    c().i32Const(static_cast<int32_t>(insertOneBased));
                    c().i32GeU();
                    if (xyo_list_limit) {
                        // At the Scratch list limit insertion truncates the
                        // tail before the delete runs, so the pair is not a
                        // simple replace. Below the limit it still is.
                        c().localGet(length);
                        c().i32Const(static_cast<int32_t>(xyo_list_limit));
                        c().i32LtU();
                        c().i32And();
                    }
                    c().if_();
                    emitListReplace(op, binding);
                    c().else_();
                    fusedHost();
                    c().end();
                    return true;
                }
                fusedHost();
                return true;
            }
        }
        // edit ABI: scratch[0]=tagged index / scratch[1]=tagged value。
        // append/deleteall は index 不使用だが ABI 語は 0 埋めする。
        if (hasIndex) storeScratchTagged(0, op.operands[indexOperand]);
        else {
            c().localGet(0);
            c().i64Const(0);
            c().i64Store(3, scratchOffset());
        }
        if (hasValue) storeScratchTagged(1, op.operands[valueOperand]);
        else {
            c().localGet(0);
            c().i64Const(0);
            c().i64Store(3, scratchOffset() + kSlotBytes);
        }
        hostCall(helper, static_cast<int32_t>(binding));
        return true;
    }

    bool directParamLocal(const Value& v, uint32_t& local) {
        if (!v.isBlockArg() || !current_ || current_->entry ||
            v.block != current_->ir->body)
            return false;
        const uint32_t base = current_->reporter ? 2 : 1;
        if (v.argIndex < base || v.argIndex - base >= current_->argCount)
            return false;
        local = 1 + (v.argIndex - base);
        return true;
    }

    void emitArg(Op& op) {
        const uint32_t ai = static_cast<uint32_t>(op.attrInt("index"));
        if (!current_ || current_->entry || ai >= current_->argCount) {
            fail(op, "arg index out of range");
            c().i64Const(static_cast<int64_t>(val::kUndefined));
        } else {
            c().localGet(1 + ai);
        }
        storeResult(op.result(0));
    }

    void emitProcRet(Op& op) {
        if (!current_ || current_->entry) {
            fail(op, "procret outside a procedure");
            return;
        }
        if (current_->reporter) {
            if (!op.operands.empty()) emitTagged(op.operands[0]);
            else c().i64Const(static_cast<int64_t>(val::kUndefined));
        }
        // A procedure return is a normal early exit, not a rollback. Any
        // scalar held in a loop-local transactional cache must become visible
        // before leaving the procedure.
        flushAllLoopVarCaches();
        c().return_();
    }

    void emitCall(Op& op) {
        const std::string calleeName(op.attrStr("callee"));
        const auto it = funcIndex_.find(calleeName);
        if (it == funcIndex_.end()) {
            fail(op, "call to unknown function");
            return;
        }
        FuncInfo& callee = funcs_[it->second];
        // coro builder は非 warp 再帰を interpreter スタック依存で yield する
        // 必要があることを rec/defwarp で示す。atomic WASM call ではその
        // 意味論を再現できないので compile failure（warp 再帰は直接 call でよい）。
        if (op.attrInt("rec") != 0 && op.attrInt("defwarp") == 0) {
            fail(op, "non-warp recursive procedure requires scheduler yields");
            return;
        }
        if (op.operands.size() != callee.argCount) {
            fail(op, "procedure call arity mismatch");
            return;
        }
        // 実引数は左→右で確定させてから積む。host helper 呼出しや分枝を
        // 含む式でも wasm operand stack に途中値を挟まない。
        std::vector<uint32_t> temps(op.operands.size());
        for (size_t i = 0; i < op.operands.size(); ++i) {
            temps[i] = nextLocal(wasm::ValType::I64);
            emitTagged(op.operands[i]);
            c().localSet(temps[i]);
        }
        const bool wantsValue = !op.resultTypes.empty();
        uint32_t retTemp = 0;
        if (callee.reporter)
            retTemp = nextLocal(wasm::ValType::I64);
        auto emitGenericCall = [&] {
            c().localGet(0);
            for (uint32_t temp : temps) c().localGet(temp);
            c().call(callee.wasmIndex);
            if (callee.reporter)
                c().localSet(retTemp);
            propagateCallBail();
        };

        const auto specIt = integerCallIndex_.find(calleeName);
        const bool useIntegerKernel =
            !callee.reporter && specIt != integerCallIndex_.end() &&
            current_ && current_->ir && current_->ir->name != calleeName;
        if (useIntegerKernel) {
            wasm_icall::Plan& spec = integerCalls_[specIt->second];
            c().localGet(0);
            for (uint32_t temp : temps) c().localGet(temp);
            c().i32Const(0);
            c().call(spec.wasmIndex);
            // The checked kernel returns only a status. Validation failure
            // restores anything it normalized, so falling back is precise.
            c().i32Eqz();
            c().if_();
            emitGenericCall();
            c().end();
        } else {
            emitGenericCall();
        }
        if (callee.reporter) {
            if (wantsValue) {
                c().localGet(retTemp);
                storeResult(op.result(0));
            }
        } else if (wantsValue) {
            c().i64Const(static_cast<int64_t>(val::kUndefined));
            storeResult(op.result(0));
        }
    }

    bool emitListOp(Op& op) {
        if (op.name == "xyo.list.ptr") {
            uint32_t binding = 0;
            if (!listBinding(op.result(0), binding)) {
                // list.ptr 自身は result を見ず attr から引く（上の通常経路は
                // result op が自分自身なのでここには来ない）。
                const std::string id(op.attrStr("id"));
                const auto it = listIndex_.find(id);
                if (it == listIndex_.end()) {
                    fail(op, "list id was not present in the pre-scan");
                    c().i64Const(0);
                } else {
                    binding = it->second;
                    c().i64Const(binding);
                }
            } else {
                c().i64Const(binding);
            }
            storeResult(op.result(0));
            return true;
        }
        if (emitListWrite(op)) return true;
        return emitListRead(op);
    }

    bool selectableIfWasm(const Op& op) const {
        static const std::set<std::string> kOk = {
            "xyo.const",      "xyo.const.f64", "xyo.const.i",
            "xyo.add.f",      "xyo.sub.f",     "xyo.mul.f",
            "xyo.div.f",      "xyo.round.f",   "xyo.box.f",
            "xyo.from_num",   "xyo.boolval",   "xyo.and",
            "xyo.or",         "xyo.bnot",      "xyo.band",
            "xyo.bor",        "xyo.select",    "xyo.select.f64",
        };
        if (op.regions.size() != 2) return false;
        for (const auto& region : op.regions) {
            if (!region || region->blocks.size() != 1) return false;
            Block* block = region->entry();
            if (!block || block->ops.empty() ||
                block->lastOp()->name != "xyo.yield") return false;
            if (block->lastOp()->operands.size() != op.resultTypes.size())
                return false;
            for (Op* inner : block->ops) {
                if (inner->name == "xyo.yield") continue;
                if (!inner->regions.empty() || !kOk.count(inner->name))
                    return false;
            }
        }
        if (op.region(0)->entry()->lastOp()->operands.size() == op.resultTypes.size()) {
            Op* a = op.region(0)->entry()->lastOp();
            Op* b = op.region(1)->entry()->lastOp();
            for (size_t i = 0; i < op.resultTypes.size(); ++i)
                if (typeOf(a->operands[i]) != typeOf(b->operands[i])) return false;
        }
        return true;
    }

    void emitIf(Op& op) {
        if (op.operands.empty() || op.regions.size() != 2 ||
            !op.region(0)->entry() || !op.region(1)->entry()) {
            fail(op, "malformed xyo.if");
            return;
        }
        if (selectableIfWasm(op)) {
            const uint32_t condition = nextLocal(wasm::ValType::I32);
            emitBool(op.operands[0]);
            c().localSet(condition);
            Block* thenBlock = op.region(0)->entry();
            Block* elseBlock = op.region(1)->entry();
            lowerBlock(*thenBlock);
            lowerBlock(*elseBlock);
            Op* thenTerm = thenBlock->lastOp();
            Op* elseTerm = elseBlock->lastOp();
            for (size_t i = 0; i < op.resultTypes.size(); ++i) {
                emitValue(thenTerm->operands[i]);
                emitValue(elseTerm->operands[i]);
                c().localGet(condition);
                c().select();
                storeResult(op.result(static_cast<uint32_t>(i)));
            }
            return;
        }
        emitBool(op.operands[0]);
        c().if_();
        lowerBlock(*op.region(0)->entry());
        lowerTerminatorCopies(op.region(0)->entry(), op);
        c().else_();
        lowerBlock(*op.region(1)->entry());
        lowerTerminatorCopies(op.region(1)->entry(), op);
        c().end();
    }

    static Value stripWarpYieldIdentity(Value value) {
        while (value.op && value.op->name == "xyo.warp_yield" &&
               value.index < value.op->operands.size())
            value = value.op->operands[value.index];
        return value;
    }

    size_t countValueUses(const Value& needle) const {
        size_t count = 0;
        source_.forEachOp([&](Op& user) {
            for (const Value& operand : user.operands)
                if (sameValue(operand, needle)) ++count;
        });
        return count;
    }

    size_t countOpUses(const Op* needle) const {
        size_t count = 0;
        source_.forEachOp([&](Op& user) {
            for (const Value& operand : user.operands)
                if (operand.op == needle) ++count;
        });
        return count;
    }

    bool rematProducerUsesAllowed(const Op* producer) const {
        bool any = false;
        bool allowed = true;
        source_.forEachOp([&](Op& user) {
            for (const Value& operand : user.operands) {
                if (operand.op != producer) continue;
                any = true;
                if (user.name != "xyo.warp_yield" &&
                    user.name != "xyo.to_num" &&
                    user.name != "xyo.to_num.d")
                    allowed = false;
            }
        });
        if (!any || !allowed) return false;
        size_t warpYieldUses = 0;
        source_.forEachOp([&](Op& user) {
            if (user.name != "xyo.warp_yield") return;
            for (const Value& operand : user.operands)
                if (operand.op == producer) ++warpYieldUses;
        });
        return warpYieldUses <= 1;
    }

    bool blockArgUsedInLoop(Block* body, uint32_t argIndex,
                            const Op* ignoreOp = nullptr) const {
        bool used = false;
        std::function<void(Block*)> scan = [&](Block* block) {
            if (!block || used) return;
            for (Op* op : block->ops) {
                if (op == ignoreOp) continue;
                for (const Value& operand : op->operands)
                    if (operand.isBlockArg() && operand.block == body &&
                        operand.argIndex == argIndex) {
                        used = true;
                        return;
                    }
                for (const auto& region : op->regions)
                    if (region)
                        for (const auto& nested : region->blocks)
                            scan(nested.get());
            }
        };
        scan(body);
        return used;
    }

    struct LoopRemat {
        uint32_t taggedArg = 0;
        uint32_t rawArg = 0;
        bool integer = false;
        const Op* producer = nullptr;
    };

    // CSE can make two tagged phis share one box producer. Rematerializing
    // only one of them would leave the other phi reading an unemitted local
    // (zero), so either every tagged backedge using that producer is
    // rematerialized or none is.
    std::vector<LoopRemat> validateLoopRemats(
        std::vector<LoopRemat> remats, Block* phiBlock, Op* bodyTerm) {
        std::unordered_map<const Op*, size_t> producerEdges;
        std::unordered_map<const Op*, size_t> producerSelected;
        for (uint32_t tagged = 0; tagged < phiBlock->args.size(); ++tagged) {
            Op* producer = stripWarpYieldIdentity(
                bodyTerm->operands[tagged]).op;
            if (producer && producer->operands.size() == 1 &&
                (producer->name == "xyo.box.f" ||
                 producer->name == "xyo.from_num" ||
                 producer->name == "xyo.from_int"))
                ++producerEdges[producer];
        }
        for (const LoopRemat& remat : remats) ++producerSelected[remat.producer];
        remats.erase(std::remove_if(remats.begin(), remats.end(),
            [&](const LoopRemat& remat) {
                return producerSelected[remat.producer] !=
                       producerEdges[remat.producer];
            }), remats.end());
        for (const LoopRemat& remat : remats)
            rematerializedLoopBoxes_.insert(remat.producer);
        return remats;
    }

    // In an atomic wasm loop, intermediate warp-yield states are invisible.
    // Numeric optimized IR nevertheless carries both raw values and their
    // tagged boxes around every iteration solely so a yield could observe
    // them. When a tagged phi is dead inside the body and its backedge value
    // is exactly box/raw companion of another phi, recompute that box once
    // after the loop instead. Restrict this to trip counts that provably
    // execute at least once; otherwise the initial tagged value can differ
    // from box(numeric interpretation) and must be preserved.
    std::vector<LoopRemat> analyzeRepeatRemats(
        Op& repeat, Block* body, Op* bodyTerm) {
        double trips = 0.0;
        int64_t integerTrips = 0;
        const bool constantTrips =
            !repeat.operands.empty() &&
            ((positiveIntegerConstant(repeat.operands[0], integerTrips) &&
              integerTrips >= 1) ||
             (constF64(repeat.operands[0], &trips) && trips >= 0.5));
        if (!constantTrips) return {};
        if (!bodyTerm || bodyTerm->name != "xyo.yield" ||
            bodyTerm->operands.size() != body->args.size())
            return {};
        std::vector<LoopRemat> out;
        for (uint32_t tagged = 0; tagged < body->args.size(); ++tagged) {
            if (typeOf(body->args[tagged]) != Type::value() ||
                blockArgUsedInLoop(body, tagged) ||
                countValueUses(bodyTerm->operands[tagged]) != 1)
                continue;
            const Value finalTagged =
                stripWarpYieldIdentity(bodyTerm->operands[tagged]);
            Op* producer = finalTagged.op;
            if (!producer || producer->operands.size() != 1 ||
                (producer->name != "xyo.box.f" &&
                 producer->name != "xyo.from_num" &&
                 producer->name != "xyo.from_int") ||
                !rematProducerUsesAllowed(producer))
                continue;
            const bool integer = producer->name == "xyo.from_int";
            const Value rawFinal = producer->operands[0];
            for (uint32_t raw = 0; raw < body->args.size(); ++raw) {
                if (raw == tagged ||
                    !sameValue(
                        stripWarpYieldIdentity(bodyTerm->operands[raw]),
                        rawFinal))
                    continue;
                const Type rawType = typeOf(body->args[raw]);
                if (integer ? (rawType != Type::i32() && rawType != Type::i64())
                            : rawType != Type::f64())
                    continue;
                out.push_back({tagged, raw, integer, producer});
                break;
            }
        }
        return validateLoopRemats(std::move(out), body, bodyTerm);
    }

    bool whileForwardsIdentity(Op* condTerm, Block* before, Block* body,
                               uint32_t index) const {
        if (!condTerm || index + 1 >= condTerm->operands.size() ||
            index >= before->args.size() || index >= body->args.size())
            return false;
        return sameValue(
            stripWarpYieldIdentity(condTerm->operands[index + 1]),
            before->args[index]);
    }

    // while can exit before the first body execution, so unlike repeat the
    // initial tagged phi must be preserved for the zero-trip case. The
    // caller therefore reconstructs these phis under an `executed` flag.
    std::vector<LoopRemat> analyzeWhileRemats(
        Block* before, Block* body, Op* condTerm, Op* bodyTerm) {
        static const bool enabled = [] {
            const char* env = std::getenv("XYO_WASM_WHILE_REMAT");
            return !env || env[0] != '0';
        }();
        if (!enabled) return {};
        if (!condTerm || condTerm->name != "xyo.condition" ||
            !bodyTerm || bodyTerm->name != "xyo.yield" ||
            before->args.size() != body->args.size() ||
            bodyTerm->operands.size() != before->args.size())
            return {};
        std::vector<LoopRemat> out;
        for (uint32_t tagged = 0; tagged < before->args.size(); ++tagged) {
            if (typeOf(before->args[tagged]) != Type::value() ||
                !whileForwardsIdentity(condTerm, before, body, tagged) ||
                blockArgUsedInLoop(before, tagged, condTerm) ||
                blockArgUsedInLoop(body, tagged) ||
                countValueUses(bodyTerm->operands[tagged]) != 1)
                continue;
            const Value finalTagged =
                stripWarpYieldIdentity(bodyTerm->operands[tagged]);
            Op* producer = finalTagged.op;
            if (!producer || producer->operands.size() != 1 ||
                (producer->name != "xyo.box.f" &&
                 producer->name != "xyo.from_num" &&
                 producer->name != "xyo.from_int") ||
                !rematProducerUsesAllowed(producer))
                continue;
            const bool integer = producer->name == "xyo.from_int";
            const Value rawFinal = producer->operands[0];
            for (uint32_t raw = 0; raw < before->args.size(); ++raw) {
                if (raw == tagged ||
                    !whileForwardsIdentity(condTerm, before, body, raw) ||
                    !sameValue(
                        stripWarpYieldIdentity(bodyTerm->operands[raw]),
                        rawFinal))
                    continue;
                const Type rawType = typeOf(before->args[raw]);
                if (integer ? (rawType != Type::i32() && rawType != Type::i64())
                            : rawType != Type::f64())
                    continue;
                out.push_back({tagged, raw, integer, producer});
                break;
            }
        }
        return validateLoopRemats(std::move(out), before, bodyTerm);
    }

    void emitRepeatRemats(Block* body,
                          const std::vector<LoopRemat>& remats) {
        for (const LoopRemat& remat : remats) {
            const Value& raw = body->args[remat.rawArg];
            emitValue(raw);
            if (remat.integer) {
                if (typeOf(raw) == Type::i32()) c().f64ConvertI32S();
                else c().f64ConvertI64S();
                c().i64ReinterpretF64();
            } else {
                canonicalBoxedFromF64();
            }
            c().localSet(localFor(body->args[remat.taggedArg]));
        }
    }

    void hoistLoopConstants(const std::vector<Block*>& blocks) {
        std::vector<Op*> constants;
        std::function<void(Block*)> scan = [&](Block* block) {
            if (!block) return;
            for (Op* op : block->ops) {
                if (op->name == "xyo.const" ||
                    op->name == "xyo.const.i" ||
                    op->name == "xyo.const.f64")
                    constants.push_back(op);
                for (const auto& region : op->regions)
                    if (region)
                        for (const auto& nested : region->blocks)
                            scan(nested.get());
            }
        };
        for (Block* block : blocks) scan(block);
        for (Op* op : constants) {
            if (hoistedConstants_.count(op)) continue;
            // Constants are pure and have no operands, so emitting them once
            // before the loop cannot change observable state. Liftoff-style
            // baseline wasm otherwise pays a local write on every iteration.
            emitOp(*op);
            hoistedConstants_.insert(op);
        }
    }

    void emitRepeat(Op& op) {
        if (op.operands.empty() || op.regions.size() != 1 ||
            !op.region(0)->entry()) {
            fail(op, "malformed xyo.repeat");
            return;
        }
        // WASM は fiber/yield できない。warp repeat だけを bounded atomic
        // region として実行し、fuel を使い切ったら rollback → interpreter。
        if (op.attrInt("warp") == 0) {
            fail(op, "non-warp repeat requires scheduler yields");
            return;
        }
        Block* body = op.region(0)->entry();
        if (body->args.size() + 1 != op.operands.size() &&
            !(body->args.empty() && op.operands.size() == 1)) {
            fail(op, "repeat phi arity mismatch");
            return;
        }
        uint32_t remaining = 0;
        auto existing = repeatRemaining_.find(&op);
        if (existing == repeatRemaining_.end()) {
            remaining = nextLocal(wasm::ValType::F64);
            repeatRemaining_[&op] = remaining;
        } else {
            remaining = existing->second;
        }
        emitNumber(op.operands[0]);
        c().localSet(remaining);
        consumeRepeatFuel(remaining);

        Op* term = body->lastOp();
        const LoopIntRangeScope intRangeScope(*this, &op);
        const std::vector<LoopRemat> remats =
            analyzeRepeatRemats(op, body, term);
        std::vector<Value> initial;
        for (size_t i = 1; i < op.operands.size(); ++i)
            initial.push_back(op.operands[i]);
        parallelCopy(initial, body->args);
        hoistLoopConstants({body});
        const bool varCache = installLoopVarCache({body});

        c().block();
        c().loop();
        c().localGet(remaining);
        c().f64Const(0.5);
        c().f64Lt();
        c().brIf(1);

        lowerBlock(*body);
        if (!term || term->name != "xyo.yield") {
            fail(op, "repeat body must end with xyo.yield");
            c().end();
            c().end();
            return;
        }
        c().localGet(remaining);
        c().f64Const(1.0);
        c().f64Sub();
        c().localSet(remaining);
        if (remats.empty()) {
            parallelCopy(term->operands, body->args);
        } else {
            std::vector<Value> forwarded;
            std::vector<Value> destinations;
            for (size_t i = 0; i < term->operands.size(); ++i) {
                const bool rematerialized = std::any_of(
                    remats.begin(), remats.end(), [&](const LoopRemat& remat) {
                        return remat.taggedArg == i;
                    });
                if (rematerialized) continue;
                forwarded.push_back(term->operands[i]);
                destinations.push_back(body->args[i]);
            }
            parallelCopy(forwarded, destinations);
        }
        c().br(0);
        c().end();
        c().end();
        flushLoopVarCache();
        popLoopVarCache(varCache);
        emitRepeatRemats(body, remats);

        // 最適化済み IR では repeat 自身が loop-carried 値を返す。
        std::vector<Value> results;
        for (size_t i = 0; i < op.resultTypes.size(); ++i)
            results.push_back(op.result(static_cast<uint32_t>(i)));
        parallelCopy(body->args, results);
    }

    void emitForEach(Op& op) {
        if (op.operands.size() != 1 || op.regions.size() != 1 ||
            !op.region(0)->entry()) {
            fail(op, "malformed xyo.for_each");
            return;
        }
        Block* body = op.region(0)->entry();
        Op* term = body->lastOp();
        if (!term || term->name != "xyo.yield" || !body->args.empty()) {
            fail(op, "for_each body must end with xyo.yield");
            return;
        }
        bool warp = false;
        for (Op* inner : body->ops)
            if (inner->name == "xyo.loop_yield" && inner->attrInt("warp") != 0)
                warp = true;
        if (!warp) {
            fail(op, "non-warp for_each requires scheduler yields");
            return;
        }
        const uint32_t count = nextLocal(wasm::ValType::F64);
        const uint32_t index = nextLocal(wasm::ValType::F64);
        emitNumber(op.operands[0]);
        c().localSet(count);
        consumeRepeatFuel(count);
        c().f64Const(1.0);
        c().localSet(index);
        const uint32_t variable = slotFor(op);
        c().block();
        c().loop();
        // Scratch/native と同じく (index - 1) < count。
        c().localGet(index);
        c().f64Const(1.0);
        c().f64Sub();
        c().localGet(count);
        c().f64Ge();
        c().brIf(1);
        // index は有限正整数なので raw f64 bits が exact tagged number。
        c().localGet(index);
        c().i64ReinterpretF64();
        c().localSet(bitsLocal_);
        emitRawSlotStore(variable);
        lowerBlock(*body);
        if (!error_.empty()) {
            c().end();
            c().end();
            return;
        }
        c().localGet(index);
        c().f64Const(1.0);
        c().f64Add();
        c().localSet(index);
        c().br(0);
        c().end();
        c().end();
    }

    void lowerNonTerminatorOps(Block& block) {
        const size_t count = block.ops.empty() ? 0 : block.ops.size() - 1;
        for (size_t i = 0; i < count; ++i) {
            if (!error_.empty()) return;
            emitOp(*block.ops[i]);
        }
    }

    struct LoopVarUses {
        std::set<std::string> reads;
        std::set<std::string> writes;
        std::set<uint32_t> listReads;
        std::set<uint32_t> listWrites;
        bool opaqueCall = false;
    };

    void scanLoopVarUses(Block* block, LoopVarUses& uses) {
        if (!block) return;
        for (Op* op : block->ops) {
            if (op->name == "xyo.getvar") {
                const std::string id(op->attrStr("id"));
                if (!id.empty()) uses.reads.insert(id);
            } else if (op->name == "xyo.setvar") {
                const std::string id(op->attrStr("id"));
                if (!id.empty()) uses.writes.insert(id);
            } else if (op->name == "xyo.for_each" ||
                       op->name == "xyo.parfor.try") {
                // These composite loops write their induction/counter slots
                // internally rather than through xyo.setvar. Keep the memory
                // cache conservative instead of serving stale cached bits.
                uses.opaqueCall = true;
            } else if (op->name == "xyo.call" ||
                       op->name == "xyo.matpow.try") {
                // A callee can write any scalar slot. Within one atomic wasm
                // segment nothing else can, so only explicit calls make the
                // invariant cache conservative.
                uses.opaqueCall = true;
            }
            if (op->name.rfind("xyo.list.", 0) == 0 &&
                op->name != "xyo.list.ptr") {
                uint32_t binding = 0;
                if (!op->operands.empty() &&
                    listBinding(op->operands[0], binding)) {
                    const std::string& ln = op->name;
                    if (ln == "xyo.list.add" || ln == "xyo.list.replace" ||
                        ln == "xyo.list.replace.i" || ln == "xyo.list.delete" ||
                        ln == "xyo.list.deleteall" || ln == "xyo.list.insert") {
                        uses.listWrites.insert(binding);
                    } else if (ln == "xyo.list.length" || ln == "xyo.list.len" ||
                               ln == "xyo.list.len.i" || ln == "xyo.list.contents" ||
                               ln == "xyo.list.item" || ln == "xyo.list.item.i" ||
                               ln == "xyo.list.item.num" || ln == "xyo.list.item.num.i" ||
                               ln == "xyo.list.itemnum" || ln == "xyo.list.itemnum.i" ||
                               ln == "xyo.list.contains") {
                        uses.listReads.insert(binding);
                    } else {
                        uses.opaqueCall = true;
                    }
                } else {
                    uses.opaqueCall = true;
                }
            }
            for (const auto& region : op->regions)
                if (region) scanLoopVarUses(region->entry(), uses);
        }
    }

    struct LoopVarCacheEntry {
        uint32_t bits = 0;
        uint32_t number = 0;
        bool written = false;
        bool read = false;
    };
    struct LoopListCacheEntry {
        uint32_t flags = 0;
        uint32_t length = 0;
        uint32_t items = 0;
    };
    struct LoopVarCacheFrame {
        std::unordered_map<uint32_t, LoopVarCacheEntry> entries;
        std::unordered_map<uint32_t, LoopListCacheEntry> listEntries;
    };
    std::vector<LoopVarCacheFrame> loopVarCaches_;

    using LoopIntRangeMap =
        std::unordered_map<std::string, std::pair<int64_t, int64_t>>;
    std::vector<const LoopIntRangeMap*> loopIntRangeStack_;
    mutable std::unordered_map<const Op*, bool> fusedIntegerDivisions_;
    struct LoopIntRangeScope {
        Gen& self;
        bool active = false;
        LoopIntRangeScope(Gen& self, const Op* loop) : self(self) {
            const auto it = self.source_.loopIntRanges.find(loop);
            if (it == self.source_.loopIntRanges.end()) return;
            self.loopIntRangeStack_.push_back(&it->second);
            active = true;
        }
        ~LoopIntRangeScope() {
            if (active) self.loopIntRangeStack_.pop_back();
        }
    };

    bool intValueRange(const Value& v, int64_t& lo, int64_t& hi,
                       uint32_t depth = 0) const {
        if (!v.valid() || depth > 8) return false;
        if (v.op && v.op->name == "xyo.const.i") {
            lo = hi = v.op->attrInt("v");
            return lo >= INT32_MIN && hi <= INT32_MAX;
        }
        if (v.isBlockArg()) {
            const auto varIt = source_.blockArgVar.find({v.block, v.argIndex});
            if (varIt == source_.blockArgVar.end()) return false;
            for (auto it = loopIntRangeStack_.rbegin();
                 it != loopIntRangeStack_.rend(); ++it) {
                const auto range = (*it)->find(varIt->second);
                if (range == (*it)->end()) continue;
                lo = range->second.first;
                hi = range->second.second;
                return true;
            }
            return false;
        }
        if (!v.op || v.op->operands.size() != 2 ||
            (v.op->name != "xyo.add.i" && v.op->name != "xyo.sub.i"))
            return false;
        int64_t aLo = 0, aHi = 0, bLo = 0, bHi = 0;
        if (!intValueRange(v.op->operands[0], aLo, aHi, depth + 1) ||
            !intValueRange(v.op->operands[1], bLo, bHi, depth + 1))
            return false;
        if (v.op->name == "xyo.add.i") {
            lo = aLo + bLo;
            hi = aHi + bHi;
        } else {
            lo = aLo - bHi;
            hi = aHi - bLo;
        }
        return lo >= INT32_MIN && hi <= INT32_MAX;
    }


    bool installLoopVarCache(const std::vector<Block*>& blocks) {
        LoopVarUses uses;
        for (Block* block : blocks) scanLoopVarUses(block, uses);
        if (uses.opaqueCall) return false;
        // A writable outer cache owns the memory state until its exit flush.
        // Do not let a nested cache snapshot or flush across that ownership;
        // the outer cache already serves accesses inside nested loops.
        for (const LoopVarCacheFrame& active : loopVarCaches_)
            for (const auto& [slot, entry] : active.entries)
                if (entry.written) return false;
        LoopVarCacheFrame frame;
        std::set<std::string> cachedIds = uses.reads;
        cachedIds.insert(uses.writes.begin(), uses.writes.end());
        for (const std::string& id : cachedIds) {
            auto slotIt = slotIndex_.find(id);
            if (slotIt == slotIndex_.end()) continue;
            if (frame.entries.size() >= 64) break;
            const uint32_t bits = nextLocal(wasm::ValType::I64);
            const uint32_t number = nextLocal(wasm::ValType::F64);
            if (const LoopVarCacheEntry* inherited =
                    findLoopVarCache(slotIt->second)) {
                c().localGet(inherited->bits);
            } else {
                emitRawSlotLoad(slotIt->second);
            }
            c().localSet(bits);
            const bool read = uses.reads.count(id) != 0;
            if (read) {
                c().localGet(bits);
                c().localSet(bitsLocal_);
                emitImmediateToNumber();
            } else {
                // Write-only slots still need their final tagged bits for the
                // exit flush, but no numeric interpretation is observable in
                // the loop. Avoid rejecting a write-only string/object here.
                c().f64Const(0.0);
            }
            c().localSet(number);
            frame.entries[slotIt->second] = {
                bits, number, uses.writes.count(id) != 0, read};
        }
        // Read-only direct-list descriptors are invariant for the same reason:
        // one atomic segment has no concurrent writer. Cache only bindings
        // without any textual write in this loop; a write anywhere inside the
        // loop would otherwise be stale after the backedge even when it is
        // emitted after the read in the straight-line body.
        for (const uint32_t binding : uses.listReads) {
            if (uses.listWrites.count(binding) != 0) continue;
            if (frame.listEntries.size() >= 16) break;
            if (findLoopListCache(binding)) continue;
            const uint32_t flags = nextLocal(wasm::ValType::I32);
            const uint32_t length = nextLocal(wasm::ValType::I32);
            const uint32_t items = nextLocal(wasm::ValType::I32);
            c().localGet(0);
            c().i32Load(2, directListByteOffset(
                binding, wasm::list_direct::kFlagsWord));
            c().localSet(flags);
            c().localGet(0);
            c().i32Load(2, directListByteOffset(
                binding, wasm::list_direct::kLengthWord));
            c().localSet(length);
            c().localGet(0);
            c().i32Load(2, directListByteOffset(
                binding, wasm::list_direct::kItemsWord));
            c().localSet(items);
            frame.listEntries[binding] = {flags, length, items};
        }
        if (frame.entries.empty() && frame.listEntries.empty()) return false;
        loopVarCaches_.push_back(std::move(frame));
        return true;
    }

    void flushLoopVarCache() {
        if (loopVarCaches_.empty()) return;
        for (const auto& [slot, entry] : loopVarCaches_.back().entries) {
            if (!entry.written) continue;
            c().localGet(entry.bits);
            c().localSet(bitsLocal_);
            emitRawSlotStore(slot);
        }
    }

    void flushAllLoopVarCaches() {
        for (LoopVarCacheFrame& frame : loopVarCaches_) {
            for (const auto& [slot, entry] : frame.entries) {
                if (!entry.written) continue;
                c().localGet(entry.bits);
                c().localSet(bitsLocal_);
                emitRawSlotStore(slot);
            }
        }
    }

    void popLoopVarCache(bool installed) {
        if (installed) loopVarCaches_.pop_back();
    }

    const LoopVarCacheEntry* findLoopVarCache(uint32_t slot) const {
        for (auto it = loopVarCaches_.rbegin(); it != loopVarCaches_.rend(); ++it) {
            const auto found = it->entries.find(slot);
            if (found != it->entries.end()) return &found->second;
        }
        return nullptr;
    }

    const LoopListCacheEntry* findLoopListCache(uint32_t binding) const {
        for (auto it = loopVarCaches_.rbegin(); it != loopVarCaches_.rend(); ++it) {
            const auto found = it->listEntries.find(binding);
            if (found != it->listEntries.end()) return &found->second;
        }
        return nullptr;
    }

    static std::vector<std::pair<std::string, std::string>>
    parseParForLists(const std::string& raw) {
        std::vector<std::string> tokens;
        size_t pos = 0;
        while (pos <= raw.size()) {
            const size_t sep = raw.find('\x1e', pos);
            std::string token = raw.substr(
                pos, sep == std::string::npos ? std::string::npos
                                              : sep - pos);
            if (!token.empty()) tokens.push_back(std::move(token));
            if (sep == std::string::npos) break;
            pos = sep + 1;
        }
        std::vector<std::pair<std::string, std::string>> out;
        for (size_t i = 0; i + 1 < tokens.size(); i += 2)
            out.emplace_back(tokens[i], tokens[i + 1]);
        return out;
    }

    // Execute the simple par-for append body serially, but with the same
    // indexed-write specialization as native. The transaction pre-resizes a
    // speculative vector, so generated stores remain rollback-safe.
    void emitParForTry(Op& op) {
        const uint32_t success = nextLocal(wasm::ValType::I32);
        c().i32Const(0);
        c().localSet(success);
        auto finishFalse = [&] {
            c().localGet(success);
            storeResult(op.result(0));
        };
        if (op.operands.empty() || op.regions.empty() ||
            !op.region(0)->entry() || parFor_.active) {
            if (!op.operands.empty() && !op.regions.empty() && parFor_.active)
                fail(op, "nested parfor is not supported");
            finishFalse();
            return;
        }
        const double delta = op.attr("delta") ? op.attr("delta")->asDouble(1.0)
                                              : 1.0;
        const std::vector<std::pair<std::string, std::string>> lists =
            parseParForLists(std::string(op.attrStr("lists")));
        const auto counterIt = slotIndex_.find(std::string(op.attrStr("counter")));
        if (lists.empty() || counterIt == slotIndex_.end() ||
            !std::isfinite(delta) || delta != std::floor(delta)) {
            finishFalse();
            return;
        }
        std::vector<uint32_t> bindings;
        bindings.reserve(lists.size());
        for (const auto& [id, name] : lists) {
            (void)name;
            const auto it = listIndex_.find(id);
            if (it == listIndex_.end()) {
                finishFalse();
                return;
            }
            bindings.push_back(it->second);
        }

        const uint32_t count = nextLocal(wasm::ValType::F64);
        const uint32_t safeCount = nextLocal(wasm::ValType::F64);
        const uint32_t tripF = nextLocal(wasm::ValType::F64);
        const uint32_t trip = nextLocal(wasm::ValType::I64);
        const uint32_t init = nextLocal(wasm::ValType::F64);
        const uint32_t usable = nextLocal(wasm::ValType::I32);
        emitNumber(op.operands[0]);
        c().localSet(count);
        // Clamp before the trapping f64→i64 conversion. Out-of-range and
        // NaN counts become trip=0, which fails the normal par-for gate and
        // uses the exact sequential fallback instead of trapping.
        c().localGet(count);
        c().f64Const(0.5);
        c().f64Ge();
        c().localGet(count);
        c().f64Const(1000000.0);
        c().f64Le();
        c().i32And();
        c().if_();
        c().localGet(count);
        c().localSet(safeCount);
        c().else_();
        c().f64Const(0.0);
        c().localSet(safeCount);
        c().end();
        c().localGet(safeCount);
        c().f64Const(0.5);
        c().f64Add();
        c().f64Floor();
        c().localSet(tripF);
        c().localGet(tripF);
        c().i64TruncF64S();
        c().localSet(trip);

        emitRawSlotLoad(counterIt->second);
        c().localSet(bitsLocal_);
        emitImmediateToNumber();
        c().localSet(init);

        // Match xyo_par_for's gates: positive moderate trip, integral
        // counter/delta and exact integer counter range. The warp-only gate
        // is structural here because this lowering only compiles warp code.
        c().localGet(count);
        c().f64Const(0.5);
        c().f64Ge();
        c().localGet(count);
        c().f64Const(1000000.0);
        c().f64Le();
        c().i32And();
        c().localGet(tripF);
        c().f64Const(512.0);
        c().f64Ge();
        c().i32And();
        c().localGet(trip);
        c().i64Const(512);
        c().i64GeS();
        c().i32And();
        c().localGet(init);
        c().localGet(init);
        c().f64Floor();
        c().f64Eq();
        c().i32And();
        c().localGet(init);
        c().f64Abs();
        c().localGet(tripF);
        c().f64Const(std::fabs(delta));
        c().f64Mul();
        c().f64Add();
        c().f64Const(9.0e15);
        c().f64Lt();
        c().i32And();
        c().localSet(usable);

        c().localGet(usable);
        c().if_();

        // A par-for batch is one bounded primitive in the same sense as the
        // closed-form loop rewrites: its trip is already capped at 1e6, and
        // the enclosing structured loop still consumes normal iteration fuel.
        // Charging every element would make large optimized batches deopt
        // precisely when they become fast, so charge the batch once.
        c().globalGet(fuelGlobal_);
        c().i32Eqz();
        c().if_();
        bail();
        c().end();
        c().globalGet(fuelGlobal_);
        c().i32Const(1);
        c().i32Sub();
        c().globalSet(fuelGlobal_);

        std::vector<uint32_t> itemLocals;
        std::vector<uint32_t> baseLocals;
        for (uint32_t binding : bindings) {
            const uint32_t items = nextLocal(wasm::ValType::I64);
            const uint32_t base = nextLocal(wasm::ValType::I64);
            const uint32_t scratch = scratchOffset();
            c().localGet(0);
            c().localGet(tripF);
            c().f64Store(3, scratch);
            hostCall(43, static_cast<int32_t>(binding));
            c().localGet(0);
            c().i64Load(3, scratch);
            c().localSet(items);
            c().localGet(0);
            c().i64Load(3, scratch + 8);
            c().localSet(base);
            itemLocals.push_back(items);
            baseLocals.push_back(base);
        }

        const uint32_t iter = nextLocal(wasm::ValType::I64);
        c().i64Const(0);
        c().localSet(iter);
        c().block();
        c().loop();
        c().localGet(iter);
        c().localGet(trip);
        c().i64GeS();
        c().brIf(1);

        ActiveParFor previous = parFor_;
        parFor_.active = true;
        parFor_.iter = iter;
        parFor_.init = init;
        parFor_.delta = delta;
        parFor_.items = itemLocals;
        parFor_.bases = baseLocals;
        lowerBlock(*op.region(0)->entry());
        parFor_ = previous;
        if (!error_.empty()) {
            c().end();
            c().end();
            c().end();
            return;
        }

        c().localGet(iter);
        c().i64Const(1);
        c().i64Add();
        c().localSet(iter);
        c().br(0);
        c().end();
        c().end();

        // Native par-for writes the final counter as init + trip * delta.
        c().localGet(init);
        c().localGet(tripF);
        c().f64Const(delta);
        c().f64Mul();
        c().f64Add();
        canonicalBoxedFromF64();
        c().localSet(bitsLocal_);
        emitRawSlotStore(counterIt->second);
        c().i32Const(1);
        c().localSet(success);
        c().end();

        c().localGet(success);
        storeResult(op.result(0));
    }

    void emitPfCtr(const Op& op) {
        if (!parFor_.active) {
            fail(op, "pfctr outside parfor body");
            c().i64Const(0);
            return;
        }
        c().localGet(parFor_.init);
        c().localGet(parFor_.iter);
        c().f64ConvertI64S();
        c().f64Const(parFor_.delta);
        c().f64Mul();
        c().f64Add();
        canonicalBoxedFromF64();
    }

    void emitPfWrite(const Op& op) {
        const int64_t slot = op.attrInt("slot", -1);
        if (!parFor_.active || slot < 0 ||
            static_cast<size_t>(slot) >= parFor_.items.size() ||
            op.operands.empty()) {
            fail(op, "bad pfwrite slot");
            return;
        }
        const uint32_t item = nextLocal(wasm::ValType::I64);
        emitTagged(op.operands[0]);
        c().localSet(item);
        c().localGet(parFor_.items[static_cast<size_t>(slot)]);
        c().localGet(parFor_.bases[static_cast<size_t>(slot)]);
        c().localGet(parFor_.iter);
        c().i64Add();
        c().i64Const(3);
        c().i64Shl();
        c().i64Add();
        c().i32WrapI64();
        c().localGet(item);
        c().i64Store(3, 0);
    }

    void emitWhile(Op& op) {
        if (op.attrInt("warp") == 0) {
            fail(op, "non-warp while requires scheduler yields");
            return;
        }
        if (op.regions.size() != 2 || !op.region(0)->entry() ||
            !op.region(1)->entry()) {
            fail(op, "malformed xyo.while");
            return;
        }
        Block* before = op.region(0)->entry();
        Block* body = op.region(1)->entry();
        Op* condTerm = before->lastOp();
        Op* bodyTerm = body->lastOp();
        if (!condTerm || condTerm->name != "xyo.condition" ||
            !bodyTerm || bodyTerm->name != "xyo.yield") {
            fail(op, "while regions must end with condition/yield");
            return;
        }
        if (before->args.size() != op.operands.size() ||
            body->args.size() + 1 != condTerm->operands.size() ||
            before->args.size() != bodyTerm->operands.size()) {
            fail(op, "while phi arity mismatch");
            return;
        }

        const LoopIntRangeScope intRangeScope(*this, &op);
        const std::vector<LoopRemat> remats =
            analyzeWhileRemats(before, body, condTerm, bodyTerm);
        parallelCopy(op.operands, before->args);
        hoistLoopConstants({before, body});
        const bool varCache = installLoopVarCache({before, body});
        const uint32_t fuelCountdown = nextLocal(wasm::ValType::I32);
        c().i32Const(0);
        c().localSet(fuelCountdown);
        uint32_t executed = 0;
        if (!remats.empty()) {
            executed = nextLocal(wasm::ValType::I32);
            c().i32Const(0);
            c().localSet(executed);
        }
        c().block();
        c().loop();
        lowerNonTerminatorOps(*before);
        if (!error_.empty()) {
            c().end();
            c().end();
            return;
        }
        if (condTerm->operands.empty()) {
            fail(op, "while condition is empty");
            c().end();
            c().end();
            return;
        }
        emitBool(condTerm->operands[0]);
        c().i32Eqz();
        c().brIf(1);

        // 1 回の body 実行だけを atomic に進める。fuel を超える total
        // loop/call work は rollback し、interpreter が正確にやり直す。
        consumeBatchedLoopFuel(fuelCountdown);
        std::vector<Value> forwarded;
        for (size_t i = 1; i < condTerm->operands.size(); ++i)
            forwarded.push_back(condTerm->operands[i]);
        if (!remats.empty()) {
            std::vector<Value> filteredForward;
            std::vector<Value> filteredDestinations;
            for (size_t i = 0; i < forwarded.size(); ++i) {
                const bool rematerialized = std::any_of(
                    remats.begin(), remats.end(), [&](const LoopRemat& remat) {
                        return remat.taggedArg == i;
                    });
                if (rematerialized) continue;
                filteredForward.push_back(forwarded[i]);
                filteredDestinations.push_back(body->args[i]);
            }
            forwarded = std::move(filteredForward);
            parallelCopy(forwarded, filteredDestinations);
        } else {
            parallelCopy(forwarded, body->args);
        }
        lowerNonTerminatorOps(*body);
        if (!error_.empty()) {
            c().end();
            c().end();
            return;
        }
        if (executed) {
            c().i32Const(1);
            c().localSet(executed);
        }
        if (remats.empty()) {
            parallelCopy(bodyTerm->operands, before->args);
        } else {
            std::vector<Value> backedge;
            std::vector<Value> destinations;
            for (size_t i = 0; i < bodyTerm->operands.size(); ++i) {
                const bool rematerialized = std::any_of(
                    remats.begin(), remats.end(), [&](const LoopRemat& remat) {
                        return remat.taggedArg == i;
                    });
                if (rematerialized) continue;
                backedge.push_back(bodyTerm->operands[i]);
                destinations.push_back(before->args[i]);
            }
            parallelCopy(backedge, destinations);
        }
        c().br(0);
        c().end();
        c().end();
        refundBatchedLoopFuel(fuelCountdown);
        flushLoopVarCache();
        popLoopVarCache(varCache);
        if (executed) {
            c().localGet(executed);
            c().if_();
            emitRepeatRemats(before, remats);
            c().end();
        }

        std::vector<Value> results;
        for (size_t i = 0; i < op.resultTypes.size(); ++i)
            results.push_back(op.result(static_cast<uint32_t>(i)));
        parallelCopy(before->args, results);
    }

    void lowerBlock(Block& block) {
        for (Op* op : block.ops) {
            if (!error_.empty()) return;
            if (op->name == "xyo.yield")
                continue;
            if (op->name == "func.return")
                continue;  // function epilogue below supplies the ABI result
            emitOp(*op);
        }
    }

    void emitMatPowTry(Op& op) {
        static const bool enabled = [] {
            const char* env = std::getenv("XYO_WASM_MATPOW");
            return !env || env[0] != '0';
        }();
        if (!enabled) {
            c().i32Const(0);
            return;
        }
        const int64_t condKind = op.attrInt("cond", 0);
        const int64_t cmpKind = op.attrInt("cmp", 0);
        const int64_t stmtBound = op.attrInt("bound", 1);
        const int32_t flags = static_cast<int32_t>(op.attrInt("flags", 0) & 1);

        std::vector<std::pair<std::string, std::string>> vars;
        {
            const std::string raw(op.attrStr("vars"));
            size_t pos = 0;
            while (pos < raw.size()) {
                const size_t sep = raw.find('\x1e', pos);
                const std::string part = raw.substr(
                    pos, sep == std::string::npos ? std::string::npos
                                                  : sep - pos);
                if (part.empty()) break;
                const size_t mid = part.find('\x1f');
                if (mid == std::string::npos) {
                    fail(op, "matpow: bad vars attr");
                    return;
                }
                vars.emplace_back(part.substr(0, mid), part.substr(mid + 1));
                if (sep == std::string::npos) break;
                pos = sep + 1;
            }
        }
        const int64_t kv = static_cast<int64_t>(vars.size());
        const int64_t dim = op.attrInt("dim", kv + 1);
        if (kv <= 0 || kv > 32 || dim != kv + 1) {
            fail(op, "matpow: bad attrs");
            return;
        }
        auto unhex = [](char ch) -> int {
            if (ch >= '0' && ch <= '9') return ch - '0';
            if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
            if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
            return -1;
        };
        auto parseHex64 = [&](const std::string& hex, size_t idx,
                              uint64_t* out) -> bool {
            if ((idx + 1) * 16 > hex.size()) return false;
            uint64_t v = 0;
            for (int h = 0; h < 16; ++h) {
                const int digit = unhex(hex[idx * 16 + size_t(h)]);
                if (digit < 0) return false;
                v = (v << 4) | uint64_t(digit);
            }
            *out = v;
            return true;
        };

        const std::string matHex(op.attrStr("mat"));
        const std::string postHex(op.attrStr("post"));
        const std::string writRaw(op.attrStr("writ"));
        if (matHex.size() != size_t(dim * dim * 16) ||
            int64_t(postHex.size()) != kv * 8 ||
            int64_t(writRaw.size()) != kv) {
            fail(op, "matpow: bad constant sizes");
            return;
        }
        wasm::MatPowHostPlan plan;
        plan.k = kv;
        plan.dim = dim;
        plan.stmtBound = stmtBound;
        plan.flags = flags;
        plan.condKind = static_cast<int32_t>(condKind);
        plan.cmpKind = static_cast<int32_t>(cmpKind);
        plan.scratchOffset = scratchOffset();
        plan.mat.resize(size_t(dim * dim));
        plan.post.resize(size_t(kv));
        plan.writ.resize(size_t(kv));
        for (int64_t r = 0; r < dim; ++r) {
            for (int64_t cix = 0; cix < dim; ++cix) {
                uint64_t v = 0;
                if (!parseHex64(matHex, size_t(r * dim + cix), &v)) {
                    fail(op, "matpow: bad mat hex");
                    return;
                }
                plan.mat[size_t(r * dim + cix)] = static_cast<int64_t>(v);
            }
        }
        if (condKind != 0) {
            const std::string diffHex(op.attrStr("diff"));
            if (int64_t(diffHex.size()) != dim * 16) {
                fail(op, "matpow: bad diff attr");
                return;
            }
            plan.diff.resize(size_t(dim));
            for (int64_t i = 0; i < dim; ++i) {
                uint64_t v = 0;
                if (!parseHex64(diffHex, size_t(i), &v)) {
                    fail(op, "matpow: bad diff hex");
                    return;
                }
                plan.diff[size_t(i)] = static_cast<int64_t>(v);
            }
        }
        for (int64_t i = 0; i < kv; ++i) {
            uint32_t pv = 0;
            for (int h = 0; h < 8; ++h) {
                const int digit = unhex(postHex[size_t(i) * 8 + size_t(h)]);
                if (digit < 0) {
                    fail(op, "matpow: bad post hex");
                    return;
                }
                pv = (pv << 4) | uint32_t(digit);
            }
            plan.post[size_t(i)] = static_cast<int32_t>(pv);
            plan.writ[size_t(i)] = writRaw[size_t(i)] == '1' ? 1 : 0;
            const auto slot = slotIndex_.find(vars[size_t(i)].first);
            if (slot == slotIndex_.end()) {
                fail(op, "matpow variable was not present in the pre-scan");
                return;
            }
            plan.slots.push_back(slot->second);
        }
        const uint32_t planIndex = wasm::registerMatPowHostPlan(std::move(plan));
        if (planIndex == UINT32_MAX) {
            fail(op, "matpow plan registry exhausted");
            return;
        }

        const uint32_t nLocal = nextLocal(wasm::ValType::F64);
        if (!op.operands.empty()) emitNumber(op.operands[0]);
        else c().f64Const(0.0);
        c().localSet(nLocal);
        c().localGet(0);
        c().localGet(nLocal);
        c().f64Store(3, scratchOffset());
        usedHost_ = true;
        c().i32Const(44);
        c().localGet(0);
        c().i32Const(static_cast<int32_t>(planIndex));
        c().call(hostHelper_);
        c().if_();
        bail();
        c().end();
        c().localGet(0);
        c().i32Load(2, scratchOffset());
        c().i32Const(0);
        c().i32Ne();
    }

    void emitOp(Op& op) {
        if (elidedListDelete_.count(&op)) return;
        if (hoistedConstants_.count(&op)) return;
        const std::string& n = op.name;
        if (n == "xyo.div.f" && integerDivisionFullyFused(op)) return;
        if (n == "xyo.const") {
            const mlir::Attr* bits = op.attr("bits");
            if (!bits || !bits->isInt()) {
                fail(op, "missing bits attribute");
                c().i64Const(0);
            } else if (!op.resultTypes.empty() &&
                       (op.resultTypes[0] == Type::boolean() ||
                        op.resultTypes[0] == Type::i32())) {
                // 最適化 pass は raw boolean/int 定数も xyo.const で表す
                // （例: bits=1 : !xyo.bool）。!xyo.value の tagged bits と
                // 混同しないよう結果型で分ける。
                c().i32Const(static_cast<int32_t>(bits->i));
            } else {
                c().i64Const(bits->i);
            }
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.const.f64") {
            const mlir::Attr* d = op.attr("d");
            if (!d) fail(op, "missing d attribute");
            c().f64Const(d && d->isDouble() ? d->d :
                         d && d->isInt() ? double(d->i) : 0.0);
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.const.i") {
            c().i64Const(op.attrInt("v"));
            if (op.resultTypes.size() && op.resultTypes[0] == Type::i32()) {
                c().i32WrapI64();
            }
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.getvar") {
            const uint32_t slot = slotFor(op);
            if (const LoopVarCacheEntry* cached = findLoopVarCache(slot))
                c().localGet(cached->bits);
            else
                emitRawSlotLoad(slot);
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.setvar") {
            if (op.operands.empty()) {
                fail(op, "setvar needs one operand");
                return;
            }
            const uint32_t slot = slotFor(op);
            emitTagged(op.operands[0]);
            c().localSet(bitsLocal_);
            if (LoopVarCacheFrame* frame =
                    loopVarCaches_.empty() ? nullptr : &loopVarCaches_.back()) {
                auto cached = frame->entries.find(slot);
                if (cached != frame->entries.end()) {
                    c().localGet(bitsLocal_);
                    c().localSet(cached->second.bits);
                    if (cached->second.read) {
                        emitNumber(op.operands[0]);
                        c().localSet(cached->second.number);
                    }
                    return;
                }
            }
            emitRawSlotStore(slot);
            return;
        }
        if (n == "xyo.hostarg") {
            const uint32_t index = static_cast<uint32_t>(op.attrInt("index"));
            if (!current_ || !current_->entry || index >= procedureArgCount_) {
                fail(op, "hostarg outside the procedure entry ABI");
                c().i64Const(static_cast<int64_t>(val::kUndefined));
            } else {
                // [0,n): scalar / [n]: capture / [n+1,n+2]: helper scratch /
                // [n+3,...): procedure arguments. hot_jit が同じ layout で書く。
                const uint32_t offset =
                    (static_cast<uint32_t>(slotIds_.size()) + 3 + index) *
                    kSlotBytes;
                c().localGet(0);
                c().i64Load(3, offset);
            }
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.hostret") {
            if (!current_ || !current_->entry || op.operands.empty()) {
                fail(op, "hostret outside the procedure entry ABI");
                return;
            }
            emitTagged(op.operands[0]);
            c().localSet(bitsLocal_);
            // capture slot slots[n] は repeat count と同じ host ABI 語を使う。
            emitRawSlotStore(static_cast<uint32_t>(slotIds_.size()));
            return;
        }
        if (n == "xyo.arg") {
            emitArg(op);
            return;
        }
        if (n == "xyo.procret") {
            emitProcRet(op);
            return;
        }
        if (n == "xyo.call") {
            emitCall(op);
            return;
        }
        if (n == "xyo.add" || n == "xyo.sub" || n == "xyo.mul" ||
            n == "xyo.div") {
            emitBoxedArithmetic(op);
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.add.f" || n == "xyo.sub.f" || n == "xyo.mul.f" ||
            n == "xyo.div.f") {
            emitF64Arithmetic(op);
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.mod") {
            emitBoxedModulo(op);
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.mod.f") {
            // Optimized numeric IR form: same host floor-modulo semantics,
            // but the SSA result remains raw f64.
            if (op.operands.size() < 2) {
                fail(op, "mod.f needs two operands");
                c().f64Const(0.0);
            } else if (emitProvenIntegerModuloConstant(op)) {
                // emitted directly
            } else {
                const uint32_t left = nextLocal(wasm::ValType::F64);
                const uint32_t right = nextLocal(wasm::ValType::F64);
                emitNumber(op.operands[0]);
                c().localSet(left);
                emitNumber(op.operands[1]);
                c().localSet(right);
                double rightConst = 0.0;
                const bool hasRightConst = constF64(op.operands[1], &rightConst);
                if (hasRightConst) emitModuloLocals(left, right, rightConst);
                else emitDynamicModuloLocals(left, right);
            }
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.round") {
            if (op.operands.empty()) {
                fail(op, "round needs one operand");
                c().i64Const(0);
            } else if (!emitIntegerDivFloorOrRound(op, true)) {
                emitNumber(op.operands[0]);
                emitRoundF64();
                canonicalBoxedFromF64();
            } else {
                canonicalBoxedFromF64();
            }
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.round.f") {
            if (op.operands.empty()) {
                fail(op, "round.f needs one operand");
                c().f64Const(0.0);
            } else if (!emitIntegerDivFloorOrRound(op, true)) {
                emitNumber(op.operands[0]);
                emitRoundF64();
            }
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.mathop") {
            emitMathOp(op, true);
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.mathop.f") {
            emitMathOp(op, false);
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.add.i" || n == "xyo.sub.i" || n == "xyo.mul.i") {
            emitIntArithmetic(op);
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.div.i" || n == "xyo.mod.i") {
            emitIntDivMod(op);
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.lt" || n == "xyo.gt" || n == "xyo.eq") {
            emitCompare(op);
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.cmp.f") {
            emitCmpF(op);
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.cmp.i") {
            emitCmpI(op);
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.cmp.guarded") {
            emitCmpGuarded(op);
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.from_int") {
            if (deadFusedDivisionInputConversion(op)) return;
            if (elidedLetterFromInts_.count(&op) ||
                numericOnlyIntBoxes_.count(&op) ||
                rematerializedLoopBoxes_.count(&op)) return;
            if (op.operands.empty()) {
                fail(op, "from_int needs one operand");
                c().f64Const(0.0);
            } else if (typeOf(op.operands[0]) == Type::i32()) {
                emitValue(op.operands[0]);
                c().f64ConvertI32S();
            } else if (typeOf(op.operands[0]) == Type::i64()) {
                emitValue(op.operands[0]);
                c().f64ConvertI64S();
            } else {
                fail(op, "from_int input is not integer SSA");
                c().f64Const(0.0);
            }
            if (!op.resultTypes.empty() && op.resultTypes[0] == Type::value()) {
                // Widening a signed integer to f64 is never NaN, so the box is
                // just the raw binary64 bits; skip canonical-NaN selection.
                c().i64ReinterpretF64();
            }
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.to_int") {
            if (op.operands.empty()) {
                fail(op, "to_int needs one operand");
                c().i32Const(0);
            } else {
                emitNumber(op.operands[0]);
                c().localSet(tmpLocal_);
                // Trapping conversion is not a rollback status, so reject
                // NaN and out-of-range inputs conservatively before trunc.
                c().localGet(tmpLocal_);
                c().localGet(tmpLocal_);
                c().f64Eq();
                c().localGet(tmpLocal_);
                c().f64Const(-2147483648.0);
                c().f64Ge();
                c().i32And();
                c().localGet(tmpLocal_);
                c().f64Const(2147483647.0);
                c().f64Le();
                c().i32And();
                c().i32Eqz();
                c().if_();
                bail();
                c().end();
                c().localGet(tmpLocal_);
                c().i32TruncF64S();
            }
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.truthy") {
            if (op.operands.empty()) {
                fail(op, "truthy needs one operand");
                c().i32Const(0);
            } else {
                emitBool(op.operands[0]);
            }
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.boolval") {
            if (op.operands.empty()) {
                fail(op, "boolval needs one operand");
                c().i64Const(static_cast<int64_t>(val::kFalse));
            } else {
                c().i64Const(static_cast<int64_t>(val::kTrue));
                c().i64Const(static_cast<int64_t>(val::kFalse));
                emitBool(op.operands[0]);
                c().select();
            }
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.and" || n == "xyo.band") {
            if (op.operands.size() < 2) {
                fail(op, "and needs two operands");
                c().i32Const(0);
            } else {
                emitBool(op.operands[0]);
                emitBool(op.operands[1]);
                c().i32And();
            }
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.or" || n == "xyo.bor") {
            if (op.operands.size() < 2) {
                fail(op, "or needs two operands");
                c().i32Const(0);
            } else {
                emitBool(op.operands[0]);
                emitBool(op.operands[1]);
                c().i32Or();
            }
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.not" || n == "xyo.bnot") {
            if (op.operands.empty()) {
                fail(op, "not needs one operand");
                c().i32Const(0);
            } else if (op.operands[0].op &&
                       (op.operands[0].op->name == "xyo.not" ||
                        op.operands[0].op->name == "xyo.bnot") &&
                       !op.operands[0].op->operands.empty()) {
                // Boolean negation is an involution. The optimizer leaves
                // not(not(x)) in some guarded loop conditions; avoid four
                // boolean materializations in every iteration.
                emitBool(op.operands[0].op->operands[0]);
            } else {
                emitBool(op.operands[0]);
                c().i32Eqz();
            }
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.to_num" || n == "xyo.to_num.d") {
            if (deadFusedDivisionInputConversion(op)) return;
            if (elidedLetterShadows_.count(&op)) return;
            if (op.operands.empty()) {
                fail(op, "to_num needs one operand");
                c().f64Const(0.0);
            } else {
                emitNumber(op.operands[0]);
            }
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.from_num" || n == "xyo.box.f") {
            if (lazyNumericBoxes_.count(&op) ||
                rematerializedLoopBoxes_.count(&op)) return;
            if (op.operands.empty()) {
                fail(op, "from_num needs one operand");
                c().i64Const(0);
            } else {
                emitNumber(op.operands[0]);
                canonicalBoxedFromF64();
            }
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.int_exact_ok") {
            if (op.operands.empty()) {
                fail(op, "int_exact_ok needs one operand");
                c().i32Const(0);
            } else {
                const uint32_t scratch = scratchOffset();
                emitTagged(op.operands[0]);
                c().localSet(bitsLocal_);
                if (!intGuardLocal_)
                    intGuardLocal_ = nextLocal(wasm::ValType::I32);
                // Hot integer loops overwhelmingly carry plain numeric bits.
                // Evaluate xyo_int_exact_ok's numeric domain inline and keep
                // the host helper only for canonical integer strings (whose
                // lexical form must be inspected). This is exact for numbers:
                // NaN and infinity fail the range comparisons, non-integers
                // fail trunc equality, and -0.0 is rejected by bit pattern.
                emitIsNumberBits(bitsLocal_);
                c().if_();
                c().localGet(bitsLocal_);
                c().f64ReinterpretI64();
                c().localSet(numLocal_);
                c().localGet(numLocal_);
                c().f64Trunc();
                c().localGet(numLocal_);
                c().f64Eq();
                c().localGet(bitsLocal_);
                c().i64Const(static_cast<int64_t>(0x8000000000000000ULL));
                c().i64Ne();
                c().i32And();
                if (op.attrInt("nonneg")) {
                    c().localGet(numLocal_);
                    c().f64Const(0.0);
                    c().f64Ge();
                    c().i32And();
                    c().localGet(numLocal_);
                    c().f64Const(1073741824.0);
                    c().f64Le();
                    c().i32And();
                } else {
                    c().localGet(numLocal_);
                    c().f64Abs();
                    c().f64Const(1073741824.0);
                    c().f64Le();
                    c().i32And();
                }
                c().localSet(intGuardLocal_);
                c().else_();
                c().localGet(0);
                c().localGet(bitsLocal_);
                c().i64Store(3, scratch);
                hostCall(41, static_cast<int32_t>(op.attrInt("nonneg")));
                c().localGet(0);
                c().f64Load(3, scratch);
                c().f64Const(0.0);
                c().f64Ne();
                c().localSet(intGuardLocal_);
                c().end();
                c().localGet(intGuardLocal_);
            }
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.num_ok") {
            if (op.operands.empty()) {
                fail(op, "num_ok needs one operand");
                c().i32Const(0);
            } else {
                emitTagged(op.operands[0]);
                c().localSet(bitsLocal_);
                emitIsNumberBits(bitsLocal_);
            }
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.select" || n == "xyo.select.f64") {
            if (op.operands.size() < 3) {
                fail(op, "select needs three operands");
                neutralValue(op.resultTypes.empty() ? Type::value()
                                                    : op.resultTypes[0]);
            } else {
                emitValue(op.operands[1]);
                emitValue(op.operands[2]);
                emitBool(op.operands[0]);
                c().select();
            }
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.to_str") {
            // join(x, "") は Scratch ToString と同じ exact tagged result。
            // 既存 host effect ABI を使い、WASM 側で文字列化規則を複製しない。
            if (op.operands.empty()) {
                fail(op, "to_str needs one operand");
                c().i64Const(static_cast<int64_t>(val::kEmptyStr));
            } else {
                const uint32_t scratch = scratchOffset();
                emitTagged(op.operands[0]);
                c().localSet(bitsLocal_);
                c().localGet(0);
                c().localGet(bitsLocal_);
                c().i64Store(3, scratch);
                c().localGet(0);
                c().i64Const(static_cast<int64_t>(val::kEmptyStr));
                c().i64Store(3, scratch + 8);
                hostCall(18);
                c().localGet(0);
                c().i64Load(3, scratch);
            }
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.join") {
            emitTaggedBinaryHost(op, 18, 0, false);
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.letterof") {
            if (elidedLetterOf_.count(&op)) return;
            emitLetterOf(op);
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.strlen") {
            if (op.operands.empty()) {
                fail(op, "strlen needs one operand");
                c().i64Const(0);
            } else {
                emitStringLength(op.operands[0]);
                canonicalBoxedFromF64();
            }
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.timer" || n == "xyo.days2000" ||
            n == "xyo.days2000.f64") {
            const uint32_t scratch = scratchOffset();
            if (n == "xyo.days2000.f64") {
                emitNowF64();
                storeResult(op.result(0));
                return;
            }
            if (n == "xyo.days2000") {
                emitNowF64();
            } else {
                hostCall(27);
                c().localGet(0);
                c().f64Load(3, scratch);
            }
            canonicalBoxedFromF64();
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.parfor.try") {
            emitParForTry(op);
            return;
        }
        if (n == "xyo.matpow.try") {
            emitMatPowTry(op);
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.pfctr") {
            emitPfCtr(op);
            storeResult(op.result(0));
            return;
        }
        if (n == "xyo.pfwrite") {
            emitPfWrite(op);
            return;
        }
        if (n == "xyo.strcontains") {
            if (!emitConstAsciiContainsFast(op) &&
                !emitConstNeedleContainsFast(op)) {
                emitTaggedBinaryHost(op, 20, 0, true);
                // env.h adapter は bool を f64 0/1 で返す。MLIR 側は tagged
                // Scratch boolean を期待するので exact tag へ戻す。
                c().f64Const(0.0);
                c().f64Ne();
            }
            c().if_();
            c().i64Const(static_cast<int64_t>(val::kTrue));
            c().localSet(bitsLocal_);
            c().else_();
            c().i64Const(static_cast<int64_t>(val::kFalse));
            c().localSet(bitsLocal_);
            c().end();
            c().localGet(bitsLocal_);
            storeResult(op.result(0));
            return;
        }
        if (n.rfind("xyo.list.", 0) == 0) {
            emitListOp(op);
            return;
        }
        if (n == "xyo.if") {
            emitIf(op);
            return;
        }
        if (n == "xyo.empty_repeat") {
            if (op.operands.empty()) {
                fail(op, "empty_repeat needs a count");
                return;
            }
            // The integer-promotion pass records exact constant trip counts in
            // `trips`. x86 lowering treats that form as a pure yield-check
            // accounting update with no loop body. WASM loop fuel is likewise
            // only an implementation bound, so the empty countdown itself is
            // unobservable and can be omitted.
            if (op.attr("trips") && op.attr("trips")->isInt()) return;
            const uint32_t remaining = nextLocal(wasm::ValType::F64);
            emitNumber(op.operands[0]);
            c().localSet(remaining);
            c().block();
            c().loop();
            c().localGet(remaining);
            c().f64Const(0.5);
            c().f64Lt();
            c().brIf(1);
            // empty_repeat has no Scratch state effects. Mirror the native
            // helper's quantum jumping instead of counting every empty tick:
            // termination and NaN/Infinity behavior are unchanged, while the
            // normal finite case skips qmaxPure-sized chunks.
            c().localGet(remaining);
            c().f64Const(16384.0);
            c().f64Sub();
            c().localSet(remaining);
            c().br(0);
            c().end();
            c().end();
            return;
        }
        if (n == "xyo.repeat") {
            emitRepeat(op);
            return;
        }
        if (n == "xyo.while") {
            emitWhile(op);
            return;
        }
        if (n == "xyo.for_each") {
            emitForEach(op);
            return;
        }
        if (n == "xyo.all_at_once") {
            if (op.regions.size() != 1 || !op.region(0)->entry()) {
                fail(op, "malformed xyo.all_at_once");
                return;
            }
            lowerBlock(*op.region(0)->entry());
            return;
        }
        if (n == "xyo.loop_yield") {
            // WASM では fiber yield できない。warp 属性付きだけを bounded
            // atomic loop として扱い、反復 fuel で上限を掛ける。
            if (op.attrInt("warp") == 0)
                fail(op, "non-warp loop yield cannot be represented atomically");
            return;
        }
        if (n == "xyo.warp_yield") {
            // x86 lowering では warp budget を確認して scheduler へ譲るが、
            // WASM lowering は loop fuel で bounded atomic region に
            // 限定している。上限内で完走する限り budget yield は観測不能な
            // ので、ここでは loop-carried SSA をそのまま通過させればよい。
            // 上限を超える場合は yield ではなく rollback → interpreter で
            // 正確にやり直す。
            if (op.operands.size() != op.resultTypes.size()) {
                fail(op, "warp_yield arity mismatch");
                return;
            }
            // emitValue/copySourceLocal は結果を operand へ透過的に解決
            // するので、identity copy 自体は emit しない。
            return;
        }
        if (n == "xyo.condition") {
            fail(op, "conditional loops are not implemented in native WASM yet");
            return;
        }
        fail(op, "unsupported op in native WASM lowering");
        for (size_t i = 0; i < op.resultTypes.size(); ++i) {
            neutralValue(op.resultTypes[i]);
            storeResult(op.result(static_cast<uint32_t>(i)));
        }
    }
};


bool singleBlockRegions(Block* block) {
    if (!block) return false;
    for (Op* op : block->ops) {
        for (const auto& region : op->regions) {
            if (!region || region->blocks.size() != 1 ||
                !singleBlockRegions(region->entry()))
                return false;
        }
    }
    return true;
}

void scanRegions(Block* block, Scan& scan) {
    scan.block(block);
}

} // namespace

NativeWasmLowered lowerNativeWasm(mlir::Module& source,
                                  const std::string& entryName) {
    NativeWasmLowered missing;
    mlir::Module::Function* fn = source.function(entryName);
    if (!fn || !fn->body) {
        missing.error = "missing function " + entryName;
        return missing;
    }
    for (const auto& f : source.functions()) {
        const bool use = f.name == entryName ||
            (f.op && f.op->attrInt("proc") != 0);
        if (!use) continue;
        if (!singleBlockRegions(f.body)) {
            missing.error = "multi-block structured regions are not supported";
            return missing;
        }
    }
    Scan scan;
    for (const auto& f : source.functions()) {
        const bool use = f.name == entryName ||
            (f.op && f.op->attrInt("proc") != 0);
        if (use) scanRegions(f.body, scan);
    }
    if (scan.slotIds.size() > 4096) {
        missing.error = "too many scalar variable slots";
        return missing;
    }
    Gen gen(source, *fn, scan.slotIds, scan.written, scan.listIds,
            scan.procedureArgCount, scan.procedureReporter,
            scan.usesDays2000, scan.usesMod, scan.usesMathop,
            scan.usesMathTable, scan.usesLetterEq, scan.usesAsciiCache,
            scan.jsMathMask);
    return gen.run();
}

} // namespace xyo::native
