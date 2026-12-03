# BLACK Online 0.6 — Contratos Travados da Fase F4 (`DB-01`, `API-01`, `ADM-01`, `EVT-02`, `M-E2E-SEC`)

- **Milestone:** `M-SEC-01` (`SEC-01`)
- **Consumidores:** `M-DB-01`, `M-API-01`, `M-ADM-01`, `M-EVT-02`, `M-E2E-SEC`
- **Documento arquitetural irmão:** `docs/v0.6/SEGURANCA-F4.md`

---

## 1. Contrato de Schema SQL, Grants e RLS (`supabase/migrations/`)

### 1.1 Organização de Migrações, Rollback e Papéis

- **Migrações (up):** `supabase/migrations/0001_f4_core.sql` (novas migrações incrementam `0002_...`, sempre por escritor único serializado).
- **Rollbacks (down):** `supabase/rollbacks/0001_f4_core.down.sql` (acompanha cada migração com remoção ordenada respeitando FKs e nota explícita de que rollback de container não reverte schema incompatível sem backup/restore).
- **Papéis PostgreSQL:**
  - `anon` (`NOLOGIN`): requisições não autenticadas (zero acesso direto de escrita/leitura a dados privados).
  - `authenticated` (`NOLOGIN`): jogadores anônimos autenticados via JWT; acesso estritamente limitado às próprias linhas e colunas em `public.player_profiles` (`SELECT` e `UPDATE (nickname)` apenas — **`INSERT` direto revogado**) e `public.player_preferences`.
  - `service_role` / `black_service` (`CREATE ROLE black_service NOLOGIN BYPASSRLS;`): usada exclusivamente pelo Control Plane e Outbox Worker; ignora/contorna RLS (e possui policies explícitas `FOR ALL TO black_service` para ambientes sem `BYPASSRLS`), portanto **toda rota** do Control Plane revalida posse e escopo.
- **Compatibilidade Supabase vs. PostgreSQL 16 efêmero (`postgres:16-alpine`):**
  - Em ambientes PostgreSQL 16 locais de teste (sem stack Supabase Auth completo), a migração de bootstrap de teste cria o schema `auth` (se ausente) com `auth.uid()` retornando `NULLIF(current_setting('request.jwt.claim.sub', true), '')::uuid` e `auth.jwt()` retornando `COALESCE(NULLIF(current_setting('request.jwt.claims', true), '')::jsonb, '{}'::jsonb)` (evitando erro `22P02` em GUC vazia `''`), e concede `GRANT USAGE ON SCHEMA auth TO authenticated, black_service;` + `GRANT EXECUTE ON FUNCTION auth.uid(), auth.jwt() TO authenticated, black_service;`.
  - **Regra absoluta de colunas:** consultas executadas como `authenticated` **devem enumerar colunas explicitamente** (proibido `SELECT *` ou `RETURNING *`, pois `deleted_at` é excluída do `GRANT SELECT`).
  - **Regra absoluta de autorização:** nenhuma policy RLS ou constraint pode ler `auth.jwt() -> 'user_metadata'`.

### 1.2 Schemas e Tabelas

#### Schema `public` (exposto sob RLS estrito + grants por coluna)

1. **`public.player_profiles`**
   - `id uuid PRIMARY KEY` — igual a `auth.uid()` (imutável).
   - `public_id text NOT NULL UNIQUE CHECK (public_id ~ '^blk_[0-9a-f]{24}$')` — identificador público opaco gerado server-side por `black_service` (CSPRNG, imutável).
   - `nickname text NOT NULL CHECK (char_length(nickname) BETWEEN 1 AND 24 AND nickname !~ E'[\\x01-\\x1F\\x7F\\u0080-\\u009F\\u200B-\\u200F\\u202A-\\u202E\\u2066-\\u2069\\uFEFF]')` (rejeita controles C0, DEL, C1 e controles Bidi/invisíveis).
   - `created_at timestamptz NOT NULL DEFAULT now()` (imutável)
   - `updated_at timestamptz NOT NULL DEFAULT now()`
   - `deleted_at timestamptz NULL`

2. **`public.player_preferences`**
   - `player_id uuid NOT NULL REFERENCES public.player_profiles(id) ON DELETE CASCADE`
   - `mode text NOT NULL CHECK (mode IN ('tdm', 'coop', 'global'))`
   - `schema_version integer NOT NULL DEFAULT 1 CHECK (schema_version >= 1 AND schema_version <= 100)`
   - `settings jsonb NOT NULL DEFAULT '{}'::jsonb CHECK (jsonb_typeof(settings) = 'object' AND pg_column_size(settings) <= 8192 AND NOT (settings ?| ARRAY['health_regeneration','frag_limit','time_limit_min','grenades','max_players','damage_multiplier','team_override','admin','role']))`
   - `updated_at timestamptz NOT NULL DEFAULT now()`
   - `PRIMARY KEY (player_id, mode)`

#### Schema `black_internal` (privado — **ZERO grants** para `anon` e `authenticated`)

3. **`black_internal.servers`**
   - `server_id text PRIMARY KEY CHECK (server_id ~ '^[a-z0-9][a-z0-9_-]{1,62}$')`
   - `name text NOT NULL CHECK (char_length(name) BETWEEN 1 AND 64)`
   - `mode text NOT NULL CHECK (mode IN ('tdm', 'coop'))`
   - `region text NOT NULL DEFAULT 'default' CHECK (char_length(region) BETWEEN 1 AND 32)`
   - `enabled boolean NOT NULL DEFAULT true`
   - `created_at timestamptz NOT NULL DEFAULT now()`

4. **`black_internal.server_credentials`**
   - `credential_id uuid PRIMARY KEY`
   - `server_id text NOT NULL REFERENCES black_internal.servers(server_id) ON DELETE CASCADE`
   - `token_hash text NOT NULL UNIQUE` — SHA-256 hex do segredo do servidor (nunca texto puro)
   - `active boolean NOT NULL DEFAULT true`
   - `expires_at timestamptz NULL`
   - `rotated_at timestamptz NULL`
   - `created_at timestamptz NOT NULL DEFAULT now()`

5. **`black_internal.server_instances`**
   - `instance_id uuid PRIMARY KEY`
   - `server_id text NOT NULL REFERENCES black_internal.servers(server_id)`
   - `server_run_id text NOT NULL UNIQUE CHECK (server_run_id ~ '^[0-9a-f]{32}$')`
   - `mode text NOT NULL CHECK (mode IN ('tdm', 'coop'))`
   - `map_name text NOT NULL CHECK (char_length(map_name) BETWEEN 1 AND 64)`
   - `max_players integer NOT NULL CHECK (max_players BETWEEN 1 AND 8)`
   - `current_players integer NOT NULL DEFAULT 0 CHECK (current_players >= 0 AND current_players <= max_players)`
   - `status text NOT NULL CHECK (status IN ('starting', 'online', 'draining', 'offline'))`
   - `started_at timestamptz NOT NULL DEFAULT now()`
   - `last_heartbeat_at timestamptz NOT NULL DEFAULT now()`
   - `ended_at timestamptz NULL`

6. **`black_internal.participations`**
   - `participation_id uuid PRIMARY KEY`
   - `instance_id uuid NOT NULL REFERENCES black_internal.server_instances(instance_id)`
   - `player_id uuid NOT NULL`
   - `public_id text NOT NULL CHECK (public_id ~ '^blk_[0-9a-f]{24}$')`
   - `connection_id bigint NOT NULL CHECK (connection_id > 0)`
   - `slot smallint NOT NULL CHECK (slot >= 0 AND slot < 8)`
   - `ticket_jti text NULL` (preenchido por `/service/tickets/consume` ou `/service/participations/bind`; nunca exposto em `event_outbox.payload`)
   - `joined_at timestamptz NOT NULL DEFAULT now()`
   - `left_at timestamptz NULL`
   - `leave_reason text NULL CHECK (leave_reason IS NULL OR char_length(leave_reason) <= 64)`
   - `UNIQUE (instance_id, connection_id)`
   - Índice único parcial para impedir dois vínculos ativos no mesmo slot: `CREATE UNIQUE INDEX uq_active_slot ON black_internal.participations (instance_id, slot) WHERE left_at IS NULL;`

