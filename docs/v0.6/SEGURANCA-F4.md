# BLACK Online 0.6 — Arquitetura de Segurança, Modelo de Ameaças e Contratos de Confiança (`SEC-01` / Fase F4)

- **Milestone:** `M-SEC-01` (`SEC-01`)
- **Escopo:** Fase F4 (`SEC-01`, `DB-01`, `API-01`, `ADM-01`, `EVT-02`)
- **Base de código:** `/home/peterson/.codex/worktrees/b21f/BLACK-Coop` (branch `codex/v0.6`)
- **Referências normativas:** `docs/API-IDENTIDADE-SEGURANCA-0.6.md`, `docs/v0.6/VALIDACAO.md`, `docs/v0.6/CONTRATOS-F4.md`, `.agents/teamwork/orchestrator_f4/PROJECT.md`

---

## 1. Escopo e Decisões Arquiteturais Travadas

Esta especificação define a arquitetura de segurança obrigatória para a Fase F4 do BLACK Online 0.6. Nenhuma alteração de banco, API, gateway, painel administrativo ou outbox pode violar as decisões travadas abaixo:

1. **Stack de Control Plane, Admin API, Control Agent e Outbox (`server/control_plane/`)**:
   - **Runtime:** Python 3.14 + FastAPI (`0.138.1`) + Pydantic v2 (`2.13.4` com `ConfigDict(extra='forbid')` em todos os schemas de entrada) + PyJWT (`2.10.1`) + `cryptography` (`46.0.5`) + `uvicorn` (`0.49.0`).
   - **Testes automatizados:** `unittest` (stdlib) + `fastapi.testclient.TestClient` (`httpx 0.28.1`).
   - **Abstração de persistência (`server/control_plane/store.py`):**
     - `PostgresStore` (adaptador `psycopg` para produção/container, declarado em `server/control_plane/requirements.txt` e `Dockerfile`).
     - `DockerPsqlStore` (adaptador de integração executando SQL/RLS/concorrência reais contra container efêmero `postgres:16-alpine`).
     - `SqliteStore` (adaptador determinístico em processo para testes unitários de contrato HTTP, concorrência e rate-limit).
2. **Banco de Dados e RLS (`supabase/`)**:
   - **SGBD:** PostgreSQL 16 compatível com Supabase (`auth.uid()`, `auth.jwt()`, papéis `anon`, `authenticated`, `service_role`, `black_service`).
   - **Migrações versionadas:** `supabase/migrations/` (up) e `supabase/rollbacks/` (down explícito), validadas offline contra container Docker efêmero `postgres:16-alpine` (`127.0.0.1:0:5432`, `--rm`) via `docker exec -i <cid> psql -v ON_ERROR_STOP=1`.
   - **Isolamento de schemas:** tabelas públicas restritas por RLS ficam em `public`; tabelas operacionais, administrativas, de auditoria e outbox ficam em `black_internal` com **zero grants** para `anon` e `authenticated`.
3. **Gateway WebSocket (`server/web_bridge.py`)**:
   - **Dependências:** stdlib (`hmac`, `hashlib`, `json`, `struct`, `ipaddress`, `time`, `urllib.request`) + `websockets 16.0`, preservando a minimalidade do `Dockerfile.bridge`.
   - **Autenticação por primeiro frame (`--require-auth` padrão `True`):** `BLACK_BRIDGE_REQUIRE_AUTH=1` é o padrão *fail-closed* (falha na inicialização se `--require-auth` estiver ativo sem `BLACK_BRIDGE_TICKET_SECRET` >= 32 bytes). Verificação HMAC-SHA256 de join ticket de uso único (`jti`) no primeiro frame WebSocket em `/black` (`0x424B4155` `'BKAU'`, parseado antes de `valid_packet()` `MIN_PACKET=12`) e `/coop` (`{"type":"auth",...}`), com **zero tokens ou `?room=`/`?role=`/`?build=` em URLs, query strings ou logs**.
   - **F10 Server Probe e compatibilidade legada controlada:** em modo autenticado F4 (`BLACK_WEB_F4_AUTH=1` / `/api/v1` ativo), `web/multiplayer.mjs` consulta status via `GET /api/v1/servers/status` (mesma origem, sem ticket WS), enquanto `/black` sob `--require-auth` rejeita qualquer primeiro frame diferente de `BKAU` (incluindo `InfoRequest`). `web/server-probe.mjs` é preservado intacto para `--no-require-auth` e `tests/test_server_probe.mjs`. `M-API-01` atualiza `deploy/web/compose.yaml` e `deploy/release/compose.yaml` com `BLACK_BRIDGE_REQUIRE_AUTH=1` e `tests/test_coop_relay.py` linha 40 para passar `--no-require-auth` (em modo legado `--no-require-auth`, `/coop` omite `"visibility"` e `"public_id"` de `{"type":"room",...}`).
4. **Notificador Discord e Consumidores de Outbox (`deploy/discord-notify/black_discord_notify.py` + `server/control_plane/discord_consumer.py`)**:
   - `deploy/discord-notify/black_discord_notify.py` permanece stdlib-only e 100% compatível com `tests/test_discord_notify.py`.
   - O consumidor Discord da Fase F4 (`discord_consumer.py`) reutiliza formatação, sanitização (`clean_name`, `allowed_mentions: {"parse": []}`), janela de agregação TDM de 60 s, deduplicação de 600 s por jogador, teto de 20 msgs/hora e tratamento de `429 retry_after`, consumindo o outbox persistente sem acesso a Docker socket ou leitura de logs do host.
5. **Painel Administrativo em Origem Isolada (`server/admin_ui/`)**:
   - HTML estático mínimo + Vanilla ESM JS sem pipeline npm, servido exclusivamente em **origem separada** (host ou porta distintos em staging/produção, nunca como subpath na origem do jogador), e **nunca** empacotado em `web/` (`deploy/web/package.py`) nem embutido no menu F10 dos jogadores.
6. **Cliente Web (`web/identity.mjs` + integrações mínimas)**:
   - Sessão técnica anônima persistida apenas no navegador do jogador (`localStorage`), isolada dos saves em IndexedDB (`web/saves.mjs`) e de `web/*.mjs`/`index.html`/WASM.
   - Proibido incluir chaves `service_role`, segredos HMAC, credenciais de servidor ou URLs de webhook em `web/`, WASM, HTML ou pacotes de release.
7. **Reuso conceitual de `src/net/tdm/`**:
   - Os padrões conceituais já existentes em `src/net/tdm/participants.h` (`ParticipantRef{run, connection, slot}`), `admin_policy.h`, `server_config.h` (revisão monotônica + flag de restart) e `social.h` (idempotência por `request_id` + `expected_revision` + fila limitada de logs) orientam o protocolo F4 entre gateway, control plane e `mp_server`.

---

## 2. Modelo de Ameaças (STRIDE + Fronteiras de Confiança)

### 2.1 Fronteiras de Confiança (Trust Boundaries)

