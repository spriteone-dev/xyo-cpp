#!/usr/bin/env python3
# xyo-cpp: xyo_* helper の局所前方宣言への XYO_JIT_HELPER_ABI 一括注釈。
# Windows x64 native では、ホスト側から helper を直接呼ぶ TU でも宣言が
# sysv_abi で注釈されていないと ms_abi で marshaling して ABI 不一致になる。
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

def main():
    names = set()
    for f in subprocess.run(['git', 'grep', '-l', 'XYO_JIT_HELPER_ABI', '--', 'packages/xyo-cpp/src'],
                            capture_output=True, text=True, cwd=str(ROOT)).stdout.splitlines():
        try:
            text = (ROOT / f).read_text(encoding='utf-8', errors='replace')
        except OSError:
            continue
        for m in re.finditer(r'XYO_JIT_HELPER_ABI[^\n;{}]*?\b(xyo_\w+|intExactOk)\s*\(', text):
            names.add(m.group(1))

    total = 0
    files = 0
    for ext in ('*.cpp', '*.hpp'):
        for path in sorted((ROOT / 'packages/xyo-cpp/src').rglob(ext)):
            rel = path.relative_to(ROOT).as_posix()
            text = path.read_text(encoding='utf-8', errors='replace')
            lines = text.splitlines(keepends=True)
            out = []
            changed = 0
            for line in lines:
                stripped = line.strip()
                if ('XYO_JIT_HELPER_ABI' not in line and stripped.endswith(';')
                        and '(' in line):
                    for n in names:
                        if re.search(r'\b' + re.escape(n) + r'\s*\([^()]*\)\s*;', line) and \
                           re.match(r'\s*(extern\s+"C"\s+)?(u?int\d+_t|void|double|bool|const\s|char|xyo::|struct\s)', line):
                            # extern "C" の直後か行頭に挿入
                            m2 = re.match(r'^(\s*(?:extern\s+"C"\s+)?)(.*)$', line)
                            head, rest = m2.group(1), m2.group(2)
                            line = f'{head}XYO_JIT_HELPER_ABI {rest}'
                            changed += 1
                            break
                out.append(line)
            if changed:
                path.write_text(''.join(out), encoding='utf-8', newline='\n')
                total += changed
                files += 1
                print(f'{rel}: {changed}')
    print(f'total {total} annotations in {files} files')

if __name__ == '__main__':
    main()
