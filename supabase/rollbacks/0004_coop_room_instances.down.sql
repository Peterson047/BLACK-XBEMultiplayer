-- Apply only after backing up, draining private rooms and stopping F4 processes.
BEGIN;
DO $$
BEGIN
    IF EXISTS (SELECT 1 FROM black_internal.server_instances
               WHERE parent_instance_id IS NOT NULL AND status <> 'offline') THEN
        RAISE EXCEPTION 'drain and close private co-op rooms before rollback';
    END IF;
END $$;
DROP TRIGGER IF EXISTS trg_room_instance_parent ON black_internal.server_instances;
DROP FUNCTION IF EXISTS black_internal.validate_room_instance_parent();
DROP INDEX IF EXISTS black_internal.ix_server_instance_parent;
ALTER TABLE black_internal.server_instances DROP CONSTRAINT IF EXISTS server_instance_not_own_parent;
ALTER TABLE black_internal.server_instances DROP COLUMN IF EXISTS parent_instance_id;
COMMIT;
