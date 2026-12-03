"""Validate the actual RC Compose graph without starting services or using secrets."""
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import unittest

ROOT = Path(__file__).resolve().parents[1]
COMPOSE = ROOT / 'deploy/release/compose.yaml'


@unittest.skipUnless(shutil.which('docker'), 'Docker Compose CLI unavailable')
class F4ComposeTests(unittest.TestCase):
    def environment(self):
        names = set(re.findall(r'\$\{([A-Z0-9_]+)', COMPOSE.read_text()))
        env = dict(os.environ)
        env.update({key: 'fixture-value-not-a-real-secret-0123456789' for key in names})
        env.update(BLACK_COMPOSE_PROJECT='black-v06-compose-test', BLACK_WEB_PORT='18096',
                   BLACK_ISO_GID='33', BLACK_STATE_PATH='/tmp/black-compose-fixture',
                   BLACK_ISO_PATH='/tmp/fixture.iso', BLACK_XBE_PATH='/tmp/fixture.xbe',
                   BLACK_NATIVE_IMAGE='black-native:fixture', BLACK_WEB_IMAGE='black-web:fixture',
                   BLACK_BRIDGE_IMAGE='black-bridge:fixture', BLACK_CONTROL_PLANE_IMAGE='black-api:fixture',
                   BLACK_DISC_ACCESS='off', BLACK_TRUSTED_PROXY='127.0.0.1/32',
                   BLACK_PUBLIC_ORIGIN='https://game.example',
                   BLACK_PUBLIC_URL='https://game.example/releases/fixture/',
                   BLACK_DATABASE_URL='postgresql://fixture:fixture@database.invalid/fixture',
                   BLACK_SERVER_ID='tdm-fixture', BLACK_COOP_SERVER_ID='coop-fixture')
        return env

    def config(self, env=None):
        return subprocess.run(['docker','compose','--env-file','/dev/null','-f',str(COMPOSE),
                               'config','--format','json'], env=env or self.environment(),
                              text=True,capture_output=True,timeout=15)

    def test_full_stack_and_no_credentials_in_web(self):
        result = self.config()
        self.assertEqual(result.returncode, 0, result.stderr)
        doc = json.loads(result.stdout)
        services = doc['services']
        self.assertEqual(set(services), {'native','bridge','web','api','outbox'})
        bridge = services['bridge']
        self.assertEqual(bridge['environment']['BLACK_BRIDGE_REQUIRE_AUTH'], '1')
        self.assertEqual(set(bridge['networks']), {'front'})
        self.assertTrue(doc['networks']['front']['internal'])
        web_keys = services['web']['environment']
        self.assertFalse(any('SECRET' in key or 'DATABASE' in key or 'TOKEN' in key for key in web_keys))
        self.assertEqual(web_keys['BLACK_CONTROL_PLANE_UPSTREAM'], 'api:8000')
        worker_keys = services['outbox']['environment']
        self.assertFalse(any('JWT' in key or 'CONTROL_AGENT' in key or 'TICKET' in key for key in worker_keys))
        self.assertEqual(worker_keys['BLACK_OUTBOX_SERVER_IDS'], 'tdm-fixture,coop-fixture')
        native = services['native']
        self.assertIn('/state/config/server.toml',native['command'])
        self.assertFalse(any(mount['target'].endswith('server.toml') for mount in native['volumes']))
        self.assertEqual(services['web']['ports'][0]['host_ip'],'127.0.0.1')

    def test_missing_signing_secret_fails_closed(self):
        env = self.environment()
        env.pop('BLACK_JWT_SECRET')
        result = self.config(env)
        self.assertNotEqual(result.returncode,0)
        self.assertIn('BLACK_JWT_SECRET',result.stderr)


if __name__ == '__main__':
    unittest.main()
