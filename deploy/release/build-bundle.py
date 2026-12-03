#!/usr/bin/env python3
"""Create an immutable parallel web/native release (v0.5 / v0.6).

Retail ISO/XBE files and secret .env files are NEVER included in a bundle.
"""
import argparse
import gzip
import hashlib
import json
import re
import shutil
import subprocess
from pathlib import Path

RELEASE_ID_RE = re.compile(r'v0\.[56]\.[a-zA-Z0-9.-]+')
SOURCE_ROOTS = ('src', 'web', 'deploy', 'server', 'supabase', 'sdk', 'config', 'tools', 'tests', 'CMakeLists.txt')
FORBIDDEN_SUFFIXES = {'.iso', '.xbe', '.env'}


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open('rb') as f:
        for chunk in iter(lambda: f.read(1 << 20), b''):
            h.update(chunk)
    return h.hexdigest()


def source_identity(root: Path) -> dict:
    commit = subprocess.check_output(['git', 'rev-parse', 'HEAD'], cwd=root, text=True).strip()
    branch = subprocess.check_output(['git', 'rev-parse', '--abbrev-ref', 'HEAD'], cwd=root, text=True).strip()
    porcelain = subprocess.check_output(
        ['git', 'status', '--porcelain=v1', '-uall'], cwd=root, text=True
    )
    dirty_lines = [line for line in porcelain.splitlines() if line.strip()]
    h = hashlib.sha256()
    h.update(f'HEAD:{commit}\n'.encode())
    for line in sorted(dirty_lines):
        rel = line[3:].split(' -> ')[-1].strip().strip('"')
        top = rel.split('/', 1)[0]
        if top not in SOURCE_ROOTS:
            continue
        p = root / rel
        if p.suffix.lower() in FORBIDDEN_SUFFIXES or '__pycache__' in p.parts:
            continue
        if p.is_file():
            h.update(f'{line[:2]} {rel} {sha256_file(p)}\n'.encode())
        else:
            h.update(f'{line[:2]} {rel} <missing>\n'.encode())
    return {
        'commit': commit,
        'branch': branch,
        'dirty': bool(dirty_lines),
        'source_tree_sha256': h.hexdigest(),
    }


