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


def build_broadcast_interleave_project():
    blocks = {}

    def block(id, opcode, inputs=None, fields=None, top=False, y=0):
        blocks[id] = dict(opcode=opcode, next=None, parent=None,
                          inputs=inputs or {}, fields=fields or {},
                          shadow=False, topLevel=top, x=0, y=y)

    def num(value):
        return [1, [4, str(value)]]

    def var(name):
        return [3, [12, name, name], [10, '']]

    def chain(ids):
        for current, next_id in zip(ids, ids[1:] + [None]):
            blocks[current]['next'] = next_id

    block('seti', 'data_setvariableto', {'VALUE': num(0)},
          {'VARIABLE': ['i', 'i']})
    block('gt', 'operator_gt', {'OPERAND1': var('i'), 'OPERAND2': num(5)})
    block('bc', 'event_broadcast',
          {'BROADCAST_INPUT': [1, [11, 'tick', 'tick']]})
    block('inc', 'data_changevariableby', {'VALUE': num(1)},
          {'VARIABLE': ['i', 'i']})
    chain(['bc', 'inc'])
    block('loop', 'control_repeat_until',
          {'CONDITION': [2, 'gt'], 'SUBSTACK': [2, 'bc']})
    block('done', 'data_addtolist', {'ITEM': [1, [10, 'done', 'done']]},
          {'LIST': ['output', 'output']})
    chain(['seti', 'loop', 'done'])
    block('main', 'event_whenflagclicked', top=True)
    blocks['main']['next'] = 'seti'
    block('out', 'data_addtolist', {'ITEM': var('i')},
          {'LIST': ['output', 'output']})
    block('recv', 'event_whenbroadcastreceived', {},
          {'BROADCAST_OPTION': ['tick', 'tick']}, True, 100)
    blocks['recv']['next'] = 'out'

    return dict(targets=[dict(
        isStage=True, name='Stage',
        variables={'i': ['i', 0]},
        lists={'output': ['output', []]},
        broadcasts={'tick': 'tick'},
        blocks=blocks, comments={}, costumes=[], sounds=[], currentCostume=0,
        volume=100, tempo=60, videoTransparency=50, videoState='on',
        textToSpeechLanguage=None)], monitors=[], extensions=[], meta={})


def build_wait_project(dependent, ready=False):
    blocks = {}

    def block(id, opcode, inputs=None, fields=None, top=False, x=0, y=0):
        blocks[id] = dict(opcode=opcode, next=None, parent=None,
                          inputs=inputs or {}, fields=fields or {},
                          shadow=False, topLevel=top, x=x, y=y)
        return id

    def num(value):
        return [1, [4, str(value)]]

    def text(value):
        return [1, [10, value]]

    def var(name):
        return [3, [12, name, name], [10, '']]

    def gt(id, left, right):
        return block(id, 'operator_gt', {'OPERAND1': left, 'OPERAND2': right})

    def chain(ids):
        for current, next_id in zip(ids, ids[1:] + [None]):
            blocks[current]['next'] = next_id
        return ids[0]

    block('w-set-i', 'data_setvariableto', {'VALUE': num(0)},
          {'VARIABLE': ['i', 'i']})
    block('w-set-acc', 'data_setvariableto', {'VALUE': num(0)},
          {'VARIABLE': ['acc', 'acc']})
    block('w-set-gate', 'data_setvariableto', {'VALUE': num(0)},
          {'VARIABLE': ['gate', 'gate']})
    gt('w-until-gt', var('i'), num(9))
    block('w-inc', 'data_changevariableby', {'VALUE': num(1)},
          {'VARIABLE': ['i', 'i']})
    block('w-acc', 'data_changevariableby', {'VALUE': var('i')},
          {'VARIABLE': ['acc', 'acc']})
    chain(['w-inc', 'w-acc'])
    block('w-loop', 'control_repeat_until',
          {'CONDITION': [2, 'w-until-gt'], 'SUBSTACK': [2, 'w-inc']})
    block('w-open', 'data_setvariableto', {'VALUE': num(1)},
          {'VARIABLE': ['gate', 'gate']})
    block('w-done', 'data_addtolist', {'ITEM': text('done')},
          {'LIST': ['output', 'output']})
    chain(['w-set-i', 'w-set-acc', 'w-set-gate', 'w-loop', 'w-open', 'w-done'])
    block('w-main', 'event_whenflagclicked', top=True, x=0, y=0)
    blocks['w-main']['next'] = 'w-set-i'

    watched = 'i' if dependent else 'gate'
    threshold = 4 if dependent else 0
    if ready:
        blocks['w-set-gate']['inputs']['VALUE'] = num(1)
    gt('w-watch-gt', var(watched), num(threshold))
    block('w-wait', 'control_wait_until', {'CONDITION': [2, 'w-watch-gt']})
    block('w-woke', 'data_addtolist', {'ITEM': text('woke')},
          {'LIST': ['output', 'output']})
    chain(['w-wait', 'w-woke'])
    block('w-watcher', 'event_whenflagclicked', top=True, x=0, y=80)
    blocks['w-watcher']['next'] = 'w-wait'

    stage = dict(isStage=True, name='Stage',
                 variables={'i': ['i', 0], 'acc': ['acc', 0], 'gate': ['gate', 0]},
                 lists={'output': ['output', []]}, broadcasts={}, blocks=blocks,
                 comments={}, costumes=[], sounds=[], currentCostume=0,
                 volume=100, tempo=60, videoTransparency=50,
                 videoState='on', textToSpeechLanguage=None)
    return dict(targets=[stage], monitors=[], extensions=[], meta={})


