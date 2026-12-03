#!/usr/bin/env python3
"""deploy/discord-notify: log lines -> BLACK 0.6 Discord embeds, batching, results and throttles."""
import os
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), '..', 'deploy', 'discord-notify'))
from black_discord_notify import (  # noqa: E402
    COLOR_ALLY,
    COLOR_DANGER,
    COLOR_GOLD,
    Notifier,
    clean_name,
    valid_webhook_url,
)

SITE = 'https://example.com/'


def joined(name, rejoin=False):
    return f'[I] NetworkManager: Client 2 ({name}) joined from 203.0.113.7:51000{" (rejoin)" if rejoin else ""}'


def match_end(match_id, reason, winner, a, b):
    return (
        f'[I] pvp: match side=host id={match_id} phase=3 reason={reason} '
        f'winner={winner} score={a},{b} ready=2 grenades=1 remaining=0'
    )


class Clock:
    def __init__(self):
        self.now = 1000.0

    def __call__(self):
        return self.now


class NotifierTest(unittest.TestCase):
    def setUp(self):
        self.clock, self.out = Clock(), []
        self.n = Notifier(
            self.out.append,
            SITE,
            clock=self.clock,
            now_iso=lambda: '2026-11-23T19:00:00Z',
            player_seconds=600,
            batch_seconds=60,
            coop_seconds=600,
            hourly=20,
        )

    def advance(self, seconds):
        self.clock.now += seconds
        self.n.tick()

    def embed(self, idx=0):
        payload = self.out[idx]
        self.assertEqual(payload['allowed_mentions'], {'parse': []})
        self.assertEqual(payload['username'], 'BLACK Online')
        self.assertEqual(len(payload['embeds']), 1)
        return payload['embeds'][0]

    def test_single_join_after_batch_window(self):
        self.n.line('native', '[I] console: map=1 (Veblensk City Street)')
        self.n.line('native', joined('Fulano'))
        self.assertEqual(self.out, [])
        self.advance(60)
        self.assertEqual(len(self.out), 1)
        emb = self.embed(0)
        self.assertEqual(emb['color'], COLOR_GOLD)
        self.assertEqual(emb['title'], '🎯 Operator Deployed')
        self.assertIn('**Fulano** entered **Team Deathmatch**', emb['description'])
        self.assertIn(SITE, emb['description'])
        self.assertNotIn('203.0.113.7', str(emb))
        self.assertEqual(emb['fields'][0]['value'], '`Veblensk City Street`')

    def test_joins_in_window_are_one_message_and_track_map_rotation(self):
        self.n.line('native', '[I] coop: map change to 2 (Naszran Cemetery) native_level=5')
        for name in ('A', 'B', 'C'):
            self.n.line('native', joined(name))
            self.clock.now += 10
        self.advance(60)
        self.assertEqual(len(self.out), 1)
        emb = self.embed(0)
        self.assertEqual(emb['title'], '🎯 Operators Deployed')
        self.assertIn('**A**, **B** and **C** entered **Team Deathmatch**', emb['description'])
        self.assertEqual(emb['fields'][0]['value'], '`Naszran Cemetery`')

    def test_many_joins_summarised(self):
        for name in 'ABCDEF':
            self.n.line('native', joined(name))
        self.advance(60)
        self.assertIn('**A**, **B**, **C**, **D** and 2 more entered', self.embed(0)['description'])

    def test_rejoin_and_other_lines_ignored(self):
        self.n.line('native', joined('Fulano', rejoin=True))
        self.n.line('native', 'NetworkManager: Client 2 timed out')
        self.n.line('bridge', joined('Fulano'))  # wrong source
        self.advance(120)
        self.assertEqual(self.out, [])

    def test_same_player_once_per_window(self):
        self.n.line('native', joined('Fulano'))
        self.advance(60)
        self.n.line('native', joined('fulano'))  # same name, other case
        self.advance(300)
        self.assertEqual(len(self.out), 1)
        self.advance(300)
        self.n.line('native', joined('Fulano'))
        self.advance(60)
        self.assertEqual(len(self.out), 2)

    def test_coop_embed_posts_code_and_is_throttled(self):
        self.n.coop_seconds = 60
        self.n.line('bridge', 'coop: room ABC234 created (black-coop-19-abc)')
        self.assertEqual(len(self.out), 1)
        emb = self.embed(0)
        self.assertEqual(emb['color'], COLOR_ALLY)
        self.assertEqual(emb['title'], '🤝 Campaign Co-op Room Open')
        self.assertEqual(emb['fields'][0]['value'], '**`ABC234`**')
        self.n.line('bridge', 'coop: room XYZ987 created (black-coop-19-abc)')  # within 60 s
        self.n.line('bridge', 'coop: room ABC234 peer 2 joined')
        self.assertEqual(len(self.out), 1)
        self.clock.now += 60
        self.n.line('bridge', 'coop: room QQQ222 created (black-coop-19-abc)')
        self.assertEqual(len(self.out), 2)
        self.assertEqual(self.embed(1)['fields'][0]['value'], '**`QQQ222`**')

    def test_match_results_outcomes_dedup_and_skip_abandoned(self):
        self.n.line('native', match_end(1, 3, 0, 5, 2))   # abandoned -> skipped
        self.n.line('native', match_end(2, 2, 0, 0, 0))   # empty 0-0 -> skipped
        self.assertEqual(self.out, [])

        self.n.line('native', match_end(3, 1, 1, 50, 38))  # Black Ops win
        self.n.line('native', match_end(3, 1, 1, 50, 38))  # duplicate match id -> skipped
        self.n.line('native', match_end(4, 2, 2, 31, 40))  # Seventh Wave win
        self.n.line('native', match_end(5, 2, 0, 25, 25))  # Draw
        self.assertEqual(len(self.out), 3)

        e0 = self.embed(0)
        self.assertEqual(e0['color'], COLOR_ALLY)
        self.assertEqual(e0['title'], '🏆 Black Ops Victory')
        self.assertIn('`50`  —  `38`', e0['description'])
        self.assertEqual(e0['fields'][1]['value'], '`Frag Limit Reached`')

        e1 = self.embed(1)
        self.assertEqual(e1['color'], COLOR_DANGER)
        self.assertEqual(e1['title'], '🏆 Seventh Wave Victory')
        self.assertEqual(e1['fields'][1]['value'], '`Time Expired`')

        e2 = self.embed(2)
        self.assertEqual(e2['color'], COLOR_GOLD)
        self.assertEqual(e2['title'], '⚖️ Match Ended in a Draw')

    def test_hourly_cap(self):
        self.n.hourly = 2
        for _ in range(3):
            self.n.line('bridge', 'coop: room ABC234 created (x)')
            self.clock.now += 601
        self.assertEqual(len(self.out), 2)
        self.clock.now += 3600
        self.n.line('bridge', 'coop: room ABC234 created (x)')
        self.assertEqual(len(self.out), 3)

    def test_name_sanitised(self):
        self.assertEqual(clean_name('@everyone'), '@\u200beveryone')
        self.assertEqual(clean_name('**x**_y'), r'\*\*x\*\*\_y')
        self.assertEqual(clean_name('a\x07b'), 'ab')
        self.assertEqual(clean_name(''), 'Someone')
        self.assertEqual(len(clean_name('x' * 100)), 24)

    def test_v06_coop_tag_and_webhook_ssrf_guard(self):
        self.n.line('bridge', 'coop: room Z9K4M2 created (v0.6.0-rc1)')
        self.assertEqual(len(self.out), 1)
        self.assertEqual(self.embed(0)['fields'][0]['value'], '**`Z9K4M2`**')
        self.assertTrue(valid_webhook_url('https://discord.com/api/webhooks/123456789012345678/AbCdEfGhIjKlMnOpQrStUvWxYz012345'))
        self.assertTrue(valid_webhook_url('https://canary.discord.com/api/webhooks/123456789012345678/AbCdEfGhIjKlMnOpQrStUvWxYz012345'))
        for bad in (
            '',
            'http://discord.com/api/webhooks/123456789012345678/AbCdEfGhIjKlMnOpQrStUvWxYz012345',
            'https://127.0.0.1/api/webhooks/123456789012345678/AbCdEfGhIjKlMnOpQrStUvWxYz012345',
            'https://169.254.169.254/latest/meta-data/',
            'https://discord.com@evil.example/api/webhooks/123456789012345678/AbCdEfGhIjKlMnOpQrStUvWxYz012345',
            'https://discord.com/api/webhooks/123456789012345678/short',
        ):
            self.assertFalse(valid_webhook_url(bad), bad)

    def test_no_real_env_secret_in_repo_folder(self):
        notify_dir = os.path.join(os.path.dirname(__file__), '..', 'deploy', 'discord-notify')
        for entry in os.listdir(notify_dir):
            self.assertFalse(entry.endswith('.env'), f'unexpected secret env file: {entry}')


if __name__ == '__main__':
    unittest.main()
