-- BLACK Online 0.6 — Phase F4 Core Schema, Roles, Minimal Grants, RLS & Triggers
-- Migration: 0001_f4_core.sql
-- Compatible with Supabase PostgreSQL 16 and standalone PostgreSQL 16 (postgres:16-alpine).

BEGIN;

-- ---------------------------------------------------------------------------
-- 1. Roles & Local/Supabase Auth Shim
-- ---------------------------------------------------------------------------
DO $$
BEGIN
    IF NOT EXISTS (SELECT 1 FROM pg_roles WHERE rolname = 'anon') THEN
        CREATE ROLE anon NOLOGIN;
    END IF;
    IF NOT EXISTS (SELECT 1 FROM pg_roles WHERE rolname = 'authenticated') THEN
        CREATE ROLE authenticated NOLOGIN;
    END IF;
    IF NOT EXISTS (SELECT 1 FROM pg_roles WHERE rolname = 'black_service') THEN
        BEGIN
            CREATE ROLE black_service NOLOGIN BYPASSRLS;
        EXCEPTION
            WHEN insufficient_privilege THEN
                CREATE ROLE black_service NOLOGIN;
        END;
    ELSE
        BEGIN
            ALTER ROLE black_service BYPASSRLS;
        EXCEPTION
            WHEN insufficient_privilege THEN
                NULL;
        END;
    END IF;
    IF EXISTS (SELECT 1 FROM pg_roles WHERE rolname = 'service_role') THEN
        BEGIN
            GRANT black_service TO service_role;
        EXCEPTION
            WHEN insufficient_privilege THEN
                NULL;
        END;
    END IF;
END
$$;

-- In hosted Supabase, schema `auth` (and `auth.uid()` / `auth.jwt()`) already
-- exists and is owned by `supabase_auth_admin`. Only create the local shim when
-- running on standalone PostgreSQL (e.g. ephemeral `postgres:16-alpine`).
DO $$
BEGIN
    IF NOT EXISTS (SELECT 1 FROM pg_namespace WHERE nspname = 'auth') THEN
        EXECUTE 'CREATE SCHEMA auth';
    END IF;

    IF to_regprocedure('auth.uid()') IS NULL THEN
        EXECUTE $fn$
            CREATE FUNCTION auth.uid()
            RETURNS uuid
            LANGUAGE sql
            STABLE
            SET search_path = pg_catalog, public
            AS $body$
                SELECT NULLIF(current_setting('request.jwt.claim.sub', true), '')::uuid;
            $body$
        $fn$;
    END IF;

    IF to_regprocedure('auth.jwt()') IS NULL THEN
        EXECUTE $fn$
            CREATE FUNCTION auth.jwt()
            RETURNS jsonb
            LANGUAGE sql
            STABLE
            SET search_path = pg_catalog, public
            AS $body$
                SELECT COALESCE(NULLIF(current_setting('request.jwt.claims', true), '')::jsonb, '{}'::jsonb);
            $body$
        $fn$;
    END IF;

    BEGIN
        EXECUTE 'GRANT USAGE ON SCHEMA auth TO authenticated, black_service';
        EXECUTE 'GRANT EXECUTE ON FUNCTION auth.uid(), auth.jwt() TO authenticated, black_service';
    EXCEPTION
        WHEN insufficient_privilege THEN
            NULL;
    END;
END
$$;

CREATE SCHEMA IF NOT EXISTS black_internal;

-- ---------------------------------------------------------------------------
-- 2. Public Schema Tables (Exposed under strict RLS + Column-Level Grants)
-- ---------------------------------------------------------------------------
CREATE TABLE IF NOT EXISTS public.player_profiles (
    id uuid PRIMARY KEY,
    public_id text NOT NULL UNIQUE CHECK (public_id ~ '^blk_[0-9a-f]{24}$'),
    nickname text NOT NULL CHECK (
        char_length(nickname) BETWEEN 1 AND 24
        AND nickname !~ E'[\\x01-\\x1F\\x7F\\u0080-\\u009F\\u200B-\\u200F\\u202A-\\u202E\\u2066-\\u2069\\uFEFF]'
    ),
    created_at timestamptz NOT NULL DEFAULT now(),
    updated_at timestamptz NOT NULL DEFAULT now(),
    deleted_at timestamptz NULL
);

