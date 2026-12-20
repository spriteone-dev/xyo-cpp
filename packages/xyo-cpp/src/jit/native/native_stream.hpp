// Read-only, ordered binary64 reductions over affine or cyclic indices.
// Called after nest::Compiler::scan has checked effects and SSA availability.
#pragma once
#include "native_integer_region.hpp"

namespace xyo::native::stream {
template<class State, class C>
bool compile(C& c, mlir::Block& body, int64_t count) {
#if defined(XYO_SAIKYO) && XYO_SAIKYO
    if (const char* s = std::getenv("XYO_SAIKYO"); s && *s == '0') return false;
    // Two independent updates: i += step (before or after the read), and
    // sum += list[index(i)]. No other writes or conditional execution.
    mlir::Op *index = nullptr, *counter = nullptr, *total = nullptr;
    bool pre = false;
    int64_t step = 0;
    for (auto* op : body.ops) {
        if (!op->regions.empty()) return false;
        if (op->name != "xyo.setvar") continue;
        auto* add = C::arg(*op);
        if (!add || add->name != "xyo.add") return false;
        auto *lhs = C::arg(*add), *rhs = C::arg(*add, 1);
        if (!lhs || !rhs || lhs->name != "xyo.getvar" || C::key(*lhs) != C::key(*op)) return false;
        if (rhs->name == "xyo.list.item") {
            if (total) return false;
            total = op;
            index = C::arg(*rhs, 1);
        } else {
            if (counter || !C::literal(rhs, step) || !step) return false;
            counter = op;
            pre = !total;
        }
    }
    if (!counter || !index || C::key(*counter) == C::key(*total)) return false;
    const unsigned iv = C::slot(c.vars, *counter), sum = C::slot(c.vars, *total);
    // Linear: scale*i + bias. Cyclic: (scale*i + bias) % d + offset.
    int64_t scale = 1, bias = 0, period = 0, offset = 0;
    auto peel = [&](const char* name, int64_t& k) {
        if (!index || index->name != name) return true;
        if (!C::literal(C::arg(*index, 1), k)) return false;
        index = C::arg(*index);
        return index != nullptr;
    };
    if (!peel("xyo.add", offset)) return false;
    if (index->name == "xyo.mod") {
        if (!peel("xyo.mod", period) || period <= 0 || offset < 1 ||
            period + offset - 1 > INT32_MAX || !peel("xyo.add", bias)) return false;
    } else {
        bias = offset;
    }
    if (!peel("xyo.mul", scale) || index->name != "xyo.getvar" ||
        C::key(*index) != C::key(*counter)) return false;
    auto p = jit::saikyo::proveProgression(step, count, scale, bias, period);
    if (!p || p->stride < INT32_MIN || p->stride > INT32_MAX) return false;
    // The incoming i is i32. The final update, including a post-increment
    // after the last read, is checked separately from the accessed interval.
    auto& e = c.e;
    constexpr Reg base = C::base, idx = Reg::r8, ptr = Reg::r9, left = Reg::r10, end = Reg::r11;
    constexpr Reg tmp = Reg::rdx, a = Reg::rax;
    constexpr Xmm acc = Xmm::xmm0, term = Xmm::xmm1;
    const int slot = offsetof(State, num) + 8 * iv;
    e.push(C::ticks);
    e.movMR(idx, base, slot);
    e.movImm(end, step * count);
    e.addRR(end, idx);
    e.movsxd(tmp, end);
    e.cmpRR(tmp, end);
    e.jcc(Cond::ne, c.fail);
    if (pre) e.addImm(idx, int32_t(step));
    e.movImm(tmp, p->first.lo);
    e.cmpRR(idx, tmp);
    e.jcc(Cond::l, c.fail);
    e.movImm(tmp, p->first.hi);
    e.cmpRR(idx, tmp);
    e.jcc(Cond::g, c.fail);
    if (scale != 1) {
        e.movImm(tmp, scale);
        e.imulRR(idx, tmp);
    }
    if (bias) e.addImm(idx, int32_t(bias));
    e.movMR(ptr, base, offsetof(State, stream));
    if (period) {
        c.minSize[0] = unsigned(period + offset - 1);
        e.movRR(a, idx);
        e.xorRR(tmp, tmp);
        e.movImm(left, period);
        e.divReg(left);
        e.movRR(idx, tmp);
        if (offset != 1) {
            e.movImm(a, 8 * (offset - 1));
            e.addRR(ptr, a);
        }
    } else {
        // Unsigned end checks cover zero and overrun in both directions.
        e.subImm(idx, 1);
        e.movMR(tmp, base, offsetof(State, sizes));
        e.cmpRR(idx, tmp);
        e.jcc(Cond::ae, c.fail);
        e.movImm(a, (count - 1) * p->stride);
        e.addRR(a, idx);
        e.cmpRR(a, tmp);
        e.jcc(Cond::ae, c.fail);
    }
    e.movsdLoad(acc, base, offsetof(State, total));
    e.movMR(C::ticks, base, offsetof(State, ticks));
    e.movImm(left, count);
    auto head = e.newLabel(), done = e.newLabel();
    e.bind(head);
    e.movMRIdx(a, ptr, idx, 0);
    e.movqToXmm(term, a);
    e.addsd(acc, term);
    if (p->stride) {
        e.addImm(idx, int32_t(p->stride));
        if (period) {
            e.lea(tmp, idx, -int32_t(period));
            e.cmpImm(idx, int32_t(period));
            e.cmovcc(Cond::ae, idx, tmp);
        }
    }
    c.poll();
    e.subImm(left, 1);
    e.jcc(Cond::ne, head);
    // All tags are NaNs. Ordered SSE additions propagate NaN to the end,
    // so one test catches tags, numeric NaNs and opposite infinities. No
    // partial sum can escape; retry with the ordinary Scratch conversions.
    e.ucomisd(acc, acc);
    e.jcc(Cond::p, c.fail);
    e.movsdStore(base, offsetof(State, total), acc);
    e.movRM(base, slot, end);
    e.xorRR(tmp, tmp);
    e.movRM(base, offsetof(State, str) + 8 * iv, tmp);
    e.movRR(a, C::ticks);
    e.jmp(done);
    e.bind(c.fail);
    e.xorRR(a, a);
    e.bind(done);
    e.pop(C::ticks);
    e.ret();
    e.resolve();
    c.streamSum = sum + 1;
    c.modifiedVars = (1u << sum) | (1u << iv);
    ++c.proofs;
    return true;
#else
    return false;
#endif
}
} // namespace xyo::native::stream
