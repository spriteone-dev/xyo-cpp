#!/usr/bin/env python3
"""Exact interpreter parity for bounded straight-line numeric loop bursts."""
import argparse
import json
import os
from pathlib import Path
import subprocess
import zipfile


def build_project():
    blocks = {}

    def block(id, opcode, inputs=None, fields=None):
        blocks[id] = dict(opcode=opcode, next=None, parent=None,
                          inputs=inputs or {}, fields=fields or {},
                          shadow=False, topLevel=False, x=0, y=0)
        return id

    def num(value):
        return [1, [4, str(value)]]

    def var(name):
        return [3, [12, name, name], [10, '']]

    def binary(id, opcode, left, right):
        names = ('NUM1', 'NUM2') if opcode in (
            'operator_add', 'operator_subtract', 'operator_multiply',
            'operator_divide', 'operator_mod') else ('OPERAND1', 'OPERAND2')
        return block(id, opcode, {names[0]: left, names[1]: right})

    def chain(ids):
        for current, next_id in zip(ids, ids[1:] + [None]):
            blocks[current]['next'] = next_id
        return ids[0]

    # repeatuntil: three straight-line numeric writes per iteration.
    block('set-i0', 'data_setvariableto', {'VALUE': num(0)},
          {'VARIABLE': ['i', 'i']})
    block('set-acc0', 'data_setvariableto', {'VALUE': num(0)},
          {'VARIABLE': ['acc', 'acc']})
    binary('until-gt', 'operator_gt', var('i'), num(9))
    block('until-inc', 'data_changevariableby', {'VALUE': num(1)},
          {'VARIABLE': ['i', 'i']})
    block('until-acc', 'data_changevariableby', {'VALUE': var('i')},
          {'VARIABLE': ['acc', 'acc']})
    binary('z-plus', 'operator_add', var('acc'), num(1))
    block('until-z', 'data_setvariableto', {'VALUE': [2, 'z-plus']},
          {'VARIABLE': ['z', 'z']})
    chain(['until-inc', 'until-acc', 'until-z'])
    block('until', 'control_repeat_until',
          {'CONDITION': [2, 'until-gt'], 'SUBSTACK': [2, 'until-inc']})
    block('out-i1', 'data_addtolist', {'ITEM': var('i')},
          {'LIST': ['output', 'output']})
    block('out-acc1', 'data_addtolist', {'ITEM': var('acc')},
          {'LIST': ['output', 'output']})
    block('out-z1', 'data_addtolist', {'ITEM': var('z')},
          {'LIST': ['output', 'output']})

    # while: two writes per iteration, including a same-variable read.
    binary('while-lt', 'operator_lt', var('i'), num(20))
    block('while-inc', 'data_changevariableby', {'VALUE': num(2)},
          {'VARIABLE': ['i', 'i']})
    block('while-acc', 'data_changevariableby', {'VALUE': var('i')},
          {'VARIABLE': ['acc', 'acc']})
    chain(['while-inc', 'while-acc'])
    block('while', 'control_while',
          {'CONDITION': [2, 'while-lt'], 'SUBSTACK': [2, 'while-inc']})
    block('out-i2', 'data_addtolist', {'ITEM': var('i')},
          {'LIST': ['output', 'output']})
    block('out-acc2', 'data_addtolist', {'ITEM': var('acc')},
          {'LIST': ['output', 'output']})
    block('stop', 'control_stop', {}, {'STOP_OPTION': ['all', None]})

    chain(['set-i0', 'set-acc0', 'until', 'out-i1', 'out-acc1', 'out-z1',
           'while', 'out-i2', 'out-acc2', 'stop'])
    blocks['flag'] = dict(opcode='event_whenflagclicked', next='set-i0',
                          parent=None, inputs={}, fields={}, shadow=False,
                          topLevel=True, x=0, y=0)
    stage = dict(isStage=True, name='Stage',
                 variables={'i': ['i', 0], 'acc': ['acc', 0], 'z': ['z', 0]},
                 lists={'output': ['output', []]}, broadcasts={}, blocks=blocks,
                 comments={}, costumes=[], sounds=[], currentCostume=0,
                 volume=100, tempo=60, videoTransparency=50,
                 videoState='on', textToSpeechLanguage=None)
    return dict(targets=[stage], monitors=[], extensions=[], meta={})


def run(binary, project, burst):
    env = dict(os.environ)
    if burst:
        env.pop('XYO_FAST_NUMERIC_LOOP_BURST', None)
        env['XYO_JIT_MEGA_REPEAT_BURST'] = '1'
    else:
        env['XYO_FAST_NUMERIC_LOOP_BURST'] = '0'
    result = subprocess.run(
        [str(binary), 'run', str(project), '--jit=off', '--print-list', 'output',
         '--fps', '30', '--list-limit', '200000'],
        env=env, text=True, capture_output=True, timeout=30)
    assert result.returncode == 0, (burst, result.stdout, result.stderr)
    lines = [line for line in result.stdout.splitlines() if line != 'DONE']
    assert lines[:5] == ['10', '55', '56', '20', '135'], (burst, lines)
    return lines


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('binary', type=Path)
    parser.add_argument('--out', type=Path, required=True)
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    project = args.out / 'fast-numeric-loop.sb3'
    with zipfile.ZipFile(project, 'w', zipfile.ZIP_DEFLATED) as archive:
        archive.writestr('project.json', json.dumps(build_project(), separators=(',', ':')))
    binary = args.binary.resolve()
    baseline = run(binary, project, 0)
    burst = run(binary, project, 64)
    assert burst == baseline, (baseline, burst)
    print(f'fast numeric loop: {len(burst)}/{len(baseline)} exact')


if __name__ == '__main__':
    main()
