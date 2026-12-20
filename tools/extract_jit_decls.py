#!/usr/bin/env python3
# xyo-cpp: JIT helper 宣言の抽出（Windows sysv_abi ブリッジ用）。
# rt_symbols.cpp / lower_native_internal.hpp / aot_native.cpp から
# extern "C" ヘルパ宣言を集め、重複を除いた一覧を出力する。
# 生成物は手でレビューして jit_rt_decls.hpp に反映する。
import re
import sys
import io

sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding='utf-8', errors='replace')

ROOT = 'packages/xyo-cpp'

def read(p):
    return open(p, encoding='utf-8').read()

# (ret, name, args, source) — 1行関数宣言のみ（複数行引数は別途手で足す）
pat = re.compile(
    r'^([A-Za-z_][\w:<>\*&\s]*?)\s+(xyo_\w+)\s*\(([^;{}]*)\);', re.M)

decls = {}
order = []

def add(ret, name, args, src):
    ret = re.sub(r'\s+', ' ', ret.strip())
    args = re.sub(r'\s+', ' ', args.strip())
    key = name
    sig = (ret, args)
    if key in decls:
        if decls[key][0] != sig:
            print(f'CONFLICT {name}: {decls[key][0]} [{decls[key][1]}] vs {sig} [{src}]')
        return
    decls[key] = (sig, src)
    order.append(key)

def scan(path, srcname):
    src = read(path)
    for m in re.finditer(r'extern "C" \{(.*?)\n\}', src, re.S):
        body = m.group(1)
        # 複数行にまたがる宣言を1行へ潰す（引数内の改行）
        flat = re.sub(r'\n\s+', ' ', body)
        flat = flat.replace('\n', '\n')
        for dm in pat.finditer(flat):
            add(dm.group(1), dm.group(2), dm.group(3), srcname)

scan(f'{ROOT}/src/jit/rt_symbols.cpp', 'rt_symbols')
scan(f'{ROOT}/src/jit/native/lower_native_internal.hpp', 'internal')

print(f'# {len(order)} unique helpers')
for name in order:
    (ret, args), src = decls[name]
    print(f'{ret} {name}({args});  // {src}')