```text
  [TB-1] Browser Jogador (web/ + F10)        [TB-2] Admin Browser (origem separada: admin_ui/)
           │ HTTPS / WSS + Origin                     │ HTTPS + Cookie/CSRF-HMAC ou Bearer + MFA
           ▼                                          ▼
  ══════════════════════ [TB-3] Edge Proxy (nginx: black.conf.template) ══════════════════════
           │ /black, /coop (WS)                       │ /api/v1/* (HTTP, 32k body, no-store)
           ▼                                          ▼
  [TB-4] Gateway (web_bridge.py)             [TB-6] Control Plane (/api/v1 + Control Agent)
           │                                          │                    │
           │ UDP (1 socket/WS + bind slot)            │ SQL/RLS            │ Canal JSON local tipado
           ▼                                          ▼                    ▼
  [TB-5] Game Tick 60 Hz (mp_server/NetworkManager)  [TB-7] Postgres 16 (public vs black_internal)
         (--trusted-bridge; console.fifo OFF)         │
                                                      ▼
                                             [TB-8] Outbox Worker (webhooks.py / discord_consumer.py)
                                                      │ HTTPS :443 (SSRF guard + IP pinning + HMAC)
                                                      ▼
                                             [TB-9] Destinos Externos (Discord / Webhooks genéricos)
```

| Fronteira | Descrição | Dados que atravessam | Invariante de segurança |
| --- | --- | --- | --- |
| `TB-1 -> TB-3` | Navegador jogador -> Edge nginx | JWT de sessão, perfil/prefs, join ticket em body HTTP ou 1º frame WS | Nenhuma credencial ou `?room=`/`?role=`/`?build=` na URL/query string; `web/saves.mjs` nunca exporta sessão |
| `TB-2 -> TB-3` | Navegador admin -> Edge nginx | Credencial admin, código TOTP/MFA, `X-CSRF-Token` (vinculado ao `jti`), `If-Match` | Origem separada e CSP isolada do cliente de jogo; cookie `HttpOnly; Secure; SameSite=Strict` |
| `TB-3 -> TB-4/TB-6` | Edge nginx -> Gateway / Control Plane | `X-Forwarded-For $remote_addr`, `X-Request-Id`, frames WS, JSON `/api/v1` (até `32k`) | Proxy força `X-Forwarded-For $remote_addr` e preserva `Cache-Control: no-store`; `BLACK_TRUSTED_PROXIES` limitado a CIDRs exatos |
| `TB-4 -> TB-5` | Gateway -> Servidor nativo 60 Hz | Datagramas UDP `0x424C4143` (`player_name` imposto pelo ticket) e vínculo `(principal, instance, connection, slot)` | Gateway consome ticket obrigatoriamente no Control Plane, vincula `slot` via `PacketJoinAck` e `/service/participations/bind`; `--trusted-bridge` isenta IP compartilhado de `AddressOnly()` |
| `TB-6 -> TB-5` | Control Plane / Agent -> `mp_server` | Config tipada + `desired_revision`, comandos tipados por `ParticipantRef` | Proibido escrever em `console.fifo` ou formatar TOML não escapado; `console.fifo` desabilitado quando Control Agent está ativo; sem shell ou Docker socket |
| `TB-6 -> TB-7` | Control Plane -> PostgreSQL 16 | Queries autenticadas (RLS ou `black_service` com `BYPASSRLS`) | `public` protegido por RLS sem `user_metadata` e sem `INSERT` direto de `authenticated` em `player_profiles`; `black_internal` inacessível ao cliente |
| `TB-8 -> TB-9` | Outbox Worker -> Webhooks externos | Eventos assinados (`HMAC-SHA256`) ou embeds Discord sanitizados | Apenas HTTPS na porta `443`, sem IPs literais, validação DNS+IP (`is_global` + NAT64/`::/96`/reservados), IP pinning com TLS SNI `CERT_REQUIRED`, sem redirects |

### 2.2 Matriz de Ameaças STRIDE e Mitigações Concretas

