"""Production dispatcher entrypoint: python -m server.control_plane.outbox_worker.

It does not create/migrate schemas, seed users or contact Discord on startup.
Configuration, database readiness and exclusive ownership must succeed first.
"""
from __future__ import annotations

import os
import signal
import time
from urllib.parse import urlsplit

from .config import ControlPlaneConfig
from .https_transport import PinnedHTTPSender
from .outbox import OutboxWorker
from .outbox_pg import PostgresDispatchState, validate_server_scope


def main():
    cfg = ControlPlaneConfig.from_env()
    cfg.validate(worker=True)
    if cfg.env_mode != "production" or not cfg.database_url:
        raise RuntimeError("Outbox requires production configuration and DATABASE_URL")
    public_url = os.environ.get("BLACK_PUBLIC_URL", "")
    parsed = urlsplit(public_url)
    if parsed.scheme != "https" or not parsed.hostname or parsed.username or parsed.password or parsed.fragment:
        raise RuntimeError("Outbox requires an explicit HTTPS BLACK_PUBLIC_URL")
    server_ids = validate_server_scope([sid.strip() for sid in os.environ.get("BLACK_OUTBOX_SERVER_IDS", "").split(",") if sid.strip()])
    from .postgres_store import PostgresStore

    store = PostgresStore(database_url=cfg.database_url, outbox_pending_cap=cfg.outbox_pending_cap)
    state = PostgresDispatchState(cfg.database_url, server_ids=server_ids)
    stopped = False

    def stop(*_):
        nonlocal stopped
        stopped = True

    signal.signal(signal.SIGTERM, stop)
    signal.signal(signal.SIGINT, stop)
    try:
        if not state.acquire():
            raise RuntimeError("Another dispatcher owns one of this worker's servers")
        worker = OutboxWorker(cfg, store, http_sender=PinnedHTTPSender(), dispatch_state=state, site=public_url)
        print(f"outbox: ready; {len(server_ids)} scoped servers; persistent leadership; HTTPS pinning enabled", flush=True)
        while not stopped:
            for server_id in server_ids:
                if stopped:
                    break
                worker.process_pending_batch(server_id=server_id, limit=100)
            time.sleep(1)
    finally:
        state.close()
        close = getattr(store, "close", None)
        if close:
            close()


if __name__ == "__main__":
    main()
