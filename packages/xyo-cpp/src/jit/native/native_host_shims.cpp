// xyo-cpp: native JIT 生成コードから CRT/外部関数へ呼び出すための shim。
// CRT 関数（puts 等）はホスト ABI（Windows では Win64）でコンパイル済み
// のため、生成コードの SysV 私有 ABI からは直接呼べない。自分たちの
// コードで書いた shim には XYO_JIT_HELPER_ABI を付けられるので、内部で
// コンパイラが ABI 変換を行う。Linux ではマクロは空でコストも同じ。
#include "../jit_rt_abi.hpp"

#include <cstdio>

extern "C" XYO_JIT_HELPER_ABI int xyo_native_puts(const char* s) {
    return std::puts(s);
}
