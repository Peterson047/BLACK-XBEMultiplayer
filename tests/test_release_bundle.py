#!/usr/bin/env python3
"""Tests for deploy/release/build-bundle.py (v0.6 release packaging, provenance, checksums & safety)."""
import gzip
import hashlib
import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SCRIPT = ROOT / 'deploy/release/build-bundle.py'


class ReleaseBundleTest(unittest.TestCase):
    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix='black-v06-rel-test-'))
        self.native = self.tmp / 'BLACK'
        self.native.write_bytes(b'\x7fELFdummy-native-binary')
        self.native.chmod(0o755)
        self.web = self.tmp / 'web-dist'
        self.web.mkdir()
        (self.web / 'index.html').write_text((ROOT / 'web/index.html').read_text())
        (self.web / 'black-boot-probe.wasm').write_bytes(b'\x00asm\x01\x00\x00\x00dummy')
        music_dir = self.web / 'assets/audio/music'
        music_dir.mkdir(parents=True)
        (music_dir / 'index.json').write_text(json.dumps({'attribution': 'Music by DavidKBD', 'tracks': [], 'loops': []}))

    def tearDown(self):
        import shutil
        shutil.rmtree(self.tmp, ignore_errors=True)

    def run_builder(self, *args):
        return subprocess.run(
            [sys.executable, str(SCRIPT), *args],
            cwd=ROOT,
            text=True,
            capture_output=True,
        )

    def test_v06_bundle_manifest_rewrite_discord_and_checksums(self):
        out = self.tmp / 'release-v06'
        res = self.run_builder(
            '--native', str(self.native),
            '--web', str(self.web),
            '--release-id', 'v0.6.0-rc.1-test',
            '--output', str(out),
        )
        self.assertEqual(res.returncode, 0, res.stderr)

        manifest = json.loads((out / 'release.json').read_text())
        self.assertEqual(manifest['schema_version'], 2)
        self.assertEqual(manifest['release'], 'v0.6.0-rc.1-test')
        self.assertEqual(manifest['client_prefix'], '/releases/v0.6.0-rc.1-test/')
        self.assertEqual(manifest['protocol_version'], 4)
        self.assertEqual(manifest['coop_protocol_version'], 19)
        self.assertEqual(len(manifest['source_tree_sha256']), 64)
        self.assertTrue(manifest['discord_notify_included'])
        self.assertFalse(manifest['retail_files_included'])
        self.assertFalse(manifest['secrets_included'])
        self.assertIsNotNone(manifest['music_manifest_sha256'])

        # Both index.html and index.html.gz must carry the rewritten release prefix.
        html = (out / 'out/web-dist/index.html').read_text()
        gz_html = gzip.decompress((out / 'out/web-dist/index.html.gz').read_bytes()).decode()
        self.assertEqual(html, gz_html)
        self.assertIn('name="black-disc" content="/releases/v0.6.0-rc.1-test/disc/Black.iso"', html)
        self.assertIn('name="black-bridge" content="/releases/v0.6.0-rc.1-test/black"', html)
        self.assertIn('Online 0.6 · WebGPU', html)

        # Staging server.toml defaults to 0.6 and health_regeneration = false.
        toml = (out / 'deploy/release/server.toml').read_text()
        self.assertIn('BLACK 0.6 staging', toml)
        self.assertIn('health_regeneration = false', toml)
        self.assertIn('maps = ["veblensk"]', toml)

        # Discord notifier and MIT license are bundled; no secrets or retail files exist.
        self.assertTrue((out / 'deploy/discord-notify/black_discord_notify.py').is_file())
        self.assertTrue((out / 'LICENSES/black-seamless-coop-MIT.txt').is_file())
        for item in out.rglob('*'):
            if item.is_file():
                self.assertNotIn(item.suffix.lower(), {'.iso', '.xbe', '.env'}, str(item))
                self.assertNotEqual(item.name, '.env', str(item))

        # SHA256SUMS validates cleanly.
        chk = subprocess.run(['sha256sum', '--quiet', '-c', 'SHA256SUMS'], cwd=out, capture_output=True, text=True)
        self.assertEqual(chk.returncode, 0, chk.stderr)

        # Output is immutable: re-running to same destination fails cleanly.
        dup = self.run_builder(
            '--native', str(self.native),
            '--web', str(self.web),
            '--release-id', 'v0.6.0-rc.1-test',
            '--output', str(out),
        )
        self.assertNotEqual(dup.returncode, 0)

    def test_rejects_invalid_release_id_and_forbidden_retail_files(self):
        bad_id = self.run_builder(
            '--native', str(self.native),
            '--web', str(self.web),
            '--release-id', 'v1.0.0-bad',
            '--output', str(self.tmp / 'bad-id'),
        )
        self.assertNotEqual(bad_id.returncode, 0)

        (self.web / 'leak.env').write_text('BLACK_DISCORD_WEBHOOK=secret')
        bad_secret = self.run_builder(
            '--native', str(self.native),
            '--web', str(self.web),
            '--release-id', 'v0.6.0-rc.1-secret',
            '--output', str(self.tmp / 'bad-secret'),
        )
        self.assertNotEqual(bad_secret.returncode, 0)
        self.assertFalse((self.tmp / 'bad-secret').exists())

    def test_native_attestation_is_bound_to_binary(self):
        attestation = self.tmp / 'native-build.json'
        data = {
            'binary_sha256': '0' * 64,
            'dev_hooks': False,
            'source_tree_sha256': '1' * 64,
            'builder_image_id': 'sha256:test-builder',
            'max_required_glibc': '2.39',
        }
        attestation.write_text(json.dumps(data))
        out = self.tmp / 'attested-release'
        args = ('--native', str(self.native), '--web', str(self.web),
                '--release-id', 'v0.6.0-rc.2-test', '--output', str(out),
                '--native-build-manifest', str(attestation))
        result = self.run_builder(*args)
        self.assertNotEqual(result.returncode, 0)
        self.assertFalse(out.exists())
        data['binary_sha256'] = hashlib.sha256(self.native.read_bytes()).hexdigest()
        data['dev_hooks'] = True
        attestation.write_text(json.dumps(data))
        self.assertNotEqual(self.run_builder(*args).returncode, 0)
        self.assertFalse(out.exists())
        data['dev_hooks'] = False
        attestation.write_text(json.dumps(data))
        self.assertEqual(self.run_builder(*args).returncode, 0)
        manifest = json.loads((out / 'release.json').read_text())
        self.assertIs(manifest['native_dev_hooks'], False)
        self.assertEqual(manifest['native_build'], data)


if __name__ == '__main__':
    unittest.main()