7. **`black_internal.match_results`**
   - `match_id uuid PRIMARY KEY`
   - `instance_id uuid NOT NULL REFERENCES black_internal.server_instances(instance_id)`
   - `external_match_seq bigint NOT NULL CHECK (external_match_seq >= 0)`
   - `mode text NOT NULL CHECK (mode IN ('tdm', 'coop'))`
   - `map_name text NOT NULL CHECK (char_length(map_name) BETWEEN 1 AND 64)`
   - `reason smallint NOT NULL CHECK (reason BETWEEN 0 AND 16)`
   - `winner smallint NOT NULL CHECK (winner BETWEEN 0 AND 3)`
   - `score_a integer NOT NULL CHECK (score_a >= 0)`
   - `score_b integer NOT NULL CHECK (score_b >= 0)`
   - `participant_stats jsonb NOT NULL DEFAULT '[]'::jsonb`
   - `finished_at timestamptz NOT NULL DEFAULT now()`
   - `UNIQUE (instance_id, external_match_seq)`

8. **`black_internal.server_configs`**
   - `server_id text PRIMARY KEY REFERENCES black_internal.servers(server_id)`
   - `desired_revision bigint NOT NULL DEFAULT 1 CHECK (desired_revision >= 1)`
   - `desired_config jsonb NOT NULL`
   - `effective_revision bigint NOT NULL DEFAULT 0 CHECK (effective_revision >= 0)`
   - `effective_config jsonb NOT NULL DEFAULT '{}'::jsonb`
   - `restart_required boolean NOT NULL DEFAULT false`
   - `restart_required_fields jsonb NOT NULL DEFAULT '[]'::jsonb`
   - `updated_by_admin_id uuid NULL`
   - `updated_at timestamptz NOT NULL DEFAULT now()`
   - `applied_at timestamptz NULL`

9. **`black_internal.server_config_revisions`**
   - `id bigint GENERATED ALWAYS AS IDENTITY PRIMARY KEY`
   - `server_id text NOT NULL REFERENCES black_internal.servers(server_id)`
   - `revision bigint NOT NULL CHECK (revision >= 1)`
   - `request_id text NOT NULL`
   - `payload_hash text NOT NULL CHECK (payload_hash ~ '^[0-9a-f]{64}$')` — SHA-256 canônico de `{expected_revision, config}` para detecção de conflito de idempotência
   - `config jsonb NOT NULL`
   - `author_admin_id uuid NOT NULL`
   - `status text NOT NULL CHECK (status IN ('desired', 'applied', 'rejected'))`
   - `error_message text NULL`
   - `created_at timestamptz NOT NULL DEFAULT now()`
   - `acked_at timestamptz NULL`
   - `UNIQUE (server_id, revision)`
   - `UNIQUE (server_id, request_id)`

10. **`black_internal.admin_users`**
    - `admin_id uuid PRIMARY KEY`
    - `handle text NOT NULL UNIQUE CHECK (char_length(handle) BETWEEN 3 AND 64)`
    - `password_hash text NOT NULL` — KDF `Argon2id` (ou `scrypt`) com sal aleatório por admin
    - `totp_secret_encrypted text NOT NULL` — cifrado com **AEAD AES-256-GCM** (`BLACK_DATA_ENCRYPTION_KEY`, nonce 96 bits, prefixo de versão `v1:`, AAD `admin_totp:<admin_id>`)
    - `last_totp_step bigint NULL` — persistência atômica anti-replay do último passo TOTP aceito (`WHERE last_totp_step IS NULL OR last_totp_step < $step`)
    - `mfa_enabled boolean NOT NULL DEFAULT true`
    - `active boolean NOT NULL DEFAULT true`
    - `created_at timestamptz NOT NULL DEFAULT now()`

11. **`black_internal.admin_server_scopes`**
    - `admin_id uuid NOT NULL REFERENCES black_internal.admin_users(admin_id) ON DELETE CASCADE`
    - `server_id text NOT NULL REFERENCES black_internal.servers(server_id) ON DELETE CASCADE`
    - `scopes text[] NOT NULL CHECK (scopes <@ ARRAY['config:read','config:write','moderation:execute','webhooks:read','webhooks:write','audit:read','outbox:read']::text[])`
    - `PRIMARY KEY (admin_id, server_id)`

12. **`black_internal.admin_audit_log`** (somente inserção — imutável)
    - `audit_id bigint GENERATED ALWAYS AS IDENTITY PRIMARY KEY`
    - `occurred_at timestamptz NOT NULL DEFAULT now()`
    - `request_id text NOT NULL`
    - `admin_id uuid NULL`
    - `server_id text NULL`
    - `action text NOT NULL CHECK (char_length(action) BETWEEN 1 AND 64)`
    - `target_ref jsonb NULL`
    - `before_revision bigint NULL`
    - `after_revision bigint NULL`
    - `outcome text NOT NULL CHECK (outcome IN ('allowed', 'denied', 'conflict', 'failed'))`
    - `details jsonb NOT NULL DEFAULT '{}'::jsonb`

13. **`black_internal.token_revocations`**
    - `jti text PRIMARY KEY`
    - `subject_type text NOT NULL CHECK (subject_type IN ('player', 'admin', 'service'))`
    - `subject_id text NOT NULL`
    - `revoked_at timestamptz NOT NULL DEFAULT now()`
    - `expires_at timestamptz NOT NULL`
    - `reason text NOT NULL DEFAULT 'revoked'`

14. **`black_internal.join_tickets_used`**
    - `jti text PRIMARY KEY`
    - `instance_id uuid NOT NULL`
    - `player_id uuid NOT NULL`
    - `consumed_at timestamptz NOT NULL DEFAULT now()`
    - `expires_at timestamptz NOT NULL`

15. **`black_internal.moderation_actions`**
    - `action_id uuid PRIMARY KEY`
    - `request_id text NOT NULL UNIQUE`
    - `server_id text NOT NULL REFERENCES black_internal.servers(server_id)`
    - `instance_id uuid NOT NULL REFERENCES black_internal.server_instances(instance_id)`
    - `connection_id bigint NOT NULL CHECK (connection_id > 0)`
    - `slot smallint NOT NULL CHECK (slot >= 0 AND slot < 8)`
    - `target_player_id uuid NULL`
    - `target_public_id text NULL`
    - `action_type text NOT NULL CHECK (action_type IN ('kick', 'ban'))`
    - `reason text NOT NULL CHECK (char_length(reason) BETWEEN 1 AND 160)`
    - `duration_seconds integer NOT NULL DEFAULT 0 CHECK (duration_seconds >= 0 AND duration_seconds <= 2592000)`
    - `admin_id uuid NOT NULL REFERENCES black_internal.admin_users(admin_id)`
    - `status text NOT NULL CHECK (status IN ('pending', 'applied', 'rejected_stale_participant', 'failed'))`
    - `created_at timestamptz NOT NULL DEFAULT now()`
    - `acked_at timestamptz NULL`

16. **`black_internal.event_outbox`**
    - `outbox_id bigint GENERATED ALWAYS AS IDENTITY PRIMARY KEY`
    - `event_id uuid NOT NULL UNIQUE`
    - `event_type text NOT NULL CHECK (event_type IN ('player.joined', 'player.left', 'room.created', 'match.finished', 'config.applied'))`
    - `server_id text NOT NULL`
    - `instance_id uuid NOT NULL`
    - `revision bigint NULL`
    - `visibility text NOT NULL DEFAULT 'private' CHECK (visibility IN ('public', 'private', 'public_notice', 'internal'))`
    - `payload jsonb NOT NULL`
    - `status text NOT NULL DEFAULT 'pending' CHECK (status IN ('pending', 'delivering', 'delivered', 'dead_letter'))`
    - `attempts integer NOT NULL DEFAULT 0 CHECK (attempts >= 0)`
    - `next_attempt_at timestamptz NOT NULL DEFAULT now()`
    - `last_error text NULL`
    - `created_at timestamptz NOT NULL DEFAULT now()`
    - `delivered_at timestamptz NULL`

