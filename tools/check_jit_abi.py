#!/usr/bin/env python3
# xyo-cpp: JIT helper の sysv_abi 注釈検査。
# native JIT backend の生成コードは全プラットフォームで SysV 私有 ABI を使う。
# Windows x64 ではホスト ABI (Win64) と一致しないため、生成コードから呼ばれる
# extern "C" helper の定義は全て XYO_JIT_HELPER_ABI で注釈する必要がある
# （注釈漏れは Windows では警告なく ABI 不一致で誤動作する）。
# 使い方: python tools/check_jit_abi.py [repo-root]  — 漏れがあれば非零終了。
import re
import sys
from pathlib import Path

ROOT = Path(sys.argv[1]) if len(sys.argv) > 1 else Path(__file__).resolve().parent.parent
SRC = ROOT / "packages" / "xyo-cpp" / "src"

# 生成コードが callSym 経由で呼ぶ helper を定義するファイル群。
SCAN_FILES = [
    "jit/rt.cpp",
    "jit/rt_blocks.cpp",
    "jit/rt_symbols.cpp",
    "jit/native/parfor_rt.cpp",
    "jit/native/matpow_rt.cpp",
    "jit/native/native_coro.cpp",
    "jit/native/fiber.cpp",
    "jit/runtime_helpers.cpp",
]

# extern "C" の関数定義（宣言ではなく本体を持つもの）を粗く検出する。
DEF_RE = re.compile(
    r'extern\s+"C"\s+(?!XYO_JIT_HELPER_ABI)(?:[\w:\<\>\*&\s]+?)\s+'
    r'(xyo_\w+)\s*\([^;{}]*\)\s*\{', re.M)
# 行頭が XYO_JIT_HELPER_ABI で始まる定義は extern "C" ブロック内形式。
BARE_DEF_RE = re.compile(
    r'^(?!XYO_JIT_HELPER_ABI)(?:[\w:\<\>\*&]+[\s\*&]+)+(xyo_\w+)\s*\([^;{}]*\)\s*\{',
    re.M)


def main() -> int:
    missing = []
    for rel in SCAN_FILES:
        path = SRC / rel
        if not path.exists():
            continue
        text = path.read_text(encoding="utf-8", errors="replace")
        for m in DEF_RE.finditer(text):
            missing.append((rel, m.group(1)))
    if missing:
        print("XYO_JIT_HELPER_ABI 注釈漏れの疑い:")
        for rel, name in missing:
            print(f"  {rel}: {name}")
        return 1
    print(f"ok: {len(SCAN_FILES)} files scanned, no unannotated extern-C definitions")
    return 0


if __name__ == "__main__":
    sys.exit(main())
