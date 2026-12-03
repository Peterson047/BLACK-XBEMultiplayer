#!/usr/bin/env python3
"""Install an explicitly identified, validated full-F4 candidate in isolation.

This program never edits nginx or promotes the public root. Credentials are read
from a root-only file outside the bundle and passed in the Compose environment;
they are never copied into the release directory or printed in the plan/receipt.
"""
from __future__ import annotations

import argparse
import datetime as dt
import hashlib
import ipaddress
import json
import os
from pathlib import Path
import re
import shlex
import shutil
import socket
import stat
import subprocess
import uuid
from urllib.parse import urlsplit

RELEASE_RE = re.compile(r'v0\.6\.[A-Za-z0-9][A-Za-z0-9.-]{0,100}')
PROJECT_RE = re.compile(r'[a-z0-9][a-z0-9_-]{0,100}')
HASH_RE = re.compile(r'[0-9a-f]{64}')
PUBLIC_KEYS = {'BLACK_PUBLIC_ORIGIN', 'BLACK_DISC_ACCESS', 'BLACK_DISC_ALLOW', 'BLACK_TRUSTED_PROXY'}
SECRET_KEYS = ('BLACK_JWT_SECRET', 'BLACK_ADMIN_JWT_SECRET', 'BLACK_BRIDGE_TICKET_SECRET',
               'BLACK_DATA_ENCRYPTION_KEY', 'BLACK_CONTROL_AGENT_SECRET',
               'BLACK_SERVER_SERVICE_SECRET', 'BLACK_COOP_SERVER_SERVICE_SECRET')
IDENTITY_KEYS = ('BLACK_SERVER_ID', 'BLACK_SERVER_INSTANCE_ID',
                 'BLACK_COOP_SERVER_ID', 'BLACK_COOP_SERVER_INSTANCE_ID')
ARTIFACT_KEYS = ('source_tree_sha256', 'native_sha256', 'web_wasm_sha256')


def sha256(path: Path) -> str:
    value = hashlib.sha256()
    with path.open('rb') as stream:
        for block in iter(lambda: stream.read(1 << 20), b''):
            value.update(block)
    return value.hexdigest()


def read_json(path: Path) -> dict:
    if path.is_symlink() or not path.is_file() or path.stat().st_size > 2_000_000:
        raise ValueError(f'Expected a bounded regular JSON file: {path.name}')
    value = json.loads(path.read_text())
    if not isinstance(value, dict):
        raise ValueError(f'Expected an object in {path.name}')
    return value


def verify_checksums(root: Path) -> None:
    checksums = root / 'SHA256SUMS'
    if checksums.is_symlink():
        raise ValueError('SHA256SUMS cannot be a symlink')
    seen = set()
    for line in checksums.read_text().splitlines():
        match = re.fullmatch(r'([0-9a-f]{64})  (.+)', line)
        if not match:
            raise ValueError('Malformed checksum inventory')
        digest, relative = match.groups()
        item = Path(relative)
        if item.is_absolute() or '..' in item.parts or relative in seen:
            raise ValueError('Unsafe or duplicate checksum path')
        seen.add(relative)
        target = root / item
        if target.is_symlink() or not target.is_file() or not target.resolve().is_relative_to(root.resolve()):
            raise ValueError('Checksum path is not a release file')
        if sha256(target) != digest:
            raise ValueError(f'Checksum mismatch: {relative}')
    required = {'release.json', 'native/out/build/release/BLACK', 'out/web-dist/black-boot-probe.wasm',
                'deploy/release/compose.yaml', 'deploy/release/stage.py', 'deploy/release/route.py'}
    if not required <= seen:
        raise ValueError('Checksum inventory omits required candidate files')


def verify_bound_receipt(receipt: dict, meta: dict) -> None:
    if receipt.get('result') != 'passed' or receipt.get('release') != meta['release']:
        raise ValueError('Receipt does not accept this exact release')
    if any(receipt.get(key) != meta.get(key) for key in ARTIFACT_KEYS):
        raise ValueError('Receipt artifact/source hashes do not match this release')