CREATE TABLE IF NOT EXISTS public.player_preferences (
    player_id uuid NOT NULL REFERENCES public.player_profiles(id) ON DELETE CASCADE,
    mode text NOT NULL CHECK (mode IN ('tdm', 'coop', 'global')),
    schema_version integer NOT NULL DEFAULT 1 CHECK (schema_version >= 1 AND schema_version <= 100),
    settings jsonb NOT NULL DEFAULT '{}'::jsonb CHECK (
        jsonb_typeof(settings) = 'object'
        AND pg_column_size(settings) <= 8192
        AND NOT (settings ?| ARRAY[
            'health_regeneration',
            'frag_limit',
            'time_limit_min',
            'grenades',
            'max_players',
            'damage_multiplier',
            'team_override',
            'admin',
            'role'
        ])
    ),
    updated_at timestamptz NOT NULL DEFAULT now(),
    PRIMARY KEY (player_id, mode)
);

-- ---------------------------------------------------------------------------
-- 3. Private Internal Schema Tables (Zero Grants to anon / authenticated)
-- ---------------------------------------------------------------------------
CREATE TABLE IF NOT EXISTS black_internal.servers (
    server_id text PRIMARY KEY CHECK (server_id ~ '^[a-z0-9][a-z0-9_-]{1,62}$'),
    name text NOT NULL CHECK (char_length(name) BETWEEN 1 AND 64),
    mode text NOT NULL CHECK (mode IN ('tdm', 'coop')),
    region text NOT NULL DEFAULT 'default' CHECK (char_length(region) BETWEEN 1 AND 32),
    enabled boolean NOT NULL DEFAULT true,
    created_at timestamptz NOT NULL DEFAULT now()
);

CREATE TABLE IF NOT EXISTS black_internal.server_credentials (
    credential_id uuid PRIMARY KEY,
    server_id text NOT NULL REFERENCES black_internal.servers(server_id) ON DELETE CASCADE,
    token_hash text NOT NULL UNIQUE CHECK (token_hash ~ '^[0-9a-f]{64}$'),
    active boolean NOT NULL DEFAULT true,
    expires_at timestamptz NULL,
    rotated_at timestamptz NULL,
    created_at timestamptz NOT NULL DEFAULT now()
);

CREATE TABLE IF NOT EXISTS black_internal.server_instances (
    instance_id uuid PRIMARY KEY,
    server_id text NOT NULL REFERENCES black_internal.servers(server_id) ON DELETE CASCADE,
    server_run_id text NOT NULL UNIQUE CHECK (server_run_id ~ '^[0-9a-f]{32}$'),
    mode text NOT NULL CHECK (mode IN ('tdm', 'coop')),
    map_name text NOT NULL CHECK (char_length(map_name) BETWEEN 1 AND 64),
    max_players integer NOT NULL CHECK (max_players BETWEEN 1 AND 8),
    current_players integer NOT NULL DEFAULT 0 CHECK (current_players >= 0 AND current_players <= max_players),
    status text NOT NULL CHECK (status IN ('starting', 'online', 'draining', 'offline')),
    started_at timestamptz NOT NULL DEFAULT now(),
    last_heartbeat_at timestamptz NOT NULL DEFAULT now(),
    ended_at timestamptz NULL
);

CREATE TABLE IF NOT EXISTS black_internal.participations (
    participation_id uuid PRIMARY KEY,
    instance_id uuid NOT NULL REFERENCES black_internal.server_instances(instance_id) ON DELETE CASCADE,
    player_id uuid NOT NULL,
    public_id text NOT NULL CHECK (public_id ~ '^blk_[0-9a-f]{24}$'),
    connection_id bigint NOT NULL CHECK (connection_id > 0),
    slot smallint NOT NULL CHECK (slot >= 0 AND slot < 8),
    ticket_jti text NULL,
    joined_at timestamptz NOT NULL DEFAULT now(),
    left_at timestamptz NULL,
    leave_reason text NULL CHECK (leave_reason IS NULL OR char_length(leave_reason) <= 64),
    UNIQUE (instance_id, connection_id)
);

