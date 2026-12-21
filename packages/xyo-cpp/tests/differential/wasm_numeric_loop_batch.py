#!/usr/bin/env python3
"""Exact long-running batches for generated-WASM numeric non-warp loops."""
import argparse
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "bench" / "algos"))
from gen_algo_bench import (
    Gen, ge, lt, make_project, num, text, var, write_sb3)

ROOT = Path(__file__).resolve().parents[2]


def emit_assignment(gen, parent, name, expr, change=False):
    block = gen.new(
        "data_changevariableby" if change else "data_setvariableto",
        parent=parent, fields={"VARIABLE": gen.field("VARIABLE", name)})
    gen.blocks[block]["inputs"]["VALUE"] = gen.emit_value(expr, block)
    return block


def chain(gen, ids):
    for before, after in zip(ids, ids[1:]):
        gen.blocks[before]["next"] = after
        gen.blocks[after]["parent"] = before
    return ids[0]


def numeric_batch_project(path, opcode):
    gen = Gen(["x", "acc"], [])
    sender = gen.script([])
    loop = gen.new(opcode, parent=sender)
    condition = ge(var("x"), num(1000)) if opcode == "control_repeat_until" else lt(var("x"), num(1000))
    gen.blocks[loop]["inputs"]["CONDITION"] = gen.emit_value(condition, loop, True)
    increment_x = emit_assignment(gen, loop, "x", num(1), True)
    increment_acc = emit_assignment(gen, loop, "acc", num(1), True)
    gen.blocks[increment_x]["next"] = increment_acc
    gen.blocks[increment_acc]["parent"] = increment_x
    gen.blocks[loop]["inputs"]["SUBSTACK"] = [2, increment_x]
    gen.blocks[sender]["next"] = loop
    write_sb3(str(path), make_project(list(gen.vars.keys()), [], gen))


def type_fallback_project(path):
    gen = Gen(["x", "y", "i", "acc"], [])
    sender = gen.script([])
    init = emit_assignment(gen, sender, "y", text("abc"))
    gen.blocks[sender]["next"] = init
    loop = gen.new("control_repeat_until", parent=init)
    gen.blocks[init]["next"] = loop
    gen.blocks[loop]["inputs"]["CONDITION"] = gen.emit_value(
        ge(var("i"), num(1000)), loop, True)
    statements = [
        emit_assignment(gen, loop, "x", var("y")),
        emit_assignment(gen, loop, "acc", var("x"), True),
        emit_assignment(gen, loop, "i", num(1), True),
    ]
    gen.blocks[loop]["inputs"]["SUBSTACK"] = [2, chain(gen, statements)]
    write_sb3(str(path), make_project(list(gen.vars.keys()), [], gen))


def run(node, loader, runtime, project, burst, mode):
    env = dict(os.environ)
    env.update(
        XYO_DUMPVARS="json", XYO_PAR="0", XYO_EXIT_ON_DONE="1",
        XYO_JIT_COMMON_CFG="0", XYO_WASM_LOOP_BATCH_DEBUG="1")
    if burst is None:
        env.pop("XYO_FAST_NUMERIC_LOOP_BURST", None)
    else:
        env["XYO_FAST_NUMERIC_LOOP_BURST"] = str(burst)
    result = subprocess.run(
        [node, str(loader), str(runtime), "run", str(project),
         "--frames", "100", "--jit", mode],
        cwd=ROOT, env=env, text=True, capture_output=True, timeout=30)
    if result.returncode != 0:
        raise AssertionError(result.stdout[-500:] + result.stderr[-1000:])
    start = result.stdout.find("{")
    if start < 0:
        raise AssertionError(f"missing variable dump: {result.stdout}")
    values = json.JSONDecoder().raw_decode(result.stdout[start:])[0]
    return json.dumps(values["Bench"], sort_keys=True), result.stderr


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("runtime", type=Path)
    parser.add_argument("--node", default="node")
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    loader = ROOT / "web/xyo-node.mjs"
    cases = []
    with tempfile.TemporaryDirectory(prefix="wasm-loop-batch-", dir=args.out) as tmp:
        for opcode, name in (
            ("control_repeat_until", "until"),
            ("control_while", "while"),
        ):
            project = Path(tmp) / f"{name}.sb3"
            numeric_batch_project(project, opcode)
            cases.append((name, project, {"acc": "1000", "x": "1000"}))
        fallback = Path(tmp) / "type-fallback.sb3"
        type_fallback_project(fallback)
        cases.append(("type_fallback", fallback,
                      {"acc": "0", "i": "1000", "x": "abc", "y": "abc"}))
        for name, project, expected in cases:
            baseline, _ = run(
                args.node, loader, args.runtime.resolve(), project, 0, "hotspot")
            interpreted, interpreted_log = run(
                args.node, loader, args.runtime.resolve(), project, None, "off")
            batched, log = run(
                args.node, loader, args.runtime.resolve(), project, None, "hotspot")
            expected_json = json.dumps(expected, sort_keys=True)
            if baseline != expected_json:
                raise AssertionError(f"{name}: baseline={baseline}")
            if interpreted != baseline:
                raise AssertionError(
                    f"{name}: baseline={baseline} interpreted={interpreted}")
            if batched != baseline:
                raise AssertionError(f"{name}: baseline={baseline} batched={batched}")
            compiled = any(
                line.startswith("[wasm-loop-batch] compiled")
                for line in log.splitlines())
            if not compiled:
                raise AssertionError(f"{name}: batch did not compile\n{log[-1000:]}")
            if any(line.startswith("[wasm-loop-batch] compiled")
                   for line in interpreted_log.splitlines()):
                raise AssertionError(f"{name}: batch compiled with --jit off")
            print(f"PASS {name}: exact generated loop batch")
    return 0


if __name__ == "__main__":
    sys.exit(main())
