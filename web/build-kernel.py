"""Compile the actual SDK kernel for a future threaded Wasm host; no game launch."""
import concurrent.futures
import os
from pathlib import Path
import shutil
import subprocess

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
exceptions = os.environ.get('BLACK_WEB_EXCEPTIONS', 'wasm' if target == 'wasm64' else 'js')
if exceptions not in {'js', 'wasm'}:
    raise SystemExit('BLACK_WEB_EXCEPTIONS must be js or wasm; compile and link every archive with the same mode.')
exception_flag = '-fwasm-exceptions' if exceptions == 'wasm' else '-fexceptions'
cache_pages = int(os.environ.get('BLACK_WEB_TRANSLATION_CACHE_PAGES', '16384'))
if cache_pages < 16 or cache_pages > 16384 or cache_pages & (cache_pages - 1):
    raise SystemExit('BLACK_WEB_TRANSLATION_CACHE_PAGES must be a power of two between 16 and 16384.')
memory_profile = os.environ.get('BLACK_WEB_MEMORY_PROFILE', '0')
if memory_profile not in {'0', '1'}:
    raise SystemExit('BLACK_WEB_MEMORY_PROFILE must be 0 or 1.')
memory_flags = [f'-DBLACK_WEB_TRANSLATION_CACHE_PAGES={cache_pages}']
if memory_profile == '1': memory_flags.append('-DBLACK_WEB_MEMORY_PROFILE=1')
out = root / os.environ.get('BLACK_WEB_KERNEL_OUT', 'out/web64-kernel')
out.mkdir(parents=True, exist_ok=True)
compiler = shutil.which(os.environ.get('EMXX', 'em++'))
if not compiler:
    raise SystemExit('Activate Emscripten or set EMXX.')
units = sorted((root / 'sdk/runtime/kernel').glob('*.cpp'))
units += [root / 'sdk/runtime/core/log.cpp', root / 'src/web/address_space.cpp']


def compile_unit(unit):
    obj = out / (unit.stem + '.o')
    with (out / (unit.stem + '.log')).open('w') as log:
        result = subprocess.run([compiler, '-sMEMORY64=1', '-std=c++20', opt_flag, *simd_flags, *target_flags, *memory_flags, exception_flag, '-pthread',
                                 '-DBLACK_WEB_MEMORY=1', '-I' + str(root / 'sdk/runtime'),
                                 '-I' + str(root / 'src/web'), '-c', str(unit), '-o', str(obj)],
                                stdout=log, stderr=subprocess.STDOUT)
    if result.returncode:
        raise RuntimeError(f'{unit.name}: see {out / (unit.stem + ".log")}')
    return obj


workers = int(os.environ.get('BLACK_BUILD_WORKERS', str(min(8, os.cpu_count() or 4))))
with concurrent.futures.ThreadPoolExecutor(max_workers=workers) as pool:
    objects = list(pool.map(compile_unit, units))
archiver = os.environ.get('EMAR', str(Path(compiler).parent / 'emar'))
subprocess.run([archiver, 'rcs', str(out / 'libblack-kernel.a'), *map(str, objects)], check=True)
print(f'Kernel: {len(objects)} real translation units compiled; host/game imports still unresolved.')
