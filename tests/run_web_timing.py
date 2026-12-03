#!/usr/bin/env python3
"""Exercise web timing against real locally recompiled BLACK timer bodies.

Native: python3 tests/run_web_timing.py --sanitize
Wasm64: EM_CONFIG=... EMXX=... NODE=... python3 tests/run_web_timing.py --wasm

The generated sources must already exist. This test does not extract the ISO
or add guest code to the repository. Extracted guest bodies live only in a temporary
directory and are removed after the compiler/test completes.
"""
import argparse
import os
from pathlib import Path
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parent.parent
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--generated', type=Path, default=root / 'out/web-game/generated')
parser.add_argument('--wasm', action='store_true')
parser.add_argument('--sanitize', action='store_true')
args = parser.parse_args()
if args.wasm and args.sanitize:
    parser.error('--sanitize is native only')
generated = args.generated.resolve()
if not (generated / 'x86_recomp_shared.h').exists():
    parser.error('Missing local generated headers; generate the recomp before testing.')

wanted = {'000BE380': None, '000BE3F0': None}
for source in sorted(generated.glob('x86_recomp.*.cpp')):
    text = source.read_text()
    for name in wanted:
        if wanted[name] is not None:
            continue
        # Keep the real emitted body verbatim. A changed emitter format must
        # be reviewed instead of silently substituting a synthetic timer.
        match = re.search(r'(?m)^X86_FUNC\(__imp__sub_' + name
                          + r'\) \{\n.*?^\}\n(?=X86_WEAK_FUNC\(sub_' + name
                          + r', __imp__sub_' + name + r'\))', text, re.S)
        if match:
            wanted[name] = match.group()
    if all(wanted.values()):
        break
if not all(wanted.values()):
    parser.error('Real timer bodies were not found in the local generated sources.')

with tempfile.TemporaryDirectory(prefix='black-web-timing-') as scratch:
    scratch = Path(scratch)
    original = scratch / 'original.cpp'
    original.write_text('#include "x86_recomp_shared.h"\n' + wanted['000BE380']
                        + '\nX86_WEAK_FUNC(sub_000BE380, __imp__sub_000BE380)\n'
                        + wanted['000BE3F0'])
    output = scratch / ('timing.mjs' if args.wasm else 'timing')
    compiler = os.environ.get('EMXX', 'em++') if args.wasm else os.environ.get('CXX', 'c++')
    flags = ['-std=c++20', '-O2', '-fexceptions', '-pthread', '-DBLACK_WEB_MEMORY=1',
             '-ffunction-sections', '-fdata-sections', '-Wl,--gc-sections']
    if args.wasm:
        flags += ['-sMEMORY64=1', '-sENVIRONMENT=node', '-sEXIT_RUNTIME=1',
                  '-sALLOW_MEMORY_GROWTH=1', '-sMAXIMUM_MEMORY=8589934592']
    elif args.sanitize:
        flags += ['-g', '-fsanitize=address,undefined']
    for include in [root / 'src', root / 'src/web', root / 'sdk/runtime', generated]:
        flags += ['-I' + str(include)]
    subprocess.run([compiler, *flags, str(root / 'tests/test_web_timing.cpp'),
                    str(original), str(root / 'src/web/address_space.cpp'),
                    '-o', str(output)], check=True)
    if args.wasm:
        # Emscripten's ES module exports a factory; running the file alone does
        # not run main. Invoke the factory explicitly and propagate failures.
        loader = scratch / 'run.mjs'
        loader.write_text('import run from "./timing.mjs";\nawait run();\n')
        subprocess.run([os.environ.get('NODE', 'node'), str(loader)], check=True)
    else:
        env = dict(os.environ)
        env.setdefault('ASAN_OPTIONS', 'detect_leaks=0')
        subprocess.run([str(output)], check=True, env=env)