| ID | Categoria STRIDE | Ameaça | Vetor / Superfície | Mitigação obrigatória |
| --- | --- | --- | --- | --- |
| `T-01` | **Spoofing** | Impersonação por `public_id` ou apelido | Cliente envia `blk_<24hex>` ou nickname de outro jogador esperando assumir conta/stats, ou forja `PacketJoinRequest.player_name` via UDP | `public_id` e `nickname` são públicos não-secretos. Toda mutação exige JWT válido (`iss`, `aud`, `exp`, `sub`, não-revogado, `deleted_at IS NULL`). `web_bridge.py` sobrescreve `PacketJoinRequest.player_name` pelo `nickname` do ticket e limita `JoinRequest` a `2 req/s` (burst `4`) |
| `T-02` | **Tampering / EoP** | Adulteração de `user_metadata` | Jogador edita metadados no provedor Auth (ex. `{"role":"admin"}`) tentando escalar privilégio em RLS/API | Nenhuma policy RLS ou endpoint lê `user_metadata` para autorização. Papéis e escopos administrativos residem exclusivamente em `black_internal.admin_users` e `admin_server_scopes` |
| `T-03` | **Elevation of Privilege** | Armadilha do papel SQL `authenticated` | Usuário anônimo Supabase recebe papel Postgres `authenticated`; policy permissiva libera escrita global ou escolha de `public_id` | RLS deny-by-default em todas as tabelas; `authenticated` só faz `SELECT`/`UPDATE(nickname)` na própria linha de `player_profiles` (sem `INSERT` direto) e própria linha de `player_preferences`; zero grants em `black_internal.*` |
| `T-04` | **Information Disclosure** | Vazamento de token/ticket/`room_code` em URLs, logs ou `.zip` de saves | `?ticket=...` ou `?room=...` em WS aparece em logs nginx/bridge; exportação em `web/saves.mjs` inclui `localStorage` | Join tickets trafegam apenas em resposta JSON de `POST /api/v1/sessions/join-ticket` e no 1º frame WS (`BKAU` / `{"type":"auth"}`); `--require-auth` proíbe `?room=`/`?role=`/`?build=` na URL `/coop`; `saves.mjs` lê apenas `/saves/E`; logger redige segredos |
| `T-05` | **Denial of Service / Spoofing** | Colisão de IP compartilhado do bridge no `NetworkManager` | `web_bridge.py` abre sockets UDP do mesmo container IP; `AddressOnly` em `src/net/network.cpp` agrupa ou bane todos os jogadores web | Sob `--trusted-bridge <cidr>`, `NetworkManager` não aplica `join_by_address_`, `PasswordLocked()` nem `bans_` por `AddressOnly()` (limita flood por `(ip, port)`). Limites e bans web usam `principal_id`, `connection_id` e `black_internal.server_bans` |
| `T-06` | **Elevation / Repudiation** | Transferência de identidade/privilégio em reuso de slot | Jogador A sai do slot 3 (`join_count_[3]` antigo); jogador B entra no slot 3 antes de um kick/ban ou evento | `web_bridge.py` extrai `slot` do `PacketJoinAck`, vincula `(server_instance_id, connection_id, slot, player_id, public_id, ticket_jti)` via `/service/participations/bind` (auto-fechando linha antiga com `connection_id` menor) e `mp_server` valida `(server_instance_id, connection_id, slot)` na thread de autoridade |
| `T-07` | **Tampering** | Lost-update race e deadlocks de retry em configuração (`If-Match`) | Dois admins editam config simultaneamente; `If-Match: *` ou retry após `503` quebra consistência | `If-Match` obrigatório (rejeita `*`, `W/`, sem aspas, zeros à esquerda e múltiplos ETags); idempotência por `(server_id, request_id)` + `payload_hash`; falha síncrona do Control Agent faz rollback sem incrementar `desired_revision` (`503`); aceitação assíncrona incrementa `desired_revision` (`202`) até `config/ack` monotônico |
| `T-08` | **Elevation of Privilege** | Abuso de console livre, `console.fifo`, caminhos ou Docker socket | Painel admin ou Control Agent injeta texto em `console.fifo` (`\n`, `password`, `reload`), TOML não escapado, shell ou `/var/run/docker.sock` | Nenhuma rota aceita texto livre, shell, caminhos arbitrários ou Docker socket. Control Agent é proibido de escrever em `console.fifo` ou formatar TOML não escapado; `mp_server` desabilita `console.fifo` no modo Control Agent e aceita apenas JSON tipado validado |
| `T-09` | **SSRF / Info Disclosure** | SSRF no cadastro/entrega de webhooks genéricos | Admin comprometido ou erro registra `http://`, portas não-443, IPs literais (octal/hex/int/zone-ID), `::127.0.0.1`, NAT64 `64:ff9b::/96`, `fec0::/10`, DNS rebinding ou `302 -> internal` | Cadastro exige admin+MFA; apenas `https://` na porta `443`, sem `userinfo`, proibição de qualquer IP literal; na conexão resolve DNS, exige `is_global and not is_multicast`, extrai IPv4 de `::ffff:0:0/96`, `::/96`, `2002::/16`, `2001:0::/32`, `64:ff9b::/96` e `64:ff9b:1::/48`, bloqueia reservados, fixa IP no socket com TLS `CERT_REQUIRED` + `check_hostname=True` + SNI e desabilita redirects |
| `T-10` | **Tampering / Replay** | Replay, adulteração ou envenenamento de cache em webhooks | Atacante envia `event_id` forjado antes do HMAC para envenenar cache anti-replay ou usa janela assimétrica de 601 s contra cache de 300 s | Assinatura HMAC-SHA256 sobre `f"{timestamp}.{event_id}.".encode("utf-8") + raw_body_bytes`; receptor valida `^[0-9]{1,12}$`, janela `[now - 300, now + 60]` e `hmac.compare_digest` **antes** de consultar/gravar cache anti-replay (TTL >= 3600 s) ou parsear JSON; checa `body.event_id` e `body.event_type` |
| `T-11` | **Denial of Service** | Spam de contas anônimas e abuso de rate limit | Bot cria milhares de sessões anônimas, tickets ou consultas de status exaurindo cota global | Rate limit dedicado em `POST /api/v1/auth/anonymous` (`5 req/min`, burst `10` por Trusted IP + cota por `Origin`), separado dos buckets autenticados/admin, usando `X-Forwarded-For` forçado pelo nginx (`$remote_addr`) e `BLACK_TRUSTED_PROXIES` restrito |
| `T-12` | **Denial of Service / Downgrade** | Queda de banco, provedor de Auth ou webhook | Indisponibilidade de Postgres/Auth/Discord tenta travar o tick de 60 Hz ou força fallback sem auth ou rejeita `match.finished` | Tick 60 Hz nunca faz I/O de DB/HTTP/DNS; novas conexões/mutações falham fechadas (`401/403/503`, inclusive `/service/tickets/consume`); `match_results` persiste independente do cap de `10.000` linhas do outbox |

---

## 3. Identidade Técnica Anônima de Jogador e Semântica de Recuperação

### 3.1 Separação Estrita em 3 Camadas

| Camada | Artefato / Representação | Quem gera / valida | Pode autenticar? | Pode autorizar admin/stats? |
| --- | --- | --- | --- | --- |
| **1. Identidade Pública** | `public_id` opaco (formato `blk_<24hex>`, ex.: `blk_9f8e7d6c5b4a3210fedcba98`) + `nickname` (1..24 chars UTF-8 sanitizados, sem controles C0/C1/DEL/Bidi) | Servidor gera `public_id` via CSPRNG server-side (`black_service` em `POST /api/v1/auth/anonymous`); jogador escolhe `nickname` | **NUNCA** | **NUNCA** |
| **2. Autenticação (Sessão)** | `access_token` (JWT assinado, `aud="black-player-v1"`) + `refresh_token` via login anônimo técnico (sem formulário de email/senha). Uso de pseudônimo técnico no backend (`sub` UUID) | Provedor de Auth / emissor F4; validado por assinatura, `iss`, `aud`, `exp`, `sub`, `jti`, `subject_revocations` e `deleted_at IS NULL` | **SIM** (posse do token secreto) | **NÃO** por si só (exige checagem de recurso/escopo) |
| **3. Autorização** | Permissões por tabela/linha (RLS em `public.player_profiles`, `public.player_preferences`) e regras de endpoint no Control Plane | PostgreSQL RLS + FastAPI authorization guards | N/A | **SIM** — e `authenticated` nunca autoriza stats, kills, roles, bans ou config |

Regras adicionais de privacidade e anti-abuso:
- `public_id` persistente é um **pseudônimo**, não garantia de anonimato absoluto. Rankings, eventos e notificações nunca incluem IP, `sub` interno bruto, email ou tokens.
- Nunca usar fingerprint de hardware, hash de `nickname` ou endereço IP como prova de identidade ou autenticação.

### 3.2 Semântica Explícita de Perda e Recuperação

1. **Persistência inicial no navegador:**
   - A sessão técnica do jogador é persistida localmente no navegador (`localStorage`, chave dedicada `black-session`, separada de preferências `black-online` e de saves).
2. **Perda irreversível na fase inicial:**
   - Limpar dados do navegador (`localStorage`), usar janela anônima fechada, encerrar sessão definitivamente (`DELETE /api/v1/me` ou logout sem refresh) ou perder o dispositivo **resulta na perda da identidade anônima**.
   - **Proibição de recuperação por dado público:** É proibido prometer ou implementar recuperação entre dispositivos a partir apenas do `public_id` ou do `nickname`.
3. **Isolamento de exportação de saves (`web/saves.mjs`):**
   - `web/saves.mjs` opera exclusivamente sobre `/saves/E` (IndexedDB `black-saves`) ao gerar/importar `.zip`. Nenhuma credencial de sessão (`access_token`, `refresh_token`, join ticket) pode ser incluída no `.zip` de saves.
4. **Fluxo futuro (fora de escopo F4):**
   - Qualquer futura recuperação por frase secreta ou pareamento entre dispositivos exigirá especificação própria com rotação de chaves, revogação, proteção contra roubo/replay e aprovação explícita de produto.