17. **`black_internal.webhook_destinations`**
    - `destination_id uuid PRIMARY KEY`
    - `server_id text NOT NULL REFERENCES black_internal.servers(server_id) ON DELETE CASCADE`
    - `name text NOT NULL CHECK (char_length(name) BETWEEN 1 AND 64)`
    - `kind text NOT NULL CHECK (kind IN ('discord', 'generic'))`
    - `url text NOT NULL CHECK (url ~ '^https://')`
    - `secret_ciphertext text NULL` — cifrado com **AEAD AES-256-GCM** (`BLACK_DATA_ENCRYPTION_KEY`, AAD `webhook_secret:<destination_id>:<server_id>`)
    - `enabled boolean NOT NULL DEFAULT true`
    - `allow_private_room_codes boolean NOT NULL DEFAULT false`
    - `event_types text[] NOT NULL`
    - `created_by_admin_id uuid NOT NULL REFERENCES black_internal.admin_users(admin_id)`
    - `created_at timestamptz NOT NULL DEFAULT now()`
    - `updated_at timestamptz NOT NULL DEFAULT now()`
    - `CHECK (kind <> 'generic' OR secret_ciphertext IS NOT NULL)`

18. **`black_internal.webhook_deliveries`**
    - `delivery_id bigint GENERATED ALWAYS AS IDENTITY PRIMARY KEY`
    - `event_id uuid NOT NULL REFERENCES black_internal.event_outbox(event_id) ON DELETE CASCADE`
    - `destination_id uuid NOT NULL REFERENCES black_internal.webhook_destinations(destination_id) ON DELETE CASCADE`
    - `status text NOT NULL CHECK (status IN ('pending', 'delivered', 'failed', 'dead_letter'))`
    - `attempt integer NOT NULL DEFAULT 0`
    - `http_status integer NULL`
    - `error_message text NULL`
    - `created_at timestamptz NOT NULL DEFAULT now()`
    - `delivered_at timestamptz NULL`
    - `UNIQUE (event_id, destination_id)`

19. **`black_internal.server_bans`**
    - `ban_id uuid PRIMARY KEY`
    - `server_id text NOT NULL REFERENCES black_internal.servers(server_id) ON DELETE CASCADE`
    - `player_id uuid NOT NULL`
    - `public_id text NOT NULL CHECK (public_id ~ '^blk_[0-9a-f]{24}$')`
    - `reason text NOT NULL CHECK (char_length(reason) BETWEEN 1 AND 160)`
    - `banned_by_admin_id uuid NOT NULL REFERENCES black_internal.admin_users(admin_id)`
    - `created_at timestamptz NOT NULL DEFAULT now()`
    - `expires_at timestamptz NULL`
    - `revoked_at timestamptz NULL`
    - Índice parcial de busca ativa: `CREATE INDEX idx_server_bans_active ON black_internal.server_bans (server_id, player_id) WHERE revoked_at IS NULL;`

20. **`black_internal.subject_revocations`**
    - `subject_type text NOT NULL CHECK (subject_type IN ('player', 'admin', 'service'))`
    - `subject_id text NOT NULL`
    - `revoked_before timestamptz NOT NULL DEFAULT now()`
    - `reason text NOT NULL DEFAULT 'revoked'`
    - `updated_at timestamptz NOT NULL DEFAULT now()`
    - `PRIMARY KEY (subject_type, subject_id)`

### 1.3 Grants Mínimos, RLS e Triggers de Imutabilidade

```sql
REVOKE ALL ON SCHEMA public FROM PUBLIC, anon, authenticated;
GRANT USAGE ON SCHEMA public TO authenticated, black_service;

REVOKE ALL ON SCHEMA black_internal FROM PUBLIC, anon, authenticated;
GRANT USAGE ON SCHEMA black_internal TO black_service;
GRANT ALL ON ALL TABLES IN SCHEMA black_internal TO black_service;
GRANT USAGE, SELECT ON ALL SEQUENCES IN SCHEMA black_internal TO black_service;

REVOKE ALL ON ALL FUNCTIONS IN SCHEMA public, black_internal FROM PUBLIC, anon, authenticated;
ALTER DEFAULT PRIVILEGES IN SCHEMA public, black_internal
  REVOKE EXECUTE ON FUNCTIONS FROM PUBLIC, anon, authenticated;

-- Grants por coluna em public.player_profiles (sem INSERT direto para authenticated)
REVOKE ALL ON public.player_profiles FROM PUBLIC, anon, authenticated;
GRANT SELECT (id, public_id, nickname, created_at, updated_at) ON public.player_profiles TO authenticated;
GRANT UPDATE (nickname) ON public.player_profiles TO authenticated;
GRANT ALL ON public.player_profiles TO black_service;

-- Grants por coluna em public.player_preferences
REVOKE ALL ON public.player_preferences FROM PUBLIC, anon, authenticated;
GRANT SELECT (player_id, mode, schema_version, settings, updated_at) ON public.player_preferences TO authenticated;
GRANT INSERT (player_id, mode, schema_version, settings) ON public.player_preferences TO authenticated;
GRANT UPDATE (schema_version, settings) ON public.player_preferences TO authenticated;
GRANT ALL ON public.player_preferences TO black_service;

-- RLS Deny-by-default
ALTER TABLE public.player_profiles ENABLE ROW LEVEL SECURITY;
ALTER TABLE public.player_profiles FORCE ROW LEVEL SECURITY;
ALTER TABLE public.player_preferences ENABLE ROW LEVEL SECURITY;
ALTER TABLE public.player_preferences FORCE ROW LEVEL SECURITY;

CREATE POLICY player_profiles_service_all ON public.player_profiles
  FOR ALL TO black_service
  USING (true)
  WITH CHECK (true);

CREATE POLICY player_profiles_select_own ON public.player_profiles
  FOR SELECT TO authenticated
  USING (id = auth.uid() AND deleted_at IS NULL);

CREATE POLICY player_profiles_update_own ON public.player_profiles
  FOR UPDATE TO authenticated
  USING (id = auth.uid() AND deleted_at IS NULL)
  WITH CHECK (id = auth.uid() AND deleted_at IS NULL);

CREATE POLICY player_preferences_service_all ON public.player_preferences
  FOR ALL TO black_service
  USING (true)
  WITH CHECK (true);

CREATE POLICY player_preferences_select_own ON public.player_preferences
  FOR SELECT TO authenticated
  USING (player_id = auth.uid());

CREATE POLICY player_preferences_insert_own ON public.player_preferences
  FOR INSERT TO authenticated
  WITH CHECK (player_id = auth.uid());

CREATE POLICY player_preferences_update_own ON public.player_preferences
  FOR UPDATE TO authenticated
  USING (player_id = auth.uid())
  WITH CHECK (player_id = auth.uid());
```

Triggers obrigatórios (sem `SECURITY DEFINER` inseguro; sempre com `SET search_path = pg_catalog, public, black_internal`):
- `trg_player_profiles_immutable_identity` (`BEFORE UPDATE` em `public.player_profiles`): falha com `42501` se `NEW.id <> OLD.id`, `NEW.public_id <> OLD.public_id` ou `NEW.created_at <> OLD.created_at`; atualiza `NEW.updated_at = now()`.
- `trg_player_preferences_touch_updated_at` (`BEFORE UPDATE` em `public.player_preferences`): atualiza `NEW.updated_at = now()` em `UPDATE` e `INSERT ... ON CONFLICT DO UPDATE`.
- `trg_admin_audit_log_immutable` (`BEFORE UPDATE OR DELETE` em `black_internal.admin_audit_log`): sempre dispara `RAISE EXCEPTION 'admin_audit_log is append-only' USING ERRCODE = '42501'`.

