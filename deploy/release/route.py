#!/usr/bin/env python3
"""Add an isolated candidate route; promote/rollback only an exact accepted build."""
from __future__ import annotations

import argparse
import datetime as dt
import hashlib
import json
import os
from pathlib import Path
import re
import stat
import subprocess
import tempfile
import urllib.request
from urllib.parse import urlsplit

ARTIFACT_KEYS = ('source_tree_sha256', 'native_sha256', 'web_wasm_sha256')
PREFIX_RE = re.compile(r'/releases/v0\.6\.[A-Za-z0-9][A-Za-z0-9.-]{0,100}/')
PROXY = '''        proxy_http_version 1.1;
        proxy_set_header Host $host;
        proxy_set_header X-Real-IP $remote_addr;
        proxy_set_header X-Forwarded-For $proxy_add_x_forwarded_for;
        proxy_set_header Upgrade $http_upgrade;
        proxy_set_header Connection "upgrade";
        proxy_read_timeout 3600s;
        proxy_buffering off;
'''


def bounded_json(path: Path) -> dict:
    if path.is_symlink() or not path.is_file() or path.stat().st_size > 2_000_000:
        raise ValueError(f'Expected a bounded regular JSON file: {path.name}')
    value = json.loads(path.read_text())
    if not isinstance(value, dict):
        raise ValueError(f'Expected an object in {path.name}')
    return value


def block_end(text: str, opening: int) -> int:
    """Locate a balanced nginx block without counting quoted/comment braces."""
    depth, quote, comment, escape = 0, None, False, False
    for position in range(opening, len(text)):
        char = text[position]
        if comment:
            if char == '\n':
                comment = False
            continue
        if escape:
            escape = False
            continue
        if char == '\\':
            escape = True
            continue
        if quote:
            if char == quote:
                quote = None
            continue
        if char in ('"', "'"):
            quote = char
        elif char == '#':
            comment = True
        elif char == '{':
            depth += 1
        elif char == '}':
            depth -= 1
            if depth == 0:
                return position + 1
    raise ValueError('Unbalanced nginx block')


def root_block(text: str) -> tuple[re.Match, int]:
    roots = list(re.finditer(r'(?m)^[ \t]*location[ \t]+/[ \t]*\{', text))
    if len(roots) != 1:
        raise ValueError('Expected one unambiguous root location')
    match = roots[0]
    return match, block_end(text, match.end() - 1)


def block_port(text: str) -> int:
    matches = list(re.finditer(r'proxy_pass\s+http://127\.0\.0\.1:(\d+)/?\s*;', text))
    if len(matches) != 1:
        raise ValueError('Expected one loopback upstream in the location')
    value = int(matches[0].group(1))
    if not 1024 <= value <= 65535:
        raise ValueError('Invalid loopback upstream port')
    return value


def validate_receipt(meta: dict, receipt: dict, baseline_project: str) -> None:
    release = meta.get('release', '')
    prefix = meta.get('client_prefix', '')
    if not isinstance(prefix, str) or not PREFIX_RE.fullmatch(prefix) or prefix != f'/releases/{release}/':
        raise ValueError('Invalid candidate prefix')
    if meta.get('release_profile') != 'full-f4' or meta.get('f4_enabled') is not True or meta.get('f4_runtime_verified') is not True:
        raise ValueError('Candidate F4 runtime has not been verified')
    if receipt.get('release') != release or receipt.get('result') != 'installed' or receipt.get('activation_gates_passed') is not True:
        raise ValueError('Candidate is not an installed validated release')
    if receipt.get('baseline_project') != baseline_project:
        raise ValueError('Baseline project does not match the installation receipt')
    if receipt.get('root_promoted') is not False:
        raise ValueError('Unexpected installation receipt root state')
    for key in ARTIFACT_KEYS:
        if not isinstance(meta.get(key), str) or not re.fullmatch('[0-9a-f]{64}', meta[key]) or receipt.get(key) != meta[key]:
            raise ValueError('Installation receipt does not match artifact/source hashes')
    for key in ('port', 'baseline_port'):
        if type(receipt.get(key)) is not int or not 1024 <= receipt[key] <= 65535:
            raise ValueError('Installation receipt has no explicit valid ports')
    if receipt['port'] == receipt['baseline_port']:
        raise ValueError('Candidate and baseline ports must differ')


def validate_acceptance(acceptance: dict, meta: dict, receipt: dict) -> None:
    verify = ('result', 'release', *ARTIFACT_KEYS)
    expected = {'result': 'passed', 'release': meta['release'], **{key: meta[key] for key in ARTIFACT_KEYS}}
    if any(acceptance.get(key) != expected[key] for key in verify):
        raise ValueError('Promotion requires acceptance of these exact source/artifacts')
    origin = receipt.get('public_origin', '')
    parsed = urlsplit(origin)
    if parsed.scheme != 'https' or not parsed.hostname or parsed.path not in {'', '/'} or parsed.username or parsed.password or parsed.query or parsed.fragment:
        raise ValueError('Installation receipt lacks its HTTPS public origin')
    if acceptance.get('root') != origin.rstrip('/') + meta['client_prefix']:
        raise ValueError('Promotion requires acceptance of this exact candidate URL')
    if not isinstance(acceptance.get('human_reviewer'), str) or not acceptance['human_reviewer'].strip():
        raise ValueError('Promotion requires an identified human reviewer')


