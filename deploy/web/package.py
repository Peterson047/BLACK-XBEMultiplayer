#!/usr/bin/env python3
"""Assemble the deployable browser bundle (runtime only) from a Wasm64 build.

Usage: python3 deploy/web/package.py out/wasm64-release3 [out/web-dist]

Copies the page, the browser modules, the linked runtime, the shader compiler
and the project's own HUD assets. Never copies an ISO, retail XBE, test
captures or native-host fixtures. Precompresses text/wasm for nginx gzip_static.
"""
import gzip
import shutil
import sys
from pathlib import Path

root = Path(__file__).resolve().parents[2]
web = root / 'web'
build = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else root / 'out/wasm64-release3'
dist = Path(sys.argv[2]).resolve() if len(sys.argv) > 2 else root / 'out/web-dist'

# Build/dev tooling that lives in web/ but must not ship.
DEV_ONLY = {'prepare-recomp.mjs', 'run-boot-probe.mjs', 'runtime-worker.mjs', 'worker-client.mjs', 'webgpu.mjs'}


def need(path):
    if not path.exists():
        raise SystemExit(f'missing: {path}')
    return path


runtime = [need(build / 'black-boot-probe.mjs'), need(build / 'black-boot-probe.wasm')]
slang = need(root / 'out/web-tools/slang-2026.21')
marks = need(build / 'assets/mark/index.json').parent
body = need(root / 'assets/anim/body.bca')

if dist.exists():
    shutil.rmtree(dist)
dist.mkdir(parents=True)
for page in ['index.html', 'style.css']:
    shutil.copy2(web / page, dist / page)
for module in sorted(web.glob('*.mjs')):
    if module.name not in DEV_ONLY:
        shutil.copy2(module, dist / module.name)
for item in runtime:
    shutil.copy2(item, dist / item.name)
shutil.copy2(need(root / 'src/common/europe.patch'), dist / 'europe.patch')
(dist / 'slang').mkdir()
for name in ['slang-wasm.js', 'slang-wasm.wasm']:
    shutil.copy2(need(slang / name), dist / 'slang' / name)
for extra in slang.iterdir():
    if extra.name.upper().startswith('LICENSE'):
        (shutil.copytree if extra.is_dir() else shutil.copy2)(extra, dist / 'slang' / extra.name)
shutil.copytree(marks, dist / 'assets/mark')
(dist / 'assets/anim').mkdir(parents=True)
shutil.copy2(body, dist / 'assets/anim/body.bca')
# The kill announcer and effects (assets/sounds/kill/*.wav), with the list the page reads.
sounds = root / 'assets/sounds/kill'
if sounds.is_dir():
    import json
    (dist / 'assets/sounds/kill').mkdir(parents=True)
    names = sorted(f.name for f in sounds.glob('*.wav'))
    for name in names:
        shutil.copy2(sounds / name, dist / 'assets/sounds/kill' / name)
    (dist / 'assets/sounds/kill/index.json').write_text(json.dumps(names))
# Multiplayer music tracks and mini loops (assets/audio/music/*.ogg), streamed on demand.
music = root / 'assets/audio/music'
if music.is_dir():
    import json
    import re as _re
    (dist / 'assets/audio/music').mkdir(parents=True)
    tracks = []
    loops = []
    for audio_file in sorted(music.glob('*.ogg')):
        shutil.copy2(audio_file, dist / 'assets/audio/music' / audio_file.name)
        stem = audio_file.stem
        if 'mini loop' in stem.lower():
            title = _re.sub(r'^DavidKBD-', '', stem, flags=_re.IGNORECASE).strip()
            loops.append({'file': audio_file.name, 'title': title})
        else:
            title = _re.sub(r'^DavidKBD-\d+\s*-\s*', '', stem, flags=_re.IGNORECASE)
            title = _re.sub(r'\s*\(\d+\)\s*$', '', title).strip()
            tracks.append({'file': audio_file.name, 'title': title})
    (dist / 'assets/audio/music/index.json').write_text(json.dumps({
        'attribution': 'Music by DavidKBD',
        'tracks': tracks,
        'loops': loops,
    }))
(dist / 'config/tdm').mkdir(parents=True)
shutil.copy2(need(root / 'config/tdm/voice_catalog.csv'), dist / 'config/tdm/voice_catalog.csv')

# Every module the page or a worker imports must be present.
import re
for module in dist.glob('*.mjs'):
    for ref in re.findall(r"""(?:from|import\()\s*['"]\./([^'"]+)['"]""", module.read_text(errors='ignore')):
        if not (dist / ref).exists():
            raise SystemExit(f'{module.name} imports missing ./{ref}')

compressed = 0
for item in dist.rglob('*'):
    if item.is_file() and item.suffix in {'.html', '.css', '.mjs', '.js', '.wasm', '.json', '.patch'}:
        data = item.read_bytes()
        packed = gzip.compress(data, 9, mtime=0)
        if len(packed) < len(data) * 0.9:
            item.with_name(item.name + '.gz').write_bytes(packed)
            compressed += 1

size = sum(f.stat().st_size for f in dist.rglob('*') if f.is_file() and not f.name.endswith('.gz'))
print(f'{dist}: {size / 2**20:.1f} MiB, {compressed} precompressed files')
