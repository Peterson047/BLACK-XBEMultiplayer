"""Public endpoints (`/api/v1/health`, `/api/v1/servers/status`) for BLACK 0.6 Phase F4."""
from __future__ import annotations

import threading
import time

from fastapi import APIRouter, Request
from fastapi.responses import JSONResponse

from .config import ControlPlaneConfig
from .rate_limit import TokenBucketLimiter
from .store import SqliteStore

router = APIRouter()
_status_cache_lock = threading.Lock()
_STATUS_CACHE_TTL = 3.0


@router.get("/health")
def get_health(request: Request) -> JSONResponse:
    config: ControlPlaneConfig = request.app.state.config
    store: SqliteStore = request.app.state.store
    storage_ok = store.check_health()
    auth_ok = not getattr(config, "auth_outage", False)
    overall_ok = storage_ok and auth_ok
    body = {
        "status": "ok" if overall_ok else "degraded",
        "storage": "ok" if storage_ok else "unavailable",
        "auth": "ok" if auth_ok else "unavailable",
        "version": "0.6",
    }
    status_code = 200 if overall_ok else 503
    headers = {} if overall_ok else {"Retry-After": "5"}
    return JSONResponse(status_code=status_code, content=body, headers=headers)


@router.get("/servers/status")
def get_servers_status(request: Request) -> JSONResponse:
    config: ControlPlaneConfig = request.app.state.config
    store: SqliteStore = request.app.state.store
    limiter: TokenBucketLimiter = request.app.state.limiter
    client_ip = config.extract_client_ip(
        request.client.host if request.client else "127.0.0.1",
        request.headers.get("X-Forwarded-For"),
    )
    origin = request.headers.get("Origin", "")
    limiter.check_public_status(client_ip, origin)
    if getattr(store, "db_path", None) is None and store.available:
        now = time.monotonic()
        cached = getattr(request.app.state, "_public_status_cache", None)
        if cached and now - cached[0] < _STATUS_CACHE_TTL:
            return JSONResponse(status_code=200, content={"servers": cached[1]})
        with _status_cache_lock:
            now = time.monotonic()
            cached = getattr(request.app.state, "_public_status_cache", None)
            if cached and now - cached[0] < _STATUS_CACHE_TTL:
                return JSONResponse(status_code=200, content={"servers": cached[1]})
            servers = store.list_public_servers()
            request.app.state._public_status_cache = (time.monotonic(), servers)
            return JSONResponse(status_code=200, content={"servers": servers})
    servers = store.list_public_servers()
    return JSONResponse(status_code=200, content={"servers": servers})
