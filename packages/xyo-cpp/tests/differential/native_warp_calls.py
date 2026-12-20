#!/usr/bin/env python3
"""Compare native warp recursion with the interpreter, including stop propagation."""
from __future__ import annotations

import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tests/bench/algos"))
from gen_algo_bench import (
    Gen, S_add, S_call, S_change, S_if, S_ifelse, S_repeat, S_set,
    add, arg, gt, join, make_project, mul, num, sub, text, var, write_sb3,
)


def swap_case(gen: Gen) -> list[str]:
    # All arguments must be read before the next invocation overwrites them.
    # Only the recursive call in the nested if is in tail position.
    sig = "swap %s %s %s"
    gen.define(sig, ["n", "left", "right"], [
        S_change("count", num(1)),
        S_ifelse(gt(arg("n"), num(0)), [
            S_if(gt(arg("n"), num(0)), [
                S_call(sig, [sub(arg("n"), num(1)), arg("right"), arg("left")]),
            ]),
        ], [S_set("out", arg("left"))]),
    ])
    gen.script([
        S_repeat(num(3), [
            S_call(sig, [num(7), text("007"), join(text("tag"), var("count"))]),
            S_add("trace", var("out")),
            S_call(sig, [num(2), text("007"), text("unused")]),
            S_add("trace", var("out")),
        ]),
        S_add("trace", var("count")),
    ])
    return ["tag0", "007", "tag11", "007", "tag22", "007", "33"]


def unwind_case(gen: Gen) -> list[str]:
    # The enclosing if has a continuation: every caller must resume with its
    # own argument intact even though the call ends the inner arm.
    sig = "unwind %s"
    gen.define(sig, ["n"], [
        S_if(gt(arg("n"), num(0)), [S_call(sig, [sub(arg("n"), num(1))])]),
        S_change("count", arg("n")),
    ])
    gen.script([S_call(sig, [num(8)]), S_add("trace", var("count"))])
    return ["36"]


def branches_case(gen: Gen) -> list[str]:
    # Both recursive edges return to different statements; the second reads
    # the value produced by the first. Overflow must restart the outer call.
    sig = "branch %s %s"
    n, weight = arg("depth"), arg("weight")
    gen.define(sig, ["depth", "weight"], [
        S_change("count", weight),
        S_ifelse(gt(n, num(0)), [
            S_call(sig, [sub(n, num(1)), add(weight, num(1))]),
            S_change("out", n),
            S_call(sig, [sub(n, num(1)), add(weight, num(2))]),
            S_change("out", weight),
        ], [S_set("out", add(var("out"), weight))]),
    ])
    def visit(level, w):
        if level <= 0:
            return w, w
        a, b = visit(level - 1, w + 1)
        c, d = visit(level - 1, w + 2)
        return w + a + c, b + level + d + w
    script, want = [], []
    for k, w, start in [(6, 3, 10), (4, 0, 2147483620), (5, 9, 5), (3, -3, 42),
                        (0, 8, 1), (4, 2.5, 0), (5, 7, 2147483643), (3, 11, 2)]:
        script += [S_set("count", num(start)), S_set("out", num(0)),
                   S_call(sig, [num(k), text("007") if w == 7 else num(w)]),
                   S_add("trace", var("count")), S_add("trace", var("out"))]
        visits, total = visit(k, w)
        want += [str(start + visits).removesuffix(".0"), str(total).removesuffix(".0")]
    gen.script(script)
    return want


def tail_case(gen: Gen) -> list[str]:
    sig = "rotate %s %s"
    left, right = arg("left"), arg("right")
    gen.define(sig, ["left", "right"], [
        S_change("count", num(1)),
        S_ifelse(gt(left, num(0)), [S_call(sig, [right, sub(left, num(1))])],
                 [S_set("out", mul(right, num(3)))]),
    ])
    script, want = [], []
    for a, b in [(9, 3), (0, 23), (4, 17), (7, 3), (2, 2147483646)]:
        script += [S_set("count", num(0)), S_call(sig, [num(a), num(b)]),
                   S_add("trace", var("count")), S_add("trace", var("out"))]
        visits = 1
        while a > 0:
            a, b = b, a - 1
            visits += 1
        want += [str(visits), str(b * 3)]
    gen.script(script)
    return want


def mutual_case(gen: Gen, stop: bool) -> list[str]:
    # Declare both prototypes before emitting either side of the cycle.
    a, b = "walk A %s", "walk B %s"
    defs = {sig: gen.define(sig, ["n"], []) for sig in (a, b)}
    for sig, other in ((a, b), (b, a)):
        body = [S_add("trace", arg("n"))]
        if stop and sig == b:
            body.append(S_if(gt(num(1), arg("n")), [
                ("motion", "control_stop", {}, {"STOP_OPTION": "all"}),
            ]))
        body += [
            S_if(gt(arg("n"), num(0)), [S_call(other, [sub(arg("n"), num(1))])]),
            S_add("trace", text("return")),
        ]
        gen.blocks[defs[sig]]["next"] = gen.chain(body, defs[sig])
    gen.script([S_call(a, [num(3)]), S_add("trace", text("done"))])
    return ["3", "2", "1", "0"] + ([] if stop else ["return"] * 4 + ["done"])


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--binary", type=Path, default=ROOT / "build-native/xyo")
    binary = parser.parse_args().binary.resolve()
    env = {k: v for k, v in os.environ.items() if not k.startswith("XYO_")}
    env.update(XYO_JIT_BACKEND="native", XYO_NATIVE_VERBOSE="1", XYO_DP="0",
               XYO_MATPOW="0", XYO_SAIKYO="0", XYO_MLIR_NOCONSTLOOP="1")
    cases = {"swap": swap_case, "unwind": unwind_case, "branches": branches_case, "rotate": tail_case,
             "mutual": lambda g: mutual_case(g, False),
             "stop": lambda g: mutual_case(g, True)}
    with tempfile.TemporaryDirectory(prefix="xyo-warp-call-") as tmp:
        for name, build in cases.items():
            gen = Gen(["count", "out"], ["trace"])
            want = build(gen)
            sb3 = Path(tmp) / f"{name}.sb3"
            write_sb3(sb3, make_project(gen.vars, gen.lists, gen))
            for mode, enabled in (("off", "0"), ("eager", "0"), ("eager", "1"), ("hotspot", "1")):
                result = subprocess.run(
                    [binary, "run", sb3, f"--jit={mode}", "--print-list", "trace"],
                    env=dict(env, XYO_NATIVE_INTEGER_CALLS=enabled, XYO_NATIVE_DUMP="1"),
                    timeout=15, capture_output=True, text=True, check=True,
                )
                if mode == "eager" and "[native] compiled" not in result.stderr:
                    raise AssertionError(f"{name}: no native compilation: {result.stderr}")
                if mode == "eager" and sys.platform == "linux" and os.uname().machine == "x86_64":
                    expected = enabled == "1" and name in ("unwind", "branches", "rotate")
                    if ("integerCall = " in result.stderr) != expected:
                        raise AssertionError(f"{name}: expected integer call {expected}: {result.stderr}")
                got = result.stdout.splitlines()
                if got != want:
                    raise AssertionError(f"{name}/{mode}: expected {want}, got {got}")
            print(f"ok {name}: {want}")


if __name__ == "__main__":
    main()