CREATE UNIQUE INDEX IF NOT EXISTS uq_active_slot
    ON black_internal.participations (instance_id, slot)
    WHERE left_at IS NULL;

CREATE TABLE IF NOT EXISTS black_internal.match_results (
    match_id uuid PRIMARY KEY,
    instance_id uuid NOT NULL REFERENCES black_internal.server_instances(instance_id) ON DELETE CASCADE,
    external_match_seq bigint NOT NULL CHECK (external_match_seq >= 0),
    mode text NOT NULL CHECK (mode IN ('tdm', 'coop')),
    map_name text NOT NULL CHECK (char_length(map_name) BETWEEN 1 AND 64),
    reason smallint NOT NULL CHECK (reason BETWEEN 0 AND 16),
    winner smallint NOT NULL CHECK (winner BETWEEN 0 AND 3),
    score_a integer NOT NULL CHECK (score_a >= 0),
    score_b integer NOT NULL CHECK (score_b >= 0),
    participant_stats jsonb NOT NULL DEFAULT '[]'::jsonb,
    finished_at timestamptz NOT NULL DEFAULT now(),
    UNIQUE (instance_id, external_match_seq)
);

CREATE TABLE IF NOT EXISTS black_internal.server_configs (
    server_id text PRIMARY KEY REFERENCES black_internal.servers(server_id) ON DELETE CASCADE,
    desired_revision bigint NOT NULL DEFAULT 1 CHECK (desired_revision >= 1),
    desired_config jsonb NOT NULL,
    effective_revision bigint NOT NULL DEFAULT 0 CHECK (effective_revision >= 0),
    effective_config jsonb NOT NULL DEFAULT '{}'::jsonb,
    restart_required boolean NOT NULL DEFAULT false,
    restart_required_fields jsonb NOT NULL DEFAULT '[]'::jsonb,
    updated_by_admin_id uuid NULL,
    updated_at timestamptz NOT NULL DEFAULT now(),
    applied_at timestamptz NULL
);

CREATE TABLE IF NOT EXISTS black_internal.server_config_revisions (
    id bigint GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
    server_id text NOT NULL REFERENCES black_internal.servers(server_id) ON DELETE CASCADE,
    revision bigint NOT NULL CHECK (revision >= 1),
    request_id text NOT NULL,
    payload_hash text NOT NULL CHECK (payload_hash ~ '^[0-9a-f]{64}$'),
    config jsonb NOT NULL,
    author_admin_id uuid NOT NULL,
    status text NOT NULL CHECK (status IN ('desired', 'applied', 'rejected')),
    error_message text NULL,
    created_at timestamptz NOT NULL DEFAULT now(),
    acked_at timestamptz NULL,
    UNIQUE (server_id, revision),
    UNIQUE (server_id, request_id)
);

CREATE TABLE IF NOT EXISTS black_internal.admin_users (
    admin_id uuid PRIMARY KEY,
    handle text NOT NULL UNIQUE CHECK (char_length(handle) BETWEEN 3 AND 64),
    password_hash text NOT NULL,
    totp_secret_encrypted text NOT NULL,
    last_totp_step bigint NULL,
    mfa_enabled boolean NOT NULL DEFAULT true,
    active boolean NOT NULL DEFAULT true,
    created_at timestamptz NOT NULL DEFAULT now()
);

CREATE TABLE IF NOT EXISTS black_internal.admin_server_scopes (
    admin_id uuid NOT NULL REFERENCES black_internal.admin_users(admin_id) ON DELETE CASCADE,
    server_id text NOT NULL REFERENCES black_internal.servers(server_id) ON DELETE CASCADE,
    scopes text[] NOT NULL CHECK (
        scopes <@ ARRAY[
            'config:read',
            'config:write',
            'moderation:execute',
            'webhooks:read',
            'webhooks:write',
            'audit:read',
            'outbox:read'
        ]::text[]
    ),
    PRIMARY KEY (admin_id, server_id)
);

