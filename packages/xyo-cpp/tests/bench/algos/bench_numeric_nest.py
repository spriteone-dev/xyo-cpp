#!/usr/bin/env python3
"""Fixed-work check for native loop versions. No internal timers or repeated inputs.

Pass one or more xyo executables; all run the same generated projects. Each
sample includes process startup, loading, compilation and printing the trace.
CPU time includes child workers; do not compare it to scratch-bench ops/ms.
"""
import argparse
import os
from pathlib import Path
import resource
from statistics import median
import subprocess
import tempfile
import time

from gen_algo_bench import (
    Gen, S_add, S_call, S_change, S_if, S_ifelse, S_repeat, S_replace, S_set, S_until,
    add, arg, div, eq, floor_, ge, gt, item, join, make_project, mod, mul, num, op, sub, text, var, write_sb3,
)


def advance():
    return S_set("seed", mod(add(mul(var("seed"), num(234577)), num(1343)), num(1000000007)))


def next_value(seed):
    return (seed * 234577 + 1343) % 1000000007


def generate(path, g, lists, inner, rounds):
    g.define("work", [], [S_set("seed", num(3345)), S_set("t", num(0)), S_repeat(num(rounds), inner)])
    trace = [S_add("trace", var("seed")), S_add("trace", var("t"))]
    trace += [S_add("trace", item("cells", num(i + 1))) for i in range(len(lists["cells"]))]
    g.script([S_call("work"), *trace])
    write_sb3(path, make_project(g.vars, g.lists, g, lists))


def affine(path, sort=False):
    rounds, n = (2600 if sort else 55000), 97
    g = Gen(["row", "col", "seed", "tmp", "t"], ["cells", "trace"])
    row, col = var("row"), var("col")
    left, right = item("cells", col), item("cells", add(col, num(1)))
    inner = [S_set("row", num(0)), S_repeat(num(n), [
        S_change("row", num(1)), advance(),
        S_replace("cells", row, mod(var("seed"), num(65536))),
    ])]
    if sort:
        inner += [S_set("row", num(0)), S_repeat(num(n - 1), [
            S_set("col", num(1)), S_repeat(sub(num(n - 1), row), [
                S_if(gt(right, left), [S_set("tmp", right), S_replace("cells", add(col, num(1)), left),
                                       S_replace("cells", col, var("tmp"))]),
                S_change("col", num(1)),
            ]), S_change("row", num(1)),
        ])]
    inner.append(S_set("t", mod(add(var("t"), item("cells", num(43))), num(65536))))
    generate(path, g, {"cells": [0] * n}, inner, rounds)
    seed, total = 3345, 0
    for _ in range(rounds):
        cells = []
        for _ in range(n):
            seed = next_value(seed)
            cells.append(seed % 65536)
        if sort:
            cells.sort(reverse=True)
        total = (total + cells[42]) % 65536
    return [seed, total, *cells]


def weighted(path):
    rows, cols, rounds = 19, 37, 24000
    g = Gen(["row", "col", "seed", "sum", "t"], ["samples", "weights", "cells", "trace"])
    row, col, seed = var("row"), var("col"), var("seed")
    values = [(i * 31 + 81) % 197 for i in range(rows * cols)]
    weights = [(i * 23 + 7) % 137 for i in range(cols)]
    inner = [advance(), S_replace("samples", add(mod(seed, num(len(values))), num(1)), mod(seed, num(256))),
             S_set("row", num(1)), S_repeat(num(rows), [
                 S_set("col", num(0)), S_set("sum", num(0)), S_repeat(num(cols), [
                     S_change("sum", mul(item("samples", add(row, mul(col, num(rows)))),
                                         item("weights", sub(num(cols), col)))),
                     S_change("col", num(1)),
                 ]),
                 S_replace("cells", row, var("sum")), S_change("row", num(1)),
             ]),
             S_set("t", mod(add(var("t"), item("cells", add(mod(seed, num(rows)), num(1)))), num(65536)))]
    generate(path, g, {"cells": [0] * rows, "samples": values, "weights": weights}, inner, rounds)
    # Independent oracle: recompute just the affected row after each edit.
    def dot(r):
        return sum(a * b for a, b in zip(values[r::rows], reversed(weights)))
    cells = [dot(r) for r in range(rows)]
    x, total = 3345, 0
    for _ in range(rounds):
        x = next_value(x)
        values[x % len(values)] = x % 256
        cells[x % rows] = dot(x % rows)
        total = (total + cells[x % rows]) % 65536
    return [x, total, *cells]


