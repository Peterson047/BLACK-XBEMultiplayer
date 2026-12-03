# Evidência — ADM-01 (Autenticação Admin isolada com MFA/TOTP + Escopos por Servidor + Concorrência `If-Match` + Moderação Tipada + `server/admin_ui/`)

- **ID / executor / data e fuso:** `ADM-01` / `8c8a2a2b` / 23/11/2026, America/Sao_Paulo
- **Base HEAD / branch / worktree:** `bf09d85` / `codex/v0.6` / `/home/peterson/.codex/worktrees/b21f/BLACK-Coop`
- **Objetivo e critérios aceitos:**
  - Separar identidade administrativa (`aud="black-admin-v1"`) da identidade de jogador (`aud="black-player-v1"` recusado com `403 FORBIDDEN`).
  - Exigir senha (`scrypt` com verificação dummy em tempo constante) + MFA TOTP RFC 6238 (`aal2`, segredo TOTP cifrado em repouso com AEAD AES-256-GCM e proteção anti-replay atômica por `last_totp_step`), suportando cookie `HttpOnly; Secure; SameSite=Strict` + `X-CSRF-Token` vinculado ao `jti` ou Bearer token.
  - Garantir autorização granular por `(admin_id, server_id, escopo)` via `admin_server_scopes` (`403 SERVER_SCOPE_DENIED` ao tentar acessar outro servidor).
  - Implementar `GET` e `PATCH /api/v1/admin/servers/{server_id}/config` com schema fechado (`ServerConfigPayload`), validação estrita de `If-Match` (`428 PRECONDITION_REQUIRED` se ausente, `400 BAD_REQUEST` se `*`/`W/`/sem aspas/zeros à esquerda, `422` se divergente de `expected_revision`), idempotência por `(server_id, request_id)` + `payload_hash` (`409 IDEMPOTENCY_CONFLICT` em payload divergente), concorrência otimista (`409 CONFLICT`), rollback sem incrementar `desired_revision` quando o Control Agent está indisponível (`503 CONTROL_AGENT_UNAVAILABLE`) e convergência monotônica de `effective_revision` via `/service/servers/{id}/config/ack`.
  - Implementar moderação tipada por `(server_instance_id, connection_id, slot)` (`422` se enviar apenas `slot`, `409 PARTICIPANT_NOT_ACTIVE` se o jogador desconectou ou o slot foi reutilizado por nova conexão), ban/unban transacional refletido na emissão de join tickets (`403 PLAYER_BANNED`) e trilha imutável em `admin_audit_log`.
  - Criar painel administrativo estático e isolado em `server/admin_ui/` (`index.html`, `admin.css`, `admin.mjs`), separado do cliente do jogo `web/` e do menu F10.
- **Entregáveis:**
  - `server/control_plane/{admin_auth,control_agent,routes_admin}.py`
  - `server/admin_ui/{index.html,admin.css,admin.mjs}`
  - `tests/test_f4_admin.py`
- **Comandos executados / exit code:**
  - `python3 -m unittest -v tests/test_f4_admin.py` → `EXIT 0` (`Ran 3 tests in 0.426s — OK`)
  - `git diff --check` → `EXIT 0`
- **Reserva liberada por:** `8c8a2a2b`
