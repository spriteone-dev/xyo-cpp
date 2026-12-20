#!/usr/bin/env python3
"""Numeric warp branches, fractional array indices and rollback vs interpreter."""
import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tests/bench/algos"))
from gen_algo_bench import (
    Gen, S_add, S_call, S_change, S_ifelse, S_repeat, S_replace, S_set, S_until,
    add, div, eq, floor_, ge, gt, item, lt, make_project, mul, num, op, sub,
    text, var, write_sb3,
)


def mathop(name, x):
    return op("operator_mathop", {"OPERATOR": name}, NUM=x)


def generate(path):
    outputs = ["x", "y", "step", "total", "visits", "i", "weight", "side", "copy", "last"]
    # The last written variable has a slot above bit 23 of the mutation mask.
    extra = [f"s{i}" for i in range(15)]
    g = Gen(outputs + extra + ["limit", "scale", "offset", "t_i", "t_acc"],
            ["samples", "trace", "order", "weights", "source", "dest", "raw"])
    x, y, step, i = map(var, ["x", "y", "step", "i"])
    g.define("walk", [], [
        S_set("i", num(0)), S_set("visits", num(0)), S_set("total", num(0)),
        S_repeat(num(29), [
            S_set("x", div(sub(i, num(13)), var("scale"))),
            S_set("y", mathop("ceiling", mul(x, num(1.125)))),
            S_set("step", num(0)),
            S_until(op("operator_or", OPERAND1=ge(step, var("limit")),
                       OPERAND2=gt(mathop("abs", x), num(100))), [
                S_change("visits", num(1)),
                S_set("weight", mul(item("samples", add(step, var("offset"))), num(0.125))),
                S_ifelse(lt(x, y), [S_change("x", var("weight")), S_set("side", text("1"))],
                         [S_change("y", var("weight")), S_set("side", text("2"))]),
                S_set("copy", var("side")), S_change("step", num(1)),
            ]),
            S_repeat(num(3), [S_change("total", floor_(mul(x, y)))]),
            S_change("total", mathop("sqrt", mathop("abs", sub(x, y)))),
            S_change("i", num(1)),
            *(S_set(name, add(i, num(j))) for j, name in enumerate(extra)),
            S_set("last", mul(x, var(extra[-1]))),
        ]),
    ])
    body = []
    for scale, limit, offset, value in [
        (4, 4, 1.25, num(2.5)), (1.5, 6, 1, text("3.25")), (2, 0, 1, num(-4)),
        (-1.25, 4, 2.25, num(9)), (4, 3, 1, text("007")), (4, 3, 1, text("word")),
        (4, 3, 1, num(-3)), (2, 4, 0.5, num(2)), (5, 6, 3, num(0)),
        (0, 4, 1, num(2)), (2.25, 5, 1, num(0)),
    ]:
        body += [S_set("scale", num(scale)), S_set("limit", num(limit)),
                 S_set("offset", num(offset)), S_replace("samples", num(2), value), S_call("walk")]
        body += [S_add("trace", var(s)) for s in outputs + extra]
    # Force a late failure after successful writes. NaNs nested in arithmetic
    # must use Scratch's toNumber; the sign of zero is observable by division.
    g.define("fraction", [], [
        S_set("i", num(0)), S_set("total", num(0)),
        S_repeat(num(25), [
            S_change("i", num(1)),
            S_set("x", div(num(0), var("scale"))),
            S_set("y", div(num(1), x)),
            S_change("total", add(mathop("sqrt", sub(var("limit"), i)), num(1))),
        ]),
    ])
    for scale, limit in [(-2, 27), (3, 24), (0, 31), (1, 53)]:
        body += [S_set("scale", num(scale)), S_set("limit", num(limit)), S_call("fraction")]
        body += [S_add("trace", var(s)) for s in ("x", "y", "total", "i")]
    # Indirection through different-sized arrays and two independent outputs.
    # Change the final index to force rollback after 12 valid iterations.
    g.define("scatter", [], [
        S_set("i", num(0)), S_set("total", num(0)),
        S_repeat(num(13), [
            S_change("i", num(1)),
            S_set("x", item("source", item("order", i))),
            S_set("y", div(mul(x, item("weights", i)), var("scale"))),
            S_ifelse(lt(x, num(0)), [S_replace("raw", i, x)],
                     [S_replace("raw", i, item("samples", num(3)))]),
            S_replace("dest", add(i, var("offset")), y),
            S_change("total", y),
        ]),
    ])
    for scale, offset, last in [(2, 1.75, num(2)), (-1.5, 0, num(4.5)), (4, 1, num(5)),
                                (2, 3, num(1)), (0, 0, num(3)), (5.5, 1.5, text("02"))]:
        body += [S_set("scale", num(scale)), S_set("offset", num(offset)),
                 S_replace("order", num(13), last), S_call("scatter"), S_add("trace", var("total"))]
        for name, size in (("raw", 13), ("dest", 14)):
            body += [S_add("trace", item(name, num(k))) for k in range(1, size + 1)]
    # Transcendental helpers inside one counted loop: equal-angle sin/cos
    # addition and subtraction, atan, tan (including a pole), ln, exp,
    # log10 and 10^. Starts include negative, fractional, string and cases
    # that produce a NaN partway through (forcing whole-trial rollback).
    ti = var("t_i")
    g.define("trans", [], [
        S_repeat(num(9), [
            S_change("t_i", num(1)),
            S_change("t_acc", add(mathop("sin", ti), mathop("cos", ti))),
            S_change("t_acc", add(mathop("atan", div(ti, num(7))),
                                  mathop("tan", mul(ti, num(3))))),
            S_change("t_acc", sub(mathop("sin", ti), mathop("cos", ti))),
            S_change("t_acc", mathop("ln", add(ti, num(2)))),
            S_change("t_acc", mul(mathop("e ^", div(ti, num(6))),
                                  mathop("log", add(ti, num(3))))),
            S_change("t_acc", add(mathop("10 ^", div(ti, num(5))),
                                  mathop("sin", mul(ti, num(4))))),
        ]),
    ])
    for start, initial in [
        (num(0), num(0)), (num(0.5), num(-1.25)), (num(3), num(7)),
        (num(250), num(3.5)), (num(-3.5), num(2)), (text("2.5"), text("3.5")),
    ]:
        body += [S_set("t_i", start), S_set("t_acc", initial), S_call("trans"),
                 S_add("trace", ti), S_add("trace", var("t_acc"))]
    g.script(body)
    lists = {"samples": [1.75, 2, -3.125, 4, 0, -0.625], "source": [-1.125, "-2.5", 0, 7],
             "weights": [k / 8 for k in range(13)], "order": [1, 2, 3, 4] * 3 + [1],
             "dest": ["keep"] * 14, "raw": ["keep"] * 13}
    write_sb3(path, make_project(g.vars, g.lists, g, lists))
    return 11 * (len(outputs) + len(extra)) + 16 + 6 * 28 + 6 * 2


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--binary", type=Path, default=ROOT / "build-native/xyo")
    binary = ap.parse_args().binary.resolve()
    env = {k: v for k, v in os.environ.items() if not k.startswith("XYO_")}
    with tempfile.TemporaryDirectory(prefix="xyo-real-") as tmp:
        path = Path(tmp) / "walk.sb3"
        count = generate(path)
        reference = None
        for label, mode, flags in [
            ("interpreter", "off", {}), ("ordinary", "eager", {"XYO_NATIVE_FLOAT_REGION": "0"}),
            ("clock off", "eager", {"XYO_JIT_WARP_CLOCK": "0"}),
            ("binary64", "eager", {}), ("hotspot", "hotspot", {}),
        ]:
            p = subprocess.run([binary, "run", path, f"--jit={mode}", "--print-list", "trace"],
                               env=dict(env, XYO_NATIVE_DUMP="1", **flags), capture_output=True,
                               text=True, timeout=25, check=True)
            values = p.stdout.splitlines()
            if len(values) != count:
                raise AssertionError(f"{label}: expected {count}, got {len(values)}")
            if reference is None:
                reference = values
            if values != reference:
                bad = [(j, a, b) for j, (a, b) in enumerate(zip(reference, values)) if a != b]
                raise AssertionError(f"{label}: differences {bad[:12]}")
            versions = [s for s in p.stderr.splitlines() if '"xyo.int_region.try"' in s and 'binary64 = 1' in s]
            if mode == "eager" and bool(versions) != (label == "binary64"):
                raise AssertionError(f"{label}: unexpected versions: {versions}")
            if label == "binary64" and not all(any(f"lists = {n} : i64" in s for s in versions) for n in (0, 1, 6)):
                raise AssertionError(f"missing scalar or list trial: {versions}")
            if label == "binary64" and not any("t_i" in s and "t_acc" in s for s in versions):
                raise AssertionError(f"missing transcendental trial: {versions}")
            print(f"ok {label}: {count} values")


if __name__ == "__main__":
    main()
