#!/usr/bin/env python3
"""Check native range-based parfor bodies on sequential, parallel and fallback paths."""
import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tests/bench/algos"))
from gen_algo_bench import (
    Gen, S_add, S_call, S_change, S_delall, S_repeat, S_set,
    item, join, make_project, mul, num, text, var, write_sb3,
)


def generate(path: Path):
    g = Gen(["k_i", "acc", "s_acc"], ["l_a", "l_b", "l_s", "trace"])
    g.define("seq_work", [], [
        S_set("k_i", num(0)),
        S_set("acc", num(0)),
        S_repeat(num(3), [
            S_delall("l_a"),
            S_repeat(num(700), [
                S_add("l_a", var("k_i")),
                S_change("k_i", num(1)),
            ]),
            S_change("acc", item("l_a", num(700))),
        ]),
    ])
    g.define("par_work", [], [
        S_repeat(num(2), [
            S_delall("l_a"),
            S_delall("l_b"),
            S_repeat(num(2500), [
                S_add("l_a", var("k_i")),
                S_add("l_b", mul(var("k_i"), num(2))),
                S_change("k_i", num(3)),
            ]),
            S_change("acc", item("l_a", num(1))),
            S_change("acc", item("l_a", num(2500))),
            S_change("acc", item("l_b", num(2500))),
        ]),
    ])
    g.define("str_work", [], [
        S_delall("l_s"),
        S_repeat(num(2100), [
            S_add("l_s", join(text("v"), var("k_i"))),
            S_change("k_i", num(1)),
        ]),
        S_set("s_acc", item("l_s", num(2100))),
    ])
    g.script([
        S_set("k_i", num(0)),
        S_set("acc", num(0)),
        S_set("s_acc", text("")),
        S_call("seq_work"),
        S_add("trace", var("acc")),
        S_add("trace", var("k_i")),
        S_call("par_work"),
        S_add("trace", var("acc")),
        S_add("trace", var("k_i")),
        S_call("str_work"),
        S_add("trace", var("s_acc")),
        S_add("trace", var("k_i")),
        S_add("trace", item("l_s", num(1))),
        S_add("trace", item("l_s", num(2100))),
    ])
    write_sb3(path, make_project(g.vars, g.lists, g,
                                 {"l_a": [], "l_b": [], "l_s": [], "trace": []}))
    return 8


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--binary", type=Path, default=ROOT / "build-native/xyo")
    binary = ap.parse_args().binary.resolve()
    env = {k: v for k, v in os.environ.items() if not k.startswith("XYO_")}
    with tempfile.TemporaryDirectory(prefix="xyo-parfor-") as tmp:
        path = Path(tmp) / "parfor.sb3"
        count = generate(path)
        reference = None
        for label, mode, flags in [
            ("interpreter", "off", {}),
            ("fallback", "eager", {"XYO_PARFOR": "0"}),
            ("range-sequential", "eager", {"XYO_PARFOR_PARALLEL_MIN": "100000"}),
            ("range-parallel", "eager", {}),
            ("hotspot", "hotspot", {}),
        ]:
            p = subprocess.run(
                [binary, "run", path, f"--jit={mode}", "--print-list", "trace"],
                env=dict(env, **flags), capture_output=True, text=True,
                timeout=60, check=True)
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
