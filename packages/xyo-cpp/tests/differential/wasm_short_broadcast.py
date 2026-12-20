#!/usr/bin/env python3
"""Exact scheduler semantics for loop-free WASM broadcast receivers."""
import argparse
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "bench" / "algos"))
from gen_algo_bench import (Gen, S_change, num, text,
                            make_project, write_sb3)

ROOT = Path(__file__).resolve().parents[2]


def run(node, loader, runtime, sb3, mode, short_sync=None):
    env = dict(os.environ)
    env.update(
        XYO_DUMPVARS="json", XYO_HOT_INVOCATIONS="1",
        XYO_JIT_VERBOSE="1", XYO_PAR="0", XYO_JIT_WARP_CLOCK="0",
        XYO_EXIT_ON_DONE="1",
    )
    if short_sync is not None:
        env["XYO_WASM_SHORT_SYNC"] = short_sync
    result = subprocess.run(
        [node, str(loader), str(runtime), "run", str(sb3),
         "--frames", "20", "--jit", mode],
        cwd=ROOT, env=env, text=True, capture_output=True, timeout=60)
    if result.returncode != 0:
        raise AssertionError(
            f"{mode} exited {result.returncode}: {result.stdout[-900:]}"
            f"\n{result.stderr[-1400:]}")
    start = result.stdout.find("{")
    if start < 0:
        raise AssertionError(f"missing variable dump: {result.stdout}")
    values = json.JSONDecoder().raw_decode(result.stdout[start:])[0]
    return (json.dumps(values["Bench"], sort_keys=True),
            result.stdout + result.stderr)


def broadcast_input(blocks, block):
    blocks[block]["inputs"]["BROADCAST_INPUT"] = [1, [11, "go", "b1"]]


def receiver(gen):
    block = gen.script([S_change("x", num(1))])
    gen.blocks[block]["opcode"] = "event_whenbroadcastreceived"
    gen.blocks[block]["fields"]["BROADCAST_OPTION"] = ["go", "b1"]


def fixture(directory, kind):
    gen = Gen(["x", "y"], [])
    sender = gen.script([])
    if kind in ("repeat", "wait", "type_change"):
        repeat = gen.new("control_repeat", parent=sender)
        gen.blocks[sender]["next"] = repeat
        gen.blocks[repeat]["inputs"]["TIMES"] = gen.emit_value(num(8), repeat)
        event = gen.new(
            "event_broadcastandwait" if kind == "wait" else "event_broadcast",
            parent=repeat)
        broadcast_input(gen.blocks, event)
        gen.blocks[repeat]["inputs"]["SUBSTACK"] = [2, event]
        last = repeat
        if kind == "type_change":
            bad = gen.new("data_setvariableto", parent=last,
                          fields={"VARIABLE": gen.field("VARIABLE", "x")})
            gen.blocks[bad]["inputs"]["VALUE"] = gen.emit_value(
                text("not-a-number"), bad)
            gen.blocks[last]["next"] = bad
            last = bad
            final = gen.new("event_broadcast", parent=last)
            broadcast_input(gen.blocks, final)
            gen.blocks[last]["next"] = final
    elif kind == "predrain":
        first = gen.new("event_broadcast", parent=sender)
        second = gen.new("event_broadcast", parent=first)
        broadcast_input(gen.blocks, first)
        broadcast_input(gen.blocks, second)
        gen.blocks[sender]["next"] = first
        gen.blocks[first]["next"] = second
    else:
        raise ValueError(kind)
    receiver(gen)
    project = make_project(list(gen.vars.keys()), list(gen.lists.keys()), gen)
    project["targets"][0]["broadcasts"]["b1"] = "go"
    file = directory / f"{kind}.sb3"
    write_sb3(str(file), project)
    return file


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("runtime", type=Path)
    parser.add_argument("--node", default="node")
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    loader = ROOT / "web/xyo-node.mjs"
    expected = {
        "repeat": '{"x": "8", "y": "0"}',
        "wait": '{"x": "8", "y": "0"}',
        # Re-broadcasting a still-pending receiver restarts it; the body
        # must run once, not once per broadcast.
        "predrain": '{"x": "1", "y": "0"}',
        # A nonnumeric string converts to zero for Scratch addition.
        "type_change": '{"x": "1", "y": "0"}',
    }
    with tempfile.TemporaryDirectory(prefix="short-bcast-", dir=args.out) as tmp:
        for kind, want in expected.items():
            project = fixture(Path(tmp), kind)
            interp, _ = run(args.node, loader, args.runtime.resolve(),
                            project, "off")
            if interp != want:
                raise AssertionError(f"{kind} interpreter {interp} != {want}")
            for enabled in ("1", "0"):
                hot, log = run(args.node, loader, args.runtime.resolve(),
                               project, "hotspot", enabled)
                if hot != interp:
                    raise AssertionError(
                        f"{kind} flag={enabled}: interp={interp} hot={hot}\n"
                        f"{log[-2000:]}")
                if kind in ("repeat", "wait") and "wasm return=" not in log:
                    raise AssertionError(f"{kind} never invoked generated WASM")
            print(f"PASS {kind}: exact interpreter/HotSpot parity")
    return 0


if __name__ == "__main__":
    sys.exit(main())