### 1.4 Retenção, Poda (`Pruning`) e Overflow do Outbox

| Tabela | Retenção padrão | Regra de poda / overflow |
| --- | --- | --- |
| `black_internal.join_tickets_used` | `expires_at + interval '1 hour'` | `DELETE WHERE expires_at < now() - interval '1 hour'` |
| `black_internal.token_revocations` | `expires_at + interval '24 hours'` | `DELETE WHERE expires_at < now() - interval '24 hours'` |
| `black_internal.event_outbox` | `delivered`: 14 dias; `dead_letter`: 30 dias | Cap de `10.000` linhas pendentes: poda `delivered`/`dead_letter` antigos primeiro e, se ainda acima do cap, descarta pendentes não-críticos mais antigos (`player.joined`/`player.left`) sem nunca bloquear `match_results` |
| `black_internal.webhook_deliveries` | 30 dias | Poda em cascata com `event_outbox` ou `created_at < now() - interval '30 days'` |
| `black_internal.admin_audit_log` | **>= 365 dias** | Nunca removida em `DELETE /api/v1/me` do jogador |

---

## 2. Contrato HTTP `/api/v1`

### 2.1 Convenções Globais, Cabeçalhos e Envelope de Erro

- **Prefixo:** `/api/v1`
- **Schemas fechados:** Todo corpo JSON usa Pydantic v2 `model_config = ConfigDict(extra='forbid')`. Qualquer campo desconhecido (ex.: `kills`, `score`, `role`, `is_admin`, `ban`, `server_config`) resulta em `422 Unprocessable Entity` (`VALIDATION_ERROR`).
- **Cabeçalhos padrão:**
  - `X-Request-Id`: UUIDv4 (eco do cliente se válido `^[0-9a-fA-F-]{36}$`, caso contrário gerado pelo servidor) presente em **todas** as respostas e logs.
  - `Authorization`: `Bearer <jwt>` para jogador, serviço ou cliente programático admin.
  - `X-CSRF-Token`: obrigatório em `POST/PATCH/PUT/DELETE` quando admin autenticado via cookie `HttpOnly`, vinculado por HMAC-SHA256 ao `jti` da sessão admin.
  - `If-Match`: obrigatório em `PATCH /api/v1/admin/servers/{server_id}/config` no formato exato `"<revision>"` ou `"rev-<revision>"` (dígitos sem zeros à esquerda). **Proibido** `If-Match: *`, ETag fraco `W/"..."`, valores sem aspas, zeros à esquerda (`"rev-03"`) ou múltiplos ETags separados por vírgula (`400 BAD_REQUEST` / `422 VALIDATION_ERROR`). Ausência do cabeçalho retorna **`428 PRECONDITION_REQUIRED`**.
  - `ETag`: retornado em `GET/PATCH /api/v1/admin/servers/{server_id}/config` (`"rev-<desired_revision>"`).
  - `X-Server-Id`: obrigatório nas rotas `/api/v1/service/*`, validado contra o escopo da credencial do servidor.
  - `Retry-After`: segundos inteiros retornado em `429` e `503`.
- **Envelope padrão de erro:**

```json
{
  "error": {
    "code": "CONFLICT",
    "message": "Configuration revision mismatch.",
    "request_id": "550e8400-e29b-41d4-a716-446655440000",
    "details": {
      "expected_revision": 3,
      "current_revision": 4
    }
  }
}
```

- **Códigos HTTP permitidos (lista fechada):** `200`, `201`, `202`, `400`, `401`, `403`, `404`, `409`, `422`, `428`, `429`, `503`.
- **Sub-códigos de erro fechados (`error.code`):**
  - `400`: `BAD_REQUEST`
  - `401`: `UNAUTHORIZED`
  - `403`: `FORBIDDEN`, `MFA_REQUIRED`, `SERVER_SCOPE_DENIED`, `PLAYER_BANNED`
  - `404`: `NOT_FOUND`
  - `409`: `CONFLICT`, `TICKET_REPLAYED`, `PARTICIPANT_NOT_ACTIVE`, `IDEMPOTENCY_CONFLICT`
  - `422`: `VALIDATION_ERROR`
  - `428`: `PRECONDITION_REQUIRED`
  - `429`: `RATE_LIMITED`
  - `503`: `AUTH_UNAVAILABLE`, `STORAGE_UNAVAILABLE`, `CONTROL_AGENT_UNAVAILABLE`

### 2.2 Limites de Taxa (`Rate Limiting`)

| Escopo | Chave | Limite padrão | Isolamento / Resposta |
| --- | --- | --- | --- |
| Bootstrap anônimo `POST /auth/anonymous` | Trusted IP + Origin | `5 req/min` (burst `10`) por Trusted IP; `20 req/min` por `Origin` | Bucket isolado de autenticados/admin; `429` + `Retry-After` |
| Público `/servers/status` | Trusted IP + Origin | `60 req/min` | Bucket público isolado; `429` + `Retry-After` |
| Jogador leitura/escrita `/me*` | `principal_id` | `30 req/min` | Bucket autenticado; `429` + `Retry-After` |
| Emissão de tickets `/sessions/join-ticket` | `principal_id` + Trusted IP | `10 req/min` (principal) / `30 req/min` (IP) | Bucket autenticado; `429` + `Retry-After` |
| Login / MFA Admin `/admin/auth/*` | Trusted IP + `handle` | `5 req/min` | Bucket admin isolado; `429` + `Retry-After` |
| Global `/api/v1/*` (por plano) | Global autenticado vs. não-autenticado | `600 req/min` | Cotas não-autenticadas nunca esgotam cotas admin/serviço; `429` + `Retry-After` |

### 2.3 Endpoints Públicos

1. **`GET /api/v1/health`**
   - Resposta `200` (`503` se DB/Auth críticos falharem):
     `{"status": "ok" | "degraded", "storage": "ok" | "unavailable", "auth": "ok" | "unavailable", "version": "0.6"}`

2. **`GET /api/v1/servers/status`**
   - Sem autenticação. Nunca retorna IPs, logs brutos, segredos ou lista de salas privadas co-op. Usado também pelo menu F10 (`web/multiplayer.mjs`) quando `BLACK_WEB_F4_AUTH=1`.
   - Resposta `200`:
     ```json
     {
       "servers": [
         {
           "server_id": "tdm-br-1",
           "name": "BLACK TDM 0.6",
           "version": "0.6",
           "mode": "tdm",
           "map": "Veblensk City Street",
           "slots_used": 4,
           "slots_max": 7,
           "available": true,
           "instance_id": "11111111-1111-4111-8111-111111111111"
         }
       ]
     }
     ```

### 2.4 Endpoints de Jogador Autenticado

Requer `Authorization: Bearer <player_jwt>` válido (`sig`, `iss`, `aud="black-player-v1"`, `exp`, `jti` não-revogado em `token_revocations`, `subject_revocations.revoked_before < iat` e `public.player_profiles.deleted_at IS NULL` — mesmo durante fallback JWKS; falha no DB retorna `503`).

1. **`POST /api/v1/auth/anonymous`** (provisiona `public.player_profiles` via `black_service` gerando `public_id` server-side com CSPRNG; `authenticated` não tem `INSERT` direto)
   - Request (`extra='forbid'`): `{"nickname": "PlayerOne"}` (`1..24` chars UTF-8, sem controles C0/DEL/C1 ou Bidi).
   - Resposta `201`:
     `{"access_token": "...", "token_type": "bearer", "expires_in": 3600, "profile": {"public_id": "blk_...", "nickname": "PlayerOne"}}`

2. **`GET /api/v1/me`**
   - Resposta `200`:
     `{"public_id": "blk_...", "nickname": "PlayerOne", "created_at": "...", "updated_at": "..."}`

3. **`PATCH /api/v1/me/profile`**
   - Request (`extra='forbid'`): `{"nickname": "NewNick"}`
   - Qualquer tentativa de enviar `public_id`, `role`, `id`, `kills`, `score`, `admin` -> `422`.
   - Resposta `200`: perfil atualizado.

