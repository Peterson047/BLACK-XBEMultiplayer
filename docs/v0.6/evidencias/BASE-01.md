# BASE-01 — Inventário e preservação do estado herdado

- **ID / executor / data e fuso:** `BASE-01` / `orchestrator_v06` (pesquisa: `explorer_base_r1`; documentação: `worker_board_r1`) / `22/11/2026, America/Sao_Paulo`
- **Base HEAD / branch / worktree:** `bf09d85` (`fix(web): latch the co-op camera in timing.cpp's own 0x176F60 hook`) / `codex/v0.6` / `/home/peterson/.codex/worktrees/b21f/BLACK-Coop`
- **Objetivo e critérios aceitos:** Inventariar integralmente todas as alterações locais herdadas (rastreadas modificadas e não rastreadas) sobre `codex/v0.6` (`bf09d85`), registrar estatísticas de diff, ausência inicial de `out/` e `build/` neste worktree, worktrees irmãos com dependências de leitura apenas, e comprovar preservação integral sem uso de `git reset`, `git clean`, `git stash` ou `git checkout`.
- **Arquivos reservados e alterações herdadas preservadas:**
  - Escopo de escrita exclusivo: `docs/v0.6/evidencias/BASE-01.md`, `docs/v0.6/evidencias/BASE-02.md`, `docs/v0.6/TAREFAS.md`.
  - Todos os 38 arquivos herdados fora de `.agents/` (18 modificados + 20 não rastreados) foram preservados integralmente na abertura da sessão (antes do início concorrente de `LNG-00` em `src/web/prompts_web.cpp` e `web/build-boot.py`).
- **O que mudou / por quê:** Apenas criação deste registro de inventário e preservação (`BASE-01.md`); nenhuma alteração em código-fonte, testes, assets ou configuração do jogo.
- **Contratos afetados e consumidores revisados:** Nenhum contrato de runtime alterado. Mapeadas as áreas críticas de conflito em `docs/v0.6/COORDENACAO.md` (`mp_match.cpp/.h`, `mp_server.cpp`, `translations.cpp/.h`, `prompts_web.cpp`, `browser_multiplayer.cpp`, `web/build-boot.py`, `web/game-worker.mjs`, `web/multiplayer.mjs`).
- **Comandos executados / exit code / log:**
  - `git status --short --untracked-files=all` (`EXIT=0`): registrou no baseline F0 exatamente 18 arquivos modificados e 20 arquivos não rastreados (38 arquivos fora de `.agents/`).
  - `git diff --stat` no baseline F0 (`explorer_base_r1`, `EXIT=0`): `18 files changed, 241 insertions(+), 26 deletions(-)`.
  - `git log -n 5 --oneline` (`EXIT=0`):
    - `bf09d85` (`HEAD -> codex/v0.6, origin/seamless-coop, origin/release/v0.5.3, release/v0.5.3`) `fix(web): latch the co-op camera in timing.cpp's own 0x176F60 hook`
    - `2973d4e` `feat: v0.5.3 - co-op names and revive; mouse and keys on hints; disc read-ahead`
    - `f5ec82d` (`origin/release/v0.5.2, release/v0.5.2`) `fix: v0.5.2 - the TDM sprint ran 1.5 x 1.4 times the run`
    - `7ed8f74` (`origin/release/v0.5.1, release/v0.5.1`) `fix(relay): a co-op peer that stops reading no longer stalls its room`
    - `db84594` `release: v0.5.1 - the campaign co-op in the browser; copy and paste in text fields`
  - Verificação de artefatos em `b21f` no baseline F0: `out/` e `build/` inexistentes inicialmente em `/home/peterson/.codex/worktrees/b21f/BLACK-Coop` (apenas dois `__pycache__` git-ignored: `deploy/discord-notify/__pycache__/black_discord_notify.cpython-314.pyc` e `web/__pycache__/build-boot.cpython-314.pyc`). Nota de concorrência: após o início de `LNG-00`, `out/v06/` e `out/web-tools/` passaram a ser usados exclusivamente para `LNG-00`, e `src/web/prompts_web.cpp` + `web/build-boot.py` receberam edições da reserva `LNG-00`.
- **Build e hash do artefato (ou: não gerado):** Não gerado nesta tarefa documental (`BASE-01`).

## Inventário completo arquivo por arquivo (38 arquivos herdados no baseline F0)

### Arquivos rastreados modificados (18 arquivos — `18 files changed, 241 insertions(+), 26 deletions(-)`)

