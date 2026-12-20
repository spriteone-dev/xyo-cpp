// xyo-cpp: JIT 生成コードとホスト C++ の間の ABI ブリッジ。
//
// native JIT backend の生成コードは全プラットフォームで System V AMD64
// calling convention を使う（codegen 内閉鎖の私有 ABI: 引数 rdi/rsi/rdx/
// rcx/r8/r9、xmm は全て caller-saved）。Linux x86-64 ではこれはホスト ABI
// と一致するため何もしなくてよい。Windows x64 (MinGW) ではホストは Win64
// ABI（引数 rcx/rdx/r8/r9、xmm6-15 は callee-saved、shadow space 32B）で、
// そのままでは生成コードとホスト関数は相互に呼べない。
//
// このヘッダの注釈は次の契約を実現する:
//   - JIT 生成コードから呼ばれる extern "C" ヘルパ（rt.cpp/rt_blocks.cpp
//     等）は XYO_JIT_HELPER_ABI を定義に付け、SysV 規約でコンパイルする。
//     GCC/Clang (MinGW) は sysv_abi 属性をサポートし、ms_abi 側からの呼出し
//     はコンパイラが自動で正しくマーシャルする（xmm6-15 も sysv 呼出しでは
//     clobbered 扱いになることを検証済み）。
//   - 生成コードのエントリポイント型（ScriptFn 等）にも同じ属性を付け、
//     C++ 側の呼出しを正しい規約で emit させる。
//
// 属性を付け忘れた新規ヘルパは Windows では静かに誤動作するため、
// tools/check_jit_abi.py が定義の注釈を検査する。backend はコンパイル時
// 排他（XYO_JIT_BACKEND_NATIVE は native ビルドでのみ定義）なので、
// LLVM backend ビルドに影響はない。
#pragma once

#if defined(_WIN32) && defined(XYO_JIT_BACKEND_NATIVE) && \
    defined(__x86_64__) && !defined(__EMSCRIPTEN__) && \
    (defined(__GNUC__) || defined(__clang__))
#define XYO_JIT_SYSV_ABI 1
#define XYO_JIT_HELPER_ABI __attribute__((sysv_abi))
#else
#define XYO_JIT_HELPER_ABI
#endif
