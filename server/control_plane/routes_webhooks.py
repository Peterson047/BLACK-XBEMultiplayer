"""Admin Webhook management endpoints (`/api/v1/admin/webhooks*`) for BLACK 0.6 Phase F4 (`EVT-02`)."""
from __future__ import annotations

from typing import Any, Dict
import uuid

from fastapi import APIRouter, Depends, Query, Request
from fastapi.responses import JSONResponse

from .admin_auth import require_admin_principal, require_server_scope
from .app import get_request_id
from .config import ControlPlaneConfig
from .models import AdminWebhookCreateRequest, ApiError
from .ssrf import validate_webhook_destination_url
from .store import SqliteStore
from .webhooks import encrypt_webhook_secret

router = APIRouter(prefix="/admin")


@router.post("/webhooks")
def post_admin_webhook(
    payload: AdminWebhookCreateRequest,
    request: Request,
    admin: Dict[str, Any] = Depends(require_admin_principal),
) -> JSONResponse:
    config: ControlPlaneConfig = request.app.state.config
    store: SqliteStore = request.app.state.store
    require_server_scope(store, admin, payload.server_id, "webhooks:write")

    dns_resolver = getattr(request.app.state, "webhook_dns_resolver", None)
    normalized_url, _ = validate_webhook_destination_url(
        payload.url,
        kind=payload.kind,
        resolver=dns_resolver,
    )

    dest_id = str(uuid.uuid4())
    secret_ct = None
    if payload.secret:
        secret_ct = encrypt_webhook_secret(
            config.data_encryption_key,
            dest_id,
            payload.server_id,
            payload.secret,
        )

    created = store.create_webhook_destination(
        destination_id=dest_id,
        server_id=payload.server_id,
        name=payload.name,
        kind=payload.kind,
        url=normalized_url,
        secret_ciphertext=secret_ct,
        allow_private_room_codes=payload.allow_private_room_codes,
        event_types=list(payload.event_types),
        created_by_admin_id=admin["admin_id"],
        request_id=get_request_id(request),
    )
    return JSONResponse(status_code=201, content=created, headers={"Cache-Control": "no-store"})


@router.get("/webhooks")
def get_admin_webhooks(
    request: Request,
    server_id: str = Query(..., min_length=2, max_length=63),
    admin: Dict[str, Any] = Depends(require_admin_principal),
) -> JSONResponse:
    store: SqliteStore = request.app.state.store
    require_server_scope(store, admin, server_id, "webhooks:read")
    items = store.list_webhook_destinations(server_id, include_secrets=False)
    return JSONResponse(status_code=200, content={"webhooks": items}, headers={"Cache-Control": "no-store"})


@router.delete("/webhooks/{destination_id}")
def delete_admin_webhook(
    destination_id: str,
    request: Request,
    admin: Dict[str, Any] = Depends(require_admin_principal),
) -> JSONResponse:
    store: SqliteStore = request.app.state.store
    existing = store.get_webhook_destination_raw(destination_id)
    if not existing:
        raise ApiError(404, "NOT_FOUND", "Webhook destination not found.")
    require_server_scope(store, admin, existing["server_id"], "webhooks:write")
    res = store.delete_webhook_destination(destination_id, admin["admin_id"], get_request_id(request))
    return JSONResponse(status_code=200, content=res, headers={"Cache-Control": "no-store"})