| # | Caminho | Tamanho | Linhas | Área / Recurso | Resumo do diff | Risco / Observação |
| --- | --- | --- | --- | --- | --- | --- |
| 1 | `.gitignore` | 883 B | 59 L | discord-notify / segredos | `+2`: ignora `deploy/discord-notify/*.env` e `.env` | Baixo; higiene de segredos |
| 2 | `.project/state/context.md` | 2.568 B | 17 L | estado de sessão / v0.6 | Substitui contexto 0.5 pelo handoff 0.6 / `DOC-01` | Baixo; metadados |
| 3 | `.project/state/decisions.md` | 42.322 B | 200 L | estado de sessão / v0.6 | `+14`: adiciona seção `## 2026-11-22 — 0.6 scope` | Baixo; metadados |
| 4 | `docs/README.md` | 2.051 B | 26 L | documentação v0.6 | `+5`: links para `REFINAMENTO-0.6.md`, `ELEMENTOS-0.6.md`, `API-IDENTIDADE-SEGURANCA-0.6.md` | Baixo |
| 5 | `server/README.md` | 7.876 B | 106 L | TDM health regen / docs | `+13`: documenta `healthregen on/off` e `health_regeneration` | Baixo |
| 6 | `server/server.toml.example` | 1.186 B | 35 L | TDM health regen / config | `+4`: adiciona `health_regeneration = false` comentado | Baixo; default seguro |
| 7 | `src/common/translations.h` | 601 B | 16 L | localização | `+3`: declara `void app::SetInterfaceLanguage(bool portuguese);` | Header compartilhado nativo/web |
| 8 | `src/common/translations.cpp` | 15.653 B | 284 L | localização | `+83`: `#ifdef BLACK_WEB_MULTIPLAYER`, `interface_language` atômico, `kModPortuguese` (60 entradas), `SetInterfaceLanguage`, ramo runtime em `app::Ui` | **Alto (LNG-00)**: omitido por `web/build-boot.py`; `Ui` colidia com `prompts_web.cpp:17` |
| 9 | `src/game/mp/match/mp_match.cpp` | 138.514 B | 2.725 L | TDM health regen | `+46`: inclui `mp_health_regen.h`, `g_health_regeneration`, `SetHealthRegeneration`/`HealthRegenerationEnabled`, `Player::regeneration`, reset de dano e cura no host em `Frame()` | **Alto conflito** (`COORDENACAO.md`); aceitação manual 2 clientes pendente (M03) |
| 10 | `src/game/mp/match/mp_match.h` | 5.460 B | 129 L | TDM health regen | `+4`: declara `SetHealthRegeneration(bool)` e `HealthRegenerationEnabled()` | Header compartilhado |
| 11 | `src/game/mp/server/mp_server.cpp` | 21.115 B | 493 L | TDM health regen | `+35/-2`: parser estrito `health_regeneration` TOML, `Apply()`, `healthregen on\|off`, `Tick()`, `status` e `help` | Médio; requer teste em servidor real (`REG-01`) |
| 12 | `src/web/browser_multiplayer.cpp` | 11.193 B | 173 L | localização / ponte web | `+3`: inclui `common/translations.h`, exporta `black_web_ui_language(int portuguese)` | **Bloqueado por LNG-00** até ligar `translations.cpp` no WASM |
| 13 | `tests/README.md` | 3.942 B | 34 L | testes / docs | `+4/-2`: atualiza contagem de `pvp_dev_check.sh` para 10 executáveis e escopo de `test_mp_health_regen.cpp` | Baixo |
| 14 | `tools/pvp_dev_check.sh` | 1.035 B | 26 L | gate PvP | `+4/-2`: inclui `tests/test_mp_health_regen.cpp` e `tests/test_interface_language.cpp src/common/translations.cpp -DBLACK_WEB_MULTIPLAYER` (10 executáveis) | Verificado PASS |
| 15 | `web/build-boot.py` | 10.112 B | 130 L | localização / build WASM | `+2/-2`: adiciona `_black_web_ui_language` em `native_exports` (linha 89) | **Bloqueador LNG-00**: exportava símbolo sem compilar `translations.cpp` nem remover stub `prompts_web.cpp:17` |
| 16 | `web/game-worker.mjs` | 12.119 B | 254 L | localização / web worker | `+1`: trata `data.type === 'interface-language'` -> `runtime?._black_web_ui_language?.(data.language==='pt-BR'?1:0)` | Médio; depende do export WASM de `LNG-00` |
| 17 | `web/i18n.mjs` | 2.613 B | 36 L | localização / web UI | `+4/-2`: rastreia `interfaceLanguage`, exporta `getInterfaceLanguage()`, dispara evento `black-interface-language` | Verificado por `test_interface_language.mjs` |
| 18 | `web/multiplayer.mjs` | 6.623 B | 93 L | localização / web UI | `+6/-1`: importa `getInterfaceLanguage`, envia `interface-language` em `ready()` e evento `black-interface-language` | Médio; exige atenção em `ISO-01` |

### Arquivos não rastreados herdados (20 arquivos)

