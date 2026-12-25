"""Profile fixed SDL frames; optionally compare without pen strokes (not a score)."""
import argparse
import csv
import json
import os
from pathlib import Path
import re
import statistics
import subprocess
import tempfile


def measure(binary, project, frames, skip, timeout):
    with tempfile.TemporaryDirectory() as directory:
        profile = Path(directory) / 'frames.csv'
        env = dict(os.environ, SDL_VIDEODRIVER='offscreen', SDL_AUDIODRIVER='dummy',
                   XYO_JIT_MODE='hotspot', XYO_EXIT_FRAMES=str(frames),
                   XYO_PLAY_PROFILE=str(profile), XYO_JIT_COMPILE_STATS='1', XYO_PENPROF='1')
        for key in ('XYO_PENSKIP', 'XYO_EXIT_ON_DONE', 'XYO_EXIT_ON_STOP'):
            env.pop(key, None)
        if skip:
            env['XYO_PENSKIP'] = '1'
        result = subprocess.run([binary, 'play', project, '--print-list', 'output',
                                 '--list-limit', '200000'], env=env, capture_output=True,
                                timeout=timeout, text=True, errors='replace')
        if result.returncode or not profile.exists():
            raise RuntimeError(f'{project}: exit {result.returncode}\n{result.stderr[-2000:]}')
        with profile.open(newline='') as stream:
            rows = list(csv.DictReader(stream))
        if len(rows) != frames:
            raise RuntimeError(f'{project}: got {len(rows)}/{frames} frames')
        vm = [float(row['vm_ms']) for row in rows]
        summary = {'binary': str(binary), 'project': str(project), 'skip_strokes': skip,
                   'frames': frames, 'vm_ms': round(sum(vm), 2),
                   'median_vm_ms': round(statistics.median(vm), 3),
                   'vm_ge_490ms': sum(v >= 490 for v in vm),
                   'draw_ms': round(sum(float(r['draw_ms']) for r in rows), 2),
                   'peak_rss_kib': max(int(r['rss_kib']) for r in rows),
                   'replay': [line for line in result.stdout.splitlines()
                              if re.match(r'^\d+ \| [\d.]+ \| ', line)],
                   'diagnostics': [line for line in result.stderr.splitlines()
                                   if line.startswith(('PENPROF ', '[jit-compile] sync '))]}
        print(json.dumps(summary, ensure_ascii=False), flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('binary', type=Path)
    parser.add_argument('projects', type=Path, nargs='+')
    parser.add_argument('--frames', type=int, default=150)
    parser.add_argument('--timeout', type=float, default=90)
    parser.add_argument('--compare-pen', action='store_true')
    args = parser.parse_args()
    if args.frames < 1 or args.timeout <= 0:
        parser.error('frames and timeout must be positive')
    for project in args.projects:
        for skip in ([False, True] if args.compare_pen else [False]):
            measure(args.binary.resolve(), project.resolve(), args.frames, skip, args.timeout)


if __name__ == '__main__':
    main()