4. **`GET /api/v1/me/preferences?mode=tdm|coop|global`**
   - Resposta `200`:
     `{"mode": "tdm", "schema_version": 1, "settings": {"hud_scale": 1.0}, "updated_at": "..."}`

5. **`PUT /api/v1/me/preferences`**
   - Request (`extra='forbid'`):
     `{"mode": "tdm"|"coop"|"global", "schema_version": 1, "settings": { ... }}`
   - Rejeita chaves de regra competitiva (`health_regeneration`, `frag_limit`, `time_limit_min`, `grenades`, `max_players`, `damage_multiplier`, `team_override`, `admin`, `role`) com `422`.
   - Resposta `200`: preferências salvas.

6. **`DELETE /api/v1/me`**
   - Marca `deleted_at = now()`, anonimiza `nickname` para `"deleted"`, remove `player_preferences`, insere `jti` em `token_revocations` **e** faz upsert em `black_internal.subject_revocations` (`subject_type='player', subject_id=sub, revoked_before=now(), reason='account_deleted'`), invalidando **todos** os JWTs e join tickets ativos daquele `sub` (`401 UNAUTHORIZED` em chamadas subsequentes). Preserva `admin_audit_log`.
   - Resposta `200`: `{"deleted": true, "public_id": "blk_..."}`

7. **`POST /api/v1/sessions/join-ticket`**
   - Request (`extra='forbid'`):
     ```json
     {
       "server_id": "tdm-br-1",
       "server_instance_id": "11111111-1111-4111-8111-111111111111",
       "mode": "tdm",
       "room_action": "tdm_join",
       "room_code": null
     }
     ```
   - Validações completas `(mode, room_action, room_code)`:
     - `mode == "tdm"` exige `room_action == "tdm_join"` e `room_code is None`.
     - `mode == "coop"` exige `room_action in {"coop_host", "coop_join"}`.
     - `room_action == "coop_host"` exige `room_code is None`.
     - `room_action == "coop_join"` exige `room_code` compatível com `^[A-HJ-NP-Z2-9]{6}$` (mesmo alfabeto `COOP_CODE` de `server/web_bridge.py`, sem `0/O` e `1/I`).
   - Verifica `black_internal.server_bans` (`WHERE server_id = $1 AND player_id = $2 AND revoked_at IS NULL AND (expires_at IS NULL OR expires_at > now())`); se banido -> **`403 Forbidden` (`PLAYER_BANNED`)**.
   - Resposta `201` (`Cache-Control: no-store`):
     `{"ticket": "<compact_hmac_ticket>", "expires_in": 60, "jti": "<uuid>", "server_instance_id": "..."}`

### 2.5 Endpoints de Serviço (Servidor / Control Agent / Gateway)

Requer `X-Server-Id: <server_id>` + `Authorization: Bearer <server_secret>` verificado por hash em `black_internal.server_credentials` (`active = true`, não-expirado) e correspondência exata de `server_id`.

1. **`POST /api/v1/service/events`**
   - Request (`extra='forbid'`): envelope de evento autoritativo (ver §4) cuja `server_id` == `X-Server-Id`.
   - Persiste `match_results` independentemente do cap de `10.000` linhas pendentes de `event_outbox`.
   - Executa `INSERT INTO black_internal.event_outbox ... ON CONFLICT (event_id) DO NOTHING RETURNING event_id`; mutações derivadas em `participations` e `match_results` ocorrem **somente** se o `INSERT` retornar linha (não duplicado). Em `player.joined`, fecha automaticamente qualquer linha aberta (`left_at IS NULL`) no mesmo `(instance_id, slot)` com `connection_id < NEW.connection_id` (`leave_reason = 'slot_turnover'`) antes de inserir/atualizar.
   - Resposta `201` (ou `200` se duplicado idempotente): `{"accepted": true, "event_id": "...", "duplicate": false}`

2. **`POST /api/v1/service/tickets/consume`** (**obrigatório e fail-closed** em `--require-auth`)
   - Request (`extra='forbid'`): `{"jti": "<uuid>", "server_instance_id": "<uuid>", "player_id": "<uuid>", "expires_at": "2026-11-23T20:00:00Z"}`
   - Verifica que `server_instance_id` pertence a `X-Server-Id`, está ativo (`starting`/`online`), `player_id` não foi deletado/banido (`server_bans`) e insere em `black_internal.join_tickets_used`; se já existir -> `409 Conflict` (`TICKET_REPLAYED`). Se Control Plane/DB estiver indisponível -> gateway falha fechado (`BKAR` `7=AUTH_UNAVAILABLE` / WS `1013`).
   - Resposta `200`: `{"consumed": true, "jti": "..."}`

3. **`POST /api/v1/service/participations/bind`** e **`POST /api/v1/service/participations/unbind`**
   - Chamados por `web_bridge.py` / Control Agent ao receber `PacketJoinAck` (`MsgType=3, reject==0, assigned_id>0`) e ao desconectar o cliente WS/UDP.
   - `bind` (`extra='forbid'`): `{"server_instance_id": "<uuid>", "connection_id": 42, "slot": 3, "player_id": "<uuid>", "public_id": "blk_...", "ticket_jti": "<uuid>"}`. Fecha automaticamente linha aberta (`left_at IS NULL`) com `connection_id < $connection_id` no mesmo `(instance_id, slot)` e grava o vínculo ativo. Resposta `200`: `{"bound": true, "participation_id": "..."}`.
   - `unbind` (`extra='forbid'`): `{"server_instance_id": "<uuid>", "connection_id": 42, "slot": 3, "leave_reason": "disconnect"|"timeout"|"kicked"|"banned"}`. Marca `left_at = now()` onde `connection_id = $connection_id AND left_at IS NULL`. Resposta `200`: `{"unbound": true}`.

4. **`POST /api/v1/service/servers/{server_id}/config/ack`**
   - Request (`extra='forbid'`):
     ```json
     {
       "server_instance_id": "11111111-1111-4111-8111-111111111111",
       "revision": 4,
       "status": "applied",
       "effective_config": {"name": "BLACK TDM 0.6", "max_players": 7, "frag_limit": 30, "time_limit_min": 15, "health_regeneration": false, "grenades": 2, "maps": ["veblensk", "cemetery"]},
       "restart_required": false,
       "restart_required_fields": [],
       "error_message": null
     }
     ```
   - Verifica que `server_instance_id` pertence a `{server_id}` com `status IN ('starting', 'online')`.
   - Atualiza `effective_revision` e `effective_config` **somente** se `status == "applied"` com guarda monotônica `WHERE server_id = $1 AND effective_revision < $revision AND $revision <= desired_revision` (impedindo regressão de revisão por ack atrasado); em `"rejected"`, preserva `effective_revision` anterior.
   - Resposta `200`: `{"server_id": "...", "desired_revision": 4, "effective_revision": 4}`

5. **`POST /api/v1/service/servers/{server_id}/moderation/ack`**
   - Request (`extra='forbid'`):
     `{"action_id": "<uuid>", "status": "applied" | "rejected_stale_participant" | "failed", "detail": "..."}`
   - Resposta `200`: `{"acknowledged": true}`

### 2.6 Endpoints Administrativos (`/api/v1/admin`)

Requer identidade admin ativa (`admin_users.active AND mfa_enabled`), `aud="black-admin-v1"`, `aal == "aal2"`, `"totp"` ou `"mfa"` em `amr`, `jti` não revogado, `subject_revocations.revoked_before < iat`, `admin_server_scopes` contendo `(admin_id, server_id, escopo_requerido)`, e `X-CSRF-Token` (HMAC-SHA256 do `jti`) quando autenticado via cookie `HttpOnly`.