def transform(text: str, action: str, meta: dict, receipt: dict, acceptance: dict | None = None) -> str:
    if action not in {'stage', 'promote', 'rollback'}:
        raise ValueError('Unknown routing action')
    prefix, release = meta['client_prefix'], meta['release']
    if not PREFIX_RE.fullmatch(prefix) or prefix != f'/releases/{release}/':
        raise ValueError('Invalid candidate prefix')
    match, end = root_block(text)
    current = block_port(text[match.start():end])
    baseline, candidate = receipt['baseline_port'], receipt['port']
    if action == 'stage':
        if current != baseline:
            raise ValueError('Public root no longer matches the protected baseline')
        locations = list(re.finditer(r'(?m)^[ \t]*location[ \t]+\^~[ \t]+' + re.escape(prefix) + r'[ \t]*\{', text))
        if locations:
            if len(locations) != 1:
                raise ValueError('Candidate prefix is ambiguous')
            location = locations[0]
            existing = text[location.start():block_end(text, location.end() - 1)]
            if block_port(existing) != candidate:
                raise ValueError('Candidate prefix already targets another upstream')
            return text
        if re.search(r'(?m)^\s*location\s+(?:=\s+)?' + re.escape(prefix) + r'(?:\s|\{)', text):
            raise ValueError('Candidate prefix conflicts with an existing location')
        addition = (f'    # BLACK CANDIDATE {release}\n'
                    f'    location ^~ {prefix} {{\n'
                    f'        proxy_pass http://127.0.0.1:{candidate}/;\n' + PROXY + '    }\n\n')
        return text[:match.start()] + addition + text[match.start():]
    if action == 'promote':
        if acceptance is None:
            raise ValueError('Promotion acceptance is required')
        validate_acceptance(acceptance, meta, receipt)
        expected, target = baseline, candidate
    else:
        expected, target = candidate, baseline
    if current == target:
        return text
    if current != expected:
        raise ValueError('Root changed since staging; refusing to overwrite another release')
    block = text[match.start():end]
    updated, count = re.subn(r'(proxy_pass\s+http://127\.0\.0\.1:)\d+(/?\s*;)',
                            lambda m: m.group(1) + str(target) + m.group(2), block)
    if count != 1:
        raise ValueError('Ambiguous root upstream')
    return text[:match.start()] + updated + text[end:]


def healthcheck(port: int) -> None:
    # No redirects: a redirect is not proof that the candidate itself is healthy.
    class NoRedirect(urllib.request.HTTPRedirectHandler):
        def redirect_request(self, req, fp, code, msg, headers, newurl):
            return None
    with urllib.request.build_opener(NoRedirect).open(f'http://127.0.0.1:{port}/healthz', timeout=5) as response:
        if response.status != 204:
            raise ValueError('Candidate web is not healthy')


def atomic_replace(path: Path, content: str, info) -> None:
    name = None
    try:
        with tempfile.NamedTemporaryFile('w', dir=path.parent, delete=False) as stream:
            name = Path(stream.name)
            stream.write(content)
            stream.flush()
            os.fsync(stream.fileno())
        os.chmod(name, stat.S_IMODE(info.st_mode))
        os.chown(name, info.st_uid, info.st_gid)
        os.replace(name, path)
    finally:
        if name:
            name.unlink(missing_ok=True)


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('action', choices=['stage', 'promote', 'rollback'])
    parser.add_argument('--release-dir', required=True, type=Path)
    parser.add_argument('--baseline-project', required=True)
    parser.add_argument('--nginx-file', type=Path, default=Path('/etc/nginx/sites-available/black-web'))
    parser.add_argument('--dry-run', action='store_true')
    args = parser.parse_args(argv)
    if os.geteuid() != 0:
        parser.error('must run as root')
    try:
        root = args.release_dir.resolve()
        meta = bounded_json(root / 'release.json')
        if root != Path('/opt/black-releases') / meta.get('release', ''):
            raise ValueError('Unexpected release directory')
        receipt = bounded_json(root / 'staging.json')
        validate_receipt(meta, receipt, args.baseline_project)
        config = args.nginx_file
        if config.is_symlink() or not config.is_file():
            raise ValueError('Expected a regular nginx site file')
        before, info = config.read_text(), config.stat()
        acceptance = bounded_json(root / 'evidence/acceptance.json') if args.action == 'promote' else None
        after = transform(before, args.action, meta, receipt, acceptance)
        result = {'action': args.action, 'release': meta['release'], 'changed': before != after,
                  'candidate_port': receipt['port'], 'baseline_port': receipt['baseline_port'],
                  'root_promoted': args.action == 'promote',
                  'sha256': hashlib.sha256(after.encode()).hexdigest()}
        if args.dry_run:
            print(json.dumps({**result, 'dry_run': True}, indent=2))
            return 0
        if args.action != 'rollback':
            healthcheck(receipt['port'])
        if after != before:
            archive = root / 'route-history'
            if archive.is_symlink():
                raise ValueError('Route history cannot be a symlink')
            archive.mkdir(exist_ok=True)
            stamp = dt.datetime.now(dt.timezone.utc).strftime('%Y%m%dT%H%M%S.%fZ')
            (archive / (stamp + '-before.conf')).write_text(before)
            atomic_replace(config, after, info)
            try:
                subprocess.run(['nginx', '-t'], check=True)
                subprocess.run(['systemctl', 'reload', 'nginx'], check=True)
            except BaseException:
                atomic_replace(config, before, info)
                subprocess.run(['nginx', '-t'], check=True)
                subprocess.run(['systemctl', 'reload', 'nginx'], check=True)
                raise
        print(json.dumps(result, indent=2))
        return 0
    except (ValueError, OSError, subprocess.CalledProcessError) as exc:
        if isinstance(exc, subprocess.CalledProcessError):
            parser.exit(1, f'Routing failed: subprocess exit {exc.returncode}; original config restored\n')
        parser.exit(1, f'Routing failed: {exc}\n')


if __name__ == '__main__':
    raise SystemExit(main())
