#!/usr/bin/env python3
"""Stage a pinned official compiler archive in ignored build output, never in Git.
Download source: https://github.com/shader-slang/slang/releases/download/v2026.21/slang-2026.21-wasm.zip
Usage: python3 web/prepare-shader-compiler.py /path/slang-2026.21-wasm.zip
"""
import hashlib
from pathlib import Path
import sys
import zipfile
EXPECTED = 'b5498f22b40e4c7880048d4a6e179547feface0b711137ff6d43048f685637df'
if len(sys.argv) != 2:
    raise SystemExit(__doc__)
archive = Path(sys.argv[1])
if hashlib.sha256(archive.read_bytes()).hexdigest() != EXPECTED:
    raise SystemExit('Slang archive SHA-256 mismatch; refusing unpinned compiler.')
out = Path(__file__).resolve().parent.parent / 'out/web-tools/slang-2026.21'
with zipfile.ZipFile(archive) as package:
    # Extract only known runtime files and licensing, no arbitrary archive paths.
    for name in package.namelist():
        if name in ('slang-wasm.js', 'slang-wasm.wasm', 'LICENSE', 'LICENSE.txt') or name.startswith(('LICENSES/', 'third-party-notices/')):
            info = package.getinfo(name)
            if info.is_dir():
                continue
            parts = Path(name).parts
            if '..' in parts or Path(name).is_absolute():
                raise SystemExit('Unsafe compiler archive path')
            target = out.joinpath(*parts)
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes(package.read(name))
print(out)