def rewrite_client_index(index: Path, prefix: str) -> str:
    text = index.read_text()
    text = re.sub(
        r'name="black-disc"\s+content="/?disc/Black\.iso"',
        f'name="black-disc" content="{prefix}disc/Black.iso"',
        text,
    )
    text = re.sub(
        r'name="black-bridge"\s+content="/?black"',
        f'name="black-bridge" content="{prefix}black"',
        text,
    )
    if f'content="{prefix}disc/Black.iso"' not in text or f'content="{prefix}black"' not in text:
        raise SystemExit(f'failed to rewrite black-disc/black-bridge meta tags in {index}')
    index.write_text(text)
    index.with_suffix('.html.gz').write_bytes(gzip.compress(text.encode(), 9, mtime=0))
    return sha256_file(index)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--native', required=True, type=Path)
    p.add_argument('--web', required=True, type=Path)
    p.add_argument('--release-id', required=True)
    p.add_argument('--output', required=True, type=Path)
    p.add_argument('--native-build-manifest', type=Path,
                   help='build attestation bound to this native binary; absent means dev hooks are unverified')
    p.add_argument('--maps', default='veblensk',
                   help='comma-separated TDM map list for default staging server.toml (default: veblensk)')
    p.add_argument('--health-regeneration', action='store_true',
                   help='enable optional TDM health regeneration in staging server.toml (default: false)')
    p.add_argument('--f4-runtime-verified', action='store_true',
                   help='attest that the full F4 runtime test suite passed on this exact source tree (default: false)')
    a = p.parse_args()

    root = Path(__file__).resolve().parents[2]
    if not RELEASE_ID_RE.fullmatch(a.release_id):
        p.error('invalid release id (expected v0.5.* or v0.6.*)')
    if a.output.exists():
        p.error('output already exists: releases must be immutable')
    if not a.native.is_file() or not (a.web / 'index.html').is_file():
        p.error('missing native binary or web bundle')
    native_build = None
    if a.native_build_manifest:
        native_build = json.loads(a.native_build_manifest.read_text())
        if native_build.get('binary_sha256') != sha256_file(a.native):
            p.error('native build manifest does not match the binary')
        if native_build.get('dev_hooks') is not False:
            p.error('native build manifest must attest dev_hooks=false')
        for key in ('source_tree_sha256', 'builder_image_id', 'max_required_glibc'):
            if not isinstance(native_build.get(key), str) or not native_build[key]:
                p.error(f'native build manifest missing {key}')

    maps = [m.strip().lower() for m in a.maps.split(',') if m.strip()]
    allowed_maps = {'veblensk', 'cemetery'}
    if not maps or any(m not in allowed_maps for m in maps):
        p.error(f'invalid --maps: expected subset of {sorted(allowed_maps)}')

    release = a.output
    release.mkdir(parents=True)
    prefix = '/releases/' + a.release_id + '/'
    minor = '0.6' if a.release_id.startswith('v0.6.') else '0.5'

    shutil.copytree(a.web, release / 'out/web-dist')
    web_index_sha = rewrite_client_index(release / 'out/web-dist/index.html', prefix)

    ignore = shutil.ignore_patterns('.env', '*.env', '__pycache__', '*.pyc')
    for folder in ['deploy/web', 'deploy/release']:
        shutil.copytree(root / folder, release / folder, ignore=ignore)

    discord_included = False
    discord_src = root / 'deploy/discord-notify'
    if discord_src.is_dir():
        shutil.copytree(discord_src, release / 'deploy/discord-notify', ignore=ignore)
        discord_included = True

    (release / 'server').mkdir()
    shutil.copy2(root / 'server/web_bridge.py', release / 'server/web_bridge.py')  # Dockerfile.bridge context
    shutil.copy2(root / 'server/control_runtime.py', release / 'server/control_runtime.py')
    shutil.copy2(root / 'server/query.py', release / 'server/query.py')
    shutil.copytree(root / 'server/control_plane', release / 'server/control_plane', ignore=ignore)
    shutil.copytree(root / 'server/admin_ui', release / 'out/web-dist/admin', ignore=ignore)
    shutil.copytree(root / 'supabase', release / 'supabase', ignore=ignore)
    shutil.copytree(
        root / 'server',
        release / 'native/server',
        ignore=shutil.ignore_patterns('.env', '*.env', 'logs', '*.pid', 'server.toml', 'bans.txt', '__pycache__', '*.pyc'),
    )
    binary = release / 'native/out/build/release/BLACK'
    binary.parent.mkdir(parents=True)
    shutil.copy2(a.native, binary)

    for folder in ['anim', 'pvp_audio', 'levels']:
        source = root / 'assets' / folder
        if source.exists():
            shutil.copytree(source, release / 'native/assets' / folder)
    (release / 'native/config/tdm').mkdir(parents=True)
    shutil.copy2(root / 'config/tdm/voice_catalog.csv', release / 'native/config/tdm/voice_catalog.csv')

    # Preserve upstream licenses in every release bundle.
    licenses_dir = release / 'LICENSES'
    licenses_dir.mkdir(parents=True)
    for src_lic, dst_name in [
        (root / 'src/game/seamless/LICENSE', 'black-seamless-coop-MIT.txt'),
        (root / 'sdk/LICENSE', 'sdk-LICENSE.txt'),
    ]:
        if src_lic.is_file():
            shutil.copy2(src_lic, licenses_dir / dst_name)

    maps_toml = ', '.join(json.dumps(m) for m in maps)
    regen_toml = 'true' if a.health_regeneration else 'false'
    (release / 'deploy/release/server.toml').write_text(
        f'name = "BLACK {minor} staging"\n'
        f'max_players = 7\n'
        f'maps = [{maps_toml}]\n'
        f'frag_limit = 50\n'
        f'time_limit = 10\n'
        f'grenades = 1\n'
        f'health_regeneration = {regen_toml}\n'
        f'bans_file = "/state/bans.txt"\n'
        f'motd = ["BLACK {minor} | F10 menu | TAB scoreboard | B armory | F6 rematch"]\n'
    )

    # Hard guard: never ship retail media or secret .env files.
    for item in release.rglob('*'):
        if item.is_file() and (item.suffix.lower() in FORBIDDEN_SUFFIXES or item.name == '.env'):
            shutil.rmtree(release)
            raise SystemExit(f'refusing to package forbidden file: {item.relative_to(release)}')

    src_id = source_identity(root)
    music_manifest = release / 'out/web-dist/assets/audio/music/index.json'
    manifest = {
        'schema_version': 2,
        'release': a.release_id,
        'commit': src_id['commit'],
        'branch': src_id['branch'],
        'dirty': src_id['dirty'],
        'source_tree_sha256': src_id['source_tree_sha256'],
        'client_prefix': prefix,
        'protocol_version': 4,
        'coop_protocol_version': 19,
        'native_dev_hooks': native_build['dev_hooks'] if native_build else None,
        'native_build': native_build,
        'release_profile': 'full-f4' if minor == '0.6' else 'legacy',
        'f4_enabled': minor == '0.6',
        'f4_runtime_verified': bool(a.f4_runtime_verified) if minor == '0.6' else False,
        'native_sha256': sha256_file(binary),
        'web_wasm_sha256': sha256_file(release / 'out/web-dist/black-boot-probe.wasm'),
        'web_index_sha256': web_index_sha,
        'music_manifest_sha256': sha256_file(music_manifest) if music_manifest.is_file() else None,
        'discord_notify_included': discord_included,
        'retail_files_included': False,
        'secrets_included': False,
    }
    (release / 'release.json').write_text(json.dumps(manifest, indent=2) + '\n')

    # Docker copies modes as-is; the container user (10002) must read every file.
    for path in [release, *release.rglob('*')]:
        if not path.is_symlink():
            path.chmod(0o755 if path.is_dir() or path.stat().st_mode & 0o100 else 0o644)

    lines = []
    for file in sorted(release.rglob('*')):
        if file.is_file():
            lines.append(sha256_file(file) + '  ' + file.relative_to(release).as_posix())
    (release / 'SHA256SUMS').write_text('\n'.join(lines) + '\n')
    print(release)


if __name__ == '__main__':
    main()