CREATE TABLE IF NOT EXISTS black_internal.admin_audit_log (
    audit_id bigint GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
    occurred_at timestamptz NOT NULL DEFAULT now(),
    request_id text NOT NULL,
    admin_id uuid NULL,
    server_id text NULL,
    action text NOT NULL CHECK (char_length(action) BETWEEN 1 AND 64),
    target_ref jsonb NULL,
    before_revision bigint NULL,
    after_revision bigint NULL,
    outcome text NOT NULL CHECK (outcome IN ('allowed', 'denied', 'conflict', 'failed')),
    details jsonb NOT NULL DEFAULT '{}'::jsonb
);

CREATE TABLE IF NOT EXISTS black_internal.token_revocations (
    jti text PRIMARY KEY,
    subject_type text NOT NULL CHECK (subject_type IN ('player', 'admin', 'service')),
    subject_id text NOT NULL,
    revoked_at timestamptz NOT NULL DEFAULT now(),
    expires_at timestamptz NOT NULL,
    reason text NOT NULL DEFAULT 'revoked'
);

CREATE TABLE IF NOT EXISTS black_internal.join_tickets_used (
    jti text PRIMARY KEY,
    instance_id uuid NOT NULL,
    player_id uuid NOT NULL,
    consumed_at timestamptz NOT NULL DEFAULT now(),
    expires_at timestamptz NOT NULL
);

CREATE TABLE IF NOT EXISTS black_internal.moderation_actions (
    action_id uuid PRIMARY KEY,
    request_id text NOT NULL UNIQUE,
    server_id text NOT NULL REFERENCES black_internal.servers(server_id) ON DELETE CASCADE,
    instance_id uuid NOT NULL REFERENCES black_internal.server_instances(instance_id) ON DELETE CASCADE,
    connection_id bigint NOT NULL CHECK (connection_id > 0),
    slot smallint NOT NULL CHECK (slot >= 0 AND slot < 8),
    target_player_id uuid NULL,
    target_public_id text NULL,
    action_type text NOT NULL CHECK (action_type IN ('kick', 'ban')),
    reason text NOT NULL CHECK (char_length(reason) BETWEEN 1 AND 160),
    duration_seconds integer NOT NULL DEFAULT 0 CHECK (duration_seconds >= 0 AND duration_seconds <= 2592000),
    admin_id uuid NOT NULL REFERENCES black_internal.admin_users(admin_id),
    status text NOT NULL CHECK (status IN ('pending', 'applied', 'rejected_stale_participant', 'failed')),
    created_at timestamptz NOT NULL DEFAULT now(),
    acked_at timestamptz NULL
);

CREATE TABLE IF NOT EXISTS black_internal.event_outbox (
    outbox_id bigint GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
    event_id uuid NOT NULL UNIQUE,
    event_type text NOT NULL CHECK (event_type IN ('player.joined', 'player.left', 'room.created', 'match.finished', 'config.applied')),
    server_id text NOT NULL,
    instance_id uuid NOT NULL,
    revision bigint NULL,
    visibility text NOT NULL DEFAULT 'private' CHECK (visibility IN ('public', 'private', 'public_notice', 'internal')),
    payload jsonb NOT NULL,
    status text NOT NULL DEFAULT 'pending' CHECK (status IN ('pending', 'delivering', 'delivered', 'dead_letter')),
    attempts integer NOT NULL DEFAULT 0 CHECK (attempts >= 0),
    next_attempt_at timestamptz NOT NULL DEFAULT now(),
    last_error text NULL,
    created_at timestamptz NOT NULL DEFAULT now(),
    delivered_at timestamptz NULL
);

CREATE INDEX IF NOT EXISTS idx_event_outbox_pending
    ON black_internal.event_outbox (status, next_attempt_at)
    WHERE status IN ('pending', 'delivering');