1. **`POST /api/v1/admin/auth/login`**: `{"handle": "...", "password": "..."}` -> valida `Argon2id`/`scrypt` (executando verificação dummy em tempo constante se `handle` não existir); retorna `200` com `mfa_challenge_token` (`aud="black-admin-mfa-challenge-v1"`, `aal1`, uso único, validade 180 s, máximo 5 tentativas TOTP erradas) e `mfa_required: true`.
2. **`POST /api/v1/admin/auth/mfa/verify`**: `{"mfa_challenge_token": "...", "totp_code": "123456"}` -> consome `mfa_challenge_token`, valida TOTP RFC 6238 e atualiza atomicamente `admin_users.last_totp_step` (`WHERE last_totp_step IS NULL OR last_totp_step < $step`); emite cookie `HttpOnly; Secure; SameSite=Strict` + `csrf_token` (HMAC do `jti`, para `server/admin_ui/`) ou `admin_access_token` (`aal2`, `aud="black-admin-v1"`) para API client.
3. **`POST /api/v1/admin/auth/logout`**: revoga `jti` em `token_revocations` e limpa cookie.
4. **`GET /api/v1/admin/servers/{server_id}/config`** (escopo `config:read`):
   - Resposta `200` com `ETag: "rev-<desired_revision>"`:
     ```json
     {
       "server_id": "tdm-br-1",
       "desired_revision": 4,
       "effective_revision": 3,
       "desired_config": { ... },
       "effective_config": { ... },
       "restart_required": true,
       "restart_required_fields": ["max_players"],
       "applicability": {
         "immediate": ["health_regeneration"],
         "next_match": ["frag_limit", "time_limit_min", "grenades", "maps"],
         "restart_required": ["max_players", "name"]
       }
     }
     ```
5. **`PATCH /api/v1/admin/servers/{server_id}/config`** (escopo `config:write`, cabeçalho `If-Match` obrigatório):
   - **Schema fechado `ServerConfigPayload` (`extra='forbid'`):**

     | Campo | Tipo | Domínio / Restrição | Aplicabilidade |
     | --- | --- | --- | --- |
     | `name` | `str` | `1..64` chars UTF-8 sem `\r`, `\n`, controles C0/C1/Bidi | `restart_required` |
     | `max_players` | `int` | `1..7` | `restart_required` |
     | `frag_limit` | `int` | `0..1000` | `next_match` |
     | `time_limit_min` | `int` | `0..120` | `next_match` |
     | `grenades` | `int` | `0..9` | `next_match` |
     | `health_regeneration` | `bool` | `true` \| `false` | `immediate` |
     | `maps` | `list[str]` | `1..16` itens em `{"veblensk", "cemetery"}` | `next_match` |

     Campos como `password`, `bans_file`, `motd` ou chaves TOML livres são proibidos (`422 VALIDATION_ERROR`).
   - Request (`extra='forbid'`):
     ```json
     {
       "request_id": "a7f9c1b2-3333-4444-8555-666677778888",
       "expected_revision": 3,
       "config": {
         "name": "BLACK TDM 0.6",
         "max_players": 7,
         "frag_limit": 40,
         "time_limit_min": 15,
         "grenades": 2,
         "health_regeneration": true,
         "maps": ["veblensk", "cemetery"]
       }
     }
     ```
   - **Ordem e concorrência determinística:**
     1. Validar `If-Match` estrito (ausente -> `428 PRECONDITION_REQUIRED`; `*`, `W/`, sem aspas, leading zero ou múltiplos ETags -> `400`/`422`; divergente de `expected_revision` -> `422 VALIDATION_ERROR`).
     2. Verificar idempotência `(server_id, request_id)` **primeiro** (com escopo `author_admin_id` e comparação do SHA-256 canônico `payload_hash` de `{expected_revision, config}`): mesmo `payload_hash` -> replay idempotente `200`/`202`; `payload_hash` diferente -> `409 IDEMPOTENCY_CONFLICT`.
     3. Verificar `expected_revision == desired_revision`; divergência -> `409 CONFLICT`.
     4. Enviar `apply_config` ao Control Agent tipado. **Se o Control Agent estiver inacessível sincronamente**, executar rollback e **NÃO** incrementar `desired_revision` (auditar `outcome = 'failed'` e retornar **`503 CONTROL_AGENT_UNAVAILABLE`** com `Retry-After: 5`, permitindo retry seguro com o mesmo `expected_revision` e `request_id`).
     5. Se aceito assincronamente pelo Control Agent, persistir `desired_revision = desired_revision + 1`, `server_config_revisions(status='desired', payload_hash=...)` e `admin_audit_log`, retornando **`202 Accepted`** (ou `200` se `effective_revision` já convergiu) com `ETag: "rev-<desired_revision>"` e `effective_revision < desired_revision` até `config/ack`.
6. **`POST /api/v1/admin/servers/{server_id}/moderation`** (escopo `moderation:execute`):
   - Request (`extra='forbid'`):
     ```json
     {
       "request_id": "b8f9c1b2-3333-4444-8555-666677779999",
       "server_instance_id": "11111111-1111-4111-8111-111111111111",
       "connection_id": 42,
       "slot": 3,
       "action": "kick",
       "reason": "Team griefing",
       "duration_seconds": 0
     }
     ```
   - Proibido enviar somente `slot` sem `server_instance_id` e `connection_id` (`422`). Se a participação não estiver ativa -> `409 Conflict` (`PARTICIPANT_NOT_ACTIVE`).
   - Quando `action == "ban"`, grava `target_player_id` e insere transacionalmente o registro ativo em `black_internal.server_bans` (`expires_at = now() + duration_seconds` se `> 0`, senão `NULL`).
   - Resposta `202` / `200`: `{"action_id": "...", "status": "pending" | "applied"}`
7. **`GET /api/v1/admin/servers/{server_id}/moderation/{action_id}`**: consulta estado e ack da ação.
8. **`GET /api/v1/admin/servers/{server_id}/bans`** (escopo `moderation:execute`): lista bans ativos (`revoked_at IS NULL`) de `server_id`.
9. **`DELETE /api/v1/admin/servers/{server_id}/bans/{ban_id}`** (escopo `moderation:execute`): revoga ban (`SET revoked_at = now()`) apenas se pertencente a `server_id` e grava `admin_audit_log`.
10. **`POST /api/v1/admin/webhooks`** (escopo `webhooks:write`):
    - Request (`extra='forbid'`): `{"server_id": "tdm-br-1", "name": "Ops Hook", "kind": "generic"|"discord", "url": "https://...", "secret": "<min-32-chars-para-generic>", "allow_private_room_codes": false, "event_types": ["match.finished", "config.applied"]}`
    - Valida escopo admin sobre `server_id`, porta `443` apenas, proibição de IP literal e SSRF DNS na inscrição; cifra `secret` com AEAD AES-256-GCM. Resposta `201` **nunca** devolve `secret` ou URL completa de Discord se sensível (redigido: `secret_redacted: true`, `url_preview: "https://host/***"`).
11. **`GET /api/v1/admin/webhooks?server_id=...`** (escopo `webhooks:read`): lista destinos do `server_id` autorizado com segredos redigidos.
12. **`DELETE /api/v1/admin/webhooks/{destination_id}`** (escopo `webhooks:write`): valida escopo sobre `destination.server_id`, remove destino e grava auditoria.
13. **`GET /api/v1/admin/audit-logs?server_id=...&limit=50`** (escopo `audit:read`): leitura paginada de `admin_audit_log`.
14. **`GET /api/v1/admin/outbox?server_id=...&status=...`** (escopo `outbox:read`): leitura de estado do outbox.

---

## 3. Formatos de Fio (`Wire Formats`)

### 3.1 Join Ticket Compacto (`HMAC-SHA256`)

Formato: `<b64url(header)>.<b64url(payload)>.<b64url(hmac_sha256(signing_input))>` (sem padding `=`).

- **Header JSON:** `{"alg": "HS256", "typ": "BLACK-JOIN-TICKET-V1"}`
- **Payload JSON:**
  ```json
  {
    "iss": "black-control-plane",
    "aud": "black-bridge-v1",
    "jti": "c9f1d2e3-4444-4555-8666-777788889999",
    "sub": "22222222-2222-4222-8222-222222222222",
    "public_id": "blk_0123456789abcdef01234567",
    "nickname": "PlayerOne",
    "server_id": "tdm-br-1",
    "server_instance_id": "11111111-1111-4111-8111-111111111111",
    "mode": "tdm",
    "room_action": "tdm_join",
    "room_code": null,
    "iat": 1732390800,
    "exp": 1732390860
  }
  ```
