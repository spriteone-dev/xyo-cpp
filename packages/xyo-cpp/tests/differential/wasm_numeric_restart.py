#!/usr/bin/env python3
"""Exact broadcast-restart semantics for reused numeric CFG continuations."""
import argparse
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "bench" / "algos"))
from gen_algo_bench import (Gen, S_change, S_repeat, num, text,
                            make_project, write_sb3)

ROOT = Path(__file__).resolve().parents[2]


def broadcast_input(blocks, block):
    blocks[block]["inputs"]["BROADCAST_INPUT"] = [1, [11, "go", "b1"]]


def add_receiver(gen):
    receiver = gen.script([
        S_repeat(num(6), [S_change("x", num(1))]),
        S_change("y", num(1)),
    ], x=300)
    gen.blocks[receiver]["opcode"] = "event_whenbroadcastreceived"
    gen.blocks[receiver]["fields"]["BROADCAST_OPTION"] = ["go", "b1"]


def emit_broadcast(gen, parent):
    block = gen.new("event_broadcast", parent=parent)
    broadcast_input(gen.blocks, block)
    return block


def emit_set(gen, parent, value):
    block = gen.new("data_setvariableto", parent=parent,
                    fields={"VARIABLE": gen.field("VARIABLE", "x")})
    gen.blocks[block]["inputs"]["VALUE"] = gen.emit_value(value, block)
    return block


def fixture(directory, kind):
    gen = Gen(["x", "y"], [])
    sender = gen.script([])
    repeat = gen.new("control_repeat", parent=sender)
    gen.blocks[sender]["next"] = repeat
    gen.blocks[repeat]["inputs"]["TIMES"] = gen.emit_value(num(6), repeat)
    event = emit_broadcast(gen, repeat)
    gen.blocks[repeat]["inputs"]["SUBSTACK"] = [2, event]

    if kind == "type_flap":
        bad = emit_set(gen, repeat, text("not-a-number"))
        gen.blocks[repeat]["next"] = bad
        first = emit_broadcast(gen, bad)
        gen.blocks[bad]["next"] = first
        zero = emit_set(gen, first, num(0))
        gen.blocks[first]["next"] = zero
        second = emit_broadcast(gen, zero)
        gen.blocks[zero]["next"] = second
    elif kind != "restart_midloop":
        raise ValueError(kind)

    add_receiver(gen)
    project = make_project(list(gen.vars.keys()), list(gen.lists.keys()), gen)
    project["targets"][0]["broadcasts"]["b1"] = "go"
    file = directory / f"{kind}.sb3"
    write_sb3(str(file), project)
    return file


def run(node, loader, runtime, sb3, jit_mode, common_cfg):
    env = dict(os.environ)
    env.update(
        XYO_DUMPVARS="json", XYO_HOT_INVOCATIONS="1",
        XYO_PAR="0", XYO_JIT_WARP_CLOCK="0", XYO_EXIT_ON_DONE="1",
        XYO_JIT_COMMON_CFG=common_cfg,
        XYO_NUMERIC_RESTART_TRACE="1",
    )
    result = subprocess.run(
        [node, str(loader), str(runtime), "run", str(sb3),
         "--frames", "40", "--jit", jit_mode],
        cwd=ROOT, env=env, text=True, capture_output=True, timeout=60)
    if result.returncode != 0:
        raise AssertionError(
            f"{jit_mode} exited {result.returncode}: {result.stdout[-900:]}"
            f"\n{result.stderr[-1400:]}")
    start = result.stdout.find("{")
    if start < 0:
        raise AssertionError(f"missing variable dump: {result.stdout}")
    values = json.JSONDecoder().raw_decode(result.stdout[start:])[0]
    return (json.dumps(values["Bench"], sort_keys=True),
            result.stdout + result.stderr)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("runtime", type=Path)
    parser.add_argument("--node", default="node")
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    loader = ROOT / "web/xyo-node.mjs"
    with tempfile.TemporaryDirectory(prefix="numeric-restart-", dir=args.out) as tmp:
        for kind in ("restart_midloop", "type_flap"):
            project = fixture(Path(tmp), kind)
            interpreter, _ = run(args.node, loader, args.runtime.resolve(),
                                 project, "off", "0")
            without_cfg, _ = run(args.node, loader, args.runtime.resolve(),
                                 project, "hotspot", "0")
            with_cfg, log = run(args.node, loader, args.runtime.resolve(),
                                project, "hotspot", "1")
            if without_cfg != interpreter:
                raise AssertionError(
                    f"{kind}: hotspot without CFG {without_cfg} != {interpreter}")
            if with_cfg != interpreter:
                raise AssertionError(
                    f"{kind}: hotspot with CFG {with_cfg} != {interpreter}\n"
                    f"{log[-2000:]}")
            if kind == "restart_midloop" and "[numeric-restart] reused" not in log:
                raise AssertionError(f"{kind}: numeric continuation was never restarted")
            print(f"PASS {kind}: exact numeric restart parity")
    return 0


if __name__ == "__main__":
    sys.exit(main())