CREATE TABLE IF NOT EXISTS black_internal.webhook_destinations (
    destination_id uuid PRIMARY KEY,
    server_id text NOT NULL REFERENCES black_internal.servers(server_id) ON DELETE CASCADE,
    name text NOT NULL CHECK (char_length(name) BETWEEN 1 AND 64),
    kind text NOT NULL CHECK (kind IN ('discord', 'generic')),
    url text NOT NULL CHECK (url ~ '^https://'),
    secret_ciphertext text NULL,
    enabled boolean NOT NULL DEFAULT true,
    allow_private_room_codes boolean NOT NULL DEFAULT false,
    event_types text[] NOT NULL,
    created_by_admin_id uuid NOT NULL REFERENCES black_internal.admin_users(admin_id),
    created_at timestamptz NOT NULL DEFAULT now(),
    updated_at timestamptz NOT NULL DEFAULT now(),
    CHECK (kind <> 'generic' OR secret_ciphertext IS NOT NULL)
);

CREATE TABLE IF NOT EXISTS black_internal.webhook_deliveries (
    delivery_id bigint GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
    event_id uuid NOT NULL REFERENCES black_internal.event_outbox(event_id) ON DELETE CASCADE,
    destination_id uuid NOT NULL REFERENCES black_internal.webhook_destinations(destination_id) ON DELETE CASCADE,
    status text NOT NULL CHECK (status IN ('pending', 'delivered', 'failed', 'dead_letter')),
    attempt integer NOT NULL DEFAULT 0,
    http_status integer NULL,
    error_message text NULL,
    created_at timestamptz NOT NULL DEFAULT now(),
    delivered_at timestamptz NULL,
    UNIQUE (event_id, destination_id)
);

CREATE TABLE IF NOT EXISTS black_internal.server_bans (
    ban_id uuid PRIMARY KEY,
    server_id text NOT NULL REFERENCES black_internal.servers(server_id) ON DELETE CASCADE,
    player_id uuid NOT NULL,
    public_id text NOT NULL CHECK (public_id ~ '^blk_[0-9a-f]{24}$'),
    reason text NOT NULL CHECK (char_length(reason) BETWEEN 1 AND 160),
    banned_by_admin_id uuid NOT NULL REFERENCES black_internal.admin_users(admin_id),
    created_at timestamptz NOT NULL DEFAULT now(),
    expires_at timestamptz NULL,
    revoked_at timestamptz NULL
);

CREATE INDEX IF NOT EXISTS idx_server_bans_active
    ON black_internal.server_bans (server_id, player_id)
    WHERE revoked_at IS NULL;

CREATE TABLE IF NOT EXISTS black_internal.subject_revocations (
    subject_type text NOT NULL CHECK (subject_type IN ('player', 'admin', 'service')),
    subject_id text NOT NULL,
    revoked_before timestamptz NOT NULL DEFAULT now(),
    reason text NOT NULL DEFAULT 'revoked',
    updated_at timestamptz NOT NULL DEFAULT now(),
    PRIMARY KEY (subject_type, subject_id)
);

-- ---------------------------------------------------------------------------
-- 4. Immutability, Timestamp & Pruning Functions/Triggers
-- ---------------------------------------------------------------------------
CREATE OR REPLACE FUNCTION public.fn_player_profiles_immutable_identity()
RETURNS trigger
LANGUAGE plpgsql
SET search_path = pg_catalog, public
AS $$
BEGIN
    IF NEW.id <> OLD.id OR NEW.public_id <> OLD.public_id OR NEW.created_at <> OLD.created_at THEN
        RAISE EXCEPTION 'player_profiles identity columns (id, public_id, created_at) are immutable'
            USING ERRCODE = '42501';
    END IF;
    NEW.updated_at := clock_timestamp();
    RETURN NEW;
END;
$$;

