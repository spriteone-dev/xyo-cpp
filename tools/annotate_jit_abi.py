#!/usr/bin/env python3
# xyo-cpp: JIT extern "C" ヘルパの宣言/定義に XYO_JIT_HELPER_ABI を付与する。
# Windows x64 (MinGW) では native JIT 生成コード（SysV 私有 ABI）とホスト
# C++（Win64 ABI）の境界を sysv_abi 属性で橋渡しするため、ヘルパの全宣言を
# 一貫して注釈する。Linux ではマクロは空に展開される。
#
# 対象: 行頭（インデント無し）で始まる xyo_* 関数の宣言・定義。
# 除外: アセンブリ実装のシンボル（xyo_fiber_switch / xyo_fiber_trampoline）。
#       CRT 関数（puts 等、自分たちのコードでないもの）。
import re
import sys
import io

sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding='utf-8', errors='replace')
sys.stderr = io.TextIOWrapper(sys.stderr.buffer, encoding='utf-8', errors='replace')

# アセンブリ/外部実装 — 注釈すると C++ 側の呼出し規約が変わって壊れる。
EXCLUDE = {
    'xyo_fiber_switch',
    'xyo_fiber_trampoline',
    'puts',
}

FILES = [
    'packages/xyo-cpp/src/jit/rt.cpp',
    'packages/xyo-cpp/src/jit/rt_blocks.cpp',
    'packages/xyo-cpp/src/jit/matpow_rt.cpp',
    'packages/xyo-cpp/src/jit/parfor_rt.cpp',
    'packages/xyo-cpp/src/jit/native/native_coro.cpp',
    'packages/xyo-cpp/src/jit/native/lower_native_vars.cpp',
    'packages/xyo-cpp/src/jit/rt_symbols.cpp',
    'packages/xyo-cpp/src/jit/native/lower_native_internal.hpp',
    'packages/xyo-cpp/src/jit/jit.hpp',
    'packages/xyo-cpp/src/engine/fiber.cpp',
    'packages/xyo-cpp/src/rt/runtime_helpers.cpp',
]

# 行頭で始まる関数宣言/定義の先頭行:
#   [extern "C"] [static] TYPE... xyo_name(
# TYPE にポインタ/参照/const/namespace 修飾を許す。テンプレートは対象外。
start_pat = re.compile(
    r'^(extern "C" )?((?:static )?'
    r'[A-Za-z_][\w:<>\*&,\s]*?[\*&\s])'
    r'(xyo_\w+)\s*\(')

def annotate_line(line):
    if 'XYO_JIT_HELPER_ABI' in line:
        return line, False
    m = start_pat.match(line)
    if not m:
        return line, False
    name = m.group(3)
    if name in EXCLUDE:
        return line, False
    if m.group(1):  # extern "C" 付き — 直後に挿入
        idx = line.index('extern "C"') + len('extern "C"')
        return line[:idx] + ' XYO_JIT_HELPER_ABI' + line[idx:], True
    return 'XYO_JIT_HELPER_ABI ' + line, True

def process(path):
    lines = open(path, encoding='utf-8').read().splitlines(keepends=True)
    changed = 0
    out = []
    for line in lines:
        # 行頭が空白なら宣言開始ではない
        if line and line[0] in ' \t':
            out.append(line)
            continue
        nl, did = annotate_line(line.rstrip('\n'))
        if did:
            changed += 1
        out.append(nl + ('\n' if line.endswith('\n') else ''))
    if changed:
        open(path, 'w', encoding='utf-8', newline='\n').write(''.join(out))
    return changed

total = 0
for f in FILES:
    n = process(f)
    total += n
    print(f'{f}: {n}')
print(f'total: {total}')
