-- Durable anonymous credentials. Raw refresh tokens are never stored.
BEGIN;
CREATE TABLE IF NOT EXISTS black_internal.player_refresh_tokens (
    token_hash text PRIMARY KEY CHECK (token_hash ~ '^[0-9a-f]{64}$'),
    family_id uuid NOT NULL,
    player_id uuid NOT NULL REFERENCES public.player_profiles(id),
    created_at timestamptz NOT NULL DEFAULT now(),
    expires_at timestamptz NOT NULL,
    consumed_at timestamptz NULL,
    revoked_at timestamptz NULL,
    replaced_by_hash text NULL CHECK (replaced_by_hash IS NULL OR replaced_by_hash ~ '^[0-9a-f]{64}$'),
    CHECK (expires_at > created_at)
);
CREATE INDEX IF NOT EXISTS ix_player_refresh_family ON black_internal.player_refresh_tokens(family_id);
CREATE INDEX IF NOT EXISTS ix_player_refresh_expiry ON black_internal.player_refresh_tokens(expires_at);
REVOKE ALL ON black_internal.player_refresh_tokens FROM PUBLIC, anon, authenticated;
GRANT ALL ON black_internal.player_refresh_tokens TO black_service;
ALTER TABLE black_internal.player_refresh_tokens ENABLE ROW LEVEL SECURITY;
ALTER TABLE black_internal.player_refresh_tokens FORCE ROW LEVEL SECURITY;
DROP POLICY IF EXISTS service_all ON black_internal.player_refresh_tokens;
CREATE POLICY service_all ON black_internal.player_refresh_tokens FOR ALL TO black_service USING (true) WITH CHECK (true);
COMMIT;
