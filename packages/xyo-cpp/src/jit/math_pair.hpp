// Scratch sine and cosine of one angle, rounded to the 1e-10 lattice used by
// the math blocks. Two doubles are returned in the SysV SSE registers.
#pragma once
#include "jit_rt_abi.hpp"

namespace xyo {
struct JitCtx;
}
struct XyoMathPair {
    double sine;
    double cosine;
};
extern "C" XYO_JIT_HELPER_ABI XyoMathPair xyo_math_sincos(xyo::JitCtx*, double);
