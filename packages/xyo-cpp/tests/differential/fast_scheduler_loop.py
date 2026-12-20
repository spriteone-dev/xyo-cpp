#!/usr/bin/env python3
"""Exact semantics for the nonwarp broadcast/numeric loop fast path."""
import argparse
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "bench" / "algos"))
from gen_algo_bench import (Gen, S_change, S_set, S_call, S_repeat, num, text, var, ge, gt, lt, join,
                            make_project, write_sb3)

ROOT = Path(__file__).resolve().parents[2]


def run(node, loader, runtime, sb3, enabled, mode):
    env = dict(os.environ)
    env.update(
        XYO_DUMPVARS="json", XYO_PAR="0", XYO_JIT_WARP_CLOCK="0",
        XYO_EXIT_ON_DONE="1", XYO_FAST_SCHED_LOOP=enabled,
        XYO_FAST_SCHED_LOOP_DEBUG="1", XYO_JIT_MODE="off",
    )
    result = subprocess.run(
        [node, str(loader), str(runtime), "run", str(sb3),
         "--frames", "40", "--jit", mode],
        cwd=ROOT, env=env, text=True, capture_output=True, timeout=60)
    if result.returncode != 0:
        raise AssertionError(
            f"run exited {result.returncode}: {result.stdout[-900:]}"
            f"\n{result.stderr[-1400:]}")
    start = result.stdout.find("{")
    if start < 0:
        raise AssertionError(f"missing variable dump: {result.stdout}")
    values = json.JSONDecoder().raw_decode(result.stdout[start:])[0]
    return (json.dumps(values["Bench"], sort_keys=True),
            result.stdout + result.stderr)


def broadcast_input(blocks, block):
    blocks[block]["inputs"]["BROADCAST_INPUT"] = [1, [11, "go", "b1"]]


def broadcast(gen, parent, wait=False):
    block = gen.new("event_broadcastandwait" if wait else "event_broadcast",
                    parent=parent)
    broadcast_input(gen.blocks, block)
    return block


def set_var(gen, parent, name, expr):
    block = gen.new("data_setvariableto", parent=parent,
                    fields={"VARIABLE": gen.field("VARIABLE", name)})
    gen.blocks[block]["inputs"]["VALUE"] = gen.emit_value(expr, block)
    return block


def change_var(gen, parent, name, expr):
    block = gen.new("data_changevariableby", parent=parent,
                    fields={"VARIABLE": gen.field("VARIABLE", name)})
    gen.blocks[block]["inputs"]["VALUE"] = gen.emit_value(expr, block)
    return block


def chain_blocks(gen, ids):
    for a, b in zip(ids, ids[1:]):
        gen.blocks[a]["next"] = b
        gen.blocks[b]["parent"] = a
    return ids[0] if ids else None


def receiver(gen, body, x=260, y=0, broadcast="go", broadcast_id="b1"):
    block = gen.script(body, x=x, y=y)
    gen.blocks[block]["opcode"] = "event_whenbroadcastreceived"
    gen.blocks[block]["fields"]["BROADCAST_OPTION"] = [broadcast, broadcast_id]


def loop_block(gen, parent, opcode, condition, body_ids):
    loop = gen.new(opcode, parent=parent)
    gen.blocks[loop]["inputs"]["CONDITION"] = gen.emit_value(condition, loop, True)
    first = chain_blocks(gen, body_ids(loop))
    if first:
        gen.blocks[loop]["inputs"]["SUBSTACK"] = [2, first]
    return loop


def basic_fixture(gen, opcode):
    sender = gen.script([])
    loop = loop_block(
        gen, sender, opcode,
        ge(var("x"), num(4)) if opcode == "control_repeat_until" else lt(var("x"), num(4)),
        lambda parent: [broadcast(gen, parent, wait=True)])
    gen.blocks[sender]["next"] = loop
    done = set_var(gen, loop, "done", num(1))
    gen.blocks[loop]["next"] = done
    receiver(gen, [S_change("x", num(1))])


def numeric_fixture(gen):
    sender = gen.script([])
    loop = loop_block(
        gen, sender, "control_repeat_until", ge(var("x"), num(4)),
        lambda parent: [change_var(gen, parent, "x", num(1))])
    gen.blocks[sender]["next"] = loop
    done = set_var(gen, loop, "done", num(1))
    gen.blocks[loop]["next"] = done


def fire_order_fixture(gen):
    sender = gen.script([])
    loop = loop_block(
        gen, sender, "control_repeat_until", ge(var("x"), num(4)),
        lambda parent: [broadcast(gen, parent),
                        change_var(gen, parent, "x", num(1))])
    gen.blocks[sender]["next"] = loop
    done = set_var(gen, loop, "done", num(1))
    gen.blocks[loop]["next"] = done
    # The exact ordering is subtle: the receiver is another scheduler thread
    # and can observe the pre-increment value. Both paths must agree bit-for-bit.
    receiver(gen, [S_set("order", join(var("order"), var("x")))])


def wait_suffix_fixture(gen):
    sender = gen.script([])
    loop = loop_block(
        gen, sender, "control_repeat_until", ge(var("x"), num(4)),
        lambda parent: [change_var(gen, parent, "c", num(1)),
                        broadcast(gen, parent, wait=True),
                        change_var(gen, parent, "done", num(1))])
    gen.blocks[sender]["next"] = loop
    receiver(gen, [S_change("x", num(1))])


