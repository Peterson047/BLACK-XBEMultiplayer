-- Each private co-op room has its own participation/slot namespace.
-- Only service credentials can create or inspect this relation.
BEGIN;
ALTER TABLE black_internal.server_instances
    ADD COLUMN IF NOT EXISTS parent_instance_id uuid NULL
        REFERENCES black_internal.server_instances(instance_id) ON DELETE CASCADE;
DO $$
BEGIN
    IF NOT EXISTS (SELECT 1 FROM pg_constraint WHERE conname = 'server_instance_not_own_parent'
                   AND conrelid = 'black_internal.server_instances'::regclass) THEN
        ALTER TABLE black_internal.server_instances ADD CONSTRAINT server_instance_not_own_parent
            CHECK (parent_instance_id IS NULL OR parent_instance_id <> instance_id);
    END IF;
END $$;
CREATE INDEX IF NOT EXISTS ix_server_instance_parent
    ON black_internal.server_instances(parent_instance_id)
    WHERE parent_instance_id IS NOT NULL;

CREATE OR REPLACE FUNCTION black_internal.validate_room_instance_parent()
RETURNS trigger LANGUAGE plpgsql
SET search_path = pg_catalog, black_internal AS $$
BEGIN
    IF TG_OP = 'UPDATE' AND (NEW.server_id IS DISTINCT FROM OLD.server_id
        OR NEW.mode IS DISTINCT FROM OLD.mode OR NEW.parent_instance_id IS DISTINCT FROM OLD.parent_instance_id) THEN
        RAISE EXCEPTION 'instance scope is immutable' USING ERRCODE = '23514';
    END IF;
    IF NEW.parent_instance_id IS NOT NULL AND NOT EXISTS (
        SELECT 1 FROM black_internal.server_instances p
        WHERE p.instance_id = NEW.parent_instance_id AND p.server_id = NEW.server_id
          AND p.mode = 'coop' AND p.parent_instance_id IS NULL
    ) THEN
        RAISE EXCEPTION 'invalid co-op relay parent' USING ERRCODE = '23514';
    END IF;
    IF NEW.parent_instance_id IS NOT NULL AND NEW.mode <> 'coop' THEN
        RAISE EXCEPTION 'only co-op instances can be room children' USING ERRCODE = '23514';
    END IF;
    RETURN NEW;
END $$;
REVOKE ALL ON FUNCTION black_internal.validate_room_instance_parent() FROM PUBLIC, anon, authenticated;
GRANT EXECUTE ON FUNCTION black_internal.validate_room_instance_parent() TO black_service;
DROP TRIGGER IF EXISTS trg_room_instance_parent ON black_internal.server_instances;
CREATE TRIGGER trg_room_instance_parent
    BEFORE INSERT OR UPDATE OF parent_instance_id, server_id, mode
    ON black_internal.server_instances FOR EACH ROW
    EXECUTE FUNCTION black_internal.validate_room_instance_parent();
COMMIT;
