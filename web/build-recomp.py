"""Compile locally generated BLACK functions to a Wasm archive (not a linked game)."""
import concurrent.futures
import os
from pathlib import Path
import shutil
import subprocess
import sys

root = Path(__file__).resolve().parent.parent
optimization = os.environ.get('BLACK_WEB_OPT', '2')
if optimization not in {'0', '1', '2', '3'}:
    raise SystemExit('BLACK_WEB_OPT must be 0, 1, 2 or 3; fast-math is not enabled.')
opt_flag = '-O' + optimization
simd = os.environ.get('BLACK_WEB_SIMD', '0')
if simd not in {'0', '1'}:
    raise SystemExit('BLACK_WEB_SIMD must be 0 or 1.')
simd_flags = ['-msimd128'] if simd == '1' else []
target = os.environ.get('BLACK_WEB_TARGET', 'legacy')
if target not in {'legacy', 'wasm64'}:
    raise SystemExit('BLACK_WEB_TARGET must be legacy or wasm64.')
target_flags = ['-DBLACK_WASM_TARGET=1', '-I' + str(root / 'src/web')] if target == 'wasm64' else []
exceptions = os.environ.get('BLACK_WEB_EXCEPTIONS', 'js')
if exceptions not in {'js', 'wasm'}:
    raise SystemExit('BLACK_WEB_EXCEPTIONS must be js or wasm; compile and link every archive with the same mode.')
exception_flag = '-fwasm-exceptions' if exceptions == 'wasm' else '-fexceptions'
source = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else root / 'out/web-private/generated'
output = root / os.environ.get('BLACK_WEB_RECOMP_OUT', 'out/web64-recomp')
thread_flags = ['-pthread'] if os.environ.get('BLACK_WEB_THREADS', '1') == '1' else []
compiler = shutil.which(os.environ.get('EMXX', 'em++'))
if not compiler:
    raise SystemExit('Activate Emscripten or set EMXX.')
units = sorted(source.glob('x86_recomp.*.cpp')) + list(source.glob('x86_func_mapping.cpp'))
if not units or not (source / 'x86_recomp_shared.h').exists():
    raise SystemExit('Missing locally generated recomp sources.')
output.mkdir(parents=True, exist_ok=True)


def compile_unit(unit):
    obj = output / (unit.stem + '.o')
    with (output / (unit.stem + '.log')).open('w') as log:
        result = subprocess.run([compiler, '-sMEMORY64=1', '-std=c++20', opt_flag, *simd_flags, *target_flags, exception_flag, '-fno-strict-aliasing',
                                 '-Wno-unused-label', '-Wno-parentheses-equality', '-Wno-unused-variable',
                                 *thread_flags, '-DBLACK_WEB_MEMORY=1', '-I' + str(root / 'sdk/runtime'), '-I' + str(source),
                                 '-c', str(unit), '-o', str(obj)], stdout=log, stderr=subprocess.STDOUT)
    if result.returncode:
        raise RuntimeError(f'{unit.name} failed; see {output / (unit.stem + ".log")}')
    return obj


# Bound memory consumption: generated units are large.
workers = int(os.environ.get('BLACK_BUILD_WORKERS', str(min(8, os.cpu_count() or 4))))
with concurrent.futures.ThreadPoolExecutor(max_workers=workers) as pool:
    futures = [pool.submit(compile_unit, unit) for unit in units]
    objects = []
    for future in concurrent.futures.as_completed(futures):
        objects.append(future.result())
        print(f'Wasm recomp: {len(objects)}/{len(units)}', flush=True)
archiver = os.environ.get('EMAR', str(Path(compiler).parent / 'emar'))
subprocess.run([archiver, 'rcs', str(output / 'libblack-recomp.a'), *map(str, sorted(objects))], check=True)
print('Recompiled functions archived. Kernel/hooks remain unresolved; no game execution claimed.')