def slow_receiver_fixture(gen):
    sender = gen.script([])
    loop = loop_block(
        gen, sender, "control_repeat_until", ge(var("x"), num(4)),
        lambda parent: [broadcast(gen, parent, wait=True)])
    gen.blocks[sender]["next"] = loop
    done = set_var(gen, loop, "done", num(1))
    gen.blocks[loop]["next"] = done
    # A two-turn nonwarp repeat keeps the receiver alive across several
    # scheduler turns; the sender must remain parked until it finishes.
    receiver(gen, [S_repeat(num(2), [S_change("y", num(1))]),
                   S_change("x", num(1))])


def procedure_fixture(gen):
    definition = gen.define("loop", [], [], x=0, y=280, warp=False)
    loop = loop_block(
        gen, definition, "control_repeat_until", ge(var("x"), num(4)),
        lambda parent: [broadcast(gen, parent, wait=True)])
    gen.blocks[definition]["next"] = loop
    gen.blocks[loop]["parent"] = definition
    gen.script([S_call("loop"), S_set("done", num(1))], x=0, y=0)
    receiver(gen, [S_change("x", num(1))])


def branch_tail_fixture(gen):
    # The loop is the last block inside a true single-arm if. Exiting it must
    # unwind the branch frame and reach the statement after the if.
    gen.script([
        ("if", gt(var("x"), num(-1)), [
            ("until", ge(var("x"), num(4)), [S_change("x", num(1))]),
        ]),
        S_set("done", num(1)),
    ])


def dynamic_broadcast(gen, parent, wait=False):
    block = gen.new("event_broadcastandwait" if wait else "event_broadcast",
                    parent=parent)
    variable_input = gen.emit_value(var("msg"), block)
    gen.blocks[block]["inputs"]["BROADCAST_INPUT"] = [
        3, variable_input[1], [11, "go", "b1"]]
    return block


def dynamic_broadcast_fixture(gen):
    sender = gen.script([])
    loop = loop_block(
        gen, sender, "control_repeat_until", ge(var("x"), num(2)),
        lambda parent: [dynamic_broadcast(gen, parent, wait=True),
                        set_var(gen, parent, "msg", text("other")),
                        change_var(gen, parent, "x", num(1))])
    gen.blocks[sender]["next"] = loop
    done = set_var(gen, loop, "done", num(1))
    gen.blocks[loop]["next"] = done
    receiver(gen, [S_change("got", num(1))], x=260, y=0)
    receiver(gen, [S_change("other", num(1))], x=260, y=120,
             broadcast="other", broadcast_id="b2")


def fixture(directory, kind):
    variables = {
        "fire_order": ["x", "done", "order"],
        "wait_suffix": ["x", "done", "c"],
        "slow_receiver": ["x", "done", "y"],
        "dynamic_broadcast": ["x", "done", "msg", "got", "other"],
    }.get(kind, ["x", "done"])
    gen = Gen(variables, [])
    if kind == "until":
        basic_fixture(gen, "control_repeat_until")
    elif kind == "while":
        basic_fixture(gen, "control_while")
    elif kind == "numeric":
        numeric_fixture(gen)
    elif kind == "fire_order":
        fire_order_fixture(gen)
    elif kind == "wait_suffix":
        wait_suffix_fixture(gen)
    elif kind == "slow_receiver":
        slow_receiver_fixture(gen)
    elif kind == "procedure":
        procedure_fixture(gen)
    elif kind == "branch_tail":
        branch_tail_fixture(gen)
    elif kind == "dynamic_broadcast":
        dynamic_broadcast_fixture(gen)
    else:
        raise ValueError(kind)
    project = make_project(list(gen.vars.keys()), list(gen.lists.keys()), gen)
    if kind == "dynamic_broadcast":
        project["targets"][1]["variables"][gen.vars["msg"]][1] = "go"
    project["targets"][0]["broadcasts"]["b1"] = "go"
    project["targets"][0]["broadcasts"]["b2"] = "other"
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
        "until": '{"done": "1", "x": "4"}',
        "while": '{"done": "1", "x": "4"}',
        "numeric": '{"done": "1", "x": "4"}',
        "fire_order": '{"done": "1", "order": "01234", "x": "4"}',
        "procedure": '{"done": "1", "x": "4"}',
        "wait_suffix": '{"c": "4", "done": "4", "x": "4"}',
        "slow_receiver": '{"done": "1", "x": "4", "y": "8"}',
        "branch_tail": '{"done": "1", "x": "4"}',
        "dynamic_broadcast": '{"done": "1", "got": "1", "msg": "other", "other": "1", "x": "2"}',
    }
    should_compile = {"until", "while", "numeric", "fire_order", "procedure", "wait_suffix", "slow_receiver", "branch_tail"}
    with tempfile.TemporaryDirectory(prefix="fast-bcast-loop-", dir=args.out) as tmp:
        for kind, want in expected.items():
            project = fixture(Path(tmp), kind)
            for mode in ("off", "hotspot"):
                baseline, _ = run(
                    args.node, loader, args.runtime.resolve(), project, "0", mode)
                fast, fast_log = run(
                    args.node, loader, args.runtime.resolve(), project, "1", mode)
                if baseline != want:
                    raise AssertionError(
                        f"{kind}/{mode} baseline {baseline} != {want}")
                if fast != baseline:
                    raise AssertionError(
                        f"{kind}/{mode}: baseline={baseline} fast={fast}")
                compiled = any(
                    line.startswith("[fast-sched-loop] compile") and
                    "valid=1" in line
                    for line in fast_log.splitlines())
                if mode == "off" and (kind in should_compile) != compiled:
                    raise AssertionError(
                        f"{kind}: unexpected compile state {compiled}\n{fast_log[-1600:]}")
            print(f"PASS {kind}: exact fast loop parity")
    return 0


if __name__ == "__main__":
    sys.exit(main())