DROP TRIGGER IF EXISTS trg_player_profiles_immutable_identity ON public.player_profiles;
CREATE TRIGGER trg_player_profiles_immutable_identity
    BEFORE UPDATE ON public.player_profiles
    FOR EACH ROW
    EXECUTE FUNCTION public.fn_player_profiles_immutable_identity();

CREATE OR REPLACE FUNCTION public.fn_player_preferences_touch_updated_at()
RETURNS trigger
LANGUAGE plpgsql
SET search_path = pg_catalog, public
AS $$
BEGIN
    NEW.updated_at := clock_timestamp();
    RETURN NEW;
END;
$$;

DROP TRIGGER IF EXISTS trg_player_preferences_touch_updated_at ON public.player_preferences;
CREATE TRIGGER trg_player_preferences_touch_updated_at
    BEFORE UPDATE ON public.player_preferences
    FOR EACH ROW
    EXECUTE FUNCTION public.fn_player_preferences_touch_updated_at();

CREATE OR REPLACE FUNCTION black_internal.fn_admin_audit_log_immutable()
RETURNS trigger
LANGUAGE plpgsql
SET search_path = pg_catalog, black_internal
AS $$
BEGIN
    RAISE EXCEPTION 'admin_audit_log is append-only'
        USING ERRCODE = '42501';
END;
$$;

DROP TRIGGER IF EXISTS trg_admin_audit_log_immutable ON black_internal.admin_audit_log;
CREATE TRIGGER trg_admin_audit_log_immutable
    BEFORE UPDATE OR DELETE ON black_internal.admin_audit_log
    FOR EACH ROW
    EXECUTE FUNCTION black_internal.fn_admin_audit_log_immutable();

CREATE OR REPLACE FUNCTION black_internal.prune_expired_records()
RETURNS jsonb
LANGUAGE plpgsql
SET search_path = pg_catalog, black_internal
AS $$
DECLARE
    v_tickets integer := 0;
    v_tokens integer := 0;
    v_outbox integer := 0;
    v_deliveries integer := 0;
BEGIN
    DELETE FROM black_internal.join_tickets_used
    WHERE expires_at < now() - interval '1 hour';
    GET DIAGNOSTICS v_tickets = ROW_COUNT;

    DELETE FROM black_internal.token_revocations
    WHERE expires_at < now() - interval '24 hours';
    GET DIAGNOSTICS v_tokens = ROW_COUNT;

    DELETE FROM black_internal.webhook_deliveries
    WHERE created_at < now() - interval '30 days';
    GET DIAGNOSTICS v_deliveries = ROW_COUNT;

    DELETE FROM black_internal.event_outbox
    WHERE (status = 'delivered' AND delivered_at < now() - interval '14 days')
       OR (status = 'dead_letter' AND created_at < now() - interval '30 days');
    GET DIAGNOSTICS v_outbox = ROW_COUNT;

    RETURN jsonb_build_object(
        'join_tickets_pruned', v_tickets,
        'token_revocations_pruned', v_tokens,
        'webhook_deliveries_pruned', v_deliveries,
        'event_outbox_pruned', v_outbox
    );
END;
$$;

-- ---------------------------------------------------------------------------
-- 5. Minimal Grants & Deny-by-Default RLS
-- ---------------------------------------------------------------------------
REVOKE ALL ON SCHEMA public FROM PUBLIC, anon, authenticated;
GRANT USAGE ON SCHEMA public TO authenticated, black_service;

REVOKE ALL ON SCHEMA black_internal FROM PUBLIC, anon, authenticated;
GRANT USAGE ON SCHEMA black_internal TO black_service;
GRANT ALL ON ALL TABLES IN SCHEMA black_internal TO black_service;
GRANT USAGE, SELECT ON ALL SEQUENCES IN SCHEMA black_internal TO black_service;

REVOKE ALL ON ALL FUNCTIONS IN SCHEMA public, black_internal FROM PUBLIC, anon, authenticated;
ALTER DEFAULT PRIVILEGES IN SCHEMA public, black_internal
    REVOKE EXECUTE ON FUNCTIONS FROM PUBLIC, anon, authenticated;