### 3.3 Evasão de Banimento e Abuso de Perfis Anônimos

Como perfis anônimos têm custo baixo de criação, banimento apenas por `sub`/`public_id` não impede evasão sozinho. A defesa combina:
- Rate limit dedicado em `POST /api/v1/auth/anonymous` (`5 req/min`, burst `10` por IP real confiável + cota por `Origin`), isolado das cotas de jogadores autenticados e admins.
- Limite de emissão de join tickets por principal e por IP confiável (ex.: 10 tickets/minuto por principal, 30/minuto por IP).
- Persistência de bans por servidor em `black_internal.server_bans` (verificada em `POST /api/v1/sessions/join-ticket` -> `403 PLAYER_BANNED`) e revogação imediata de sessões via `black_internal.token_revocations`, `black_internal.subject_revocations` (`revoked_before >= iat`) e `player_profiles.deleted_at IS NULL`, sem introduzir fingerprinting invasivo de hardware como credencial.

---

## 4. Identidade Administrativa Separada, MFA e Transporte

1. **Segregação total de identidades e chaves:**
   - Administradores utilizam contas exclusivas em `black_internal.admin_users` (senha com `Argon2id` ou `scrypt`, sal aleatório por admin e verificação dummy em tempo constante quando `handle` não existe) e escopos em `black_internal.admin_server_scopes`.
   - Tokens anônimos ou de jogadores (`authenticated`, `anon`, `aud="black-player-v1"`) **jamais** acessam rotas `/api/v1/admin/*` (sempre `403 Forbidden`, mesmo se o token contiver `user_metadata: {"role": "admin"}`).
   - Audiences e chaves de assinatura estritamente separadas: `aud="black-player-v1"` (jogador), `aud="black-admin-mfa-challenge-v1"` (desafio `aal1`), `aud="black-admin-v1"` (sessão admin operacional `aal2`) e `aud="black-bridge-v1"` (join ticket).
   - Segredos em repouso (`admin_users.totp_secret_encrypted` e `webhook_destinations.secret_ciphertext`) usam **AEAD AES-256-GCM** com chave dedicada `BLACK_DATA_ENCRYPTION_KEY` (separada dos segredos JWT/ticket) e AAD vinculada à chave primária da linha.
2. **Exigência obrigatória de MFA (`aal2` / TOTP RFC 6238):**
   - Login administrativo ocorre em duas etapas (`POST /api/v1/admin/auth/login` emite `mfa_challenge_token` `aal1` de **uso único** e validade 180 s, proibido de operar qualquer recurso administrativo, seguido de `POST /api/v1/admin/auth/mfa/verify` validando TOTP RFC 6238 em janela controlada de ±1 passo de 30 s).
   - `mfa_challenge_token` é consumido no primeiro sucesso e bloqueado após no máximo `5` tentativas TOTP inválidas; o passo TOTP aceito é persistido atomicamente em `black_internal.admin_users.last_totp_step` (`WHERE last_totp_step IS NULL OR last_totp_step < $step`), impedindo replay entre workers e reinícios.
   - O token administrativo operacional exige `aal == "aal2"`, `"mfa"` ou `"totp"` em `amr`, `jti` não revogado, ausência de entrada em `subject_revocations` com `revoked_before >= iat`, e confirmação no PostgreSQL de que `admin_users.active = true` e `admin_users.mfa_enabled = true`.
   - Qualquer chamada admin com token sem MFA retorna `403 Forbidden` (`MFA_REQUIRED`).
3. **Escopo granular por servidor e ação:**
   - `admin_server_scopes` lista os pares `(admin_id, server_id, scopes[])`, onde `scopes` pertence ao conjunto fechado `{"config:read", "config:write", "moderation:execute", "webhooks:read", "webhooks:write", "audit:read", "outbox:read"}`.
   - Um admin autorizado para `server-a` que tente ler/alterar `server-b` (incluindo config, moderação, auditoria, outbox ou `webhook_destinations.server_id`) recebe `403 Forbidden` (`SERVER_SCOPE_DENIED`), e a tentativa negada é auditada.
4. **Política de Transporte Administrativo (`server/admin_ui/` vs. clientes programáticos):**
   - **Browser (`server/admin_ui/`):** utiliza cookie `HttpOnly; Secure; SameSite=Strict` (`__Host-black_admin` sob HTTPS; `black_admin` apenas em loopback HTTP de teste local) pareado com `X-CSRF-Token` obrigatório em toda requisição mutante (`POST`, `PATCH`, `PUT`, `DELETE`), sendo o `X-CSRF-Token` **vinculado criptograficamente por HMAC-SHA256 ao `jti` da sessão admin**. `server/admin_ui/` nunca armazena tokens admin em `localStorage` ou `sessionStorage`.
   - **Clientes programáticos / CLI:** utilizam `Authorization: Bearer <admin_jwt>` (somente em memória de processo ou cofre do SO; nunca persistido em `localStorage` de navegador).
   - **Isolamento de UI:** `server/admin_ui/` opera obrigatoriamente em **origem separada** (host ou porta distintos em staging e produção — nunca como subpath na origem do cliente de jogo) com CSP própria; nunca é copiado para `out/web-dist` nem referenciado pelo menu F10 do cliente de jogo.

---

## 5. Protocolo de Vínculo Gateway-para-Jogo (`Principal Binding`)

O gateway `server/web_bridge.py` abre um socket UDP por cliente WebSocket, fazendo o servidor nativo (`src/net/network.cpp`) enxergar apenas o IP do container do gateway. Para impedir que `AddressOnly()` agrupe ou bana todos os jogadores web, impedir falsificação de apelido UDP e impedir transferência de identidade em reuso de slot, adota-se o seguinte protocolo:

1. **Emissão do Join Ticket (`POST /api/v1/sessions/join-ticket`):**
   - Jogador autenticado envia `{server_id, server_instance_id, mode, room_action, room_code?}` (com validação completa da matriz `mode` / `room_action` / `room_code` `^[A-HJ-NP-Z2-9]{6}$`).
   - Control Plane valida JWT, verifica `deleted_at IS NULL`, `token_revocations`, `subject_revocations` e ausência de banimento ativo em `black_internal.server_bans` (`403 PLAYER_BANNED`), e emite um **Join Ticket** compacto assinado com HMAC-SHA256 (`HS256`, segredo `BLACK_BRIDGE_TICKET_SECRET` compartilhado apenas entre Control Plane e Gateway):
     - Claims: `jti` (UUIDv4 único), `sub`, `public_id`, `nickname`, `server_id`, `server_instance_id`, `mode`, `room_action`, `room_code?`, `iat`, `exp` (`TTL = 60 s`), `iss`, `aud = "black-bridge-v1"`.
   - O ticket é devolvido no corpo JSON da resposta HTTP (`Cache-Control: no-store`). **Proibido colocar o ticket em URL, query string ou logs.**
