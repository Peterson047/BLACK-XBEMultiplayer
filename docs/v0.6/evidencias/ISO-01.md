# ISO-01 / ISO-02 — Isolamento de modos TDM ↔ Co-op, teardown thread-safe e link integrado

- **ID / executor / data e fuso:** `ISO-01` (contrato e fronteiras de modo) e `ISO-02` (lifecycle isolado + teardown; manual pendente) / `worker_iso01_r1` (pesquisa: `explorer_hit_iso_r1`; auditoria: `auditor_r1`; revisão/correção de corrida cross-thread e fechamento: `reviewer_cpp_r1` + coordenador `8c8a2a2b`) / `22–23/11/2026, America/Sao_Paulo`
- **Base HEAD / branch / worktree:** `bf09d85` / `codex/v0.6` / `/home/peterson/.codex/worktrees/b21f/BLACK-Coop`
- **Objetivo e critérios aceitos:** Eliminar vazamento de estado entre TDM, campanha co-op e solo (variável de ambiente `BLACK_TDM_MODE`, câmera, input, áudio, filas, servidor embutido, atores, painel/transporte web), garantir exclusão mútua de hooks e teardown seguro entre threads, e comprovar link WASM64 integrado.
- **Arquivos reservados e alterações herdadas preservadas:**
  - Alterados/criados: `src/game/mp/world/mp_adapter.{h,cpp}`, `src/game/mp/match/mp_match.cpp`, `src/game/mp/world/mp_world.cpp`, `src/game/mp/server/mp_server.{h,cpp}`, `src/game/mp/audio/mp_voice_manager.cpp`, `src/game/mp/ui/multiplayer.cpp`, `src/web/browser_multiplayer.cpp`, `src/game/seamless/{coop,coop_world,coop_life,coop_shots}.cpp`, `web/multiplayer.mjs`, `web/game-worker.mjs`, `tests/test_coop_pvp.cpp`, `tests/test_web_mode_isolation.mjs`.
  - Preservadas integralmente todas as alterações de `LNG-00`, `HIT-01`, `WEB-01` e todos os 38 arquivos herdados (incluindo `mp_health_regen`).