def resample(path):
    """Bounded relaxation through two independent arrays with changing input."""
    n, width, rounds = 71, 83, 12500
    g = Gen(["seed", "t", "i", "j", "x", "v", "start", "limit"],
            ["samples", "order", "cells", "trace"])
    i, j, x, v, seed = map(var, ("i", "j", "x", "v", "seed"))
    order = [(r * 17 + 5) % width + 1 for r in range(width)]
    data = [r / 8 for r in range(width)]
    body = [advance(), S_set("i", num(1)), S_set("limit", add(num(4), mod(seed, num(8)))),
            S_set("start", div(mod(seed, num(64)), num(8))),
            S_replace("samples", add(mod(seed, num(width)), num(1)), var("start")),
            S_repeat(num(n), [
                S_set("x", div(add(var("start"), i), num(4))), S_set("j", num(0)),
                S_until(ge(j, var("limit")), [
                    S_set("v", item("samples", item("order", add(i, j)))),
                    S_ifelse(gt(x, v), [S_set("x", div(sub(x, v), num(2)))],
                             [S_set("x", mul(add(x, v), num(0.75)))]),
                    S_change("j", num(1)),
                ]),
                S_replace("cells", i, floor_(mul(x, num(256)))), S_change("i", num(1)),
            ]),
            S_set("t", mod(add(var("t"), item("cells", add(mod(seed, num(n)), num(1)))), num(65536)))]
    generate(path, g, {"samples": data, "order": order, "cells": [0] * n}, body, rounds)
    # The reference evaluates only the sampled output until the final pass.
    def cell(r):
        y = (start + r + 1) / 4
        for p in order[r:r + 4 + state % 8]:
            val = data[p - 1]
            y = (y - val) * 0.5 if y > val else (y + val) * 0.75
        return int(y * 256)
    state, total = 3345, 0
    for _ in range(rounds):
        state = next_value(state)
        start = data[state % width] = (state % 64) / 8
        total = (total + cell(state % n)) % 65536
    return [state, total, *(cell(r) for r in range(n))]


