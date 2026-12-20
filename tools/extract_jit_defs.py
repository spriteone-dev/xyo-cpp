#!/usr/bin/env python3
# xyo-cpp: extern "C" JIT ヘルパの「定義」から正確なシグネチャを抽出する。
# Windows sysv_abi ブリッジ用の共有宣言ヘッダ生成を補助する。
import re
import sys
import io

sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding='utf-8', errors='replace')

FILES = [
    'packages/xyo-cpp/src/jit/rt.cpp',
    'packages/xyo-cpp/src/jit/rt_blocks.cpp',
    'packages/xyo-cpp/src/jit/matpow_rt.cpp',
    'packages/xyo-cpp/src/jit/parfor_rt.cpp',
    'packages/xyo-cpp/src/jit/native/native_coro.cpp',
    'packages/xyo-cpp/src/jit/native/lower_native_vars.cpp',
    'packages/xyo-cpp/src/engine/fiber.cpp',
]

def extract(path):
    src = open(path, encoding='utf-8').read()
    out = []
    # extern "C" ブロックを抽出（ネスト無し前提、行頭 extern "C" {）
    for m in re.finditer(r'extern "C" \{(.*?)\n\}', src, re.S):
        body = m.group(1)
        i = 0
        # 行頭始まりの関数定義: ret name(args) { を greedy スキャン
        for fm in re.finditer(
                r'\n((?:[A-Za-z_][\w:<>\*&\s,]*?\s+)?(xyo_\w+)\s*\([^()]*?(?:\([^()]*\)[^()]*)*\)\s*(?:const)?\s*)\{',
                body):
            sig = fm.group(1).strip()
            sig = re.sub(r'\s+', ' ', sig)
            # 戻り値型の先頭に static/inline は extern "C" helper では
            # 使わない想定。コメント混入は手確認。
            out.append((fm.group(2), sig))
    return out

seen = {}
dups = []
for f in FILES:
    for name, sig in extract(f):
        if name in seen:
            dups.append((name, seen[name][1], f))
            continue
        seen[name] = (sig, f)

print(f'// {len(seen)} definitions')
for name in sorted(seen):
    sig, f = seen[name]
    print(f'{sig};  // {f.split("/")[-1]}')
if dups:
    print('// DUPS:', file=sys.stderr)
    for d in dups:
        print(d, file=sys.stderr)
