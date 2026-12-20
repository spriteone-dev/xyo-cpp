#!/usr/bin/env python3
"""Check native numeric loop versions against the Scratch interpreter on changing data."""
import argparse
import os
from pathlib import Path
import random
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tests/bench/algos"))
from gen_algo_bench import (
    Gen, S_add, S_call, S_change, S_ifelse, S_repeat, S_replace, S_set, S_until,
    add, div, eq, floor_, gt, item, make_project, mod, mul, num, op, sub, text, var, write_sb3,
)


def generate(path: Path):
    rng = random.Random(3323)
    g = Gen(["row", "col", "shift", "p", "sum", "limit", "delta", "cut"],
            ["src", "dst", "trace", "weights"])
    row, col, shift = var("row"), var("col"), var("shift")
    index = add(add(mul(row, num(9)), col), num(1))
    source = add(add(mul(row, num(9)), mod(add(col, shift), num(9))), num(1))
    # Triangular rows, a short inner loop and a branch whose outcome depends
    # on the lane. Test two different indexing expressions and a tag copy.
    g.define("shift", [], [
        S_set("row", num(0)),
        S_repeat(num(9), [
            S_set("col", num(0)),
            S_repeat(sub(num(9), row), [
                S_set("shift", num(0)),
                S_repeat(num(4), [
                    S_ifelse(eq(shift, num(2)), [S_replace("dst", index, item("src", source))],
                             [S_change("sum", item("src", source))]),
                    S_change("shift", num(1)),
                ]),
                S_change("col", num(1)),
            ]),
            S_change("row", num(1)),
        ]),
    ])
    # The first exit is necessary, not sufficient. The second can stop
    # immediately. The accumulator is deliberately sensitive to call order.
    p = var("p")
    g.define("stride", [], [
        S_set("limit", num(17)),
        S_repeat(num(37), [
            S_set("p", num(1)),
            S_until(op("operator_or", OPERAND1=gt(mul(p, p), var("limit")),
                       OPERAND2=eq(p, var("cut"))), [
                S_change("sum", mod(var("limit"), p)),
                S_change("p", var("delta")),
            ]),
            S_change("limit", num(5)),
        ]),
    ])
    body = []
    for i in range(12):
        body.extend([
            S_set("cut", num(rng.randrange(1, 17))), S_set("delta", num(rng.randrange(1, 5))),
            S_replace("src", num(3), num(31*i)), S_call("shift"), S_call("stride"),
            S_add("trace", var("sum")), S_add("trace", item("dst", num(1))),
            S_add("trace", var("p")), S_add("trace", var("shift")),
        ])
    for v in [text("007"), text("word"), num(-1), num(1.25), num(2147483647)]:
        body.extend([S_replace("src", num(3), v), S_call("shift"),
                     S_add("trace", item("dst", num(1))), S_add("trace", var("sum"))])
    for i in range(1, 82):
        body.append(S_add("trace", item("dst", num(i))))
    # Intermediate values can exceed i32 by several orders of magnitude.
    # Include a non-power-of-two modulus, a mask, and negative initial data
    # that require ordinary Scratch modulo instead of unsigned reduction.
    g.define("residue", [], [
        S_set("row", num(0)),
        S_repeat(num(73), [
            S_set("p", mod(add(mul(p, num(234577)), num(1343)), num(1000000007))),
            S_change("row", num(1)),
            S_replace("dst", row, mod(p, num(65536))),
        ]),
    ])
    for seed in (1, 0, 234123, 2147483647, -19, 77):
        body.extend([S_set("p", num(seed)), S_call("residue"), S_add("trace", p)])
        body.extend(S_add("trace", item("dst", num(i))) for i in range(1, 74))
    # Simultaneous forward and reverse traversals with different strides.
    # The last two trials need rollback (sum > i32, non-integral source).
    g.define("weighted", [], [
        S_set("row", num(1)),
        S_repeat(num(9), [
            S_set("col", num(0)), S_set("sum", var("cut")),
            S_repeat(num(9), [
                S_change("sum", mul(item("src", add(row, mul(col, num(9)))),
                                    item("weights", sub(num(25), mul(col, num(3)))))),
                S_change("col", num(1)),
            ]),
            S_replace("dst", row, var("sum")), S_change("row", num(1)),
        ]),
    ])
    for bias, value in [(0, 12), (-33, 0), (81, 13), (2147483647, 32000), (10, 2.25)]:
        body.extend([S_set("cut", num(bias)), S_replace("src", num(3), num(value)),
                     S_replace("weights", num(19), num(7+value)), S_call("weighted"),
                     S_add("trace", var("col")), S_add("trace", row), S_add("trace", var("sum"))])
        body.extend(S_add("trace", item("dst", num(i))) for i in range(1, 10))
    # Positive variable divisor including the word-wrapping multiplier for 1.
    # Check both operand orders, negation, out-of-domain and changing inputs.
    g.define("split", [], [
        S_repeat(num(5), [
            S_set("p", num(1)),
            S_until(gt(p, num(256)), [
                S_ifelse(eq(mod(var("limit"), p), num(0)), [S_change("sum", p)],
                         [S_change("sum", num(1))]),
                S_ifelse(op("operator_not", OPERAND=eq(num(0), mod(var("cut"), p))),
                         [S_change("shift", num(1))], [S_change("shift", p)]),
                S_change("p", num(1)),
            ]),
        ]),
    ])
    for n in (0, 1, 251, 255, 256, 257, 3145728, 2147483647, -17, 1.5, 6):
        body.extend([S_set("limit", num(n)), S_set("cut", num(n - 1)),
                     S_set("sum", num(0)), S_set("shift", num(0)), S_call("split"),
                     S_add("trace", var("sum")), S_add("trace", var("shift")), S_add("trace", p)])
    # Moving half-integer boundaries, signs, register copies and late overflow.
    rounded = op("operator_round", NUM=div(p, num(4)))
    up = op("operator_mathop", {"OPERATOR": "ceiling"}, NUM=div(p, num(11)))
    distance = op("operator_mathop", {"OPERATOR": "abs"}, NUM=sub(p, var("cut")))
    g.define("bins", [], [S_repeat(num(97), [
        S_change("sum", add(floor_(div(p, num(9))), rounded)),
        S_change("shift", add(up, distance)), S_change("p", num(1)),
    ])])
    for start, cut in [(0, 13), (1, 200), (250, 0), (2, -23), (-1, 1), (1.125, 17),
                       (2147483599, 5), (0, -2147483648), (43, 100)]:
        body.extend([S_set("p", num(start)), S_set("cut", num(cut)), S_set("sum", num(3)),
                     S_set("shift", num(19)), S_call("bins"), S_add("trace", p),
                     S_add("trace", var("sum")), S_add("trace", shift)])
    # Bare division is never truncation. Check both exact and fractional
    # intermediate quotients, including a failure after multiple full trips.
    g.define("scale", [], [S_repeat(num(16), [
        S_set("row", num(0)), S_until(gt(row, num(3)), [
            S_ifelse(eq(mod(p, num(4)), num(0)), [S_set("p", div(p, num(4)))],
                     [S_set("p", add(p, var("delta")))]),
            S_change("sum", p), S_change("row", num(1)),
        ]), S_set("p", div(add(p, num(4)), num(2))),
    ])])
    for start, delta in [(0, 2), (65536, 4), (3, 2), (7, 1), (-16, 3), (4.75, 5), (12, 4)]:
        body.extend([S_set("p", num(start)), S_set("delta", num(delta)), S_set("sum", num(0)),
                     S_call("scale"), S_add("trace", p), S_add("trace", var("sum"))])
    # The two unrolled axes can defer both literal string and numeric
    # writes. Read them through direct list indices, copy a tag, then cross
    # an unknown branch, a zero-trip loop, or a loop backedge.
    g.define("tiles", [], [S_set("row", num(0)), S_repeat(num(9), [
        S_set("p", text("1")), S_set("cut", text("7")),
        S_repeat(num(4), [
            S_replace("dst", p, var("cut")),
            S_set("col", p), S_change("p", num(1)), S_change("cut", num(2)),
        ]),
        S_ifelse(gt(row, shift), [S_set("delta", text("5"))], [S_set("delta", num(8))]),
        S_repeat(var("limit"), [S_change("cut", var("delta")), S_set("delta", text("9"))]),
        S_change("row", num(1)),
        S_replace("dst", add(row, num(4)), add(var("cut"), item("dst", col))),
    ])])
    for limit, start in [(0, 5), (1, 3), (7, 9), (11, -2), (2, 4)]:
        body.extend([S_set("limit", num(limit)), S_set("shift", num(start)), S_call("tiles")])
        body.extend(S_add("trace", var(k)) for k in ("row", "col", "p", "cut", "delta"))
        body.extend(S_add("trace", item("dst", num(j))) for j in range(1, 14))
    # Ordered list sums: dynamic starts, pre/post step, a modulus smaller
    # than the effective stride, a linear sequence and a descending window.
    for label, step, pre, ix in [
        ('wrap', 3, True, add(mod(add(mul(p, num(47)), num(19)), num(79)), num(3))),
        ('reverse', -1, False, p),
        ('linear', 1, True, add(mul(p, num(2)), num(1))),
        ('constant_phase', 2, False, add(mod(mul(p, num(37)), num(74)), num(1))),
    ]:
        change, load = S_change('p', num(step)), S_change('sum', item('src', ix))
        g.define(label, [], [S_repeat(num(39), [change, load] if pre else [load, change])])
        for start, sample in [(0, 9), (1, 1.75), (3, -2.5), (39, 0.25), (67, '033'),
                              (41, 'n/a'), (40, 1e16), (43, 1.0), (-4, 2), (0.25, 3),
                              (2147483645, 4), (42, -1.125)]:
            body.extend([S_set('p', num(start)), S_set('sum', num(-0.25)),
                         S_replace('src', num(3), text(sample) if isinstance(sample, str) else num(sample)),
                         S_call(label), S_add('trace', p), S_add('trace', var('sum'))])
    g.script(body)
    write_sb3(path, make_project(g.vars, g.lists, g, {
        "src": [rng.randrange(200) for _ in range(81)], "dst": [0]*81,
        "weights": [rng.randrange(200) for _ in range(25)],
    }))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--binary", type=Path, default=ROOT / "build-native/xyo")
    binary = parser.parse_args().binary.resolve()
    env = {k: v for k, v in os.environ.items() if not k.startswith("XYO_")}
    with tempfile.TemporaryDirectory(prefix="xyo-numeric-nest-") as tmp:
        path = Path(tmp) / "rotate.sb3"
        generate(path)
        reference = None
        for label, mode, overrides in [
            ("interpreter", "off", {}),
            ("ordinary", "eager", {"XYO_NATIVE_NUMERIC_NEST": "0", "XYO_NATIVE_INT_REGION": "0"}),
            ("checked", "eager", {"XYO_SAIKYO": "0"}),
            ("proof", "eager", {}),
            ("hotspot", "hotspot", {}),
        ]:
            result = subprocess.run([binary, "run", path, f"--jit={mode}", "--print-list", "trace"],
                                    env=dict(env, XYO_NATIVE_DUMP="1", **overrides),
                                    text=True, capture_output=True, check=True, timeout=25)
            values = result.stdout.splitlines()
            expected_count = 139 + 6*74 + 5*12 + 11*3 + 9*3 + 7*2 + 5*18 + 4*12*2
            if len(values) != expected_count:
                raise AssertionError(f"{label}: expected {expected_count} values, got {len(values)}")
            if reference is None:
                reference = values
            if values != reference:
                bad = [(i, a, b) for i, (a, b) in enumerate(zip(reference, values)) if a != b]
                raise AssertionError(f"{label}: mismatches {bad[:10]}")
            if label in ("checked", "proof"):
                versions = [s for s in result.stderr.splitlines() if '"xyo.int_region.try"' in s]
                if not all(any(f"lists = {n} : i64" in line for line in versions) for n in (0, 2)):
                    raise AssertionError(f"{label}: missing native version: {versions}")
                if label == "proof" and not any("min0 = 81 : i64" in s for s in versions):
                    raise AssertionError(f"{label}: no proven list interval: {versions}")
                if label == "proof" and not any("residues = 2 : i64" in s for s in versions):
                    raise AssertionError(f"{label}: missing modular arithmetic proofs: {versions}")
                streams = [s for s in versions if 'streamSum = ' in s]
                if (label == 'proof' and len(streams) < 4) or (label == 'checked' and streams):
                    raise AssertionError(f'{label}: unexpected stream lowering: {versions}')
                rounded = any("quotients = 3 : i64" in s for s in versions)
                if rounded != (label == "proof"):
                    raise AssertionError(f"{label}: unexpected rounded quotient selection: {versions}")
                if not any("exactShifts = 2 : i64" in s for s in versions):
                    raise AssertionError(f"{label}: missing exact shift guards: {versions}")
                divided = any("divisibility = 2 : i64" in s for s in versions)
                if divided != (label == "proof"):
                    raise AssertionError(f"{label}: unexpected divisibility selection: {versions}")
                reduced = any("reductions = 1 : i64" in s for s in versions)
                if reduced != (label == "proof"):
                    raise AssertionError(f"{label}: unexpected reduction selection: {versions}")
            print(f"ok {label}: {len(values)} values")


if __name__ == "__main__":
    main()
