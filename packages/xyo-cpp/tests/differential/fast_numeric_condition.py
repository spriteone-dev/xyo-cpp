#!/usr/bin/env python3
"""Exact interpreter parity for cached numeric CONDITION bytecode."""
import argparse
import json
import os
from pathlib import Path
import random
import subprocess
import zipfile


def build_project():
    random.seed(4)
    blocks = {}
    counter = 0

    def bid():
        nonlocal counter
        counter += 1
        return 'b' + str(counter)

    def block(id, opcode, inputs=None, fields=None):
        blocks[id] = dict(opcode=opcode, next=None, parent=None,
                          inputs=inputs or {}, fields=fields or {},
                          shadow=False, topLevel=False, x=0, y=0)
        return id

    def num(value):
        return [1, [4, str(value)]]

    def var(name):
        return [3, [12, name, name], [10, '']]

    def input_ref(value):
        return [2, value] if isinstance(value, str) else value

    constants = ['0', '1', '2', '-3', '4.5', 'abc', 'false',
                 'NaN', 'Infinity', '-0', '10']

    def expr(depth=0):
        if depth > 2 or random.random() < .3:
            return num(random.choice(constants)) if random.random() < .75 else var(random.choice(['a', 'b']))
        op = random.choice([
            'operator_add', 'operator_subtract', 'operator_multiply',
            'operator_divide', 'operator_mod', 'operator_round',
            'operator_lt', 'operator_gt', 'operator_equals',
            'operator_and', 'operator_or', 'operator_not'])
        id = bid()
        if op in ('operator_round', 'operator_not'):
            name = 'NUM' if op == 'operator_round' else 'OPERAND'
            block(id, op, {name: input_ref(expr(depth + 1))})
        else:
            names = ('NUM1', 'NUM2') if op in (
                'operator_add', 'operator_subtract', 'operator_multiply',
                'operator_divide', 'operator_mod') else ('OPERAND1', 'OPERAND2')
            block(id, op, {names[0]: input_ref(expr(depth + 1)),
                           names[1]: input_ref(expr(depth + 1))})
        return id

    sequence = []
    for _ in range(160):
        inc = bid()
        block(inc, 'data_changevariableby', {'VALUE': num(1)},
              {'VARIABLE': ['hits', 'hits']})
        iff = bid()
        block(iff, 'control_if', {'CONDITION': input_ref(expr()), 'SUBSTACK': [2, inc]})
        sequence.append(iff)
    out = bid()
    block(out, 'data_addtolist', {'ITEM': var('hits')},
          {'LIST': ['output', 'output']})
    sequence.append(out)
    stop = bid()
    block(stop, 'control_stop', {}, {'STOP_OPTION': ['all', None]})
    sequence.append(stop)
    for current, next_id in zip(sequence, sequence[1:] + [None]):
        blocks[current]['next'] = next_id
    blocks['flag'] = dict(opcode='event_whenflagclicked', next=sequence[0],
                          parent=None, inputs={}, fields={}, shadow=False,
                          topLevel=True, x=0, y=0)
    stage = dict(isStage=True, name='Stage',
                 variables={'hits': ['hits', 0], 'a': ['a', '2.5'], 'b': ['b', 'abc']},
                 lists={'output': ['output', []]}, broadcasts={}, blocks=blocks,
                 comments={}, costumes=[], sounds=[], currentCostume=0,
                 volume=100, tempo=60, videoTransparency=50,
                 videoState='on', textToSpeechLanguage=None)
    return dict(targets=[stage], monitors=[], extensions=[], meta={})


def run(binary, project, enabled):
    env = dict(os.environ)
    env['XYO_FAST_NUMERIC_CONDITION'] = '1' if enabled else '0'
    result = subprocess.run(
        [str(binary), 'run', str(project), '--jit=off', '--print-list', 'output',
         '--fps', '30', '--list-limit', '200000'],
        env=env, text=True, capture_output=True, timeout=30)
    assert result.returncode == 0, (enabled, result.stdout, result.stderr)
    lines = result.stdout.splitlines()
    assert lines and lines[0].isdigit(), (enabled, result.stdout, result.stderr)
    return int(lines[0])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('binary', type=Path)
    parser.add_argument('--out', type=Path, required=True)
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    project = args.out / 'fast-numeric-condition.sb3'
    with zipfile.ZipFile(project, 'w', zipfile.ZIP_DEFLATED) as archive:
        archive.writestr('project.json', json.dumps(build_project(), separators=(',', ':')))
    binary = args.binary.resolve()
    disabled = run(binary, project, False)
    enabled = run(binary, project, True)
    assert disabled == 81, disabled
    assert enabled == disabled, (disabled, enabled)
    print(f'fast numeric condition: {enabled}/{disabled} exact')


if __name__ == '__main__':
    main()
