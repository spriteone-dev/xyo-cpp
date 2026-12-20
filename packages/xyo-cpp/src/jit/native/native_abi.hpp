// xyo-cpp: native JIT のターゲット ABI 定数。
//
// 生成コードの内部呼出し（手続き call・フレームレイアウト・ラベル間
// ジャンプ）は全て x86-64 SysV 風の独自規約で一貫させる。ターゲットが
// Windows でも ScriptFn と helper が sysv_abi なら変換はコンパイラが担う。
// 以下の変換はホスト ABI を直接使う場合のみ。両方を適用してはならない:
//
//  1. ホスト helper 呼出し（callSym/callAbs）: モジュール先頭に 1 つだけ
//     emit される SysV→Win64 トランスレータ `win64shim` 経由で呼ぶ。
//     shim は整数引数 6 個（rdi/rsi/rdx/rcx/r8/r9）を Win64 の
//     rcx/rdx/r8/r9 + スタックへ並べ替え、SysV スタック引数領域を
//     そのままコピーし、32 バイトの shadow space を確保してから本体を
//     call する。xmm0-3 は素通し（浮動小数点引数の位置違いは
//     各 call site で調整する。後述の kFpArgXmm を参照）。
//     shim が触れるのは Win64 で caller-saved なレジスタ（rax/rcx/rdx/
//     r8-r11/xmm0-5）だけで、xmm6-15・rbx/rbp/r12-15 は不変。rdi/rsi は
//     破壊するが、生成コードは SysV 前提で rdi/rsi を caller-saved 扱い
//     しているので問題ない（call 後に rdi/rsi の値を信用するコードは
//     存在しない）。
//  2. 生成関数の入口: JitCtx* は Win64 では rcx で届く（SysV では rdi）。
//     prologue でだけ kArg0Reg を使う。
//  3. 生成関数がホストから呼ばれる立場としての義務: Win64 では rdi/rsi が
//     callee-saved なので push/pop し、xmm6-15 は（xa/LSA 割付が使う
//     ため）prologue/epilogue で退避・復元する。
//
// AOT オブジェクト形式（aot_native）自体は ELF/COFF 非依存の独自
// コンテナなので変更不要。
#pragma once

#include "../jit_rt_abi.hpp"

#if defined(_WIN32) && !defined(XYO_JIT_SYSV_ABI)
#define XYO_NATIVE_WIN64 1
#else
#define XYO_NATIVE_WIN64 0
#endif

namespace xyo::native {

// Win64 で生成関数の第1引数（JitCtx*）が届くレジスタ。
// 内部手続き ABI は両 ABI で SysV 風（rdi 始まり）のままなので、
// これを使うのは C++ から直接呼ばれる関数の prologue だけ。
#if XYO_NATIVE_WIN64
inline constexpr bool kWin64 = true;
#else
inline constexpr bool kWin64 = false;
#endif

} // namespace xyo::native