2. **Autenticação no Primeiro Frame WebSocket (`server/web_bridge.py`):**
   - **Modo TDM (`/black`, subprotocolo `black-udp-v1`):**
     - Imediatamente após o handshake WS, antes de criar o socket UDP upstream, o cliente envia o frame binário de controle `0x424B4155` (`'BKAU'`). O gateway parseia o cabeçalho `'BKAU'` (`len >= 8`) **antes** de `valid_packet()` (`MIN_PACKET=12`), rejeitando qualquer primeiro frame diferente de `'BKAU'` (incluindo `0x424C4143` `MsgType=20` `InfoRequest` sob `--require-auth`).
     - Em modo autenticado F4 (`BLACK_WEB_F4_AUTH=1`), `web/multiplayer.mjs` consulta o status do servidor via `GET /api/v1/servers/status` (mesma origem, sem ticket WS), enquanto `web/server-probe.mjs` é preservado para `--no-require-auth` e `tests/test_server_probe.mjs`.
     - O gateway valida assinatura HMAC-SHA256 (tempo constante), `exp`/`iat`, `aud`, `mode == "tdm"`, `server_instance_id` ativo, usa o cache local de `jti` apenas como pré-filtro rápido e executa **chamada obrigatória e fail-closed** `POST /api/v1/service/tickets/consume` ao Control Plane (se o Control Plane/DB estiver indisponível, retorna `BKAR` `status=7` `AUTH_UNAVAILABLE` e fecha WS com `1013`).
     - Em caso de sucesso, o gateway aloca um `connection_id` monotônico único, envia o frame ack `0x424B4152` (`'BKAR'`) ao cliente, vincula `(verified_principal, server_instance_id, connection_id)` e abre o socket UDP para o servidor nativo.
     - **Anti-spoofing de apelido e vínculo de slot:** ao encaminhar `PacketJoinRequest` (`MsgType=2`), `web_bridge.py` **sobrescreve obrigatoriamente `player_name`** (bytes `12..44`) com o `nickname` do ticket verificado e aplica limite específico de `2 req/s` (burst `4`) para `JoinRequest` por conexão WS. Ao receber `PacketJoinAck` (`MsgType=3`, `reject == 0`, `assigned_id > 0`) do servidor nativo, `web_bridge.py` extrai o `slot` (`assigned_id`) e invoca `POST /api/v1/service/participations/bind` (e `/service/participations/unbind` ao desconectar) para manter `(server_instance_id, connection_id, slot, player_id, public_id, ticket_jti)` atualizado em `black_internal.participations`.
   - **Modo Co-op (`/coop`, subprotocolo `black-coop-v1`):**
     - Sob `--require-auth`, a URL `/coop` **proíbe** `?room=`, `?role=` e `?build=` na query string; toda a intenção é enviada exclusivamente no primeiro frame texto JSON: `{"type":"auth","ticket":"<compact_ticket>","build":"<build>","visibility":"private"|"public_notice"}`.
     - O gateway valida o ticket (`mode == "coop"`, `room_action` compatível com `"coop_host"` ou `"coop_join"`, `room_code` se `"coop_join"`) e executa `POST /api/v1/service/tickets/consume` obrigatório (fail-closed `AUTH_UNAVAILABLE` / WS `1013`) antes de criar ou ingressar na sala.
3. **Isenção `--trusted-bridge` no `mp_server` / `NetworkManager` e Proteção contra Reuso (`ParticipantRef`):**
   - Quando `--trusted-bridge <cidr>` é configurado no `mp_server` (ex.: rede bridge Docker / loopback), `NetworkManager` **não** aplica `join_by_address_`, `PasswordLocked()` nem `bans_` por `AddressOnly()` para pacotes vindos desse CIDR — aplica limite de flood por `(ip, port)` e delega identidade, rate limits e banimentos de jogadores web ao Gateway + Control Plane (`black_internal.server_bans` + `ParticipantRef`).
   - O vínculo completo associa `(verified_principal, server_instance_id, connection_id, slot)` seguindo `net::tdm::ParticipantRef{run, connection, slot}` e `join_count_[slot]` em `NetworkManager`, com `mp_server` armazenando `connection_id` por slot ativo e verificando `(server_instance_id, connection_id, slot)` atomicamente na thread de autoridade ao executar moderação (`kick`/`ban`), retornando `409 PARTICIPANT_NOT_ACTIVE` se o slot mudou.
   - Ao desconectar (`connection.close` ou timeout UDP / `ReleaseClient`), o gateway chama `/service/participations/unbind` e o servidor limpa imediatamente o vínculo. Em qualquer reuso de slot antes do unbind, o Control Plane fecha automaticamente linhas abertas (`left_at IS NULL`) com `connection_id` menor.
4. **Modo `--require-auth` / `BLACK_BRIDGE_REQUIRE_AUTH`:**
   - `server/web_bridge.py` define `--require-auth` como **`True` por padrão** (`BLACK_BRIDGE_REQUIRE_AUTH=1`, *fail-closed*); o processo falha ao iniciar se `--require-auth` estiver ativo e `BLACK_BRIDGE_TICKET_SECRET` estiver ausente ou menor que 32 bytes.
   - `M-API-01` atualiza `deploy/web/compose.yaml` e `deploy/release/compose.yaml` com `BLACK_BRIDGE_REQUIRE_AUTH=1` explícito e atualiza `tests/test_coop_relay.py` linha 40 para passar `--no-require-auth` (preservando todas as asserções existentes; em modo legado `--no-require-auth`, `/coop` omite `"visibility"` e `"public_id"` de `{"type":"room",...}`). `--no-require-auth` nunca é habilitado em staging/produção.
5. **IP Encaminhado Confiável (`BLACK_TRUSTED_PROXIES`):**
   - Tanto `nginx` (`set_real_ip_from` restrito aos CIDRs exatos do proxy/loopback) quanto `server/control_plane` e `server/web_bridge.py` ignoram `X-Forwarded-For` / `X-Real-IP` vindos de endereços fora de `BLACK_TRUSTED_PROXIES`. O edge `nginx` sobrescreve `X-Forwarded-For $remote_addr` em `/api/v1/`, `/black` e `/coop`.

---

## 6. Separação Estrita de Planos e Tabela de Modos de Falha

Os três planos são isolados:
- **Plano de Jogo (Tick 60 Hz):** `mp_server`, `mp_match`, `NetworkManager`. **Zero** chamadas síncronas a PostgreSQL, HTTP externo ou resolução DNS na thread do tick.
- **Plano de Controle (`/api/v1` + Control Agent):** autenticação, perfis, preferências, join tickets, configuração com `If-Match`, moderação tipada, auditoria.
- **Plano de Notificação (Outbox Worker):** consumo assíncrono de eventos autoritativos e entrega para Discord / webhooks genéricos.