def build_numeric_wait_project():
    blocks = {}

    def block(id, opcode, inputs=None, fields=None, top=False, x=0, y=0):
        blocks[id] = dict(opcode=opcode, next=None, parent=None,
                          inputs=inputs or {}, fields=fields or {},
                          shadow=False, topLevel=top, x=x, y=y)
        return id

    def num(value):
        return [1, [4, str(value)]]

    def var(name):
        return [3, [12, name, name], [10, '']]

    def chain(ids):
        for current, next_id in zip(ids, ids[1:] + [None]):
            blocks[current]['next'] = next_id
        return ids[0]

    for suffix, name in [('i', 'i'), ('acc', 'acc'), ('woke', 'woke'), ('seen', 'seen')]:
        block('n-set-' + suffix, 'data_setvariableto', {'VALUE': num(0)},
              {'VARIABLE': [name, name]})
    block('n-loop-gt', 'operator_gt', {'OPERAND1': var('i'), 'OPERAND2': num(9)})
    block('n-inc', 'data_changevariableby', {'VALUE': num(1)},
          {'VARIABLE': ['i', 'i']})
    block('n-acc', 'data_changevariableby', {'VALUE': var('i')},
          {'VARIABLE': ['acc', 'acc']})
    block('n-seen', 'data_setvariableto', {'VALUE': var('woke')},
          {'VARIABLE': ['seen', 'seen']})
    chain(['n-inc', 'n-acc', 'n-seen'])
    block('n-loop', 'control_repeat_until',
          {'CONDITION': [2, 'n-loop-gt'], 'SUBSTACK': [2, 'n-inc']})
    block('n-out', 'data_addtolist', {'ITEM': var('seen')},
          {'LIST': ['output', 'output']})
    chain(['n-set-i', 'n-set-acc', 'n-set-woke', 'n-set-seen',
           'n-loop', 'n-out'])
    block('n-main', 'event_whenflagclicked', top=True, x=0, y=0)
    blocks['n-main']['next'] = 'n-set-i'

    block('n-watch-gt', 'operator_gt', {'OPERAND1': var('i'), 'OPERAND2': num(4)})
    block('n-wait', 'control_wait_until', {'CONDITION': [2, 'n-watch-gt']})
    block('n-wake', 'data_changevariableby', {'VALUE': num(1)},
          {'VARIABLE': ['woke', 'woke']})
    chain(['n-wait', 'n-wake'])
    block('n-watcher', 'event_whenflagclicked', top=True, x=0, y=80)
    blocks['n-watcher']['next'] = 'n-wait'

    stage = dict(isStage=True, name='Stage',
                 variables={'i': ['i', 0], 'acc': ['acc', 0],
                            'woke': ['woke', 0], 'seen': ['seen', 0]},
                 lists={'output': ['output', []]}, broadcasts={}, blocks=blocks,
                 comments={}, costumes=[], sounds=[], currentCostume=0,
                 volume=100, tempo=60, videoTransparency=50,
                 videoState='on', textToSpeechLanguage=None)
    return dict(targets=[stage], monitors=[], extensions=[], meta={})