| # | Caminho | Tamanho | Linhas | Área / Recurso | Risco / Observação |
| --- | --- | --- | --- | --- | --- |
| 19 | `AGENTS.md` | 1.849 B | 26 L | regras de coordenação v0.6 | Baseline operacional |
| 20 | `deploy/discord-notify/README.md` | 1.968 B | 40 L | discord-notify (`EVT-01`) | Recuperado de `33d6b20`; sem segredos |
| 21 | `deploy/discord-notify/black-discord-notify.service` | 469 B | 18 L | discord-notify (`EVT-01`) | Template systemd; sem segredos |
| 22 | `deploy/discord-notify/black_discord_notify.py` | 10.007 B | 238 L | discord-notify (`EVT-01`) | Watcher de log + batch 60 s; stdlib apenas; 8 testes unitários |
| 23 | `deploy/discord-notify/discord-notify.env.example` | 432 B | 9 L | discord-notify (`EVT-01`) | Template sem webhook real |
| 24 | `docs/API-IDENTIDADE-SEGURANCA-0.6.md` | 15.002 B | 148 L | arquitetura v0.6 | Especificação apenas; não implementado |
| 25 | `docs/ELEMENTOS-0.6.md` | 6.644 B | 56 L | especificação UI/elementos v0.6 | Especificação apenas |
| 26 | `docs/REFINAMENTO-0.6.md` | 14.332 B | 129 L | especificação refinamento v0.6 | Especificação apenas |
| 27 | `docs/tdm/AUDITORIA-0.6-TDM.md` | 5.796 B | 65 L | auditoria TDM v0.6 | Relatório de auditoria |
| 28 | `docs/v0.6/COORDENACAO.md` | 6.181 B | 63 L | documentação operacional v0.6 | Contrato ativo de coordenação |
| 29 | `docs/v0.6/README.md` | 6.739 B | 52 L | documentação operacional v0.6 | Índice operacional |
| 30 | `docs/v0.6/TAREFAS.md` | 9.939 B | 91 L | quadro operacional v0.6 | Quadro de 32 tarefas |
| 31 | `docs/v0.6/VALIDACAO.md` | 13.759 B | 109 L | matriz de validação v0.6 | Checklist manual M01–M17 e gates |
| 32 | `docs/v0.6/evidencias/DOC-01.md` | 1.922 B | 14 L | evidência v0.6 | Evidência da entrega `DOC-01` |
| 33 | `docs/v0.6/prototypes/menu-f10.html` | 26.565 B | 86 L | protótipo UI v0.6 | Ilustrativo, fora do runtime; texto em PT |
| 34 | `src/game/mp/match/mp_health_regen.h` | 1.433 B | 40 L | TDM health regen | Máquina de estado pura (`HealthRegen`); coberta por `test_mp_health_regen.cpp` |
| 35 | `tests/test_discord_notify.py` | 4.064 B | 108 L | testes discord-notify | 8 testes unitários offline; PASS |
| 36 | `tests/test_interface_language.cpp` | 858 B | 21 L | teste C++ localização | Compila `translations.cpp` diretamente com `-DBLACK_WEB_MULTIPLAYER`; PASS |
| 37 | `tests/test_interface_language.mjs` | 645 B | 12 L | teste JS localização | Valida `chooseLanguage` / `getInterfaceLanguage`; PASS |
| 38 | `tests/test_mp_health_regen.cpp` | 2.906 B | 70 L | teste TDM health regen | Teste unitário puro; PASS |

### Worktrees irmãos observados na máquina (somente leitura)

- `/home/peterson/.codex/worktrees/149a/BLACK-Coop/out/`: contém `web-tools/emscripten-4.0.19`, `web-tools/emsdk`, `web-tools/node24`, `web-tools/native-deps/{imgui-src,tomlplusplus-src}`, `web-tools/slang-2026.21`, `web-tools/emdawnwebgpu-memory64`, `web-tools/xbe_recomp` e `web-private/{default.xbe,generated/*.cpp}`.
- `/home/peterson/Documentos/GitHub/BLACK-Coop/`: contém `assets/Black.iso`, `assets/default.xbe` e `out/build/release/_deps/tomlplusplus-src/include`.
- `/home/peterson/Documentos/GitHub/BLACK-Coop-seamless/out/`: symlinks `web-tools` e `web-private` apontando para `149a` (tinha alterações locais não commitadas no worktree irmão; não copiadas nem descartadas).

- **Manual: caso, passos, esperado, observado, PASS/FAIL/NAO_EXECUTADO:** `NAO_EXECUTADO` (tarefa estritamente de inventário e preservação do repositório; casos M01–M17 permanecem pendentes de candidata e validação humana).
- **Pendências, riscos e bloqueios:**
  - Alterações herdadas ainda estão sem commit em `codex/v0.6` (`bf09d85`); toda edição da onda 0.6 deve manter isolamento por arquivo e evitar `git reset`, `git clean`, `git stash` ou `git checkout`.
  - `deploy/release/build-bundle.py` ainda referencia `v0.5` e baseia o manifesto em `HEAD` (insuficiente para worktree sujo; tratado em `REL-01`).
- **Revisão independente:** Levantamento inicial por `explorer_base_r1` verificado independentemente via `git status --short --untracked-files=all`, `git log -n 5 --oneline`, `git diff --stat` e `stat -c '%n|%s'` em `worker_board_r1`.
- **Próximo passo exato e como reproduzir:** Reproduzir `git status --short --untracked-files=all` e `git log -n 5 --oneline` em `/home/peterson/.codex/worktrees/b21f/BLACK-Coop`; seguir para `BASE-02`, `LNG-00`, `HIT-01`, `WEB-01` e `ISO-01`.
- **Reserva liberada/transferida por:** `worker_board_r1` (entrega de `BASE-01.md`; reserva liberada após registro no quadro).
