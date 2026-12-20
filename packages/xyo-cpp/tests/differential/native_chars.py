#!/usr/bin/env python3
"""Native letter-of, one-character comparisons and constant character classes."""
import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'tests/bench/algos'))
from gen_algo_bench import (Gen, S_add, S_call, S_change, S_ifelse, S_repeat, S_set,
                            eq, item, join, make_project, num, op, text, var, write_sb3)


def generate(path):
    source = 'aAKkKZz[/{?0 1éÉΣσςİi０|，😀..ö:4'
    inputs = ['', 'a', 'A', 'K', 'k', 'K', 'İ', 'I', 'ı', 'Σ', 'ς', 'é', 'É', ' ',
              'z', '~', '[', '{', '|', '0', '00', '0.0', '1', 'F0', 'ab', 'A0', 0, 1, -2]
    offsets = [0, -1, 0.99, 1, 1.99, 2, '3', 'word', '1.5', 1e20, 'Infinity']
    offsets += list(range(1, len(source.encode('utf-16-le')) // 2 + 4))
    g = Gen(['i', 's', 'c', 'index'], ['trace', 'offsets', 'inputs'])
    i, c = var('i'), var('c')
    letter = op('operator_letter_of', LETTER=var('index'), STRING=var('s'))

    def log(pred):
        return S_ifelse(pred, [S_add('trace', num(1))], [S_add('trace', num(0))])

    def tests():
        return ([log(eq(c, text(ch))) for ch in ('a', 'K', 'Z', 'é', 'σ', '0', ' ', '', '{', '?')]
                + [log(eq(text(ch), c)) for ch in ('A', 'k', '[', '|', '')]
                + [log(op('operator_contains', STRING1=text(chars), STRING2=c))
                   for chars in ('543212', 'abcde', 'FfGgHh', '[|:', 'Kéσ', ' a1', '')])

    g.define('probe', [], [S_set('i', num(0)), S_repeat(num(len(offsets)), [
        S_change('i', num(1)), S_set('index', item('offsets', i)),
        log(eq(letter, text('A'))), log(eq(text('k'), letter)), log(eq(letter, text('é'))),
        log(eq(letter, text('/'))), log(eq(letter, text('σ'))), S_set('c', letter), *tests(),
    ])])
    g.define('values', [], [S_set('i', num(0)), S_repeat(num(len(inputs)), [
        S_change('i', num(1)), S_set('c', item('inputs', i)), *tests(),
    ])])
    g.script([S_set('s', text(source)), S_call('probe'), S_set('s', join(var('s'), text('aA?'))),
              S_call('probe'), S_set('s', text('Z/1(k)az~[?')), S_call('probe'), S_call('values')])
    write_sb3(path, make_project(g.vars, g.lists, g, {'offsets': offsets, 'inputs': inputs}))
    return len(offsets) * 27 * 3 + len(inputs) * 22


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--binary', type=Path, default=ROOT / 'build-native/xyo')
    binary = p.parse_args().binary.resolve()
    env = {k: v for k, v in os.environ.items() if not k.startswith('XYO_')}
    env.update(XYO_JIT_BACKEND='native', XYO_NATIVE_VERBOSE='1', XYO_MLIR_NOCONSTLOOP='1')
    modes = [('off', 'utf16', 'rope'), ('eager', 'utf16', 'rope'), ('eager', 'latin1', 'flat'),
             ('eager', 'latin1', 'append-log'), ('hotspot', 'utf16', 'flat')]
    with tempfile.TemporaryDirectory(prefix='xyo-letters-') as tmp:
        path = Path(tmp) / 'chars.sb3'
        count = generate(path)
        want = None
        for mode, leaf, storage in modes:
            proc = subprocess.run([binary, 'run', path, '--print-list', 'trace', f'--jit={mode}'],
                                  text=True, capture_output=True, timeout=30, check=True,
                                  env=dict(env, XYO_STRING_LEAF=leaf, XYO_STRING_STORAGE=storage))
            got = proc.stdout.splitlines()
            assert len(got) == count, (mode, len(got), count)
            if mode == 'eager':
                assert '[native] compiled' in proc.stderr, proc.stderr
            if want is None:
                want = got
            if got != want:
                diff = [(i, a, b) for i, (a, b) in enumerate(zip(want, got)) if a != b]
                raise AssertionError((mode, leaf, storage, len(diff), diff[:20]))
            print(f'ok {mode} {leaf} {storage}: {count} predicates')


if __name__ == '__main__':
    main()