- **O que mudou / por quê:**
  1. **Fim do latch global `BLACK_TDM_MODE=1`**: entradas TDM em `multiplayer.cpp` chamam `::coop::RequestStop()` + `Adapter::Enable(GameMode::Tdm)` sem mutar variáveis de ambiente do processo.
  2. **Teardown simétrico unificado (`game::TeardownMultiplayerSession()`)**: desconexão, rejeição, timeout, saída ao menu, `black_web_mp_leave` e início de co-op na UI chamam `TeardownMultiplayerSession()`, executando `mp::server::Stop()` → `NetworkManager::Disconnect()` → `Adapter::Disable()` → `pvp::Reset()` → `VoiceManager::Shutdown()` → reset de estado UI/input/telemetria e limpeza de `DirectMapLaunchRequest`.
  3. **Exclusão mútua bidirecional de hooks**: hooks de granada PvP em `mp_world.cpp` protegidos por `pvp::Enabled()`; hooks seamless co-op (`coop.cpp`, `coop_world.cpp`, `coop_life.cpp`, `coop_shots.cpp`) protegidos por `!game::mp::match::Enabled()` (corrigido namespace real `game::mp::match::Enabled()` no link WASM64); `WebMultiplayerPad` também exige `!game::coop::pvp::Enabled()` para ações co-op.
  4. **Correções de concorrência cross-thread identificadas na revisão C++ (`reviewer_cpp_r1` + fechamento)**:
     - `mp_adapter.h`: `enabled_`, `level_loaded_` e `reloading_` promovidos para `std::atomic<bool>` (acquire/release entre thread de UI e thread da engine). Teardown nativo de corpos (`BodyManager::OnLevelTeardown`) adiado para `Adapter::EngineFrame()` via `teardown_pending_`.
     - `mp_server.cpp`: adicionada `lifecycle_mutex` serializando `LoadConfig()`, `Start()`, `Stop()` e `Tick()` com `StopLocked()`, enquanto `ReadConsole` lê apenas atômicos (`active`, `console_generation`) e `queue_mutex` (zero inversão de lock, encerramento limpo da thread FIFO via `poll()`).
     - `mp_match.cpp`: adicionada `std::recursive_mutex g_pvp_state_mutex` serializando `Reset()` contra hooks da thread da engine (`Frame()`, `AuditFrame()`, `LocalShot()`, `DeathPosition()`, `LocalDeathActive()`, `BeginDeathCamera()`, `OnLocalGrenadeThrown()`, `ResolveRadialExplosion()`), `local_shot_count` atômico, e preservação de `g_loadout_menu_was_open` em `Reset()` para que `DrawLoadoutMenu()` restaure `ImGui::GetIO().MouseDrawCursor = false` na thread de render sem data race.
     - `multiplayer.cpp` + `src/game/seamless/coop.cpp`: serialização via `s_teardown_mutex` em `TeardownMultiplayerSession()`, adição de `RequestTeardownMultiplayerSession()` drenada na thread de UI em `MultiplayerManager::Update()`, e remoção da chamada síncrona insegura de `TeardownMultiplayerSession()` dentro de `coop::BeginFrame()` (thread da engine), adiando `StartSession()` se uma corrida com TDM ainda estiver ativa.
  5. **Isolamento web (`web/multiplayer.mjs`, `web/game-worker.mjs`)**: `ready()` não abre mais o painel TDM automaticamente (decisão #2 do usuário); adicionado `reset()` limpando painel, erro, `ime.value` e estado de transporte; `leaveMultiplayer()` deduplicado no `catch` de `network-join` e fechando tanto `blackPacketTransport` quanto `blackCoopRelay`.
- **Contratos afetados e consumidores revisados:**
  - `Adapter::Enable(GameMode)`, `Adapter::IsReloading()`, `mp::server::Stop()`, `game::TeardownMultiplayerSession()`, `game::RequestTeardownMultiplayerSession()`, `web/multiplayer.mjs::reset()`. Todos os consumidores em `src/game/mp/`, `src/game/seamless/`, `src/web/` e `web/` revisados e ligados no WASM64.
- **Comandos executados / exit code / log:**
  - Pré-fix: `node tests/test_web_mode_isolation.mjs` falhou com `ready() must NOT unconditionally send network-panel open:true at boot` (`EXIT=1`).
  - Pós-fix (após todas as correções de thread-safety e polimentos):
    - `git diff --check` → `EXIT=0` (`GIT_DIFF_CHECK_OK`).
    - `git merge-base --is-ancestor bc87a2d HEAD` → `ANCESTOR_NO`.
    - `bash tools/pvp_dev_check.sh` → `EXIT=0` (`PVP CHECK OK (10 executables)`).
    - `node tests/test_web_mode_isolation.mjs` → `EXIT=0` (`web mode isolation tests passed`).
    - Todas as outras 6 suítes Node + `python3 tests/test_discord_notify.py` → `EXIT=0`.
    - `BLACK_ISO_INTEGRATED_TEST` (em `worker_iso01_r1`) → `EXIT=0` (`ISO-01 integrated runtime teardown tests passed`).
    - `bash tools/check.sh core` → 20/20 testes TDM core ASan/UBSan passaram; aborta em `test_tdm_audio:76` (`EXIT=134`) por ausência de `assets/Black.iso` em `b21f`.
    - `tests/test_tdm_config.cpp` (ASan/UBSan) → `EXIT=0`.
    - Build WASM64 completo integrado (`out/v06/FINAL/boot-mp` e `boot-sp`):
      - `web/build-boot.py` (`BLACK_WEB_TARGET=wasm64`, `BLACK_WEB_EXCEPTIONS=wasm`, `BLACK_WEB_MULTIPLAYER=1`) → `EXIT=0`, `link.log` com 0 erros (apenas 1 aviso `[-Wpthreads-mem-growth]`).
      - Node 24 `WebAssembly.compile`: `boot-mp` `35995329` B, `97` exports (`has_ui_language=true`, `has_mp_leave=true`); `boot-sp` `34125488` B, `72` exports.
- **Build e hash do artefato (ou: não gerado):**
  - `out/v06/FINAL/kernel/libblack-kernel.a`: `f595eb6f9534897edd3d30cdee1001cddd8b4c5aec7d848f7d89ee7346904ecf`
  - `out/v06/FINAL/recomp/libblack-recomp.a`: `adf5df6287dcdadfcae420ed6aca03f6a834a49d0c6afe4c57e8709166673bef`
  - `out/v06/FINAL/recomp-sp/libblack-recomp.a`: `56fe7338b9c3c8a22251d9aa5cd909ed32447bf4982d836408c0902d5f33df32`
  - `out/v06/FINAL/boot-mp/black-boot-probe.wasm`: `e067cc7ea6e97cf7f269c6c3babc0d735a5618f25b089b09bd9fac37ec8f90a3`
  - `out/v06/FINAL/boot-mp/black-boot-probe.mjs`: `a9e4041f46fb87f4a30a9022ea504a807b801d7a44092337b2a379d4dc8459a0`
  - `out/v06/FINAL/boot-sp/black-boot-probe.wasm`: `5de9d2f1ca91ecc5d25b9b64b6ed99b25c9b5628c5f11717156ba5f66aa24b32`
  - `out/v06/FINAL/boot-sp/black-boot-probe.mjs`: `5260e6ac6e84db93b3487018a52ff898ec7b6e07e85b652f1c1e01c70d49bfdd`
- **Manual: caso, passos, esperado, observado, PASS/FAIL/NAO_EXECUTADO:**
  - `M01`, `M07`, `M08` (transições reais TDM → co-op → TDM e solo sem vazamento em build com `assets/Black.iso` e WebGPU/2 clientes): `NAO_EXECUTADO`.
- **Pendências, riscos e bloqueios:**
  - `ISO-01` (arquitetura/fronteiras/exclusão mútua/teardown thread-safe) está concluída; `ISO-02` permanece `MANUAL` até validação prática TDM↔co-op com `assets/Black.iso`.
- **Revisão independente:** `auditor_r1` (`CLEAN`), `reviewer_web_r1` (`APPROVE`), e corrida cross-thread sinalizada por `reviewer_cpp_r1` em `TeardownMultiplayerSession()` integralmente corrigida e revalidada em link WASM64 + suítes automatizadas.
- **Próximo passo exato e como reproduzir:** Rodar `bash tools/pvp_dev_check.sh`, `node tests/test_web_mode_isolation.mjs` e verificar exports de `out/v06/FINAL/boot-{mp,sp}/black-boot-probe.wasm` no Node 24; próxima onda técnica desbloqueada: `REG-01`, `WPN-01`, `MAP-01`, `UI-01`, `SEC-01` (além da bateria manual `M01`–`M17` em ambiente com `assets/Black.iso`).
- **Reserva liberada/transferida por:** Coordenador (`8c8a2a2b`) após correção de concorrência, rebuild WASM64 e atualização do quadro.
