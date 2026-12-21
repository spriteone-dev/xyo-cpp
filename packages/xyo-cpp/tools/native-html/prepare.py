#!/usr/bin/env python3
"""Build the browser runtime used by `xyo html`.

The runtime uses the LLVM-free native backend; its Emscripten build lowers
xyo-dialect IR directly to WebAssembly.  The output directory contains
browser.js, browser.wasm, player.js, index.html and runtime.json.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import zlib

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
WEB_AOT = HERE.parent / 'web-aot'


def sha256(path):
    h = hashlib.sha256()
    with path.open('rb') as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b''):
            h.update(chunk)
    return h.hexdigest()


def prepare(output, build_root, jobs=4):
    output, build_root = Path(output).resolve(), Path(build_root).resolve()
    if output.exists():
        raise ValueError('runtime output must be a new directory')
    if not os.environ.get('EMSDK'):
        raise ValueError('enable emsdk before running prepare.py')
    folder = build_root / 'browser'
    subprocess.run(
        [
            'emcmake', 'cmake', '-S', str(ROOT), '-B', str(folder), '-G', 'Ninja',
            '-DCMAKE_BUILD_TYPE=Release', '-DCMAKE_EXE_LINKER_FLAGS=',
            '-DCMAKE_TOOLCHAIN_FILE=' + str(ROOT / 'cmake/emscripten.cmake'),
            '-DXYO_JIT_BACKEND=native', '-DXYO_BUILD_TESTS=OFF',
            '-DXYO_SDL2=ON', '-DXYO_REQUIRE_SDL2=ON',
            '-DXYO_WASM_ASYNCIFY=ON', '-DXYO_WASM_BROWSER=ON',
        ],
        check=True,
    )
    subprocess.run(['cmake', '--build', str(folder), '-j', str(jobs)], check=True)
    output.mkdir(parents=True)
    for source, name in (('xyo.js', 'browser.js'), ('xyo.wasm', 'browser.wasm')):
        shutil.copyfile(folder / source, output / name)
    player = b'\n'.join(
        (WEB_AOT / name).read_bytes() for name in ('sha256.js', 'svg.js')
    ) + b'\n' + (HERE / 'player.js').read_bytes()
    (output / 'player.js').write_bytes(player)
    shutil.copyfile(HERE / 'index.html', output / 'index.html')
    manifest = {
        'version': 1,
        'backend': 'native-wasm',
        'files': {
            name: sha256(output / name)
            for name in ('browser.js', 'browser.wasm', 'player.js', 'index.html')
        },
    }
    (output / 'runtime.json').write_text(json.dumps(manifest, indent=2) + '\n')


def write_embed(output, embed):
    """Write the compact asset directory embedded by the xyo CLI build."""
    output, embed = Path(output).resolve(), Path(embed).resolve()
    embed.mkdir(parents=True, exist_ok=True)
    for name in ('browser.js', 'player.js', 'index.html'):
        shutil.copyfile(output / name, embed / name)
    wasm = (output / 'browser.wasm').read_bytes()
    (embed / 'browser.wasm.z').write_bytes(zlib.compress(wasm, 9))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output', required=True, type=Path)
    parser.add_argument('--build-root', type=Path, default=ROOT / '.xyo-native-html')
    parser.add_argument('-j', type=int, choices=range(1, 17), default=4)
    parser.add_argument(
        '--embed-output',
        type=Path,
        help='also write the compact embedded-runtime assets (runtime/native-html)',
    )
    args = parser.parse_args()
    prepare(args.output, args.build_root, args.j)
    if args.embed_output:
        write_embed(args.output, args.embed_output)
