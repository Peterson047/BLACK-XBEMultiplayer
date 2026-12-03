"""Prepare the pinned Emdawn port with typed null pointers for Memory64 imports.

Keep the upstream package and its licenses intact. Never patch generated runtime
JS or the SDK cache: a clean build must apply the same source correction.
"""
from pathlib import Path
import hashlib
import shutil
import subprocess

SOURCE_SHA256 = 'cfc007694e531b6faf6213770ed7199872f6dfbda0f07c26820de011bf180975'


def prepare(compiler, root):
    # Resolves/downloads the official SDK-pinned port even on a fresh machine.
    subprocess.run([compiler, '--use-port=emdawnwebgpu', '-sMEMORY64=1',
                    '-pthread', '-E', '-x', 'c++', '-'], input=b'',
                   stdout=subprocess.DEVNULL, check=True)
    cache = Path(subprocess.check_output(
        [str(Path(compiler).parent / 'em-config'), 'CACHE'], text=True).strip())
    package = cache / 'ports/emdawnwebgpu/emdawnwebgpu_pkg'
    relative = Path('webgpu/src/library_webgpu.js')
    original = (package / relative).read_text()
    if hashlib.sha256(original.encode()).hexdigest() != SOURCE_SHA256:
        raise RuntimeError('Emdawn source differs from the validated pinned release; review Memory64 imports before upgrading.')
    # One generator produces import helpers; two helpers are handwritten.
    # Use the existing upstream NULLPTR generator, preserving wasm32 support.
    generated = 'importJs${object}: (obj, parentPtr = 0)'
    direct = 'parentPtr = 0)'
    if original.count(generated) != 1 or original.count(direct) != 3:
        raise RuntimeError('Unexpected Emdawn pointer import declarations')
    patched = original.replace(generated, 'importJs${object}: (obj, parentPtr = ${gpu.NULLPTR})')
    patched = patched.replace(direct, 'parentPtr = {{{ gpu.NULLPTR }}})')
    output = root / 'out/web-tools/emdawnwebgpu-memory64'
    shutil.copytree(package, output, dirs_exist_ok=True)
    (output / relative).write_text(patched)
    return output / 'emdawnwebgpu.port.py'
