#!/usr/bin/env python3
"""Resumable numeric CFG coverage for control_wait_until.

One case completes through the compiled checkpoint. The other changes the
condition input to a nonnumeric string after committed slices, forcing the
transactional continuation to deopt back to the exact interpreter wait frame.
"""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import subprocess
import zipfile

ROOT = Path(__file__).resolve().parents[2]


def block(op, nxt=None, parent=None, inputs=None, fields=None, hat=False):
    return dict(opcode=op, next=nxt, parent=parent, inputs=inputs or {},
                fields=fields or {}, topLevel=hat, shadow=False)


def fixture(path: Path, result: str):
    blocks = {
        "hat": block("event_whenflagclicked", "wait", hat=True),
        "wait": block("control_wait_until", "inc", "hat",
                      {"CONDITION": [2, "gt"]}),
        "gt": block("operator_gt", None, "wait",
                    {"OPERAND1": [3, "gate-read", [4, "0"]],
                     "OPERAND2": [1, [4, "0"]]}),
        "gate-read": block("data_variable", None, "gt",
                           fields={"VARIABLE": ["gate", "vgate"]}),
        "inc": block("data_changevariableby", None, "wait",
                     {"VALUE": [1, [4, "1"]]},
                     {"VARIABLE": ["done", "vdone"]}),
        "hat2": block("event_whenflagclicked", "delay", hat=True),
        "delay": block("control_wait", "setgate", "hat2",
                       {"DURATION": [1, [4, "0.03"]]}),
        "setgate": block(
            "data_setvariableto", None, "delay",
            {"VALUE": [1, [4 if result == "number" else 10,
                          "1" if result == "number" else "abc"]]},
            {"VARIABLE": ["gate", "vgate"]}),
    }
    common = dict(lists={}, broadcasts={}, comments={}, costumes=[], sounds=[],
                  currentCostume=0, volume=100)
    stage = dict(common, isStage=True, name="Stage", variables={}, blocks={},
                 layerOrder=0, tempo=60, videoTransparency=50, videoState="on")
    sprite = dict(common, isStage=False, name="Bench",
                  variables={"vgate": ["gate", 0], "vdone": ["done", 0]},
                  blocks=blocks, layerOrder=1, visible=False, x=0, y=0,
                  size=100, direction=90, draggable=False,
                  rotationStyle="all around")
    project = {"targets": [stage, sprite], "monitors": [], "extensions": [],
               "meta": {"semver": "3.0.0", "vm": "0.2.0"}}
    path.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as archive:
        archive.writestr("project.json", json.dumps(project))


def run(wasm: Path, source: Path, compiled: bool):
    env = dict(os.environ, XYO_JIT_VERBOSE="1", XYO_DUMPVARS="json",
               XYO_HOT_INVOCATIONS="1", XYO_EXIT_ON_DONE="1", XYO_PAR="0")
    if compiled:
        env.pop("XYO_JIT_COMMON_CFG", None)
    else:
        env["XYO_JIT_COMMON_CFG"] = "0"
    proc = subprocess.run(
        ["node", "web/xyo-node.mjs", str(wasm), "run", str(source),
         "--jit", "hotspot", "--fps", "30", "--frames", "40"],
        cwd=ROOT, env=env, text=True, capture_output=True, timeout=30)
    if proc.returncode:
        raise AssertionError(proc.stderr[-1200:])
    try:
        state, _ = json.JSONDecoder().raw_decode(
            proc.stdout[proc.stdout.index("{"):])
    except (ValueError, KeyError) as error:
        raise AssertionError(f"missing variable dump: {proc.stdout}") from error
    return state["Bench"], proc.stderr


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--wasm", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    args = parser.parse_args()
    wasm = args.wasm.resolve()
    for result in ("number", "abc"):
        source = args.out / f"wait-until-{result}.sb3"
        fixture(source, result)
        baseline, _ = run(wasm, source, False)
        state, diagnostics = run(wasm, source, True)
        expected_gate = "1" if result == "number" else "abc"
        if baseline != {"done": "1", "gate": expected_gate} or state != baseline:
            raise AssertionError((result, baseline, state, diagnostics[-800:]))
        if "compiled shared CFG" not in diagnostics:
            raise AssertionError(f"{result}: wait-until was not compiled")
        deopt = "xyo-common-cfg: deopt" in diagnostics
        if deopt != (result == "abc"):
            raise AssertionError(f"{result}: unexpected deopt state {deopt}")
        print(f"PASS wait_until {result}: exact variables, deopt={deopt}",
              flush=True)


if __name__ == "__main__":
    main()
