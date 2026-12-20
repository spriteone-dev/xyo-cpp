#!/usr/bin/env python3
"""Compare native interactive JIT compile costs without a wall-time assertion."""
import argparse
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'tests/bench/algos'))
from gen_algo_bench import Gen, S_change, S_repeat, make_project, num, write_sb3


def run(binary, source, lazy):
    env = {k: v for k, v in os.environ.items() if not k.startswith('XYO_')}
    env.update(SDL_VIDEODRIVER='dummy', SDL_AUDIODRIVER='dummy',
               XYO_JIT_BACKEND='native', XYO_JIT_MODE='hotspot',
               XYO_JIT_LAZY_MODE=lazy, XYO_NATIVE_VERBOSE='1',
               XYO_JIT_COMPILE_STATS='1', XYO_DUMPVARS='json',
               XYO_EXIT_ON_DONE='1')
    result = subprocess.run([binary, 'play', source], env=env, timeout=30,
                            capture_output=True, text=True, check=True)
    state, _ = json.JSONDecoder().raw_decode(result.stdout[result.stdout.index('{'):])
    assert state['Bench']['sum'] == '4800', state
    stats = re.search(r'\[jit-compile\] sync attempts=24 success=24 total_ms=([\d.]+)', result.stderr)
    assert stats and result.stderr.count('[native] compiled ') == 24, result.stderr
    analysis = 'global' if lazy == 'off' else 'local'
    assert result.stderr.count('analysis=' + analysis) == 24, result.stderr
    print(f'lazy={lazy}: sum=4800, sync_ms={stats[1]}')


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('binary', type=Path)
    binary = parser.parse_args().binary.resolve()
    with tempfile.TemporaryDirectory() as tmp:
        source = Path(tmp) / 'native.sb3'
        g = Gen(['sum'], [])
        for i in range(24):
            g.script([S_repeat(num(2), [S_change('sum', num(1)) for _ in range(100)])], x=i*300)
        write_sb3(str(source), make_project(g.vars.keys(), g.lists.keys(), g))
        run(binary, source, 'off')
        run(binary, source, 'on')
        run(binary, source, 'auto')


if __name__ == '__main__':
    main()