| Cenário de falha | Resposta HTTP / WS (Fail-Closed) | Impacto no Tick 60 Hz ativo | Comportamento de recuperação |
| --- | --- | --- | --- |
| **Provedor de Auth indisponível** (JWKS/Auth timeout ou 5xx) | Endpoints autenticados e `POST /sessions/join-ticket` retornam `503 Service Unavailable` (`AUTH_UNAVAILABLE`); WS rejeita novas entradas com `1013`/`4401`. **Nunca** faz downgrade para identidade afirmada pelo cliente | **NENHUM** — partidas em andamento continuam sem interrupção nem queda de jogadores já vinculados | Cache de chaves JWKS pode validar tokens não-expirados somente se a verificação de revogação no PostgreSQL (`token_revocations`, `subject_revocations`, `deleted_at IS NULL`, `admin_users.active AND mfa_enabled`) tiver sucesso; se o DB falhar durante o fallback JWKS, falha fechada com `503` |
| **PostgreSQL indisponível** (conexão recusada / timeout / read-only) | Endpoints dependentes de escrita/consulta (incluindo `/service/tickets/consume`) retornam `503 Service Unavailable` (`STORAGE_UNAVAILABLE`); `GET /health` reporta `degraded`; `/black` retorna `BKAR` `7=AUTH_UNAVAILABLE` | **NENHUM** — servidor nativo e gateway mantêm sessões ativas em curso sem bloquear o loop 60 Hz | Sidecar/servidor mantém buffer limitado local de eventos autoritativos em memória; ao restabelecer o DB, drena eventos idempotentes por `event_id`; novas admissões retomam após readiness |
| **Control Agent inacessível** (timeout ou recusa no canal local) | Em falha síncrona do Control Agent, `PATCH /admin/servers/{id}/config` **faz rollback e NÃO incrementa `desired_revision`**, retornando `503 CONTROL_AGENT_UNAVAILABLE` (`Retry-After: 5`) com auditoria `failed`; moderação retorna `503` auditado | **NENHUM** — servidor mantém a última configuração válida carregada em memória | Em `503` síncrono, o operador pode reenviar com o mesmo `expected_revision` e `request_id` sem colidir em `409`. Quando aceita assincronamente (`202 Accepted`), `desired_revision` avança e `effective_revision < desired_revision` persiste até `config/ack` |
| **Destino de Webhook inacessível / HTTP `429` / `5xx` / Cap de Outbox** | Outbox não retorna erro ao jogador/jogo; entrega entra em `pending` com backoff exponencial + jitter (ou respeita `Retry-After` em `429` até 60 s). `match_results` persiste independente do cap de `10.000` linhas do `event_outbox` | **NENHUM** — zero bloqueio no jogo ou no Control Plane HTTP | Após `MAX_ATTEMPTS` (padrão 8), registro move para `dead_letter` preservando carga até poda; em overflow do cap de `10.000` pendentes, podam-se primeiro entregues/dead-letter e depois eventos pendentes não-críticos mais antigos |
| **Join Ticket expirado, assinatura inválida ou replayed (`jti` já usado)** | Gateway envia `BKAR` erro (`EXPIRED` / `REPLAYED` / `INVALID_TOKEN`) ou JSON `error` e fecha WS (`1008`/`4401`/`4403`); `/service/tickets/consume` retorna `401`/`409` | **NENHUM** — nenhum socket UDP ou slot é alocado para o atacante | Cliente autenticado deve solicitar novo `POST /api/v1/sessions/join-ticket`; tentativas repetidas disparam rate limit por principal/IP confiável |
| **Slot desconectado no meio de ação administrativa ou evento** | `POST /admin/servers/{id}/moderation` cujo `(server_instance_id, connection_id, slot)` não está mais ativo retorna `409 Conflict` (`PARTICIPANT_NOT_ACTIVE`) sem afetar novo ocupante do slot | **NENHUM** — evita kick/ban errado no novo jogador que assumiu o slot | Ação é registrada na auditoria como `rejected_stale_participant`; admin deve consultar lista atual de participantes se precisar agir sobre outra conexão |

---

## 7. Matriz Completa de Autorização

Legenda:
- **ALLOW (próprio)**: permitido apenas onde `owner == principal` e restrito às colunas permitidas.
- **ALLOW (escopo)**: permitido apenas se `admin` tem MFA (`aal2`) e `(admin_id, server_id, action_scope)` em `admin_server_scopes`.
- **DENY**: bloqueado por RLS (0 linhas / `42501`) e por camada HTTP (`401` sem auth / `403` sem permissão).

| Recurso / Endpoint | `anon` | `authenticated` Jogador A | `authenticated` Jogador B | `service` Instância S1 | `service` Instância S2 | `admin_no_mfa` | `admin_server_A` (c/ MFA) | `outbox_worker` |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| `public_server_status` (`GET /servers/status`) | **ALLOW** (agregado, sem IPs/logs/salas privadas) | **ALLOW** (agregado) | **ALLOW** (agregado) | **ALLOW** | **ALLOW** | **ALLOW** | **ALLOW** | **DENY** (não precisa) |
| `player_profiles` (`GET/PATCH /me/profile`) | **DENY** (`401` / RLS) | **ALLOW** próprio A (`nickname` apenas; `INSERT` direto revogado) | **DENY** em A; **ALLOW** próprio B | **READ** limitado via API se necessário | **READ** limitado | **DENY** (nunca mutação de perfil) | **READ** público (`public_id`, `nickname`) | **DENY** |
| `player_preferences` (`GET/PUT /me/preferences`) | **DENY** (`401` / RLS) | **ALLOW** próprio A (não altera regra competitiva) | **DENY** em A; **ALLOW** próprio B | **DENY** | **DENY** | **DENY** | **DENY** | **DENY** |
| `server_instances` / `participations` (`black_internal`) | **DENY** (0 grants) | **DENY** (0 grants) | **DENY** (0 grants) | **ALLOW** apenas `S1` (`/participations/bind|unbind`) | **DENY** em S1; **ALLOW** `S2` | **DENY** | **READ** apenas `server_A` (sem IPs brutos) | **READ** metadados de instância |
| `server_bans` / `subject_revocations` (`black_internal`) | **DENY** (0 grants) | **DENY** (0 grants) | **DENY** (0 grants) | **READ** via `/sessions/join-ticket` | **READ** via `/sessions/join-ticket` | **DENY** (`403`) | **ALLOW** ban/unban apenas `server_A` | **DENY** |
| `match_results` (`black_internal`) | **DENY** (0 grants) | **DENY** (proibido escrever kills/score) | **DENY** | **ALLOW** inserir resultados de `S1` | **DENY** em S1; **ALLOW** `S2` | **DENY** | **READ** `server_A` | **READ** para `match.finished` |
| `server_config_revisions` (`GET/PATCH /admin/servers/:id/config`) | **DENY** (`401`/`403`) | **DENY** (`403`) | **DENY** (`403`) | **ALLOW** `config/ack` apenas `S1` | **DENY** em S1; **ALLOW** `S2` | **DENY** (`403` `MFA_REQUIRED`) | **ALLOW** apenas `server_A` (`If-Match` + escopo) | **DENY** |
| `admin_audit_log` (`GET /admin/audit-logs`) | **DENY** (0 grants) | **DENY** (0 grants) | **DENY** (0 grants) | **DENY** | **DENY** | **DENY** (`403`) | **READ** filtrado por `server_A`; **APPEND** via API; **UPDATE/DELETE PROIBIDO** | **DENY** |
| `event_outbox` (`GET /admin/outbox`, `POST /service/events`) | **DENY** (0 grants) | **DENY** (0 grants) | **DENY** (0 grants) | **ALLOW** publicar eventos de `S1` | **ALLOW** publicar eventos de `S2` | **DENY** (`403`) | **READ** `server_A` | **ALLOW** claim/update delivery state |
| `webhook_destinations` (`POST/GET/DELETE /admin/webhooks`) | **DENY** (0 grants) | **DENY** (0 grants) | **DENY** (0 grants) | **DENY** | **DENY** | **DENY** (`403`) | **ALLOW** apenas `server_A` (escopo `webhooks:*`, segredo redigido no `GET`) | **READ** URL/segredo interno para envio |
| `/api/v1/sessions/join-ticket` | **DENY** (`401`) | **ALLOW** apenas para seu próprio `sub` (se não banido) | **ALLOW** apenas para seu próprio `sub` (se não banido) | **ALLOW** `/service/tickets/consume` obrigatório p/ `S1` | **DENY** tickets de `S1` | **DENY** (token admin não joga como jogador) | **DENY** | **DENY** |
| `/api/v1/admin/*` (`/admin/*`) | **DENY** (`401`/`403`) | **DENY** (`403`) | **DENY** (`403`) | **DENY** (`403`) | **DENY** (`403`) | **DENY** (`403` `MFA_REQUIRED`) | **ALLOW** apenas `server_A` e ações autorizadas | **DENY** |

