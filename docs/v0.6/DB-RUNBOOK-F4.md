# BLACK Online 0.6 — Runbook de Banco de Dados, RLS, Retenção e Rollback (`DB-01`)

## 1. Visão Geral

As migrações da Fase F4 residem em:
- **Up-migration:** `supabase/migrations/0001_f4_core.sql`
- **Down-migration (rollback):** `supabase/rollbacks/0001_f4_core.down.sql`
- **Suíte de testes automatizados (PostgreSQL 16 efêmero):** `tests/test_f4_db_rls.py`

## 2. Aplicação e Verificação Local (Docker PostgreSQL 16)

```bash
python3 tests/test_f4_db_rls.py
```

O teste sobe um container efêmero `postgres:16-alpine` vinculado exclusivamente a `127.0.0.1:0:5432`, aplica `0001_f4_core.sql`, executa os testes positivos e negativos de RLS, grants por coluna, triggers de imutabilidade, poda e ciclo `down` -> `up`, e destrói o container ao final.

## 3. Política de Retenção e Poda (`Pruning`)

A função `SELECT black_internal.prune_expired_records();` deve ser executada periodicamente pelo worker de manutenção:
- `black_internal.join_tickets_used`: remove registros com `expires_at < now() - interval '1 hour'`.
- `black_internal.token_revocations`: remove registros com `expires_at < now() - interval '24 hours'`.
- `black_internal.webhook_deliveries`: remove registros com `created_at < now() - interval '30 days'`.
- `black_internal.event_outbox`: remove `delivered` com mais de 14 dias e `dead_letter` com mais de 30 dias.
- `black_internal.admin_audit_log`: **append-only (imutável)** por trigger (`trg_admin_audit_log_immutable`); retenção mínima de 365 dias e preservada mesmo após `DELETE /api/v1/me` de jogadores.

## 4. Procedimento de Backup e Rollback

> **Importante (`docs/v0.6/VALIDACAO.md` §6):** Reverter apenas a imagem Docker do servidor não desfaz alterações de schema no PostgreSQL/Supabase.

1. **Antes de qualquer migração ou rollback em staging/produção:**
   ```bash
   pg_dump --format=custom --file="backup_pre_f4_$(date -u +%Y%m%dT%H%M%SZ).dump" "$DATABASE_URL"
   ```
2. **Para reverter `0001_f4_core.sql` em ambiente isolado:**
   ```bash
   psql -v ON_ERROR_STOP=1 "$DATABASE_URL" -f supabase/rollbacks/0001_f4_core.down.sql
   ```
