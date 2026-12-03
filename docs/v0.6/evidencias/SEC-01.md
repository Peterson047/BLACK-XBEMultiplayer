# Evidência — SEC-01 (Modelo de ameaça, identidade técnica anônima, vínculo gateway→jogo e contratos F4)

- **ID / executor / data e fuso:** `SEC-01` / `worker_sec01_r2`, `worker_sec01_r3`, revisão `auditor_sec01_r1` + painel adversarial Iteração 1 e fechamento `8c8a2a2b` / 23/11/2026, America/Sao_Paulo
- **Base HEAD / branch / worktree:** `bf09d85` / `codex/v0.6` / `/home/peterson/.codex/worktrees/b21f/BLACK-Coop`
- **Entregáveis:**
  - `docs/v0.6/SEGURANCA-F4.md` (~48 KB): modelo de ameaça completo, separação estrita em 3 conceitos (ID público opaco `blk_<24hex>` + apelido sanitizado, credencial autenticada JWT/ticket, autorização por papel/escopo), semântica explícita de perda/recuperação, protocolo de vínculo gateway→nativo (`BKAU`/`BKAR` + `ParticipantRef` + `--trusted-bridge`), separação dos planos de tick/controle/notificação e matriz de falhas *fail-closed*.
  - `docs/v0.6/CONTRATOS-F4.md` (~52 KB): contratos SQL (`public` + `black_internal`), grants por coluna, HTTP `/api/v1` (público, jogador, serviço, admin MFA `aal2` + `If-Match` + idempotência `payload_hash`), formato de fio `BLACK-JOIN-TICKET-V1` e assinatura/verificação anti-poisoning de webhooks + defesa SSRF.
- **Revisão independente e remediação:**
  - Iteração 1 auditada por 5 agentes independentes (`auditor_sec01_r1` CLEAN; `reviewer_sec01_r1`, `critic_sec01_r1`, `challenger_sec01_r1`, `challenger_sec01_r2`).
  - Todos os apontamentos Críticos/Altos/Médios/Baixos foram remediados na Iteração 2 por `worker_sec01_r3` e validados contra `postgres:16-alpine` (`PG16_ALL_CHECKS_PASSED`) e `tests/test_f4_db_rls.py`.
- **Verificações executadas / exit code:**
  - `git diff --check` → `EXIT 0`
  - Varredura de segredos em `docs/v0.6/SEGURANCA-F4.md` e `docs/v0.6/CONTRATOS-F4.md` → `EXIT 0` (`0` hits)
  - `python3 tests/test_f4_db_rls.py -v` → `EXIT 0` (`Ran 6 tests in 7.804s — OK`)
- **Reserva liberada por:** `8c8a2a2b`
