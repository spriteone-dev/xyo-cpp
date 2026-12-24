// xyo-cpp: native WASM lowering smoke emitter.
// 小さい xyo dialect Module を組み、lowerNativeWasm の出力を指定 dir に
// 書き出す。実 WASM runtime での instantiate/execute は
// tests/wasm/native_lower_check.mjs が行う。
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

#include "jit/native/lower_native_wasm.hpp"
#include "mlir/ir.hpp"
#include "core/value.hpp"
#include "core/sstr.hpp"

namespace {

using namespace xyo;

bool writeModule(const std::string& path,
                 const native::NativeWasmLowered& lowered) {
    std::ofstream f(path, std::ios::binary);
    f.write(reinterpret_cast<const char*>(lowered.bytes.data()),
            static_cast<std::streamsize>(lowered.bytes.size()));
    return bool(f);
}

void buildAddModule(mlir::Module& m) {
    auto* fn = m.createFunction("add_fn", {mlir::Type::ctx()});
    mlir::Builder b(m);
    b.setBlock(fn->body);
    mlir::Value cur = b.getVar("vx", "x");
    mlir::Value sum = b.add(cur, b.cstNum(2.5));
    b.setVar("vx", "x", sum);
    b.createTerminator("func.return", {});
}

void buildIfModule(mlir::Module& m) {
    auto* fn = m.createFunction("if_fn", {mlir::Type::ctx()});
    mlir::Builder b(m);
    b.setBlock(fn->body);
    mlir::Value cond = b.gt(b.getVar("vx", "x"), b.cstNum(1.0));
    mlir::Op* branch = b.create("xyo.if", {cond}, {});
    for (int arm = 0; arm < 2; ++arm) {
        mlir::Region* region = branch->addRegion();
        mlir::Block* body = region->addBlock();
        mlir::Builder nb(m);
        nb.setBlock(body);
        nb.setVar("vx", "x", nb.cstNum(arm == 0 ? 10.0 : 20.0));
        nb.createTerminator("xyo.yield", {});
    }
    b.createTerminator("func.return", {});
}

void buildModModule(mlir::Module& m) {
    auto* fn = m.createFunction("mod_fn", {mlir::Type::ctx()});
    mlir::Builder b(m);
    b.setBlock(fn->body);
    mlir::Value cur = b.getVar("vx", "x");
    mlir::Value mod = b.mod(cur, b.cstNum(5.0));
    b.setVar("vx", "x", mod);
    b.createTerminator("func.return", {});
}

void buildModPow2Module(mlir::Module& m) {
    auto* fn = m.createFunction("modpow2_fn", {mlir::Type::ctx()});
    mlir::Builder b(m);
    b.setBlock(fn->body);
    mlir::Value cur = b.getVar("vx", "x");
    mlir::Value mod = b.mod(cur, b.cstNum(8.0));
    b.setVar("vx", "x", mod);
    b.createTerminator("func.return", {});
}


void buildDivZeroModule(mlir::Module& m) {
    auto* fn = m.createFunction("divzero_fn", {mlir::Type::ctx()});
    mlir::Builder b(m);
    b.setBlock(fn->body);
    mlir::Op* z = b.create("xyo.div.f", {b.cstF64(0.0), b.cstF64(0.0)},
        {mlir::Type::f64()});
    mlir::Op* v = b.create("xyo.add.f", {z->result(0), z->result(0)},
        {mlir::Type::f64()});
    b.create("xyo.setvar", {v->result(0)}, {},
        {{"name", mlir::Attr::str("x")}, {"id", mlir::Attr::str("vx")}});
    b.createTerminator("func.return", {});
}

void buildDaysModule(mlir::Module& m) {
    auto* fn = m.createFunction("days_fn", {mlir::Type::ctx()});
    mlir::Builder b(m);
    b.setBlock(fn->body);
    mlir::Op* days = b.create("xyo.days2000", {}, {mlir::Type::value()});
    b.setVar("vx", "x", days->result(0));
    b.createTerminator("func.return", {});
}

void buildStringModule(mlir::Module& m) {
    auto* fn = m.createFunction("string_fn", {mlir::Type::ctx()});
    mlir::Builder b(m);
    b.setBlock(fn->body);
    mlir::Value cur = b.getVar("vx", "x");
    mlir::Op* joined = b.create("xyo.join",
        {cur, b.cst(xyo::Value::emptyStr().bits)}, {mlir::Type::value()});
    mlir::Op* len = b.create("xyo.strlen", {joined->result(0)},
        {mlir::Type::value()});
    b.setVar("vx", "x", len->result(0));
    b.createTerminator("func.return", {});
}

void buildLetterModule(mlir::Module& m) {
    auto* fn = m.createFunction("letter_fn", {mlir::Type::ctx()});
    mlir::Builder b(m);
    b.setBlock(fn->body);
    mlir::Value cur = b.getVar("vx", "x");
    mlir::Op* joined = b.create("xyo.join",
        {cur, b.cst(xyo::Value::emptyStr().bits)}, {mlir::Type::value()});
    mlir::Op* letter = b.create("xyo.letterof",
        {b.cstNum(2.0), joined->result(0)}, {mlir::Type::value()});
    mlir::Op* len = b.create("xyo.strlen", {letter->result(0)},
        {mlir::Type::value()});
    b.setVar("vx", "x", len->result(0));
    b.createTerminator("func.return", {});
}

void buildContainsModule(mlir::Module& m) {
    auto* fn = m.createFunction("contains_fn", {mlir::Type::ctx()});
    mlir::Builder b(m);
    b.setBlock(fn->body);
    mlir::Value cur = b.getVar("vx", "x");
    mlir::Op* joined = b.create("xyo.join",
        {cur, b.cst(xyo::Value::emptyStr().bits)}, {mlir::Type::value()});
    mlir::Op* contains = b.create("xyo.strcontains",
        {joined->result(0), cur}, {mlir::Type::value()});
    mlir::Op* branch = b.create("xyo.if", {contains->result(0)}, {});
    for (int arm = 0; arm < 2; ++arm) {
        mlir::Region* region = branch->addRegion();
        mlir::Block* body = region->addBlock();
        mlir::Builder nb(m);
        nb.setBlock(body);
        nb.setVar("vx", "x", nb.cstNum(arm == 0 ? 1.0 : 0.0));
        nb.createTerminator("xyo.yield", {});
    }
    b.createTerminator("func.return", {});
}

void buildTimerModule(mlir::Module& m) {
    auto* fn = m.createFunction("timer_fn", {mlir::Type::ctx()});
    mlir::Builder b(m);
    b.setBlock(fn->body);
    mlir::Op* timer = b.create("xyo.timer", {}, {mlir::Type::value()});
    b.setVar("vx", "x", timer->result(0));
    b.createTerminator("func.return", {});
}

void buildIntModule(mlir::Module& m) {
    auto* fn = m.createFunction("int_fn", {mlir::Type::ctx()});
    mlir::Builder b(m);
    b.setBlock(fn->body);
    mlir::Op* lhs = b.create("xyo.const.i", {}, {mlir::Type::i32()},
        {{"v", mlir::Attr::integer(-7)}});
    mlir::Op* rhs = b.create("xyo.const.i", {}, {mlir::Type::i32()},
        {{"v", mlir::Attr::integer(5)}});
    mlir::Op* rem = b.create("xyo.mod.i",
        {lhs->result(0), rhs->result(0)}, {mlir::Type::i32()});
    mlir::Op* boxed = b.create("xyo.from_int", {rem->result(0)},
        {mlir::Type::value()});
    b.setVar("vx", "x", boxed->result(0));
    b.createTerminator("func.return", {});
}

void buildIntDivModule(mlir::Module& m) {
    auto* fn = m.createFunction("intdiv_fn", {mlir::Type::ctx()});
    mlir::Builder b(m);
    b.setBlock(fn->body);
    mlir::Value input = b.getVar("vx", "x");
    mlir::Op* integer = b.create("xyo.to_int", {input}, {mlir::Type::i32()});
    mlir::Op* tagged = b.create("xyo.from_int", {integer->result(0)},
        {mlir::Type::value()});
    mlir::Op* numeric = b.create("xyo.to_num", {tagged->result(0)},
        {mlir::Type::f64()});
    mlir::Value divisor = b.cstF64(5.0);
    mlir::Op* div = b.create("xyo.div.f",
        {numeric->result(0), divisor}, {mlir::Type::f64()});
    mlir::Op* floor = b.create("xyo.mathop.f", {div->result(0)},
        {mlir::Type::f64()}, {{"op", mlir::Attr::integer(1)}});
    mlir::Op* round = b.create("xyo.round.f", {div->result(0)},
        {mlir::Type::f64()});
    mlir::Op* mod = b.create("xyo.mod.f",
        {numeric->result(0), divisor}, {mlir::Type::f64()});
    mlir::Op* floorBox = b.create("xyo.box.f", {floor->result(0)},
        {mlir::Type::value()});
    mlir::Op* roundBox = b.create("xyo.box.f", {round->result(0)},
        {mlir::Type::value()});
    mlir::Op* modBox = b.create("xyo.box.f", {mod->result(0)},
        {mlir::Type::value()});
    b.setVar("vx", "x", floorBox->result(0));
    b.setVar("vy", "y", roundBox->result(0));
    b.setVar("vz", "z", modBox->result(0));
    b.createTerminator("func.return", {});
}

void buildSharedRematModule(mlir::Module& m) {
    auto* fn = m.createFunction("sharedremat_fn", {mlir::Type::ctx()});
    mlir::Builder b(m);
    b.setBlock(fn->body);
    mlir::Value count = b.cstNum(2.0);
    mlir::Value initialTaggedA = b.cstNum(100.0);
    mlir::Value initialRaw = b.cstF64(0.0);
    mlir::Value initialTaggedB = b.cstNum(100.0);
    mlir::Op* repeat = b.create("xyo.repeat",
        {count, initialTaggedA, initialRaw, initialTaggedB}, {},
        {{"warp", mlir::Attr::integer(1)}});
    mlir::Block* body = repeat->addRegion()->addBlock();
    auto addArg = [&](uint32_t index, mlir::Type type) {
        mlir::Value value;
        value.block = body;
        value.argIndex = index;
        value.type = type;
        body->args.push_back(value);
        return value;
    };
    mlir::Value taggedA = addArg(0, mlir::Type::value());
    mlir::Value raw = addArg(1, mlir::Type::f64());
    mlir::Value taggedB = addArg(2, mlir::Type::value());
    (void)taggedA;
    mlir::Builder nb(m);
    nb.setBlock(body);
    mlir::Op* next = nb.create("xyo.add.f", {raw, nb.cstF64(1.0)},
        {mlir::Type::f64()});
    mlir::Op* box = nb.create("xyo.box.f", {next->result(0)},
        {mlir::Type::value()});
    mlir::Op* warpA = nb.create("xyo.warp_yield", {box->result(0)},
        {mlir::Type::value()});
    mlir::Op* warpB = nb.create("xyo.warp_yield", {box->result(0)},
        {mlir::Type::value()});
    nb.setVar("vx", "x", taggedB);
    nb.createTerminator("xyo.yield",
        {warpA->result(0), next->result(0), warpB->result(0)});
    b.createTerminator("func.return", {});
}

void buildWhileZeroRematModule(mlir::Module& m) {
    auto* fn = m.createFunction("whilezero_fn", {mlir::Type::ctx()});
    mlir::Builder b(m);
    b.setBlock(fn->body);
    mlir::Value initialTagged = b.cstNum(100.0);
    mlir::Value initialRaw = b.cstF64(0.0);
    mlir::Op* loop = b.create("xyo.while", {initialTagged, initialRaw},
        {mlir::Type::value(), mlir::Type::f64()},
        {{"warp", mlir::Attr::integer(1)}});
    mlir::Block* before = loop->addRegion()->addBlock();
    mlir::Block* body = loop->addRegion()->addBlock();
    auto addArg = [](mlir::Block* block, uint32_t index, mlir::Type type) {
        mlir::Value value;
        value.block = block;
        value.argIndex = index;
        value.type = type;
        block->args.push_back(value);
        return value;
    };
    mlir::Value beforeTagged = addArg(before, 0, mlir::Type::value());
    mlir::Value beforeRaw = addArg(before, 1, mlir::Type::f64());
    mlir::Value bodyTagged = addArg(body, 0, mlir::Type::value());
    mlir::Value bodyRaw = addArg(body, 1, mlir::Type::f64());
    (void)bodyTagged;
    {
        mlir::Builder bb(m);
        bb.setBlock(before);
        mlir::Value cond = bb.gt(bb.cstNum(0.0), bb.cstNum(1.0));
        bb.createTerminator("xyo.condition",
            {cond, beforeTagged, beforeRaw});
    }
    {
        mlir::Builder nb(m);
        nb.setBlock(body);
        mlir::Op* next = nb.create("xyo.add.f", {bodyRaw, nb.cstF64(1.0)},
            {mlir::Type::f64()});
        mlir::Op* box = nb.create("xyo.box.f", {next->result(0)},
            {mlir::Type::value()});
        mlir::Op* warp = nb.create("xyo.warp_yield", {box->result(0)},
            {mlir::Type::value()});
        nb.createTerminator("xyo.yield", {warp->result(0), next->result(0)});
    }
    b.setVar("vx", "x", loop->result(0));
    b.createTerminator("func.return", {});
}

void buildMathOpModule(mlir::Module& m) {
    auto* fn = m.createFunction("mathop_fn", {mlir::Type::ctx()});
    mlir::Builder b(m);
    b.setBlock(fn->body);
    mlir::Op* sqrt = b.create("xyo.mathop", {b.getVar("vx", "x")},
        {mlir::Type::value()}, {{"op", mlir::Attr::integer(3)}});
    b.setVar("vx", "x", sqrt->result(0));
    b.createTerminator("func.return", {});
}

void buildRoundModule(mlir::Module& m) {
    auto* fn = m.createFunction("round_fn", {mlir::Type::ctx()});
    mlir::Builder b(m);
    b.setBlock(fn->body);
    mlir::Value cur = b.getVar("vx", "x");
    mlir::Op* rounded = b.create("xyo.round", {cur}, {mlir::Type::value()});
    b.setVar("vx", "x", rounded->result(0));
    b.createTerminator("func.return", {});
}


void buildProcedureModule(mlir::Module& m) {
    mlir::AttrMap procAttrs{
        {"proc", mlir::Attr::integer(1)},
        {"warp", mlir::Attr::integer(1)},
        {"ret", mlir::Attr::integer(1)}};
    auto* proc = m.createFunction("procedure_fn_p0",
        {mlir::Type::ctx(), mlir::Type::ptr(), mlir::Type::i64()},
        std::move(procAttrs));
    {
        mlir::Builder pb(m);
        pb.setBlock(proc->body);
        mlir::Op* arg = pb.create("xyo.arg", {}, {mlir::Type::value()},
            {{"index", mlir::Attr::integer(0)}});
        mlir::Value done = pb.lt(arg->result(0), pb.cstNum(1.0));
        mlir::Op* branch = pb.create("xyo.if", {done}, {});
        for (int arm = 0; arm < 2; ++arm) {
            mlir::Region* region = branch->addRegion();
            mlir::Block* body = region->addBlock();
            mlir::Builder nb(m);
            nb.setBlock(body);
            if (arm == 0)
                nb.create("xyo.procret", {nb.cstNum(0.0)}, {});
            nb.createTerminator("xyo.yield", {});
        }
        mlir::Value less = pb.sub(arg->result(0), pb.cstNum(1.0));
        mlir::Op* nested = pb.create("xyo.call", {less},
            {mlir::Type::value()},
            {{"callee", mlir::Attr::str("procedure_fn_p0")},
             {"ret", mlir::Attr::integer(1)},
             {"rec", mlir::Attr::integer(1)},
             {"defwarp", mlir::Attr::integer(1)}});
        mlir::Value plus = pb.add(nested->result(0), pb.cstNum(1.0));
        pb.create("xyo.procret", {plus}, {});
        pb.createTerminator("func.return", {});
    }
    auto* fn = m.createFunction("procedure_fn", {mlir::Type::ctx()});
    mlir::Builder b(m);
    b.setBlock(fn->body);
    mlir::Op* hostArg = b.create("xyo.hostarg", {}, {mlir::Type::value()},
        {{"index", mlir::Attr::integer(0)}});
    mlir::Op* call = b.create("xyo.call", {hostArg->result(0)},
        {mlir::Type::value()},
        {{"callee", mlir::Attr::str("procedure_fn_p0")},
         {"ret", mlir::Attr::integer(1)}});
    b.create("xyo.hostret", {call->result(0)}, {});
    b.createTerminator("func.return", {});
}


void buildIcallModule(mlir::Module& m) {
    mlir::AttrMap procAttrs{
        {"proc", mlir::Attr::integer(1)},
        {"warp", mlir::Attr::integer(1)},
        {"ret", mlir::Attr::integer(0)}};
    auto* proc = m.createFunction("icall_fn_p0",
        {mlir::Type::ctx(), mlir::Type::i64()}, std::move(procAttrs));
    {
        mlir::Builder pb(m);
        pb.setBlock(proc->body);
        mlir::Op* arg = pb.create("xyo.arg", {}, {mlir::Type::value()},
            {{"index", mlir::Attr::integer(0)}});
        mlir::Value base = pb.lt(arg->result(0), pb.cstNum(2.0));
        mlir::Op* branch = pb.create("xyo.if", {base}, {});
        for (int arm = 0; arm < 2; ++arm) {
            mlir::Region* region = branch->addRegion();
            mlir::Block* body = region->addBlock();
            mlir::Builder nb(m);
            nb.setBlock(body);
            if (arm == 0) {
                mlir::Value next = nb.add(nb.getVar("vx", "x"), arg->result(0));
                nb.setVar("vx", "x", next);
            } else {
                mlir::Value less1 = nb.sub(arg->result(0), nb.cstNum(1.0));
                nb.create("xyo.call", {less1}, {},
                    {{"callee", mlir::Attr::str("icall_fn_p0")}});
                mlir::Value less2 = nb.sub(arg->result(0), nb.cstNum(2.0));
                nb.create("xyo.call", {less2}, {},
                    {{"callee", mlir::Attr::str("icall_fn_p0")}});
            }
            nb.createTerminator("xyo.yield", {});
        }
        pb.createTerminator("func.return", {});
    }
    auto* direct = m.createFunction("icall_direct_p0",
        {mlir::Type::ctx(), mlir::Type::i64()}, mlir::AttrMap{
            {"proc", mlir::Attr::integer(1)},
            {"warp", mlir::Attr::integer(1)},
            {"ret", mlir::Attr::integer(0)}});
    {
        mlir::Builder pb(m);
        pb.setBlock(direct->body);
        mlir::Op* arg = pb.create("xyo.arg", {}, {mlir::Type::value()},
            {{"index", mlir::Attr::integer(0)}});
        mlir::Value base = pb.lt(arg->result(0), pb.cstNum(2.0));
        mlir::Op* branch = pb.create("xyo.if", {base}, {});
        for (int arm = 0; arm < 2; ++arm) {
            mlir::Region* region = branch->addRegion();
            mlir::Block* body = region->addBlock();
            mlir::Builder nb(m);
            nb.setBlock(body);
            if (arm == 0) {
                nb.setVar("vx", "x", arg->result(0));
            } else {
                mlir::Value less = nb.sub(arg->result(0), nb.cstNum(1.0));
                nb.create("xyo.call", {less}, {},
                    {{"callee", mlir::Attr::str("icall_direct_p0")}});
            }
            nb.createTerminator("xyo.yield", {});
        }
        pb.createTerminator("func.return", {});
    }
    auto* fn = m.createFunction("icall_fn", {mlir::Type::ctx()});
    mlir::Builder b(m);
    b.setBlock(fn->body);
    mlir::Op* hostArg = b.create("xyo.hostarg", {}, {mlir::Type::value()},
        {{"index", mlir::Attr::integer(0)}});
    b.create("xyo.call", {hostArg->result(0)}, {},
        {{"callee", mlir::Attr::str("icall_fn_p0")}});
    b.createTerminator("func.return", {});
}

void buildProcedureDefaultModule(mlir::Module& m) {
    mlir::AttrMap procAttrs{
        {"proc", mlir::Attr::integer(1)},
        {"warp", mlir::Attr::integer(1)},
        {"ret", mlir::Attr::integer(1)}};
    auto* proc = m.createFunction("procedure_default_fn_p0",
        {mlir::Type::ctx(), mlir::Type::ptr()}, std::move(procAttrs));
    {
        mlir::Builder pb(m);
        pb.setBlock(proc->body);
        pb.createTerminator("func.return", {});
    }
    auto* fn = m.createFunction("procedure_default_fn", {mlir::Type::ctx()});
    mlir::Builder b(m);
    b.setBlock(fn->body);
    mlir::Op* call = b.create("xyo.call", {}, {mlir::Type::value()},
        {{"callee", mlir::Attr::str("procedure_default_fn_p0")},
         {"ret", mlir::Attr::integer(1)}});
    b.create("xyo.hostret", {call->result(0)}, {});
    b.createTerminator("func.return", {});
}

void buildProcedureEarlyReturnModule(mlir::Module& m) {
    mlir::AttrMap procAttrs{
        {"proc", mlir::Attr::integer(1)},
        {"warp", mlir::Attr::integer(1)},
        {"ret", mlir::Attr::integer(0)}};
    auto* proc = m.createFunction("procedure_early_fn_p0",
        {mlir::Type::ctx()}, std::move(procAttrs));
    {
        mlir::Builder pb(m);
        pb.setBlock(proc->body);
        mlir::Op* outer = pb.create("xyo.repeat", {pb.cstNum(2.0)}, {},
            {{"warp", mlir::Attr::integer(1)}});
        mlir::Block* outerBody = outer->addRegion()->addBlock();
        mlir::Builder ob(m);
        ob.setBlock(outerBody);
        mlir::Op* inner = ob.create("xyo.repeat", {ob.cstNum(3.0)}, {},
            {{"warp", mlir::Attr::integer(1)}});
        mlir::Block* innerBody = inner->addRegion()->addBlock();
        mlir::Builder nb(m);
        nb.setBlock(innerBody);
        mlir::Value next = nb.add(nb.getVar("vx", "x"), nb.cstNum(1.0));
        nb.setVar("vx", "x", next);
        mlir::Value done = nb.gt(nb.getVar("vx", "x"), nb.cstNum(4.5));
        mlir::Op* branch = nb.create("xyo.if", {done}, {});
        for (int arm = 0; arm < 2; ++arm) {
            mlir::Region* armRegion = branch->addRegion();
            mlir::Block* armBody = armRegion->addBlock();
            mlir::Builder ab(m);
            ab.setBlock(armBody);
            if (arm == 0) ab.create("xyo.procret", {}, {});
            ab.createTerminator("xyo.yield", {});
        }
        nb.createTerminator("xyo.loop_yield", {},
            {{"warp", mlir::Attr::integer(1)}});
        nb.createTerminator("xyo.yield", {});
        ob.createTerminator("xyo.loop_yield", {},
            {{"warp", mlir::Attr::integer(1)}});
        ob.createTerminator("xyo.yield", {});
        pb.createTerminator("func.return", {});
    }
    auto* fn = m.createFunction("procedure_early_fn", {mlir::Type::ctx()});
    mlir::Builder b(m);
    b.setBlock(fn->body);
    b.create("xyo.call", {}, {},
        {{"callee", mlir::Attr::str("procedure_early_fn_p0")}});
    b.createTerminator("func.return", {});
}

void buildRepeatBody(mlir::Module& m, mlir::Op* loop) {
    mlir::Region* region = loop->addRegion();
    mlir::Block* body = region->addBlock();
    mlir::Builder nb(m);
    nb.setBlock(body);
    nb.setVar("vx", "x", nb.add(nb.getVar("vx", "x"), nb.cstNum(3.0)));
    nb.createTerminator("xyo.loop_yield", {},
        {{"warp", mlir::Attr::integer(1)}});
    nb.createTerminator("xyo.yield", {});
}

void buildRepeatModule(mlir::Module& m) {
    auto* fn = m.createFunction("repeat_fn", {mlir::Type::ctx()});
    mlir::Builder b(m);
    b.setBlock(fn->body);
    b.setVar("vx", "x", b.cstNum(0.0));
    mlir::Value count = b.cstNum(5.0);
    mlir::Op* loop = b.create("xyo.repeat", {count}, {},
        {{"warp", mlir::Attr::integer(1)}});
    buildRepeatBody(m, loop);
    b.createTerminator("func.return", {});
}

void buildRepeatBailModule(mlir::Module& m) {
    auto* fn = m.createFunction("repeat_bail_fn", {mlir::Type::ctx()});
    mlir::Builder b(m);
    b.setBlock(fn->body);
    b.setVar("vx", "x", b.cstNum(0.0));
    mlir::Value count = b.cstNum(5000.0);
    mlir::Op* loop = b.create("xyo.repeat", {count}, {},
        {{"warp", mlir::Attr::integer(1)}});
    buildRepeatBody(m, loop);
    b.createTerminator("func.return", {});
}


void buildForEachModule(mlir::Module& m) {
    auto* fn = m.createFunction("foreach_fn", {mlir::Type::ctx()});
    mlir::Builder b(m);
    b.setBlock(fn->body);
    mlir::Op* loop = b.create("xyo.for_each", {b.cstNum(3.0)}, {},
        {{"id", mlir::Attr::str("vx")}, {"name", mlir::Attr::str("x")}});
    mlir::Region* region = loop->addRegion();
    mlir::Block* body = region->addBlock();
    mlir::Builder nb(m);
    nb.setBlock(body);
    nb.createTerminator("xyo.loop_yield", {},
        {{"warp", mlir::Attr::integer(1)}});
    nb.createTerminator("xyo.yield", {});
    b.createTerminator("func.return", {});
}

mlir::Value testListPtr(mlir::Builder& b) {
    return b.create("xyo.list.ptr", {}, {mlir::Type::ptr()},
        {{"id", mlir::Attr::str("lt")},
         {"name", mlir::Attr::str("l_t")}})->result(0);
}

void buildListSearchModule(mlir::Module& m) {
    auto* fn = m.createFunction("list_search_fn", {mlir::Type::ctx()});
    mlir::Builder b(m);
    b.setBlock(fn->body);
    static SStr* two = SStr::create(u"2");
    mlir::Value list = testListPtr(b);
    mlir::Value needle = b.cst(xyo::Value::string(two).bits);
    mlir::Op* index = b.create("xyo.list.itemnum", {list, needle},
        {mlir::Type::value()});
    b.setVar("vx", "x", index->result(0));
    b.createTerminator("func.return", {});
}

void buildListSearchDynamicModule(mlir::Module& m) {
    auto* fn = m.createFunction("list_search_dynamic_fn", {mlir::Type::ctx()});
    mlir::Builder b(m);
    b.setBlock(fn->body);
    mlir::Value list = testListPtr(b);
    mlir::Op* index = b.create("xyo.list.itemnum",
        {list, b.getVar("vx", "x")}, {mlir::Type::value()});
    b.setVar("vx", "x", index->result(0));
    b.createTerminator("func.return", {});
}

void buildListReplaceModule(mlir::Module& m) {
    auto* fn = m.createFunction("list_replace_fn", {mlir::Type::ctx()});
    mlir::Builder b(m);
    b.setBlock(fn->body);
    mlir::Value list = testListPtr(b);
    b.create("xyo.list.replace", {list, b.cstNum(2.0), b.cstNum(7.0)}, {});
    mlir::Op* item = b.create("xyo.list.item", {list, b.cstNum(2.0)},
        {mlir::Type::value()});
    b.setVar("vx", "x", item->result(0));
    b.createTerminator("func.return", {});
}

void buildParForModule(mlir::Module& m) {
    auto* fn = m.createFunction("parfor_fn", {mlir::Type::ctx()});
    mlir::Builder b(m);
    b.setBlock(fn->body);
    mlir::Value list = testListPtr(b);
    b.create("xyo.list.deleteall", {list}, {});
    b.setVar("vx", "x", b.cstNum(0.0));
    std::string encodedLists = std::string("lt") + '\x1e' + "l_t";
    mlir::Op* par = b.create("xyo.parfor.try", {b.cstNum(1000.0)},
        {mlir::Type::boolean()},
        {{"counter", mlir::Attr::str("vx")},
         {"cname", mlir::Attr::str("x")},
         {"delta", mlir::Attr::real(1.0)},
         {"lists", mlir::Attr::str(encodedLists)}});
    mlir::Region* region = par->addRegion();
    mlir::Block* body = region->addBlock();
    mlir::Builder nb(m);
    nb.setBlock(body);
    mlir::Op* ctr = nb.create("xyo.pfctr", {}, {mlir::Type::value()});
    nb.create("xyo.pfwrite", {ctr->result(0)}, {},
        {{"slot", mlir::Attr::integer(0)}});
    nb.createTerminator("xyo.yield", {});
    b.createTerminator("func.return", {});
}

void buildNonWarpRepeatModule(mlir::Module& m) {
    auto* fn = m.createFunction("nonwarp_repeat_fn", {mlir::Type::ctx()});
    mlir::Builder b(m);
    b.setBlock(fn->body);
    mlir::Value count = b.cstNum(2.0);
    mlir::Op* loop = b.create("xyo.repeat", {count}, {});
    buildRepeatBody(m, loop);
    b.createTerminator("func.return", {});
}

void buildDynamicRepeatModule(mlir::Module& m) {
    auto* fn = m.createFunction("optimized_repeat_fn", {mlir::Type::ctx()});
    mlir::Builder b(m);
    b.setBlock(fn->body);
    mlir::Value count = b.cstNum(5.0);
    mlir::Op* loop = b.create("xyo.repeat", {count}, {},
        {{"warp", mlir::Attr::integer(1)}});
    buildRepeatBody(m, loop);
    b.createTerminator("func.return", {});
}

bool emitOne(const std::string& dir, const char* name,
             void (*build)(mlir::Module&), bool requireVariableSlot = true) {
    mlir::Module m;
    build(m);
    std::vector<mlir::Diagnostic> errors;
    if (!mlir::verify(m, &errors)) {
        std::fprintf(stderr, "verify failed for %s: %s\n", name,
                     errors.empty() ? "?" : errors.front().message.c_str());
        return false;
    }
    native::NativeWasmLowered lowered = native::lowerNativeWasm(m, name);
    if (!lowered.ok) {
        std::fprintf(stderr, "lowerNativeWasm failed for %s: %s\n", name,
                     lowered.error.c_str());
        return false;
    }
    if (requireVariableSlot &&
        (lowered.slotIds.size() != 1 || lowered.slotIds[0] != "vx" ||
         lowered.writableSlots.size() != 1 || lowered.writableSlots[0] != 2)) {
        std::fprintf(stderr, "bad slot metadata for %s\n", name);
        return false;
    }
    return writeModule(dir + "/" + name + ".wasm", lowered);
}

bool emitOptimizedRepeat(const std::string& dir) {
    mlir::Module m;
    buildDynamicRepeatModule(m);
    m.intEligibleVars.insert("vx");
    mlir::PassStats stats;
    mlir::runStandardPipeline(m, &stats);
    std::vector<mlir::Diagnostic> errors;
    if (!mlir::verify(m, &errors)) {
        std::fprintf(stderr, "optimized verify failed: %s\n",
                     errors.empty() ? "?" : errors.front().message.c_str());
        return false;
    }
    native::NativeWasmLowered lowered =
        native::lowerNativeWasm(m, "optimized_repeat_fn");
    if (!lowered.ok) {
        std::fprintf(stderr, "optimized lowerNativeWasm failed: %s\n",
                     lowered.error.c_str());
        return false;
    }
    return writeModule(dir + "/optimized_repeat_fn.wasm", lowered);
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: %s <out-dir>\n", argv[0]);
        return 2;
    }
    const std::string dir = argv[1];
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (ec) {
        std::fprintf(stderr, "cannot create %s: %s\n", dir.c_str(),
                     ec.message().c_str());
        return 1;
    }
    bool ok = true;
    ok = emitOne(dir, "add_fn", buildAddModule) && ok;
    ok = emitOne(dir, "if_fn", buildIfModule) && ok;
    ok = emitOne(dir, "mod_fn", buildModModule) && ok;
    ok = emitOne(dir, "modpow2_fn", buildModPow2Module) && ok;
    ok = emitOne(dir, "divzero_fn", buildDivZeroModule) && ok;
    ok = emitOne(dir, "round_fn", buildRoundModule) && ok;
    ok = emitOne(dir, "mathop_fn", buildMathOpModule) && ok;
    ok = emitOne(dir, "int_fn", buildIntModule) && ok;
    ok = emitOne(dir, "intdiv_fn", buildIntDivModule, false) && ok;
    ok = emitOne(dir, "sharedremat_fn", buildSharedRematModule) && ok;
    ok = emitOne(dir, "whilezero_fn", buildWhileZeroRematModule) && ok;
    ok = emitOne(dir, "string_fn", buildStringModule) && ok;
    ok = emitOne(dir, "letter_fn", buildLetterModule) && ok;
    ok = emitOne(dir, "contains_fn", buildContainsModule) && ok;
    ok = emitOne(dir, "timer_fn", buildTimerModule) && ok;
    ok = emitOne(dir, "days_fn", buildDaysModule) && ok;
    ok = emitOne(dir, "procedure_fn", buildProcedureModule, false) && ok;
    ok = emitOne(dir, "procedure_default_fn", buildProcedureDefaultModule, false) && ok;
    ok = emitOne(dir, "icall_fn", buildIcallModule) && ok;
    ok = emitOne(dir, "procedure_early_fn", buildProcedureEarlyReturnModule) && ok;
    ok = emitOne(dir, "repeat_fn", buildRepeatModule) && ok;
    ok = emitOne(dir, "foreach_fn", buildForEachModule) && ok;
    ok = emitOne(dir, "list_search_fn", buildListSearchModule) && ok;
    ok = emitOne(dir, "list_search_dynamic_fn", buildListSearchDynamicModule) && ok;
    ok = emitOne(dir, "list_replace_fn", buildListReplaceModule) && ok;
    ok = emitOne(dir, "parfor_fn", buildParForModule) && ok;
    ok = emitOne(dir, "repeat_bail_fn", buildRepeatBailModule) && ok;
    ok = emitOptimizedRepeat(dir) && ok;
    {
        mlir::Module nonwarp;
        buildNonWarpRepeatModule(nonwarp);
        native::NativeWasmLowered lowered =
            native::lowerNativeWasm(nonwarp, "nonwarp_repeat_fn");
        if (lowered.ok) {
            std::fprintf(stderr, "non-warp repeat unexpectedly compiled\n");
            ok = false;
        }
    }
    std::printf("native_wasm_smoke: %s\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