def validate_release(root: Path, *, require_gates: bool = True) -> tuple[dict, list[str]]:
    meta = read_json(root / 'release.json')
    release = meta.get('release', '')
    if not isinstance(release, str) or not RELEASE_RE.fullmatch(release):
        raise ValueError('Expected a v0.6 release ID')
    if meta.get('client_prefix') != f'/releases/{release}/':
        raise ValueError('Release prefix does not match its ID')
    if meta.get('release_profile') != 'full-f4' or meta.get('f4_enabled') is not True:
        raise ValueError('Only the explicitly requested full-f4 profile is supported')
    if any(not isinstance(meta.get(key), str) or not HASH_RE.fullmatch(meta[key]) for key in ARTIFACT_KEYS):
        raise ValueError('Release lacks complete artifact/source identities')
    attestation = meta.get('native_build')
    if meta.get('native_dev_hooks') is not False or not isinstance(attestation, dict) or attestation.get('dev_hooks') is not False:
        raise ValueError('Native dev hooks must be attested OFF')
    if attestation.get('binary_sha256') != meta['native_sha256']:
        raise ValueError('Native attestation does not identify this binary')
    maximum = attestation.get('max_required_glibc', '')
    if not isinstance(maximum, str) or not re.fullmatch(r'\d+\.\d+', maximum) or tuple(map(int, maximum.split('.'))) > (2, 39):
        raise ValueError('Native binary is not attested compatible with Ubuntu 24.04')
    if not isinstance(attestation.get('builder_image_id'), str) or not attestation['builder_image_id']:
        raise ValueError('Native builder image identity is required')
    native = root / 'native/out/build/release/BLACK'
    wasm = root / 'out/web-dist/black-boot-probe.wasm'
    if native.is_symlink() or not native.is_file() or sha256(native) != meta['native_sha256']:
        raise ValueError('Native binary hash mismatch')
    with native.open('rb') as stream:
        if stream.read(4) != b'\x7fELF':
            raise ValueError('Native artifact is not ELF')
    if wasm.is_symlink() or not wasm.is_file() or sha256(wasm) != meta['web_wasm_sha256']:
        raise ValueError('WebAssembly artifact hash mismatch')
    verify_checksums(root)
    blockers = []
    if meta.get('f4_runtime_verified') is not True:
        blockers.append('release.json has no verified F4 runtime')
    for name in ('integration.json', 'manual-local.json'):
        path = root / 'evidence' / name
        if not path.exists():
            blockers.append(f'missing evidence/{name}')
            continue
        receipt = read_json(path)
        verify_bound_receipt(receipt, meta)
        if name == 'integration.json' and receipt.get('f4_runtime_verified') is not True:
            raise ValueError('Integration receipt does not verify F4')
        if name == 'manual-local.json' and (not isinstance(receipt.get('human_reviewer'), str) or not receipt['human_reviewer'].strip()):
            raise ValueError('Manual validation requires an identified human reviewer')
    if blockers and require_gates:
        raise ValueError('Candidate activation blocked: ' + '; '.join(blockers))
    return meta, blockers


def parse_env(path: Path, *, protected: bool = False) -> dict[str, str]:
    if path.is_symlink() or not path.is_file() or path.stat().st_size > 65536:
        raise ValueError('Environment must be a bounded regular file')
    if protected:
        info = path.stat()
        if stat.S_IMODE(info.st_mode) != 0o600 or info.st_uid != 0 or info.st_nlink != 1:
            raise ValueError('Secrets file must be root-owned, mode 0600, and not hard-linked')
    values = {}
    for raw in path.read_text().splitlines():
        raw = raw.strip()
        if not raw or raw.startswith('#'):
            continue
        if '=' not in raw:
            raise ValueError('Malformed environment assignment')
        key, value = raw.split('=', 1)
        key = key.strip()
        if not re.fullmatch(r'[A-Z][A-Z0-9_]*', key) or key in values:
            raise ValueError('Invalid or duplicate environment key')
        words = shlex.split(value, comments=True)
        if len(words) > 1:
            # Historical release.env uses JSON double quoting for CIDR lists.
            raise ValueError(f'Environment value must be quoted: {key}')
        values[key] = words[0] if words else ''
    return values


