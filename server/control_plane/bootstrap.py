"""Explicit one-shot provisioning of server identities and an optional admin.

Run after applying migrations. Secrets are read from the process environment,
never command-line arguments or output. Existing admin credentials are preserved.
"""
from __future__ import annotations

import argparse
import os
import uuid

from .admin_auth import encrypt_admin_totp_secret, hash_admin_password
from .config import ControlPlaneConfig
from .postgres_store import PostgresStore

SCOPES = ["config:read", "config:write", "moderation:execute", "audit:read", "webhooks:read", "webhooks:write", "outbox:read"]


def provision(config, store, environment, create_admin=False):
    config.validate()
    service_secret = environment.get("BLACK_SERVER_SERVICE_SECRET", "")
    if len(service_secret.encode()) < 32:
        raise ValueError("BLACK_SERVER_SERVICE_SECRET must contain at least 32 bytes")
    servers = []
    for server_id, instance_id, mode, credential in [
        (config.server_id, config.server_instance_id, "tdm", service_secret),
        (environment.get("BLACK_COOP_SERVER_ID", ""), environment.get("BLACK_COOP_SERVER_INSTANCE_ID", ""), "coop", environment.get("BLACK_COOP_SERVER_SERVICE_SECRET", "")),
    ]:
        if not server_id and not instance_id:
            continue
        uuid.UUID(instance_id)
        if len(credential.encode()) < 32 or (mode == "coop" and credential == service_secret):
            raise ValueError("Each server identity requires its own service credential of at least 32 bytes")
        store.seed_server(server_id=server_id, instance_id=instance_id, mode=mode,
                          server_secret=credential, name=f"BLACK 0.6 {mode.upper()}",
                          max_players=7 if mode == "tdm" else 4,
                          map_name="veblensk", status="starting")
        servers.append(server_id)
    if create_admin:
        handle = environment.get("BLACK_ADMIN_HANDLE", "")
        password = environment.get("BLACK_ADMIN_PASSWORD", "")
        totp = environment.get("BLACK_ADMIN_TOTP_SECRET", "")
        if len(handle) < 3 or len(password) < 14 or len(totp) < 16:
            raise ValueError("Explicit admin handle, password >=14 characters and TOTP secret are required")
        if store.get_admin_by_handle(handle):
            raise ValueError("Admin handle already exists; bootstrap does not overwrite credentials")
        admin_id = str(uuid.uuid4())
        store.seed_admin_user(handle=handle, admin_id=admin_id, password_hash=hash_admin_password(password),
                              totp_secret_encrypted=encrypt_admin_totp_secret(config.data_encryption_key, admin_id, totp),
                              server_scopes={sid: SCOPES for sid in servers})
    return {"servers_provisioned": len(servers), "admin_created": bool(create_admin)}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--create-admin", action="store_true")
    args = parser.parse_args()
    config = ControlPlaneConfig.from_env()
    config.validate()
    store = PostgresStore(config.database_url, config.outbox_pending_cap)
    try:
        result = provision(config, store, os.environ, args.create_admin)
        print(f"Provisioned {result['servers_provisioned']} server identities; admin_created={result['admin_created']}")
    finally:
        store.close()


if __name__ == "__main__":
    main()
