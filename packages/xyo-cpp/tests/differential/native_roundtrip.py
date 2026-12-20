#!/usr/bin/env python3
"""Check toNumber(join(x, "")) fast/full paths against the interpreter."""
import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tests/bench/algos"))
from gen_algo_bench import (
    Gen, S_add, S_call, S_change, S_repeat, S_replace, S_set,
    add, div, item, join, make_project, mul, num, text, var, write_sb3,
)


def generate(path: Path):
    g = Gen(["i", "x", "t", "y", "inv", "zero"], ["src", "trace"])
    x, t, y = var("x"), var("t"), var("y")
    g.define("roundtrip", [], [
        S_set("i", num(0)),
        S_repeat(num(18), [
            S_change("i", num(1)),
            S_set("x", item("src", var("i"))),
            S_set("t", join(x, text(""))),
            S_set("y", add(t, num(0))),
            S_set("inv", div(num(1), y)),
            S_add("trace", t),
            S_add("trace", y),
            S_add("trace", var("inv")),
        ]),
    ])
    values = [0.25, -1.5, 1e20, 1e-300, "007", "1.5", "", "word",
              "Infinity", "-Infinity", "NaN", " 12 ", True, False, 0, 0, 0, 0]
    g.script([
        S_set("zero", num(0)),
        S_replace("src", num(15), mul(num(-1), var("zero"))),      # -0.0
        S_replace("src", num(16), div(var("zero"), var("zero"))),  # NaN
        S_replace("src", num(17), div(num(1), var("zero"))),       # +Infinity
        S_replace("src", num(18), div(num(-1), var("zero"))),      # -Infinity
        S_call("roundtrip"),
    ])
    write_sb3(path, make_project(g.vars, g.lists, g, {"src": values, "trace": []}))
    return 3 * len(values)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--binary", type=Path, default=ROOT / "build-native/xyo")
    binary = ap.parse_args().binary.resolve()
    env = {k: v for k, v in os.environ.items() if not k.startswith("XYO_")}
    with tempfile.TemporaryDirectory(prefix="xyo-roundtrip-") as tmp:
        path = Path(tmp) / "roundtrip.sb3"
        count = generate(path)
        reference = None
        for label, mode, flags in [
            ("interpreter", "off", {}),
            ("ordinary", "eager", {"XYO_NATIVE_NOSTRROUNDTRIP": "1"}),
            ("eager", "eager", {}),
            ("hotspot", "hotspot", {}),
        ]:
            p = subprocess.run(
                [binary, "run", path, f"--jit={mode}", "--print-list", "trace"],
                env=dict(env, **flags), capture_output=True, text=True, timeout=25, check=True)
            values = p.stdout.splitlines()
            if len(values) != count:
                raise AssertionError(f"{label}: expected {count}, got {len(values)}")
            if reference is None:
                reference = values
            if values != reference:
                bad = [(j, a, b) for j, (a, b) in enumerate(zip(reference, values)) if a != b]
                raise AssertionError(f"{label}: differences {bad[:12]}")
            print(f"ok {label}: {count} values")


if __name__ == "__main__":
    main()