- **Regras:** `exp - iat == 60`; skew máximo de relógio aceito pelo gateway `<= 5 s`; `web_bridge.py` verifica assinatura com `hmac.compare_digest` e rejeita `jti` repetido.

### 3.2 Handshake Binário de Primeiro Frame em `/black` (`black-udp-v1`) e Vínculo com `mp_server`

Todos os inteiros multi-byte são **little-endian (`<`)**. O tamanho máximo do frame respeita `MAX_PACKET` (`<= 2048` bytes).

1. **Cliente -> Gateway (`0x424B4155` `'BKAU'`):**
   - Offset `0..3` (`uint32`): `0x424B4155`
   - Offset `4..5` (`uint16`): `version = 1`
   - Offset `6..7` (`uint16`): `ticket_len` (`1 <= ticket_len <= 1536`)
   - Offset `8..(8 + ticket_len - 1)` (`bytes`): ticket compacto UTF-8
   - **Ordem de parse e F10 Probe:** `server/web_bridge.py` deve inspecionar `'BKAU'` (`len >= 8`) **antes** de `valid_packet()` (`MIN_PACKET = 12`). Sob `--require-auth`, qualquer primeiro frame que não comece com `0x424B4155` (incluindo `0x424C4143` `MsgType=20` `InfoRequest` de `web/server-probe.mjs`) recebe `BKAR` `status=1` (`INVALID_FRAME`) e fecha o WS (`1008`/`4401`). Em modo autenticado F4 (`BLACK_WEB_F4_AUTH=1`), `web/multiplayer.mjs` consulta o status via `GET /api/v1/servers/status` (mesma origem, zero ticket WS), preservando `web/server-probe.mjs` para `--no-require-auth` e `tests/test_server_probe.mjs`.
2. **Gateway -> Cliente (`0x424B4152` `'BKAR'`, tamanho fixo `48` bytes):**
   - Offset `0..3` (`uint32`): `0x424B4152`
   - Offset `4` (`uint8`): `status` (`0=OK`, `1=INVALID_FRAME`, `2=INVALID_TOKEN`, `3=EXPIRED`, `4=REPLAYED`, `5=INSTANCE_MISMATCH`, `6=RATE_LIMITED`, `7=AUTH_UNAVAILABLE`)
   - Offset `5` (`uint8`): `reserved = 0`
   - Offset `6..7` (`uint16`): `flags = 0`
   - Offset `8..15` (`uint64`): `connection_id` (`> 0` se `OK`, `0` em falha)
   - Offset `16..47` (`char[32]`): `public_id` ASCII terminado/preenchido com `0x00`
3. **Consumo obrigatório, Anti-Spoofing UDP e Vínculo de Slot:**
   - Após validar assinatura HMAC-SHA256, `exp`/`iat`, `aud` e `server_instance_id`, `web_bridge.py` usa o cache local de `jti` apenas como pré-filtro e chama **obrigatoriamente** `POST /api/v1/service/tickets/consume` (fail-closed: indisponibilidade do Control Plane/DB devolve `BKAR` `7=AUTH_UNAVAILABLE` e fecha WS `1013`).
   - Ao encaminhar `PacketJoinRequest` (`MsgType=2`, `0x424C4143`), `web_bridge.py` **sobrescreve obrigatoriamente `player_name`** (bytes `12..44`, UTF-8 truncado <= 24 chars / 31 bytes + `\0`) com o `nickname` verificado do join ticket e impõe limite de `2 req/s` (burst `4`) de `JoinRequest` por conexão WS.
   - Ao receber `PacketJoinAck` (`MsgType=3`, `reject == 0`, `assigned_id > 0`) do servidor nativo, `web_bridge.py` extrai o `slot` (`assigned_id`) e envia `POST /api/v1/service/participations/bind` (e `POST /api/v1/service/participations/unbind` ao fechar o WS / timeout).

### 3.3 Handshake JSON de Primeiro Frame em `/coop` (`black-coop-v1`) e Contrato `--require-auth`

1. **Cliente -> Gateway (1º frame texto JSON antes de criar/entrar em sala):**
   ```json
   {
     "type": "auth",
     "ticket": "<compact_hmac_ticket>",
     "build": "0.6.0-wasm64",
     "visibility": "private"
   }
   ```
   - `visibility` padrão = `"private"`; apenas `"private"` ou `"public_notice"` são aceitos.
   - Sob `--require-auth`, a query string da URL `/coop` **proíbe** `?room=`, `?role=` e `?build=` (rejeição imediata com `INVALID_FRAME` + `close(1008)` se presentes).
   - Se `ticket.room_action == "coop_join"`, a sala solicitada vem exclusivamente de `ticket.room_code` (`^[A-HJ-NP-Z2-9]{6}$`).
2. **Gateway -> Cliente:**
   - Sucesso host (`--require-auth`): `{"type": "room", "room": "ABCDEF", "peer": 1, "visibility": "private", "public_id": "blk_..."}`
   - Sucesso joiner (`--require-auth`): `{"type": "room", "room": "ABCDEF", "peer": 2, "public_id": "blk_..."}`
   - Modo legado `--no-require-auth`: retorna estritamente `{"type": "room", "room": "ABCDEF", "peer": me}` (omitindo `"visibility"` e `"public_id"` para compatibilidade com `tests/test_coop_relay.py:14`).
   - Falha (`error.code` fechado): `{"type": "error", "code": "<CODE>", "message": "..."}` seguido de `close(1008 | 1013 | 4401 | 4403)`, onde `<CODE>` pertence a `{"INVALID_FRAME", "INVALID_TOKEN", "EXPIRED", "REPLAYED", "INSTANCE_MISMATCH", "RATE_LIMITED", "AUTH_UNAVAILABLE", "ROOM_NOT_FOUND", "BUILD_MISMATCH", "ROOM_FULL", "HOST_LEFT"}`.
3. **Contrato CLI / Ambiente de `server/web_bridge.py`:**
   - `--require-auth` (`BLACK_BRIDGE_REQUIRE_AUTH=1`) tem padrão **`True`** (*fail-closed*). O gateway recusa iniciar se `--require-auth` estiver ativo sem `BLACK_BRIDGE_TICKET_SECRET` (>= 32 bytes).
   - `M-API-01` atualiza `deploy/web/compose.yaml` e `deploy/release/compose.yaml` para declarar explicitamente `BLACK_BRIDGE_REQUIRE_AUTH=1` (junto com a configuração do secret/control plane) e atualiza `tests/test_coop_relay.py` linha 40 para passar `--no-require-auth`, preservando todas as asserções existentes.

### 3.4 Protocolo Tipado do Control Agent (`Control Plane <-> mp_server`) e `--trusted-bridge`

Transporte local isolado (Unix domain socket `0600` ou loopback autenticado por HMAC-SHA256 sobre timestamp + request_id; nunca exposto ao proxy público).
- **Proibição absoluta de `console.fifo` e TOML não escapado:** o Control Agent é **proibido** de escrever em `console.fifo` ou formatar TOML manualmente com strings do cliente. Quando o modo Control Agent está ativo, `mp_server` desabilita `console.fifo` e aceita exclusivamente os comandos JSON tipados abaixo.
- **Isenção `--trusted-bridge <cidr>` no `NetworkManager`:** quando `mp_server` inicia com `--trusted-bridge <cidr>` (ex.: rede bridge Docker/loopback), pacotes vindos desse CIDR **não** sofrem `AddressOnly()` em `join_by_address_`, `PasswordLocked()` nem `bans_` (rate limit de transporte passa a usar chave `(ip, port)` e identidade/bans ficam a cargo do Gateway + `black_internal.server_bans` + `ParticipantRef`). `mp_server` armazena `connection_id` por slot ativo junto a `join_count_[slot]` e verifica `(server_instance_id, connection_id, slot)` na thread de autoridade em cada comando de moderação.