def run(binary, project, burst, check_basic=True, jit_off=True):
    env = dict(os.environ)
    if burst:
        env.pop('XYO_FAST_NUMERIC_LOOP_BURST', None)
        env.pop('XYO_SOLO_LOOP_BURST', None)
        env['XYO_JIT_MEGA_REPEAT_BURST'] = '1'
    else:
        env['XYO_FAST_NUMERIC_LOOP_BURST'] = '0'
        env['XYO_SOLO_LOOP_BURST'] = '0'
    command = [str(binary), 'run', str(project)]
    if jit_off:
        command.append('--jit=off')
    command += ['--print-list', 'output', '--fps', '30', '--list-limit', '200000']
    result = subprocess.run(
        command,
        env=env, text=True, capture_output=True, timeout=30)
    assert result.returncode == 0, (burst, result.stdout, result.stderr)
    lines = [line for line in result.stdout.splitlines() if line != 'DONE']
    if check_basic:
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

    # A waiting thread that reads a disjoint variable may be ignored during
    # the bounded burst, but a waiter watching a written variable must still
    # wake at the same intermediate scheduler turn. In the dependent case the
    # correct order is always woke-before-done; incorrect batching would let
    # the whole counted loop finish before the waiter first runs.
    cases = [
        ('independent', False, False),
        ('dependent', True, False),
        ('ready', False, True),
    ]
    numeric_project = args.out / 'fast-numeric-wait-numeric-continuation.sb3'
    with zipfile.ZipFile(numeric_project, 'w', zipfile.ZIP_DEFLATED) as archive:
        archive.writestr('project.json', json.dumps(
            build_numeric_wait_project(), separators=(',', ':')))
    numeric_baseline = run(binary, numeric_project, 0, False, False)
    numeric_burst = run(binary, numeric_project, 64, False, False)
    assert numeric_baseline and numeric_baseline[0] in ('0', '1'), numeric_baseline
    assert numeric_burst == numeric_baseline, (numeric_baseline, numeric_burst)

    for name, dependent, ready in cases:
        wait_project = args.out / f'fast-numeric-wait-{name}.sb3'
        with zipfile.ZipFile(wait_project, 'w', zipfile.ZIP_DEFLATED) as archive:
            archive.writestr('project.json', json.dumps(
                build_wait_project(dependent, ready), separators=(',', ':')))
        wait_baseline = run(binary, wait_project, 0, False)
        wait_burst = run(binary, wait_project, 64, False)
        assert wait_burst == wait_baseline, (name, wait_baseline, wait_burst)
        if dependent or ready:
            assert wait_baseline[:2] == ['woke', 'done'], (name, wait_baseline)
    interleave_project = args.out / 'fast-numeric-broadcast-interleave.sb3'
    with zipfile.ZipFile(interleave_project, 'w', zipfile.ZIP_DEFLATED) as archive:
        archive.writestr('project.json', json.dumps(
            build_broadcast_interleave_project(), separators=(',', ':')))
    interleave_baseline = run(binary, interleave_project, 0, False)
    interleave_burst = run(binary, interleave_project, 64, False)
    assert interleave_burst == interleave_baseline, (
        interleave_baseline, interleave_burst)
    assert interleave_baseline == ['1', '2', '3', '4', '5', '6', 'done'], interleave_baseline

    print(f'fast numeric loop: {len(burst)}/{len(baseline)} exact')


if __name__ == '__main__':
    main()