def paint(path):
    """Scan every other cell; a mismatching cell starts an odd-stride fill."""
    n, rounds = 2050, 16000
    g = Gen(["i", "j", "ink", "step", "seed", "total"], ["cells", "trace"])
    i, j, ink, step, seed = map(var, ("i", "j", "ink", "step", "seed"))
    g.define("paint", [], [S_set("seed", num(3345)), S_set("ink", num(0)), S_set("total", num(0)),
        S_repeat(num(rounds), [
            advance(), S_change("ink", num(1)), S_set("i", add(num(1), mod(seed, num(2)))),
            S_set("step", add(num(5), mul(num(2), mod(seed, num(4))))),
            S_repeat(num(1024), [
                S_if(op("operator_not", OPERAND=eq(item("cells", i), ink)), [
                    S_set("j", add(i, num(0))), S_until(gt(j, num(n)), [
                        S_replace("cells", j, ink), S_change("j", step),
                    ]),
                ]), S_change("i", num(2)),
            ]), S_change("total", item("cells", add(num(1), mod(seed, num(13))))),
        ]),
    ])
    g.script([S_call("paint"), S_add("trace", seed), S_add("trace", var("total")),
              S_set("i", num(0)), S_repeat(num(n), [S_change("i", num(1)), S_add("trace", item("cells", i))])])
    write_sb3(path, make_project(g.vars, g.lists, g, {"cells": [0] * n}))
    # Each pass has a fresh color. The first s indices of the stride-two
    # scan cover every residue class exactly once since s is odd.
    cells = [0] * n
    state, total = 3345, 0
    for color in range(1, rounds + 1):
        state = next_value(state)
        first, s = state % 2, 5 + 2 * (state % 4)
        for k in range(first, first + 2 * s, 2):
            cells[k::s] = [color] * ((n - 1 - k) // s + 1)
        total += cells[state % 13]
    return [state, total, *cells]


def branch_sum(path):
    """Two-way recursion with changing edge weights and an observable unwind."""
    rounds = 5200
    g = Gen(["seed", "sum", "visited", "total"], ["trace"])
    sig = "visit %s %s"
    n, w, seed = arg("levels"), arg("mass"), var("seed")
    g.define(sig, ["levels", "mass"], [
        S_change("visited", num(1)),
        S_ifelse(gt(n, num(0)), [
            S_call(sig, [sub(n, num(1)), add(w, num(2))]),
            S_change("sum", n),
            S_call(sig, [sub(n, num(1)), add(w, num(5))]),
        ], [S_change("sum", w)]),
    ])
    g.define("work", [], [
        S_set("seed", num(3345)), S_set("visited", num(0)), S_set("total", num(0)),
        S_repeat(num(rounds), [
            advance(), S_set("sum", num(0)),
            S_call(sig, [add(num(9), mod(seed, num(4))), mod(seed, num(8192))]),
            S_set("total", mod(add(var("total"), var("sum")), num(1000000007))),
        ]),
    ])
    g.script([S_call("work"), *(S_add("trace", var(v)) for v in ("seed", "visited", "sum", "total"))])
    write_sb3(path, make_project(g.vars, g.lists, g))
    state, visited, total = 3345, 0, 0
    for _ in range(rounds):
        state = next_value(state)
        depth, mass = 9 + state % 4, state % 8192
        visited += (2 << depth) - 1
        # Each level's left/right increments occur in half of all leaves.
        value = (mass << depth) + 7 * depth * (1 << (depth - 1))
        value += sum((depth - i) << i for i in range(depth))
        total = (total + value) % 1000000007
    return [state, visited, value, total]


def odd_divisors(path):
    """Sum the small odd divisors for a moving window of 16 input numbers."""
    rounds = 21000
    g = Gen(["seed", "sum", "i"], ["trace"])
    i, seed = var("i"), var("seed")
    g.define("work", [], [
        S_set("seed", num(3345)), S_set("sum", num(0)),
        S_repeat(num(rounds), [
            advance(),
            S_repeat(num(16), [
                S_change("seed", num(1)), S_set("i", num(1)),
                S_until(gt(i, num(127)), [
                    S_if(eq(mod(seed, i), num(0)), [S_change("sum", i)]),
                    S_change("i", num(2)),
                ]),
            ]),
        ]),
    ])
    g.script([S_call("work"), S_add("trace", seed), S_add("trace", var("sum")), S_add("trace", i)])
    write_sb3(path, make_project(g.vars, g.lists, g))
    state, total = 3345, 0
    for _ in range(rounds):
        state = next_value(state)
        # Count the multiples in (state, state + 16] by endpoint quotients.
        total += sum(d * ((state + 16) // d - state // d) for d in range(1, 128, 2))
        state += 16
    return [state, total, 129]


def tokenize(path):
    """Scan moving windows of generated records, classifying delimiters and digits."""
    alphabet = 'a:7F4[]q/xA?0|-8kKz4+,~6g1a42'
    source_state = 8729
    records = []
    for _ in range(53):
        chars = []
        for _ in range(113):
            source_state = next_value(source_state)
            chars.append(alphabet[source_state % len(alphabet)])
        records.append(''.join(chars))
    rounds, width = 49000, 71
    g = Gen(['seed', 'row', 'i', 'unit', 'net', 'digits', 'fields'], ['data', 'trace'])
    i, row, unit, seed = map(var, ('i', 'row', 'unit', 'seed'))
    g.define('next', [], [S_set('unit', op('operator_letter_of', LETTER=i, STRING=row)),
                           S_change('i', num(1))])
    g.define('scan', [], [S_set('seed', num(3345)), S_set('net', num(0)), S_set('digits', num(0)),
        S_set('fields', num(0)), S_repeat(num(rounds), [
            advance(), S_set('row', item('data', add(num(1), mod(seed, num(len(records)))))),
            S_set('i', add(num(1), mod(seed, num(len(records[0]) - width + 1)))),
            S_repeat(num(width), [S_call('next'),
                S_ifelse(eq(unit, text('[')), [S_change('net', i)], [
                    S_if(eq(text(']'), unit), [S_change('net', sub(num(0), i))])]),
                S_if(eq(unit, text(':')), [S_change('fields', num(1))]),
                S_if(eq(unit, text('|')), [S_change('fields', num(2))]),
                S_if(op('operator_contains', STRING1=text('0912345678'), STRING2=unit),
                     [S_change('digits', unit)]),
            ]),
        ])])
    g.script([S_call('scan'), *[S_add('trace', var(k)) for k in ('seed', 'net', 'fields', 'digits', 'i')]])
    write_sb3(path, make_project(g.vars, g.lists, g, {'data': records}))
    state, net, fields, digits = 3345, 0, 0, 0
    for _ in range(rounds):
        state = next_value(state)
        record = records[state % len(records)]
        start = state % (len(record) - width + 1)
        window = record[start:start + width]
        net += sum(k * ((ch == '[') - (ch == ']')) for k, ch in enumerate(window, start + 2))
        fields += window.count(':') + 2 * window.count('|')
        digits += sum(int(ch) for ch in window if ch.isdigit())
    return [state, net, fields, digits, start + width + 1]


def bins(path):
    """Accumulate differently sized bins across varying integer intervals."""
    rounds, size = 14000, 601
    g = Gen(['seed', 'n', 'offset', 'total', 't'], ['trace'])
    n = var('n')
    start = mod(var('seed'), num(407))
    contributions = [floor_(div(n, num(13))), op('operator_round', NUM=div(n, num(6))),
                     op('operator_mathop', {'OPERATOR': 'ceiling'}, NUM=div(n, num(32))),
                     op('operator_mathop', {'OPERATOR': 'abs'}, NUM=sub(n, var('offset')))]
    g.define('work', [], [S_set('seed', num(3345)), S_set('t', num(0)), S_repeat(num(rounds), [
        advance(), S_set('n', start), S_set('offset', mod(var('seed'), num(997))), S_set('total', num(0)),
        S_repeat(num(size), [S_change('n', num(1)),
                             *[S_change('total', value) for value in contributions]]),
        S_change('t', mod(var('total'), num(65521))),
    ])])
    g.script([S_call('work'), *[S_add('trace', var(k)) for k in ('seed', 't', 'n', 'total')]])
    write_sb3(path, make_project(g.vars, g.lists, g))

    def prefix(n, d, bias=0):
        q, r = divmod(n + 1 + bias, d)
        return d * q * (q - 1) // 2 + q * r

    def distance(n, center):
        return (n - center) * (abs(n - center) + (1 if n >= center else -1)) // 2

    state, t = 3345, 0
    for _ in range(rounds):
        state = next_value(state)
        lo, hi = state % 407, state % 407 + size
        total = sum(prefix(hi, d, b) - prefix(lo, d, b) for d, b in [(13, 0), (6, 3), (32, 31)])
        total += distance(hi, state % 997) - distance(lo, state % 997)
        t += total % 65521
    return [state, t, hi, total]


def radix(path):
    """Strip groups of two bits, otherwise decrease the low digit by one."""
    g = Gen(['seed', 'n', 'total', 'steps'], ['trace'])
    rounds, span = 7000, 53
    n, seed = var('n'), var('seed')
    g.define('work', [], [S_set('seed', num(3345)), S_set('steps', num(0)), S_set('total', num(0)),
        S_repeat(num(rounds), [advance(), S_repeat(num(span), [
            S_change('seed', num(17)), S_set('n', seed),
            S_until(eq(n, num(0)), [
                S_ifelse(eq(mod(n, num(4)), num(0)), [S_set('n', div(n, num(4)))],
                         [S_change('n', num(-1)), S_change('total', num(1))]),
                S_change('steps', num(1)),
            ]),
        ])])])
    g.script([S_call('work'), *[S_add('trace', var(k)) for k in ('seed', 'total', 'steps', 'n')]])
    write_sb3(path, make_project(g.vars, g.lists, g))
    state, total, steps = 3345, 0, 0
    for _ in range(rounds):
        state = next_value(state)
        for _ in range(span):
            state += 17
            total += (state & 0x55555555).bit_count() + 2 * (state & 0xAAAAAAAA).bit_count()
            steps += (state.bit_length() - 1) // 2
    return [state, total, steps + total, 0]


def rope(path):
    """Direct letter comparison across a deep rope with changing positions."""
    rounds, width = 15000, 671
    parts = [''.join('kXKj9i|'[(i * j + j * j + i) % 7] for j in range(17)) for i in range(91)]
    source = ''.join(parts)
    g = Gen(['seed', 's', 'i', 'net'], ['trace', 'parts'])
    i = var('i')
    ch = op('operator_letter_of', LETTER=i, STRING=var('s'))
    g.define('work', [], [S_set('s', text('')), S_set('i', num(0)),
        S_repeat(num(len(parts)), [S_change('i', num(1)), S_set('s', join(var('s'), item('parts', i)))]),
        S_set('seed', num(3345)), S_set('net', num(0)), S_repeat(num(rounds), [
            advance(), S_set('i', mod(var('seed'), num(len(source) - width + 1))),
            S_repeat(num(width), [S_change('i', num(1)), S_if(eq(ch, text('K')), [S_change('net', i)])]),
        ])])
    g.script([S_call('work'), *[S_add('trace', var(k)) for k in ('seed', 'net', 'i')]])
    write_sb3(path, make_project(g.vars, g.lists, g, {'parts': parts}))
    prefix = [0]
    for i, unit in enumerate(source, 1):
        prefix.append(prefix[-1] + (i if unit.lower() == 'k' else 0))
    state, net = 3345, 0
    for _ in range(rounds):
        state = next_value(state)
        lo = state % (len(source) - width + 1)
        net += prefix[lo + width] - prefix[lo]
    return [state, net, lo + width]


def stencil(path):
    """A circular 12-tap box filter with one changed sample in every pass."""
    rounds, n = 8600, 173
    g = Gen(['row', 'lane', 'group', 'sum', 'seed', 'total'], ['input', 'filtered', 'trace'])
    row, lane, group, seed = map(var, ('row', 'lane', 'group', 'seed'))
    index = add(num(1), mod(add(add(row, group), lane), num(n)))
    pos = add(num(1), mod(seed, num(n)))
    g.define('work', [], [S_set('seed', num(3345)), S_set('total', num(0)),
        S_repeat(num(rounds), [advance(), S_replace('input', pos, mod(seed, num(401))),
            S_set('row', num(0)), S_repeat(num(n), [
                S_set('sum', num(0)), S_set('group', num(n-4)), S_repeat(num(3), [
                    S_set('lane', num(0)), S_repeat(num(4), [
                        S_change('sum', item('input', index)), S_change('lane', num(1)),
                    ]), S_change('group', num(4)),
                ]), S_change('row', num(1)), S_replace('filtered', row, var('sum')),
            ]), S_change('total', item('filtered', pos)),
        ])])
    g.script([S_call('work'), *[S_add('trace', var(k)) for k in ('seed', 'total', 'lane', 'group', 'row')],
              *[S_add('trace', item('filtered', num(k+1))) for k in range(n)]])
    samples = [(k * 37 + 11) % 401 for k in range(n)]
    write_sb3(path, make_project(g.vars, g.lists, g, {'input': samples, 'filtered': [0] * n}))
    state, total = 3345, 0
    def window(i):
        return sum(samples[(i + j) % n] for j in range(-4, 8))
    for _ in range(rounds):
        state = next_value(state)
        samples[state % n] = state % 401
        total += window(state % n)
    return [state, total, 4, n + 8, n, *map(window, range(n))]


def gather(path):
    """Read moving cyclic windows; perturb a visited element every pass."""
    rounds, n, width = 4200, 65521, 4217
    g = Gen(['seed', 'cursor', 'sum', 'total'], ['samples', 'trace'])
    cursor, seed = var('cursor'), var('seed')
    ix = add(mod(add(mul(cursor, num(233)), num(71)), num(n)), num(1))
    g.define('work', [], [S_set('seed', num(3345)), S_set('total', num(0)),
        S_repeat(num(rounds), [advance(), S_set('cursor', mod(seed, num(n))),
            S_set('sum', num(-2.5)), S_replace('samples', ix, mod(seed, num(1151))),
            S_repeat(num(width), [S_change('sum', item('samples', ix)), S_change('cursor', num(13))]),
            S_change('total', var('sum')),
        ])])
    g.script([S_call('work'), *[S_add('trace', var(k)) for k in ('seed', 'total', 'cursor', 'sum')]])
    samples = [(i * 11 - i // 41) % 752 - 311 for i in range(n)]
    write_sb3(path, make_project(g.vars, g.lists, g, {'samples': samples}))
    state, total = 3345, 0
    for _ in range(rounds):
        state = next_value(state)
        start = state % n
        samples[(start * 233 + 71) % n] = state % 1151
        result = sum(samples[(i * 233 + 71) % n] for i in range(start, start + width*13, 13)) - 2.5
        total += result
    return [state, int(total), start + width*13, result]


def cpu_seconds():
    usage = resource.getrusage(resource.RUSAGE_CHILDREN)
    return usage.ru_utime + usage.ru_stime


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", nargs="+", type=Path)
    parser.add_argument("--runs", type=int, default=5)
    cases = [("affine", affine), ("sort", lambda p: affine(p, True)), ("weighted", weighted),
             ("resample", resample), ("paint", paint), ("branch", branch_sum),
             ("divisors", odd_divisors), ("tokenize", tokenize), ("bins", bins), ("radix", radix),
             ("rope", rope), ("stencil", stencil), ("gather", gather)]
    parser.add_argument("--case", choices=[name for name, _ in cases])
    args = parser.parse_args()
    if args.runs < 1:
        parser.error("--runs must be positive")
    binaries = [p.resolve() for p in args.binary]
    env = {k: v for k, v in os.environ.items() if not k.startswith("XYO_")}
    with tempfile.TemporaryDirectory(prefix="xyo-changing-") as tmp:
        for name, factory in cases:
            if args.case and name != args.case:
                continue
            path = Path(tmp) / f"{name}.sb3"
            expected = list(map(str, factory(path)))
            cpu, wall = {b: [] for b in binaries}, {b: [] for b in binaries}
            for run in range(args.runs):
                start = run % len(binaries)
                for b in binaries[start:] + binaries[:start]:
                    before, t0 = cpu_seconds(), time.monotonic()
                    result = subprocess.run([b, "run", path, "--print-list", "trace", "--jit=eager"],
                                            env=env, text=True, capture_output=True, check=True, timeout=90)
                    cpu[b].append(1000 * (cpu_seconds() - before))
                    wall[b].append(1000 * (time.monotonic() - t0))
                    if result.stdout.splitlines() != expected:
                        raise AssertionError(f"{name} {b}: expected {expected}, got {result.stdout}")
            for b in binaries:
                print(f"{name} {b}: {len(expected)} outputs OK; CPU {median(cpu[b]):.2f} ms; "
                      f"wall {median(wall[b]):.2f} ms; CPU samples {[round(t, 2) for t in cpu[b]]}", flush=True)


if __name__ == "__main__":
    main()
