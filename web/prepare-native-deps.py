#!/usr/bin/env python3
"""Prepare the same pinned source dependencies as sdk/cmake/XbeRecomp.cmake."""
from pathlib import Path
import subprocess

root = Path(__file__).resolve().parent.parent
deps = root / 'out/web-tools/native-deps'
sources = [
    ('imgui-src', 'https://github.com/ocornut/imgui.git', 'v1.91.0',
     '8199457a7d9e453f8d3d9cadc14683fb54a858b5'),
    ('tomlplusplus-src', 'https://github.com/marzer/tomlplusplus.git', 'v3.4.0',
     '30172438cee64926dc41fdd9c11fb3ba5b2ba9de'),
]

for name, repository, tag, commit in sources:
    directory = deps / name
    if not directory.exists():
        deps.mkdir(parents=True, exist_ok=True)
        subprocess.run(['git', 'clone', '--depth', '1', '--branch', tag,
                        repository, str(directory)], check=True)
    actual = subprocess.check_output(['git', '-C', str(directory), 'rev-parse', 'HEAD'], text=True).strip()
    if actual != commit:
        raise SystemExit(f'{name}: expected {commit}, found {actual}; existing checkout was preserved.')
    dirty = subprocess.check_output(['git', '-C', str(directory), 'status', '--porcelain',
                                     '--untracked-files=no'], text=True).strip()
    if dirty:
        raise SystemExit(f'{name}: tracked files were modified; existing checkout was preserved.')
    print(f'{name}: {tag} / {commit}')
