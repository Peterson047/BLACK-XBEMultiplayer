# Evidência — EVT-01 (Notificador Discord integrado ao empacotamento 0.6 sem segredos)

- **ID / executor / data e fuso:** `EVT-01` / `8c8a2a2b` / 23/11/2026, America/Sao_Paulo
- **Base HEAD / branch / worktree:** `bf09d85` / `codex/v0.6` / `/home/peterson/.codex/worktrees/b21f/BLACK-Coop`
- **Objetivo e critérios aceitos:**
  - Revisar e endurecer o notificador Discord recuperado (`deploy/discord-notify/black_discord_notify.py`) mantendo batch de 60 s, throttle por jogador (600 s) e limite horário (20/h), sem IPs nem menções (`allowed_mentions: []`).
  - Validar rigorosamente a URL do webhook (`valid_webhook_url`, rejeitando HTTP, localhost, IPs internos/metadata e userinfo — proteção contra SSRF).
  - Integrar `deploy/discord-notify/` ao empacotamento `deploy/release/build-bundle.py` excluindo estritamente qualquer `.env` / segredo real.
  - Nunca enviar notificações reais nem tocar produção durante testes.
- **Arquivos modificados:**
  - `deploy/discord-notify/black_discord_notify.py`
  - `deploy/discord-notify/discord-notify.env.example`
  - `deploy/release/build-bundle.py`
  - `tests/test_discord_notify.py`
- **Comandos executados / exit code:**
  - `python3 tests/test_discord_notify.py` → `EXIT 0` (`Ran 10 tests ... OK`, incluindo SSRF guard, tag `v0.6.0-rc1` e ausência de `.env`)
  - `printf '...' | python3 deploy/discord-notify/black_discord_notify.py --stdin --dry-run` → `EXIT 0` (JSON válido, sem IP nem segredo)
  - `python3 tests/test_release_bundle.py` → `EXIT 0` (confirma inclusão de `deploy/discord-notify/` no bundle e rejeição de `.env`)
- **Pendências / observação:** `EVT-02` (outbox/eventos autoritativos + API) continua separado na trilha F4 (`SEC-01` → `API-01`).
- **Reserva liberada por:** `8c8a2a2b`
