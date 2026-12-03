#!/usr/bin/env python3
"""DB-01 automated negative & positive PostgreSQL 16 RLS, grants, triggers, and rollback tests.

Spins up an isolated ephemeral postgres:16-alpine Docker container on 127.0.0.1:0:5432,
applies supabase/migrations/0001_f4_core.sql, verifies deny-by-default RLS, column grants,
immutability triggers, user_metadata spoofing immunity, pruning, and down->up migration cycle.
"""
import subprocess
import time
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
UP_SQL = ROOT / 'supabase/migrations/0001_f4_core.sql'
DOWN_SQL = ROOT / 'supabase/rollbacks/0001_f4_core.down.sql'

PLAYER_A = '11111111-1111-4111-8111-111111111111'
PLAYER_B = '22222222-2222-4222-8222-222222222222'
ADMIN_1 = '99999999-9999-4999-8999-999999999999'
INSTANCE_1 = 'aaaaaaaa-aaaa-4aaa-8aaa-aaaaaaaaaaaa'


class PostgresRlsTest(unittest.TestCase):
    cid = None

    @classmethod
    def setUpClass(cls):
        res = subprocess.run(
            [
                'docker', 'run', '-d', '--rm',
                '-e', 'POSTGRES_PASSWORD=ephemeral_test_pw',
                '-e', 'POSTGRES_DB=black_f4_test',
                '-p', '127.0.0.1::5432',
                'postgres:16-alpine',
            ],
            capture_output=True,
            text=True,
            check=True,
        )
        cls.cid = res.stdout.strip()
        for _ in range(60):
            ready = subprocess.run(
                ['docker', 'exec', cls.cid, 'psql', '-h', '127.0.0.1', '-U', 'postgres', '-d', 'black_f4_test', '-c', 'SELECT 1;'],
                capture_output=True,
                text=True,
            )
            if ready.returncode == 0:
                break
            time.sleep(0.25)
        else:
            cls.tearDownClass()
            raise RuntimeError('postgres:16-alpine did not become ready in time')

        cls.psql_file(UP_SQL)

    @classmethod
    def tearDownClass(cls):
        if cls.cid:
            subprocess.run(['docker', 'rm', '-f', cls.cid], capture_output=True)
            cls.cid = None

    @classmethod
    def psql(cls, sql: str, expect_ok: bool = True) -> subprocess.CompletedProcess:
        proc = subprocess.run(
            [
                'docker', 'exec', '-i', cls.cid,
                'psql', '-h', '127.0.0.1', '-U', 'postgres', '-d', 'black_f4_test',
                '-v', 'ON_ERROR_STOP=1', '-Atq',
            ],
            input=sql,
            capture_output=True,
            text=True,
        )
        if expect_ok and proc.returncode != 0:
            raise AssertionError(f'SQL failed ({proc.returncode}): {proc.stderr}\nSQL:\n{sql}')
        if not expect_ok and proc.returncode == 0:
            raise AssertionError(f'Expected SQL to fail but it succeeded!\nOutput: {proc.stdout}\nSQL:\n{sql}')
        return proc

    @classmethod
    def psql_file(cls, path: Path):
        cls.psql(path.read_text(encoding='utf-8'), expect_ok=True)

    def setUp(self):
        self.psql(f"""
            TRUNCATE public.player_preferences, public.player_profiles RESTART IDENTITY CASCADE;
            TRUNCATE black_internal.servers, black_internal.admin_users, black_internal.admin_audit_log,
                     black_internal.event_outbox, black_internal.join_tickets_used,
                     black_internal.token_revocations, black_internal.subject_revocations
                     RESTART IDENTITY CASCADE;
            SET ROLE black_service;

            INSERT INTO public.player_profiles (id, public_id, nickname)
            VALUES
                ('{PLAYER_A}', 'blk_111111111111111111111111', 'Alice'),
                ('{PLAYER_B}', 'blk_222222222222222222222222', 'Bob');

            INSERT INTO public.player_preferences (player_id, mode, schema_version, settings)
            VALUES
                ('{PLAYER_A}', 'tdm', 1, '{{"hud_scale": 1.0}}'::jsonb),
                ('{PLAYER_B}', 'tdm', 1, '{{"hud_scale": 1.2}}'::jsonb);

            INSERT INTO black_internal.servers (server_id, name, mode)
            VALUES ('tdm-br-1', 'BLACK TDM 0.6', 'tdm');

            INSERT INTO black_internal.server_instances
                (instance_id, server_id, server_run_id, mode, map_name, max_players, current_players, status)
            VALUES
                ('{INSTANCE_1}', 'tdm-br-1', '0123456789abcdef0123456789abcdef', 'tdm', 'Veblensk City Street', 7, 2, 'online');

            INSERT INTO black_internal.admin_users (admin_id, handle, password_hash, totp_secret_encrypted)
            VALUES ('{ADMIN_1}', 'root_ops', 'argon2id$v=19$m=65536,t=3,p=4$dummy', 'v1:encrypted_totp');
        """)

    def test_01_anon_denied_everywhere(self):
        for stmt in [
            "SELECT id, nickname FROM public.player_profiles;",
            "SELECT player_id, mode FROM public.player_preferences;",
            "SELECT server_id FROM black_internal.servers;",
            "SELECT audit_id FROM black_internal.admin_audit_log;",
        ]:
            self.psql(f"SET ROLE anon; {stmt}", expect_ok=False)

    def test_02_player_a_isolated_from_player_b_and_user_metadata_ignored(self):
        # Even if player A forges user_metadata.role = "admin", RLS only returns player A's own row.
        out = self.psql(f"""
            BEGIN;
            SET LOCAL ROLE authenticated;
            SET LOCAL request.jwt.claim.sub = '{PLAYER_A}';
            SET LOCAL request.jwt.claims = '{{"sub":"{PLAYER_A}","user_metadata":{{"role":"admin","is_admin":true}}}}';
            SELECT public_id || ':' || nickname FROM public.player_profiles;
            COMMIT;
        """).stdout.strip().splitlines()
        self.assertEqual(out, ['blk_111111111111111111111111:Alice'])

        # Player A trying to update Player B's nickname affects 0 rows; Player B remains untouched.
        self.psql(f"""
            BEGIN;
            SET LOCAL ROLE authenticated;
            SELECT set_config('request.jwt.claim.sub', '{PLAYER_A}', true);
            UPDATE public.player_profiles SET nickname = 'HackedBob' WHERE id = '{PLAYER_B}';
            COMMIT;
        """)
        bob = self.psql(f"SET ROLE black_service; SELECT nickname FROM public.player_profiles WHERE id = '{PLAYER_B}';").stdout.strip()
        self.assertEqual(bob, 'Bob')

        # Player A can update their own nickname and preferences.
        self.psql(f"""
            BEGIN;
            SET LOCAL ROLE authenticated;
            SELECT set_config('request.jwt.claim.sub', '{PLAYER_A}', true);
            UPDATE public.player_profiles SET nickname = 'AliceV06' WHERE id = '{PLAYER_A}';
            INSERT INTO public.player_preferences (player_id, mode, schema_version, settings)
            VALUES ('{PLAYER_A}', 'coop', 1, '{{"fov": 85}}'::jsonb);
            COMMIT;
        """)
        alice = self.psql(f"SET ROLE black_service; SELECT nickname FROM public.player_profiles WHERE id = '{PLAYER_A}';").stdout.strip()
        self.assertEqual(alice, 'AliceV06')

        # Player A cannot insert preferences for Player B (RLS WITH CHECK failure).
        self.psql(f"""
            BEGIN;
            SET LOCAL ROLE authenticated;
            SELECT set_config('request.jwt.claim.sub', '{PLAYER_A}', true);
            INSERT INTO public.player_preferences (player_id, mode, schema_version, settings)
            VALUES ('{PLAYER_B}', 'coop', 1, '{{}}'::jsonb);
            COMMIT;
        """, expect_ok=False)

    def test_03_column_grants_and_immutable_identity_enforced(self):
        # authenticated cannot INSERT directly into player_profiles or SELECT * (deleted_at is revoked).
        self.psql(f"""
            BEGIN;
            SET LOCAL ROLE authenticated;
            SELECT set_config('request.jwt.claim.sub', '{PLAYER_A}', true);
            SELECT * FROM public.player_profiles;
            COMMIT;
        """, expect_ok=False)

        self.psql(f"""
            BEGIN;
            SET LOCAL ROLE authenticated;
            SELECT set_config('request.jwt.claim.sub', '33333333-3333-4333-8333-333333333333', true);
            INSERT INTO public.player_profiles (id, public_id, nickname)
            VALUES ('33333333-3333-4333-8333-333333333333', 'blk_333333333333333333333333', 'Mallory');
            COMMIT;
        """, expect_ok=False)

        # authenticated cannot mutate public_id or id (column grant + trigger protection).
        self.psql(f"""
            BEGIN;
            SET LOCAL ROLE authenticated;
            SELECT set_config('request.jwt.claim.sub', '{PLAYER_A}', true);
            UPDATE public.player_profiles SET public_id = 'blk_999999999999999999999999' WHERE id = '{PLAYER_A}';
            COMMIT;
        """, expect_ok=False)

        # Even black_service is prevented by trigger from mutating public_id/id/created_at on an existing profile.
        self.psql(f"""
            SET ROLE black_service;
            UPDATE public.player_profiles SET public_id = 'blk_999999999999999999999999' WHERE id = '{PLAYER_A}';
        """, expect_ok=False)

    def test_04_authenticated_denied_all_black_internal_tables(self):
        for table in [
            'servers', 'server_credentials', 'server_instances', 'participations',
            'match_results', 'server_configs', 'server_config_revisions',
            'admin_users', 'admin_server_scopes', 'admin_audit_log',
            'token_revocations', 'join_tickets_used', 'moderation_actions',
            'event_outbox', 'webhook_destinations', 'webhook_deliveries',
            'server_bans', 'subject_revocations',
        ]:
            self.psql(f"""
                BEGIN;
                SET LOCAL ROLE authenticated;
                SELECT set_config('request.jwt.claim.sub', '{PLAYER_A}', true);
                SELECT count(*) FROM black_internal.{table};
                COMMIT;
            """, expect_ok=False)

    def test_05_constraints_bidi_nickname_competitive_prefs_and_audit_immutability(self):
        # Bidi/control characters in nickname rejected.
        self.psql(f"""
            SET ROLE black_service;
            UPDATE public.player_profiles SET nickname = E'Evil\\u202EName' WHERE id = '{PLAYER_A}';
        """, expect_ok=False)

        # Competitive rule keys in player_preferences rejected.
        self.psql(f"""
            SET ROLE black_service;
            UPDATE public.player_preferences
            SET settings = '{{"health_regeneration": true}}'::jsonb
            WHERE player_id = '{PLAYER_A}' AND mode = 'tdm';
        """, expect_ok=False)

        # Generic webhook without secret_ciphertext rejected.
        self.psql(f"""
            SET ROLE black_service;
            INSERT INTO black_internal.webhook_destinations
                (destination_id, server_id, name, kind, url, secret_ciphertext, event_types, created_by_admin_id)
            VALUES
                ('bbbbbbbb-bbbb-4bbb-8bbb-bbbbbbbbbbbb', 'tdm-br-1', 'BadHook', 'generic',
                 'https://hooks.example.com/black', NULL, ARRAY['match.finished'], '{ADMIN_1}');
        """, expect_ok=False)

        # Active slot partial unique index prevents two active players on the same slot,
        # but allows slot reuse once left_at is populated.
        self.psql(f"""
            SET ROLE black_service;
            INSERT INTO black_internal.participations
                (participation_id, instance_id, player_id, public_id, connection_id, slot)
            VALUES
                ('cccccccc-cccc-4ccc-8ccc-cccccccccccc', '{INSTANCE_1}', '{PLAYER_A}', 'blk_111111111111111111111111', 101, 2);
        """)
        self.psql(f"""
            SET ROLE black_service;
            INSERT INTO black_internal.participations
                (participation_id, instance_id, player_id, public_id, connection_id, slot)
            VALUES
                ('dddddddd-dddd-4ddd-8ddd-dddddddddddd', '{INSTANCE_1}', '{PLAYER_B}', 'blk_222222222222222222222222', 102, 2);
        """, expect_ok=False)
        self.psql(f"""
            SET ROLE black_service;
            UPDATE black_internal.participations SET left_at = now(), leave_reason = 'disconnect'
            WHERE participation_id = 'cccccccc-cccc-4ccc-8ccc-cccccccccccc';
            INSERT INTO black_internal.participations
                (participation_id, instance_id, player_id, public_id, connection_id, slot)
            VALUES
                ('dddddddd-dddd-4ddd-8ddd-dddddddddddd', '{INSTANCE_1}', '{PLAYER_B}', 'blk_222222222222222222222222', 102, 2);
        """)

        # admin_audit_log is strictly append-only (UPDATE and DELETE both fail).
        self.psql(f"""
            SET ROLE black_service;
            INSERT INTO black_internal.admin_audit_log (request_id, admin_id, server_id, action, outcome)
            VALUES ('req-1', '{ADMIN_1}', 'tdm-br-1', 'config.patch', 'allowed');
        """)
        self.psql("SET ROLE black_service; UPDATE black_internal.admin_audit_log SET outcome = 'denied';", expect_ok=False)
        self.psql("SET ROLE black_service; DELETE FROM black_internal.admin_audit_log;", expect_ok=False)

    def test_06_pruning_and_rollback_reapply_cycle(self):
        res = self.psql("""
            SET ROLE black_service;
            INSERT INTO black_internal.join_tickets_used (jti, instance_id, player_id, expires_at)
            VALUES ('old-jti', 'aaaaaaaa-aaaa-4aaa-8aaa-aaaaaaaaaaaa', '11111111-1111-4111-8111-111111111111', now() - interval '2 hours');
            SELECT (black_internal.prune_expired_records()->>'join_tickets_pruned')::int;
        """).stdout.strip().splitlines()[-1]
        self.assertEqual(res, '1')

        # Down migration followed by Up migration applies cleanly.
        self.psql_file(DOWN_SQL)
        self.psql_file(UP_SQL)


if __name__ == '__main__':
    unittest.main()