> **Nota sobre `service_role` / `black_service`:** O uso de `service_role` / `black_service` (`BYPASSRLS`) no backend contorna o RLS do PostgreSQL. Portanto, **todo** endpoint do Control Plane deve revalidar explicitamente a identidade, posse, escopo de servidor e política da rota antes de executar consultas privilegiadas.

---

## 8. Política de Visibilidade de Salas Co-op Privadas e Defesa SSRF / Assinatura de Webhooks

### 8.1 Privacidade de Código de Sala Co-op (`room.created`)

- Toda sala co-op criada nasce com **`visibility = "private"`** por padrão.
- O evento `room.created` no outbox registra `visibility` (`"private"` ou `"public_notice"`).
- **Regra estrita de emissão (`AND`):** o campo `data.room_code` é **omitido/`null` por padrão** para **todos** os destinos (tanto webhooks genéricos quanto o consumidor Discord oficial `discord_consumer.py`). Ele só pode ser incluído no payload entregue quando **ambas** as condições forem verdadeiras simultaneamente (`AND`):
  1. A sala foi criada explicitamente com `visibility = "public_notice"`; **e**
  2. O destino cadastrado possui `allow_private_room_codes = true` definido explicitamente por um administrador autenticado com MFA.
- Uma sala criada com `visibility = "private"` **nunca** emite `room_code` para Discord nem para webhooks genéricos sob nenhuma configuração de destino. O consumidor Discord preserva igualmente o throttle de 60 s de `black_discord_notify.py`.

### 8.2 Política de SSRF e Assinatura de Webhooks Genéricos

