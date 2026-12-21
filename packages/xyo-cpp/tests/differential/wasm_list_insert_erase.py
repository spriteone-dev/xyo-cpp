#!/usr/bin/env python3
"""Exact transactional fusion of adjacent list insert/delete edits in WASM."""
import argparse
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "bench" / "algos"))
from gen_algo_bench import Gen, make_project, num, text, write_sb3

ROOT = Path(__file__).resolve().parents[2]


class InsertGen(Gen):
    def emit_stmt(self, statement, parent=None):
        if statement[0] != "insert":
            return super().emit_stmt(statement, parent)
        _, name, index, item = statement
        block = self.new(
            "data_insertatlist", parent=parent,
            fields={"LIST": self.field("LIST", name)})
        self.blocks[block]["inputs"]["INDEX"] = self.emit_value(index, block)
        self.blocks[block]["inputs"]["ITEM"] = self.emit_value(item, block)
        return block


def edge_project(path):
    lists = [f"l{i}" for i in range(1, 11)]
    gen = InsertGen([], lists)
    body = [
        ("insert", "l1", num(3), text("x")), ("delete", "l1", num(4)),
        ("insert", "l2", num(1), text("x")), ("delete", "l2", num(1)),
        ("insert", "l3", num(5), text("x")), ("delete", "l3", num(2)),
        ("insert", "l4", num(99), text("x")), ("delete", "l4", num(2)),
        ("insert", "l5", num(2), text("x")), ("delete", "l5", num(99)),
        ("insert", "l6", num(3), text("01")), ("delete", "l6", num(4)),
        ("insert", "l7", num(1.9), text("x")), ("delete", "l7", num(2)),
        ("insert", "l8", num(11), text("x")), ("delete", "l8", num(12)),
        ("insert", "l9", num(1), text("x")), ("delete", "l9", num(2)),
        ("insert", "l10", num(10), text("x")), ("delete", "l10", num(11)),
    ]
    gen.define("cases", [], body)
    gen.script([("call", "cases", [])])
    initial = {name: list(range(1, 11)) for name in lists}
    initial["l9"] = []
    write_sb3(str(path), make_project([], lists, gen, initial))


def sweep_project(path):
    pairs = [(i, j) for i in range(1, 8) for j in range(1, 8)]
    lists = [f"l{index:02d}" for index in range(len(pairs))]
    gen = InsertGen([], lists)
    body = []
    for (insert_at, delete_at), name in zip(pairs, lists):
        body.extend([
            ("insert", name, num(insert_at), text("x")),
            ("delete", name, num(delete_at)),
        ])
    gen.define("cases", [], body)
    gen.script([("call", "cases", [])])
    write_sb3(str(path), make_project(
        [], lists, gen, {name: [1, 2, 3, 4, 5] for name in lists}))


def run(node, loader, runtime, project, mode):
    env = dict(os.environ)
    env.update(XYO_DUMPVARS="json", XYO_PAR="0", XYO_EXIT_ON_DONE="1")
    result = subprocess.run(
        [node, str(loader), str(runtime), "run", str(project),
         "--frames", "10", "--jit", mode],
        cwd=ROOT, env=env, text=True, capture_output=True, timeout=30)
    if result.returncode != 0:
        raise AssertionError(result.stdout[-500:] + result.stderr[-1000:])
    start = result.stdout.find("{")
    if start < 0:
        raise AssertionError(f"missing variable dump: {result.stdout}")
    values = json.JSONDecoder().raw_decode(result.stdout[start:])[0]
    return json.dumps(values["Bench"], sort_keys=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("runtime", type=Path)
    parser.add_argument("--node", default="node")
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    loader = ROOT / "web/xyo-node.mjs"
    with tempfile.TemporaryDirectory(prefix="wasm-insdel-", dir=args.out) as tmp:
        for name, build in (("edge", edge_project), ("sweep", sweep_project)):
            project = Path(tmp) / f"{name}.sb3"
            build(project)
            interpreted = run(
                args.node, loader, args.runtime.resolve(), project, "off")
            compiled = run(
                args.node, loader, args.runtime.resolve(), project, "eager")
            if compiled != interpreted:
                raise AssertionError(
                    f"{name}: interpreted={interpreted} compiled={compiled}")
            print(f"PASS {name}: exact insert/delete fusion")
    return 0


if __name__ == "__main__":
    sys.exit(main())
