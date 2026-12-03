"""FastAPI application factory for BLACK 0.6 Phase F4 Control Plane.

Enforces `X-Request-Id` generation/echo, canonical JSON error envelopes,
closed-schema 422 mapping, and modular router mounting (`routes_public`,
`routes_player`, `routes_service`, plus `routes_admin` and `routes_webhooks`
when loaded).
"""
from __future__ import annotations

import re
import uuid
from typing import Optional

from fastapi import FastAPI, Request
from fastapi.exceptions import RequestValidationError
from fastapi.responses import JSONResponse
from starlette.exceptions import HTTPException as StarletteHTTPException

from .config import ControlPlaneConfig
from .models import ApiError
from .rate_limit import TokenBucketLimiter
from .routes_player import router as player_router
from .routes_public import router as public_router
from .routes_service import router as service_router
from .store import SqliteStore

REQUEST_ID_RE = re.compile(r"^[0-9a-fA-F-]{36}$")


def get_request_id(request: Request) -> str:
    rid = getattr(request.state, "request_id", None)
    if rid:
        return rid
    incoming = request.headers.get("X-Request-Id", "").strip()
    if incoming and REQUEST_ID_RE.match(incoming):
        rid = incoming
    else:
        rid = str(uuid.uuid4())
    request.state.request_id = rid
    return rid


def create_app(
    config: Optional[ControlPlaneConfig] = None,
    store: Optional[SqliteStore] = None,
    limiter: Optional[TokenBucketLimiter] = None,
    control_agent=None,
) -> FastAPI:
    cfg = config or ControlPlaneConfig.from_env()
    cfg.validate()
    if cfg.env_mode == "production" and store is not None:
        from .postgres_store import PostgresStore
        if not isinstance(store, PostgresStore):
            raise ValueError("Production cannot use an injected non-PostgreSQL store")
    if store is not None:
        st = store
    elif cfg.database_url:
        from .postgres_store import PostgresStore
        try:
            st = PostgresStore(database_url=cfg.database_url, outbox_pending_cap=cfg.outbox_pending_cap)
        except Exception as exc:
            raise RuntimeError("PostgreSQL startup failed; check connectivity, role and applied migrations") from None
    else:
        st = SqliteStore(db_path=cfg.sqlite_path, outbox_pending_cap=cfg.outbox_pending_cap)
    lim = limiter or TokenBucketLimiter()

    app = FastAPI(
        title="BLACK Online 0.6 Control Plane",
        version="0.6.0",
        docs_url=None,
        redoc_url=None,
        openapi_url=None,
    )
    app.state.config = cfg
    app.state.store = st
    app.state.limiter = lim
    if cfg.env_mode == "production":
        if control_agent is not None:
            raise ValueError("Production control transport cannot be replaced by a fixture")
        from .control_agent import HttpControlAgentAdapter
        app.state.control_agent = HttpControlAgentAdapter(
            base_url=cfg.control_agent_url, secret=cfg.control_agent_secret,
            server_id=cfg.server_id, instance_id=cfg.server_instance_id,
            coop_server_id=cfg.coop_server_id,
        )
    elif control_agent is not None:
        app.state.control_agent = control_agent
    else:
        try:
            from .control_agent import ControlAgentAdapter

            app.state.control_agent = ControlAgentAdapter()
        except ImportError:
            app.state.control_agent = None

    @app.middleware("http")
    async def request_id_middleware(request: Request, call_next):
        rid = get_request_id(request)
        try:
            response = await call_next(request)
        except Exception as exc:
            # Database driver exceptions may contain SQL/connection details.
            # Expose only a stable fail-closed envelope, never those details.
            if exc.__class__.__module__.startswith("psycopg"):
                return JSONResponse(status_code=503, content={"error": {
                    "code": "STORAGE_UNAVAILABLE", "message": "Database temporarily unavailable.",
                    "request_id": rid, "details": {},
                }}, headers={"X-Request-Id": rid, "Retry-After": "5", "Cache-Control": "no-store"})
            raise
        response.headers["X-Request-Id"] = rid
        return response

    @app.exception_handler(ApiError)
    async def handle_api_error(request: Request, exc: ApiError) -> JSONResponse:
        rid = get_request_id(request)
        headers = dict(exc.headers)
        headers["X-Request-Id"] = rid
        return JSONResponse(
            status_code=exc.status_code,
            content={
                "error": {
                    "code": exc.code,
                    "message": exc.message,
                    "request_id": rid,
                    "details": exc.details,
                }
            },
            headers=headers,
        )

    @app.exception_handler(RequestValidationError)
    async def handle_validation_error(request: Request, exc: RequestValidationError) -> JSONResponse:
        rid = get_request_id(request)
        sanitized_errors = []
        for err in exc.errors():
            sanitized_errors.append(
                {
                    "loc": [str(x) for x in err.get("loc", ())],
                    "msg": str(err.get("msg", "")),
                    "type": str(err.get("type", "")),
                }
            )
        return JSONResponse(
            status_code=422,
            content={
                "error": {
                    "code": "VALIDATION_ERROR",
                    "message": "Request payload failed schema validation.",
                    "request_id": rid,
                    "details": {"errors": sanitized_errors},
                }
            },
            headers={"X-Request-Id": rid},
        )

    @app.exception_handler(StarletteHTTPException)
    async def handle_http_exception(request: Request, exc: StarletteHTTPException) -> JSONResponse:
        rid = get_request_id(request)
        code_map = {
            400: "BAD_REQUEST",
            401: "UNAUTHORIZED",
            403: "FORBIDDEN",
            404: "NOT_FOUND",
            409: "CONFLICT",
            422: "VALIDATION_ERROR",
            428: "PRECONDITION_REQUIRED",
            429: "RATE_LIMITED",
            503: "STORAGE_UNAVAILABLE",
        }
        status = exc.status_code if exc.status_code in code_map else 400
        return JSONResponse(
            status_code=status,
            content={
                "error": {
                    "code": code_map.get(status, "BAD_REQUEST"),
                    "message": str(exc.detail),
                    "request_id": rid,
                    "details": {},
                }
            },
            headers={"X-Request-Id": rid},
        )

    app.include_router(public_router, prefix="/api/v1")
    app.include_router(player_router, prefix="/api/v1")
    app.include_router(service_router, prefix="/api/v1")

    try:
        from .routes_admin import router as admin_router

        app.include_router(admin_router, prefix="/api/v1")
    except ImportError:
        pass

    try:
        from .routes_webhooks import router as webhooks_router

        app.include_router(webhooks_router, prefix="/api/v1")
    except ImportError:
        pass

    return app