1. **Cadastro somente por Administrador com MFA:** jogadores e serviços não registram destinos webhook; cada destino pertence obrigatoriamente a um `server_id` validado contra `admin_server_scopes`.
2. **Validação estática e de URL:**
   - Apenas esquema `https://` (`http://`, `file://`, `gopher://`, etc. são rejeitados).
   - Proibido `userinfo` (`https://user:pass@host`), contrabarras (`\`), caracteres de controle/não-ASCII não-IDNA e pontos finais no hostname (`localhost.`).
   - Porta permitida **estritamente `443` apenas** (zero exceção para portas `>= 1024`; testes unitários usam transporte/mock em memória).
   - **Proibição de IPs literais:** rejeitar **todo** endereço IP literal no hostname (IPv4/IPv6 canônico, octal `0177.0.0.1`, hex `0x7f000001`, inteiro decimal `2130706433`, abreviado `127.1`, colchetes IPv6 e zone-IDs `%eth0`) tanto no cadastro quanto no envio.
   - Para destinos `kind = "discord"`, manter também a validação estrita de domínio oficial (`discord.com`, `discordapp.com`, `canary.discord.com`, `ptb.discord.com` sob `/api/webhooks/<id>/<token>`).
3. **Bloqueio de rede e defesa contra DNS Rebinding (no momento da conexão):**
   - Resolver todos os registros `A` e `AAAA` do hostname no momento do envio.
   - Exigir **`ip.is_global and not ip.is_multicast`** para **todos** os endereços resolvidos e rejeitar explicitamente:
     - Loopback: `127.0.0.0/8`, `::1/128`
     - Privados / Site-local (RFC1918 / ULA / deprecated site-local): `10.0.0.0/8`, `172.16.0.0/12`, `192.168.0.0/16`, `fc00::/7`, `fec0::/10`
     - Link-local / Cloud Metadata: `169.254.0.0/16` (inclui `169.254.169.254`), `fe80::/10`, `fd00:ec2::254/128`
     - Não-especificados / CGNAT / Multicast / Reservados / Documentação / Benchmarking: `0.0.0.0/8`, `100.64.0.0/10`, `192.0.0.0/24`, `192.0.2.0/24`, `198.18.0.0/15`, `198.51.100.0/24`, `203.0.113.0/24`, `224.0.0.0/4`, `240.0.0.0/4`, `::/128`, `100::/64`, `2001:db8::/32`, `ff00::/8`
     - IPv4 embutido em IPv6: extrair o IPv4 embutido e aplicar todas as verificações acima para **`::ffff:0:0/96`** (`ipv4_mapped`), **`::/96`** (IPv4-compatible), **`2002::/16`** (`sixtofour`), **`2001:0::/32`** (`teredo`) e **NAT64 (`64:ff9b::/96` e `64:ff9b:1::/48`)**.
   - **IP Pinning em nível de socket com TLS estrito:** conectar diretamente ao endereço IP validado na porta `443` usando `ssl.CERT_REQUIRED`, `check_hostname=True`, SNI `server_hostname=original_hostname` e cabeçalho `Host: <original_hostname>`, evitando segunda resolução DNS (TOCTOU / DNS rebinding) sem enfraquecer validação X.509 SAN.
   - **Redirects desabilitados:** `follow_redirects=False`; respostas `301/302/303/307/308` são tratadas como falha controlada, nunca seguidas.
4. **Assinatura HMAC-SHA256 e Proteção contra Replay:**
   - Segredo por destino (`>= 32` bytes aleatórios), armazenado cifrado com **AEAD AES-256-GCM** (`BLACK_DATA_ENCRYPTION_KEY`, AAD `webhook_secret:<destination_id>:<server_id>`) em `black_internal.webhook_destinations.secret_ciphertext` e **redigido** em respostas `GET`, logs e mensagens de erro.
   - Assinatura calculada sobre os bytes exatos do corpo HTTP (`raw_body_bytes`):
     `signing_input = f"{timestamp}.{event_id}.".encode("utf-8") + raw_body_bytes`
     `X-Black-Signature-256: sha256=<hexdigest>`
   - Ordem obrigatória no receptor: validar `X-Black-Timestamp` ASCII estrito `^[0-9]{1,12}$` e janela **`now - 300 <= timestamp <= now + 60`** (span máximo `361 s`), verificar `X-Black-Signature-256` sobre `raw_body_bytes` com `hmac.compare_digest` **antes** de ler/gravar o cache anti-replay ou parsear JSON; só então consultar cache anti-replay (TTL `>= 3600 s`), validar `body["event_id"] == X-Black-Event-Id` e `body["event_type"] == X-Black-Event-Type` e gravar `event_id` no cache.

---

## 9. Mapeamento para `VALIDACAO.md` (`M13`–`M15`) e Gate de Segurança de 15 Itens

### 9.1 Mapeamento `M13`–`M15` (`docs/v0.6/VALIDACAO.md:71-73`)

| Caso `VALIDACAO.md` | Verificação automatizada (`DB-01` / `API-01` / `ADM-01` / `EVT-02` / `M-E2E-SEC`) | Evidência humana / Staging |
| --- | --- | --- |
| **M13 — Identidade** | `test_f4_db_rls.py` (isolamento A vs B, `black_service` `BYPASSRLS`, bloqueio `user_metadata`, sem `INSERT` direto de `public_id`), `test_f4_api.py` (impersonação por `public_id`/`nickname`, sessão expirada/revogada/multi-`jti`, `DELETE /me`, rate limit `auth/anonymous`), `test_f4_saves_isolation` (`.zip` sem credenciais) | Smoke em 2 dispositivos/perfis distintos confirmando que perda de `localStorage` não recupera por hash público |
| **M14 — API/Admin** | `test_f4_api.py` + `test_f4_bridge_auth.py` + `test_f4_admin.py` (tokens inválidos/expirados, jogador chamando admin `403`, admin sem MFA `403`, cross-server `403`, `server_bans`, `last_totp_step` anti-replay, ticket replay/expirado/consume fail-closed, `PacketJoinRequest` anti-spoofing, reuso de slot, `409`/`428`/`503` `If-Match`, desired vs effective ack, audit log imutável, ausência de `console.fifo`/shell/Docker) | Teste em painel `server/admin_ui/` em origem separada em staging validando cookie+CSRF-HMAC, TOTP e reload sem queda de partida |
| **M15 — Eventos/Serviços** | `test_f4_outbox_webhooks.py` + `test_discord_notify.py` (Discord 429/unreachable, SSRF IPv4/IPv6/NAT64/`::/96`/port!=443/IP-literal/userinfo/redirects/DNS-pinning, HMAC antes do cache/replay, idempotência `event_id`, overflow de outbox preservando `match_results`, DB down sem bloquear tick, privacidade `AND` de código de sala privada) | Validação em staging com Discord sandbox e monitor de tick 60 Hz |

### 9.2 Gate Obrigatório de Segurança (15 Itens de `API-IDENTIDADE-SEGURANCA-0.6.md:132`)

| # | Requisito do Gate | Milestone responsável | Prova automatizada exigida (`M-E2E-SEC`) |
| --- | --- | --- | --- |
| 1 | Token ausente / inválido / expirado | `M-API-01` / `M-E2E-SEC` | `401 Unauthorized` em todas as rotas protegidas e rejeição WS (`BKAU` fail-closed) |
| 2 | Jogador A lendo/escrevendo Jogador B | `M-DB-01` / `M-API-01` | RLS `0 rows` / `42501` no Postgres 16 e `403`/`404` em `/api/v1` |
| 3 | Autoelevação de papel (incluindo `user_metadata`) | `M-DB-01` / `M-API-01` | Mutação de role/`user_metadata`/stats/`public_id` rejeitada (`422`/`403`/RLS) |
| 4 | Admin do Servidor A operando no Servidor B | `M-ADM-01` | `403 Forbidden` (`SERVER_SCOPE_DENIED`) + entrada na auditoria (config, moderação e webhooks) |
| 5 | Replay de token / join-ticket / webhook / TOTP | `M-API-01` / `M-ADM-01` / `M-EVT-02` | Segundo uso de `jti` rejeitado (`/service/tickets/consume`); `last_totp_step` bloqueia replay TOTP; webhook fora de `[now-300, now+60]` ou `event_id` repetido rejeitado após HMAC |
| 6 | Slot reutilizado entre principais distintos | `M-API-01` / `M-ADM-01` | Entrada de B no slot de A gera novo `connection_id`; moderação para `connection_id` antigo retorna `409` |
| 7 | Token revogado (e `DELETE /me` multi-`jti`) | `M-API-01` | Entrada em `token_revocations`, `subject_revocations` ou `deleted_at IS NOT NULL` invalida imediatamente todos os tokens (`401`) |
| 8 | Conflito de revisão de configuração (`409` / `If-Match`) | `M-ADM-01` | `If-Match` ausente (`428`) ou inválido (`400`/`422`); segundo `PATCH` com revisão antiga retorna `409 Conflict` sem sobrescrever |
| 9 | Spam de contas anônimas / abuso de rate limit | `M-API-01` | Excesso em `POST /api/v1/auth/anonymous` (`5/min`, burst `10`) dispara `429` com `Retry-After` sem afetar buckets autenticados/admin |
| 10 | Webhook inacessível / HTTP `429` | `M-EVT-02` | Backoff limitado, respeito a `retry_after`, `dead_letter`, zero impacto no jogo e `match_results` independente do cap |
| 11 | Tentativas de SSRF (HTTP, porta != 443, IP literal, loopback, RFC1918, link-local, metadata, IPv6/`::/96`/NAT64 `64:ff9b::/96`, userinfo, DNS/redirects) | `M-EVT-02` | Cadastro e conexão bloqueados antes de tráfego interno; IP pinning com TLS estrito; logs sem segredos |
| 12 | Indisponibilidade de banco / provedor Auth | `M-API-01` / `M-E2E-SEC` | Falha fechada (`503`, inclusive durante fallback JWKS e `/tickets/consume`), zero crash, zero downgrade, tick inalterado |
| 13 | Varredura de segredos em bundles, WASM, HTML e logs | `M-FINAL` / `M-E2E-SEC` | Scan programático retorna zero ocorrências de `service_role`, segredos HMAC ou URLs webhook |
| 14 | Criação e exclusão de conta/dados preservando auditoria | `M-DB-01` / `M-API-01` | `DELETE /me` remove/anonimiza perfil e revoga todas as sessões mantendo `admin_audit_log` intacto |
| 15 | Reconexão e isolamento TDM / co-op | `M-API-01` / `M-E2E-SEC` | Ticket `tdm` rejeitado em `/coop` e vice-versa; reconexão emite novo `jti`/`connection_id` sem vazamento |