def validate_secrets(values: dict) -> None:
    database = values.get('BLACK_DATABASE_URL') or values.get('DATABASE_URL', '')
    if urlsplit(database).scheme not in {'postgres', 'postgresql'}:
        raise ValueError('A PostgreSQL DATABASE_URL is required')
    if any(not isinstance(values.get(key), str) or len(values[key].encode()) < 32 for key in SECRET_KEYS):
        raise ValueError('Explicit independent production signing, service and encryption keys are required')
    if len({values[key] for key in SECRET_KEYS}) != len(SECRET_KEYS):
        raise ValueError('Production keys must be independent')
    for key in IDENTITY_KEYS:
        value = values.get(key, '')
        if not value:
            raise ValueError(f'Missing {key}')
        if key.endswith('INSTANCE_ID'):
            uuid.UUID(value)
        elif not re.fullmatch(r'[a-z0-9][a-z0-9._-]{1,63}', value):
            raise ValueError(f'Invalid {key}')
    if values['BLACK_SERVER_ID'] == values['BLACK_COOP_SERVER_ID'] or values['BLACK_SERVER_INSTANCE_ID'] == values['BLACK_COOP_SERVER_INSTANCE_ID']:
        raise ValueError('TDM and co-op must have distinct identities')


def snapshot_containers(containers: list[dict]) -> dict:
    return {item['Id']: {'name': item['Name'].lstrip('/'), 'image': item['Image'],
                         'running': item['State']['Running'],
                         'paused': item['State'].get('Paused', False),
                         'service': item['Config']['Labels'].get('com.docker.compose.service', '')}
            for item in containers}


def inspect_project(project: str) -> list[dict]:
    if not PROJECT_RE.fullmatch(project):
        raise ValueError('Invalid baseline project')
    ids = subprocess.check_output(['docker', 'ps', '-aq', '--filter', f'label=com.docker.compose.project={project}'], text=True).split()
    if not ids:
        raise ValueError('Baseline Compose project was not found')
    return json.loads(subprocess.check_output(['docker', 'inspect', *ids], text=True))


def baseline_details(containers: list[dict]) -> dict:
    services = {}
    for item in containers:
        service = item['Config']['Labels'].get('com.docker.compose.service')
        if service in services:
            raise ValueError('Ambiguous baseline service replicas')
        services[service] = item
        if not item['State'].get('Running') or item['State'].get('Paused') or item['State'].get('Health', {}).get('Status') == 'unhealthy':
            raise ValueError('All baseline containers must remain running and healthy')
    if not {'native', 'bridge', 'web'} <= services.keys():
        raise ValueError('Baseline must contain native, bridge and web')
    ports = services['web'].get('NetworkSettings', {}).get('Ports', {}).get('8080/tcp') or []
    if len(ports) != 1 or ports[0]['HostIp'] != '127.0.0.1':
        raise ValueError('Baseline web must have a single explicit loopback binding')
    mounted = {item['Destination']: item for item in services['native'].get('Mounts', [])}
    media = {}
    for key, target in [('BLACK_ISO_PATH', '/app/native/assets/Black.iso'), ('BLACK_XBE_PATH', '/app/native/assets/default.xbe')]:
        mount = mounted.get(target)
        if not mount or mount.get('RW') is not False or mount.get('Type') != 'bind' or not Path(mount['Source']).is_absolute():
            raise ValueError('Baseline retail media must be read-only file mounts')
        media[key] = mount['Source']
    env = {}
    for value in services['web']['Config'].get('Env', []):
        key, _, val = value.partition('=')
        if key in PUBLIC_KEYS:
            env[key] = val
    state = mounted.get('/state', {}).get('Source')
    return {'port': int(ports[0]['HostPort']), 'media': media, 'environment': env, 'state': state}


def candidate_project(meta: dict) -> str:
    # Source identity, not HEAD, separates candidates built from dirty worktrees.
    short_release = re.sub(r'[^a-z0-9]+', '-', meta['release'].lower()).strip('-')[:52]
    return f'black-{short_release}-{meta["source_tree_sha256"][:12]}'


