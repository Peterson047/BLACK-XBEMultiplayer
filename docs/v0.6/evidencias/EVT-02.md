# Evidência — EVT-02 (Outbox Persistente de Eventos Autoritativos, Consumidor Discord Compatível, Webhooks Assinados HMAC-SHA256 e Defesa Anti-SSRF)

- **ID / executor / data e fuso:** `EVT-02` / `8c8a2a2b` / 23/11/2026, America/Sao_Paulo
- **Base HEAD / branch / worktree:** `bf09d85` / `codex/v0.6` / `/home/peterson/.codex/worktrees/b21f/BLACK-Coop`
- **Objetivo e critérios aceitos:**
  - Implementar outbox persistente para eventos autoritativos (`player.joined`, `player.left`, `room.created`, `match.finished`, `config.applied`) com idempotência por `event_id`, backoff exponencial limitado, respeito a `429 Retry-After` (`<= 60 s`), transição para `dead_letter` após 8 tentativas e teto de pendências que preserva `match_results`.
  - Garantir a invariante estrita `AND` de privacidade de salas co-op: `room_code` é removido (`null`) em toda entrega (webhook genérico ou consumidor Discord) exceto quando `envelope.visibility == "public_notice"` **e** `data.visibility == "public_notice"` **e** `destination.allow_private_room_codes == True`.
  - Implementar assinatura HMAC-SHA256 sobre os bytes brutos (`raw_body_bytes`) com `X-Black-Event-Id`, `X-Black-Event-Type`, `X-Black-Timestamp` e `X-Black-Signature-256`, além de verificador de receptor na ordem anti-poisoning (formato -> janela `[-300s, +60s]` -> `hmac.compare_digest` **antes** de consultar/gravar no cache anti-replay -> cache anti-replay `TTL >= 3600s` -> parse JSON).
  - Implementar defesa anti-SSRF na inscrição (`POST /api/v1/admin/webhooks`) e no momento da entrega: `https://` obrigatório, porta `443` apenas, proibição de credenciais/fragmentos/IPs literais, resolução DNS bloqueando loopback, RFC1918, link-local/metadata cloud (`169.254.169.254`), CGNAT, multicast, IPv6 mapeado (`::ffff:0:0/96`) e NAT64 (`64:ff9b::/96`), proibição de redirects HTTP (`3xx`) e redação de segredos (`secret_redacted: true`, `url_preview`).
  - Integrar `OutboxDiscordConsumer` reutilizando a formatação tática, sanitização `clean_name()`, janela TDM de 60 s, dedup de 600 s e limite de 20 msgs/hora de `deploy/discord-notify/black_discord_notify.py` sem exigir Docker socket.
- **Entregáveis:**
  - `server/control_plane/{ssrf,webhooks,discord_consumer,outbox,routes_webhooks}.py`
  - `tests/test_f4_outbox_webhooks.py`, `tests/test_f4_e2e_adversarial.py`
- **Comandos executados / exit code:**
  - `python3 -m unittest -v tests/test_f4_outbox_webhooks.py` → `EXIT 0` (`Ran 4 tests in 0.335s — OK`)
  - `python3 -m unittest -v tests/test_f4_e2e_adversarial.py` → `EXIT 0` (`Ran 3 tests in 0.088s — OK`)
  - `python3 tests/test_discord_notify.py` → `EXIT 0` (`Ran 11 tests in 0.001s — OK`)
  - `git diff --check` → `EXIT 0`
- **Reserva liberada por:** `8c8a2a2b`
