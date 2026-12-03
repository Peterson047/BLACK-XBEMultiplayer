-- Persistent worker state; only the service role can access delivery metadata.
BEGIN;
CREATE TABLE IF NOT EXISTS black_internal.delivery_runtime (
    destination_id uuid PRIMARY KEY REFERENCES black_internal.webhook_destinations(destination_id) ON DELETE CASCADE,
    state jsonb NOT NULL DEFAULT '{}'::jsonb,
    updated_at timestamptz NOT NULL DEFAULT now()
);
ALTER TABLE black_internal.delivery_runtime ENABLE ROW LEVEL SECURITY;
ALTER TABLE black_internal.delivery_runtime FORCE ROW LEVEL SECURITY;
REVOKE ALL ON black_internal.delivery_runtime FROM PUBLIC, anon, authenticated;
GRANT SELECT, INSERT, UPDATE, DELETE ON black_internal.delivery_runtime TO black_service;
COMMIT;
