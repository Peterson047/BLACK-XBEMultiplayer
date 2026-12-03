-- BLACK Online 0.6 — Phase F4 Rollback (Down Migration)
-- Rollback: 0001_f4_core.down.sql
-- WARNING: Rolling back containers alone does NOT undo a database schema change.
-- Always take a logical pg_dump backup of black_internal.admin_audit_log and
-- black_internal.match_results before executing this down-migration in staging/production.

BEGIN;

DROP TRIGGER IF EXISTS trg_player_preferences_touch_updated_at ON public.player_preferences;
DROP FUNCTION IF EXISTS public.fn_player_preferences_touch_updated_at();

DROP TRIGGER IF EXISTS trg_player_profiles_immutable_identity ON public.player_profiles;
DROP FUNCTION IF EXISTS public.fn_player_profiles_immutable_identity();

DROP TRIGGER IF EXISTS trg_admin_audit_log_immutable ON black_internal.admin_audit_log;
DROP FUNCTION IF EXISTS black_internal.fn_admin_audit_log_immutable();

DROP FUNCTION IF EXISTS black_internal.prune_expired_records();

DROP TABLE IF EXISTS black_internal.subject_revocations;
DROP TABLE IF EXISTS black_internal.server_bans;
DROP TABLE IF EXISTS black_internal.webhook_deliveries;
DROP TABLE IF EXISTS black_internal.webhook_destinations;
DROP TABLE IF EXISTS black_internal.event_outbox;
DROP TABLE IF EXISTS black_internal.moderation_actions;
DROP TABLE IF EXISTS black_internal.join_tickets_used;
DROP TABLE IF EXISTS black_internal.token_revocations;
DROP TABLE IF EXISTS black_internal.admin_audit_log;
DROP TABLE IF EXISTS black_internal.admin_server_scopes;
DROP TABLE IF EXISTS black_internal.admin_users;
DROP TABLE IF EXISTS black_internal.server_config_revisions;
DROP TABLE IF EXISTS black_internal.server_configs;
DROP TABLE IF EXISTS black_internal.match_results;
DROP TABLE IF EXISTS black_internal.participations;
DROP TABLE IF EXISTS black_internal.server_instances;
DROP TABLE IF EXISTS black_internal.server_credentials;
DROP TABLE IF EXISTS black_internal.servers;

DROP SCHEMA IF EXISTS black_internal;

DROP TABLE IF EXISTS public.player_preferences;
DROP TABLE IF EXISTS public.player_profiles;

GRANT ALL ON SCHEMA public TO PUBLIC;

COMMIT;