- **Aplicação de configuração:**
  - Request: `{"op": "apply_config", "request_id": "...", "desired_revision": 4, "config": {...}, "ts": 1732390800}`
  - Ack: `{"op": "config_ack", "request_id": "...", "server_instance_id": "...", "desired_revision": 4, "effective_revision": 4, "status": "applied"|"rejected", "restart_required": false, "restart_required_fields": [], "error": null}`
- **Moderação tipada (`ParticipantRef`):**
  - Request: `{"op": "moderate_participant", "action_id": "...", "request_id": "...", "server_instance_id": "...", "connection_id": 42, "slot": 3, "action": "kick"|"ban", "reason": "...", "duration_seconds": 0}`
  - Ack: `{"op": "moderation_ack", "action_id": "...", "status": "applied"|"rejected_stale_participant"|"failed", "detail": "..."}`

### 3.5 Contrato de Edge Proxy (`deploy/web/nginx/black.conf.template`) e Origem Admin Isolada

- **`location ^~ /api/v1/`:**
  - `client_max_body_size 32k;` (sobrepõe o `1k` do `server {}` para suportar preferências `8 KiB` e eventos `match.finished`).
  - `limit_except GET POST PUT PATCH DELETE OPTIONS { deny all; }`
  - `proxy_set_header Host $host;`
  - `proxy_set_header X-Forwarded-For $remote_addr;` (nunca `$proxy_add_x_forwarded_for` de fonte não confiável).
  - `proxy_set_header X-Request-Id $request_id;`
  - Re-declara os cabeçalhos de segurança sem `add_header Cache-Control "no-cache"`, preservando `Cache-Control: no-store` vindo do Control Plane (`/sessions/join-ticket`, `/me`, `/admin/*`).
- **`location ~ ^/(black|coop)$`:**
  - Inclui `proxy_set_header X-Forwarded-For $remote_addr;` além de `Host`, `Origin`, `Upgrade` e `Connection`.
- **`set_real_ip_from` / `BLACK_TRUSTED_PROXIES`:** restrito estritamente aos CIDRs exatos do proxy reverso e loopback (`127.0.0.1/32`, `::1/128`).
- **Isolamento do painel `server/admin_ui/`:** em staging e produção, `server/admin_ui/` é servido em **origem separada** (host ou porta distintos, nunca como subpath na origem do cliente de jogo) com CSP própria.

---

## 4. Contrato do Outbox de Eventos e Assinatura de Webhooks (`EVT-02`)

### 4.1 Envelope Canônico dos Eventos Autoritativos

Todos os eventos são emitidos exclusivamente por fonte autoritativa (servidor/gateway autenticado) com `extra='forbid'`:

```json
{
  "event_id": "d1d2d3d4-1111-4222-8333-444455556666",
  "event_type": "match.finished",
  "schema_version": 1,
  "occurred_at": "2026-11-23T19:45:00Z",
  "server_id": "tdm-br-1",
  "server_instance_id": "11111111-1111-4111-8111-111111111111",
  "sequence": 102,
  "revision": null,
  "visibility": "public",
  "data": {}
}
```

Payloads fechados por `event_type` (proibido incluir IPs, tokens, `sub` bruto ou segredos):
1. **`player.joined`**: `{"public_id": "blk_...", "nickname": "...", "mode": "tdm"|"coop", "map": "...", "connection_id": 42, "slot": 3, "rejoin": false}`
2. **`player.left`**: `{"public_id": "blk_...", "nickname": "...", "connection_id": 42, "slot": 3, "duration_seconds": 312, "reason": "disconnect"|"timeout"|"kicked"|"banned"}`
3. **`room.created`**: `{"room_id": "...", "host_public_id": "blk_...", "build": "...", "visibility": "private"|"public_notice", "room_code": null | "ABCDEF"}`
   - **Invariante de privacidade (`AND`):** `room_code` **deve** ser `null` em qualquer entrega (webhook genérico ou consumidor Discord) cujo destino não tenha `allow_private_room_codes == true` **ou** quando `visibility != "public_notice"`.
4. **`match.finished`**: `{"match_seq": 7, "mode": "tdm", "map": "...", "reason": 1, "winner": 1, "score_a": 25, "score_b": 18, "participants": [{"public_id": "blk_...", "nickname": "...", "team": 0, "frags": 10, "deaths": 4}]}`
5. **`config.applied`**: `{"desired_revision": 4, "effective_revision": 4, "actor_admin_id": "...", "restart_required": false, "restart_required_fields": []}` (com `revision = 4` no envelope).

### 4.2 Assinatura HMAC-SHA256 e Verificação pelo Receptor (Webhooks Genéricos)

Para destinos `kind = "generic"`:
- **Serialização:** bytes UTF-8 exatos do corpo HTTP enviado (`raw_body_bytes`).
- **Cabeçalhos obrigatórios:**
  - `Content-Type: application/json; charset=utf-8`
  - `User-Agent: BLACK-Outbox/0.6`
  - `X-Black-Event-Id: <event_id>`
  - `X-Black-Event-Type: <event_type>`
  - `X-Black-Timestamp: <unix_epoch_seconds>`
  - `X-Black-Signature-256: sha256=<hmac_sha256_hex_lowercase>`
- **Cálculo exato da assinatura:**
  ```python
  signing_input = f"{timestamp}.{event_id}.".encode("utf-8") + raw_body_bytes
  signature = "sha256=" + hmac.new(
      destination_secret.encode("utf-8"),
      signing_input,
      hashlib.sha256,
  ).hexdigest()
  ```
- **Algoritmo obrigatório de verificação no receptor (ordem anti-poisoning):**
  1. Verificar presença e formato estrito de `X-Black-Event-Id` (UUID válido), `X-Black-Event-Type`, `X-Black-Timestamp` (ASCII estrito `^[0-9]{1,12}$`) e `X-Black-Signature-256` (`^sha256=[0-9a-f]{64}$`).
  2. Rejeitar janela expirada/futura se não atender **`now_utc_unix - 300 <= timestamp <= now_utc_unix + 60`** (span máximo `361 s`).
  3. Computar assinatura esperada sobre os `raw_body_bytes` e comparar com `hmac.compare_digest` **antes** de consultar ou gravar no cache anti-replay e **antes** de decodificar JSON.
  4. Após HMAC válido, verificar se `X-Black-Event-Id` já existe no cache anti-replay do receptor (**TTL >= `3600 s`**); se existir, rejeitar replay.
  5. Decodificar JSON, confirmar `body["event_id"] == X-Black-Event-Id` e `body["event_type"] == X-Black-Event-Type`, gravar `X-Black-Event-Id` no cache anti-replay e processar idempotentemente.

### 4.3 Política de Entrega, Backoff e Compatibilidade Discord

- **SSRF & Transporte:** porta **`443` apenas**, proibição de IPs literais, validação DNS+IP (`is_global and not is_multicast`, incluindo `::/96`, NAT64 `64:ff9b::/96` e `64:ff9b:1::/48`, `fec0::/10` e reservados), IP pinning em socket com TLS `CERT_REQUIRED` + `check_hostname=True` + SNI, timeouts connect `<= 3.0 s` / total `<= 5.0 s`, redirects **desabilitados** (`follow_redirects=False`).
- **Backoff e `429`:** em `5xx` ou erro de rede, `delay = min(300, (2 ** attempt) + jitter)`; em `429`, respeitar `Retry-After` (limitado a `<= 60 s`). Máximo `8` tentativas antes de `dead_letter`.
- **Consumidor Discord (`discord_consumer.py`):** preserva janela TDM de 60 s, dedup de 600 s por jogador, teto de 20 msgs/hora, sanitização `clean_name()`, `allowed_mentions: {"parse": []}`, skip de partidas abandonadas (`reason == 3` ou `0-0`) e política estrita `AND` de privacidade de `room_code`.