def build_environment(meta: dict, baseline: dict, secrets: dict, port: int, state: Path) -> dict:
    validate_secrets(secrets)
    if not 1024 <= port <= 65535 or port == baseline['port']:
        raise ValueError('Candidate needs a different explicit unprivileged port')
    values = dict(baseline['environment'])
    values.update({key: value for key, value in secrets.items() if key in (*SECRET_KEYS, *IDENTITY_KEYS, *PUBLIC_KEYS)})
    origin = secrets.get('BLACK_PUBLIC_ORIGIN') or values.get('BLACK_PUBLIC_ORIGIN', '')
    parsed = urlsplit(origin)
    if parsed.scheme != 'https' or not parsed.hostname or parsed.username or parsed.password or parsed.path not in {'', '/'} or parsed.query or parsed.fragment:
        raise ValueError('Explicit HTTPS public origin is required')
    origin = origin.rstrip('/')
    if values.get('BLACK_DISC_ACCESS', 'private') not in {'private', 'off'}:
        raise ValueError('Public ISO distribution cannot be inherited by staging')
    values.setdefault('BLACK_DISC_ACCESS', 'private')
    values.setdefault('BLACK_DISC_ALLOW', '')
    for network in values['BLACK_DISC_ALLOW'].split():
        ipaddress.ip_network(network, strict=False)
    values.setdefault('BLACK_TRUSTED_PROXY', '127.0.0.1/32')
    ipaddress.ip_network(values['BLACK_TRUSTED_PROXY'], strict=False)
    values.update(baseline['media'])
    values.update(BLACK_COMPOSE_PROJECT=candidate_project(meta), BLACK_NATIVE_IMAGE='black-native:' + meta['release'],
                  BLACK_WEB_IMAGE='black-web:' + meta['release'], BLACK_BRIDGE_IMAGE='black-web-bridge:' + meta['release'],
                  BLACK_CONTROL_PLANE_IMAGE='black-api:' + meta['release'], BLACK_WEB_PORT=str(port),
                  BLACK_STATE_PATH=str(state), BLACK_PUBLIC_ORIGIN=origin,
                  BLACK_PUBLIC_URL=origin + meta['client_prefix'], BLACK_ISO_GID=str(Path(values['BLACK_ISO_PATH']).stat().st_gid),
                  BLACK_DATABASE_URL=secrets.get('BLACK_DATABASE_URL') or secrets['DATABASE_URL'])
    return values


def assert_baseline_unchanged(before: dict, after: dict) -> None:
    if before != after:
        raise RuntimeError('Baseline container identity, image or running state changed; candidate is not promoted')


def atomic_json(path: Path, value: dict) -> None:
    temporary = path.with_name('.' + path.name + '.tmp')
    with temporary.open('x') as stream:
        json.dump(value, stream, indent=2)
        stream.write('\n')
        stream.flush()
        os.fsync(stream.fileno())
    os.chmod(temporary, 0o644)
    os.replace(temporary, path)