GRANT EXECUTE ON ALL FUNCTIONS IN SCHEMA public, black_internal TO black_service;

-- Column-level grants on public.player_profiles (no direct INSERT or deleted_at SELECT for authenticated)
REVOKE ALL ON public.player_profiles FROM PUBLIC, anon, authenticated;
GRANT SELECT (id, public_id, nickname, created_at, updated_at) ON public.player_profiles TO authenticated;
GRANT UPDATE (nickname) ON public.player_profiles TO authenticated;
GRANT ALL ON public.player_profiles TO black_service;

-- Column-level grants on public.player_preferences
REVOKE ALL ON public.player_preferences FROM PUBLIC, anon, authenticated;
GRANT SELECT (player_id, mode, schema_version, settings, updated_at) ON public.player_preferences TO authenticated;
GRANT INSERT (player_id, mode, schema_version, settings) ON public.player_preferences TO authenticated;
GRANT UPDATE (schema_version, settings) ON public.player_preferences TO authenticated;
GRANT ALL ON public.player_preferences TO black_service;

-- Enable & Force RLS on all tables
ALTER TABLE public.player_profiles ENABLE ROW LEVEL SECURITY;
ALTER TABLE public.player_profiles FORCE ROW LEVEL SECURITY;
ALTER TABLE public.player_preferences ENABLE ROW LEVEL SECURITY;
ALTER TABLE public.player_preferences FORCE ROW LEVEL SECURITY;

DO $$
DECLARE
    t record;
BEGIN
    FOR t IN
        SELECT tablename FROM pg_tables WHERE schemaname = 'black_internal'
    LOOP
        EXECUTE format('ALTER TABLE black_internal.%I ENABLE ROW LEVEL SECURITY;', t.tablename);
        EXECUTE format('ALTER TABLE black_internal.%I FORCE ROW LEVEL SECURITY;', t.tablename);
        EXECUTE format('DROP POLICY IF EXISTS service_all ON black_internal.%I;', t.tablename);
        EXECUTE format(
            'CREATE POLICY service_all ON black_internal.%I FOR ALL TO black_service USING (true) WITH CHECK (true);',
            t.tablename
        );
    END LOOP;
END
$$;

DROP POLICY IF EXISTS player_profiles_service_all ON public.player_profiles;
CREATE POLICY player_profiles_service_all ON public.player_profiles
    FOR ALL TO black_service
    USING (true)
    WITH CHECK (true);

DROP POLICY IF EXISTS player_profiles_select_own ON public.player_profiles;
CREATE POLICY player_profiles_select_own ON public.player_profiles
    FOR SELECT TO authenticated
    USING (id = auth.uid() AND deleted_at IS NULL);

DROP POLICY IF EXISTS player_profiles_update_own ON public.player_profiles;
CREATE POLICY player_profiles_update_own ON public.player_profiles
    FOR UPDATE TO authenticated
    USING (id = auth.uid() AND deleted_at IS NULL)
    WITH CHECK (id = auth.uid() AND deleted_at IS NULL);

DROP POLICY IF EXISTS player_preferences_service_all ON public.player_preferences;
CREATE POLICY player_preferences_service_all ON public.player_preferences
    FOR ALL TO black_service
    USING (true)
    WITH CHECK (true);

DROP POLICY IF EXISTS player_preferences_select_own ON public.player_preferences;
CREATE POLICY player_preferences_select_own ON public.player_preferences
    FOR SELECT TO authenticated
    USING (player_id = auth.uid());

DROP POLICY IF EXISTS player_preferences_insert_own ON public.player_preferences;
CREATE POLICY player_preferences_insert_own ON public.player_preferences
    FOR INSERT TO authenticated
    WITH CHECK (player_id = auth.uid());

DROP POLICY IF EXISTS player_preferences_update_own ON public.player_preferences;
CREATE POLICY player_preferences_update_own ON public.player_preferences
    FOR UPDATE TO authenticated
    USING (player_id = auth.uid())
    WITH CHECK (player_id = auth.uid());

COMMIT;