def prepare_state(state: Path, root: Path, meta: dict, baseline: dict) -> None:
    marker = {'release': meta['release'], 'source_tree_sha256': meta['source_tree_sha256']}
    if state.exists():
        if state.is_symlink() or read_json(state / 'candidate-state.json') != marker:
            raise ValueError('Existing candidate state has a different identity')
    else:
        state.mkdir(mode=0o750)
        atomic_json(state / 'candidate-state.json', marker)
    os.chown(state, 10002, 10003)
    os.chmod(state, 0o750)
    for name in ('logs', 'hdd', 'config', 'control', 'gateway-events'):
        folder = state / name
        if folder.is_symlink():
            raise ValueError('Candidate state directories cannot be symlinks')
        folder.mkdir(exist_ok=True)
        os.chown(folder, 10001 if name == 'gateway-events' else 10002, 10003)
        os.chmod(folder, 0o2770 if name in {'config', 'control', 'gateway-events'} else 0o750)
    config = state / 'config/server.toml'
    if not config.exists():
        shutil.copyfile(root / 'deploy/release/server.toml', config)
    if config.is_symlink():
        raise ValueError('Candidate config cannot be a symlink')
    os.chown(config, 10002, 10003)
    os.chmod(config, 0o660)
    bans = state / 'bans.txt'
    if not bans.exists():
        previous = Path(baseline['state']) / 'bans.txt' if baseline.get('state') else None
        if previous and previous.is_file():
            shutil.copyfile(previous, bans)
        else:
            bans.touch()
    if bans.is_symlink():
        raise ValueError('Candidate bans cannot be a symlink')
    os.chown(bans, 10002, 10003)
    os.chmod(bans, 0o640)


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--release-dir', required=True, type=Path)
    parser.add_argument('--baseline-project', required=True)
    parser.add_argument('--port', required=True, type=int)
    parser.add_argument('--secrets-file', required=True, type=Path)
    parser.add_argument('--dry-run', action='store_true')
    args = parser.parse_args(argv)
    if os.geteuid() != 0:
        parser.error('must run as root; secrets and state are root-managed')
    root = args.release_dir.resolve()
    try:
        meta, blockers = validate_release(root, require_gates=not args.dry_run)
        if root != Path('/opt/black-releases') / meta['release']:
            raise ValueError('Unexpected release directory')
        secret_path = args.secrets_file.resolve()
        if secret_path.is_relative_to(root):
            raise ValueError('Credentials must stay outside the immutable release bundle')
        # Inspect original path as well; resolve() must not hide a symlink.
        secrets = parse_env(args.secrets_file, protected=True)
        containers = inspect_project(args.baseline_project)
        before = snapshot_containers(containers)
        baseline = baseline_details(containers)
        state = Path('/opt/black-state') / meta['release']
        values = build_environment(meta, baseline, secrets, args.port, state)
        if values['BLACK_COMPOSE_PROJECT'] == args.baseline_project:
            raise ValueError('Candidate cannot reuse baseline project')
        existing = subprocess.check_output(['docker', 'ps', '-aq', '--filter', f'label=com.docker.compose.project={values["BLACK_COMPOSE_PROJECT"]}'], text=True).split()
        if existing:
            raise ValueError('Candidate project already exists; inspect it before resuming')
        with socket.socket() as probe:
            probe.bind(('127.0.0.1', args.port))
        plan = {'release': meta['release'], 'profile': 'full-f4', 'project': values['BLACK_COMPOSE_PROJECT'],
                'port': args.port, 'baseline_project': args.baseline_project,
                'baseline_port': baseline['port'], 'root_promoted': False,
                'activation_gates_passed': not blockers, 'blockers': blockers}
        if args.dry_run:
            print(json.dumps(plan, indent=2))
            return 0
        prepare_state(state, root, meta, baseline)
        environment = dict(os.environ)
        environment.update(values)
        command = ['docker', 'compose', '--project-name', values['BLACK_COMPOSE_PROJECT'],
                   '--env-file', '/dev/null', '-f', str(root / 'deploy/release/compose.yaml')]
        subprocess.run(command + ['config', '--quiet'], cwd=root, env=environment, check=True)
        subprocess.run(command + ['build'], cwd=root, env=environment, check=True)
        # Migrations must already be applied and validated; bootstrap only provisions
        # these release-scoped server identities, never an administrator or schema.
        subprocess.run(command + ['run', '--rm', '--no-deps', '--entrypoint', 'python', 'api',
                                   '-m', 'server.control_plane.bootstrap'], cwd=root, env=environment, check=True)
        subprocess.run(command + ['up', '-d', '--wait', '--wait-timeout', '240'], cwd=root, env=environment, check=True)
        after = snapshot_containers(inspect_project(args.baseline_project))
        assert_baseline_unchanged(before, after)
        new = snapshot_containers(inspect_project(values['BLACK_COMPOSE_PROJECT']))
        receipt = {**plan, **{key: meta[key] for key in ARTIFACT_KEYS},
                   'result': 'installed', 'baseline': before, 'candidate': new,
                   'created_utc': dt.datetime.now(dt.timezone.utc).isoformat()}
        atomic_json(root / 'staging.json', receipt)
        print(json.dumps(receipt, indent=2))
        return 0
    except (ValueError, OSError, subprocess.CalledProcessError) as exc:
        # Never include environment dictionaries, command stdout or credential values.
        if isinstance(exc, subprocess.CalledProcessError):
            parser.exit(1, f'Staging failed: subprocess exit {exc.returncode}; inspect local service logs\n')
        parser.exit(1, f'Staging failed: {exc}\n')


if __name__ == '__main__':
    raise SystemExit(main())
