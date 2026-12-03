# HIT-01 / HIT-02 — Causa raiz e correção da perda de dano da AK no TDM

- **ID / executor / data e fuso:** `HIT-01` (causa raiz + reprodução) e `HIT-02` (correção + regressões automatizadas; manual pendente) / `worker_hit01_r1` (pesquisa: `explorer_hit_iso_r1`; auditoria: `auditor_r1`; fechamento: coordenador `8c8a2a2b`) / `22–23/11/2026, America/Sao_Paulo`
- **Base HEAD / branch / worktree:** `bf09d85` / `codex/v0.6` / `/home/peterson/.codex/worktrees/b21f/BLACK-Coop`
- **Objetivo e critérios aceitos:** Reproduzir e comprovar por evidência de código/traço por que a AK deixa de causar dano após minutos, rematch, respawn ou troca rápida enquanto a pistola continua funcionando (sem assumir pose defasada sem prova e sem importar `bc87a2d`), corrigir mantendo autoridade do servidor e cadência, e cobrir com testes de regressão automatizados.
- **Arquivos reservados e alterações herdadas preservadas:**
  - Alterados: `src/game/mp/match/mp_match_pure.h`, `src/game/mp/match/mp_match.cpp`, `src/game/mp/combat/mp_weapon.h`, `src/game/mp/combat/mp_weapon.cpp`, `src/net/network.cpp`, `src/game/mp/ui/multiplayer.cpp`, `tests/test_coop_pvp.cpp`, `tests/test_coop_session.cpp`.
  - Preservadas integralmente todas as alterações herdadas de `mp_health_regen` em `mp_match.cpp` e demais arquivos do worktree.
  - Verificado `git merge-base --is-ancestor bc87a2d HEAD` → `ANCESTOR_NO` (nenhum código de compensação de lag de `bc87a2d` importado).
- **O que mudou / por quê (3 causas raiz comprovadas pré-fix):**
  1. **Desync de inventário 2 slots / rematch (`not_granted`)**:
     - `mp_match.cpp` permitia `kStartingWeapon (1 = pistola)` incondicionalmente, mas mantinha apenas um escalar `carry_weapon` para outras armas; além disso `ArenaStartingKit` (`mp_weapon.cpp`) pulava `native_level_index == 0` (Veblensk), deixando a AK da partida 1 no slot 1 nativo no rematch enquanto `PrepareMatch()` zerava `carry_weapon`. Ao comprar uma 3ª arma com a AK em mãos, `BeginNativeLoadout` aposentava o outro slot (pistola), deixando `[Arma3, AK47]` no cliente enquanto o servidor descartava a AK.
     - **Correção:** Removido o guard `native_level_index == 0` em `ArenaStartingKit`; substituído `carry_weapon` por `GrantedWeaponSlots` (2 slots autoritativos) em `mp_match_pure.h`/`mp_match.cpp`, sincronizado via `NativeOtherWeaponWireId` (`EventState::reserved` em `PvpLoadoutCommand` `flags == 1`) e protegido por `Contains(kept_hint)` contra hints forjados.
  2. **Lockout de `StateUpdate` em rejoin no mesmo endpoint + corrida `equipped_weapon` / `ConfirmLoadouts()`**:
     - `src/net/network.cpp` só resetava `has_state_sequence`, `last_state_sequence` e `last_state_timestamp_ms` em `new_player`, deixando sequência/timestamp antigos no rejoin `same_endpoint` (descartando todos os `StateUpdate`s por minutos — reproduzido antes do fix em `TestSameEndpointRejoinStateUpdate()` falhando na linha 2326 `sample.state.weapon_id == 6`).
     - Além disso, `PvpShot` viaja por `CoopCommand` confiável (thread da engine) enquanto `StateUpdate` viaja a 30 Hz por UDP não confiável (thread de UI), e `ConfirmLoadouts()` travava esperando `StateUpdate`.
     - **Correção:** Reset de sequência/timestamp/`has_state` em `new_player || same_endpoint` em `network.cpp`; flush imediato de `StateUpdate` na troca de arma em `multiplayer.cpp`; envio confiável `PvpLoadoutCommand(flags == 5)` antes do disparo (validado contra `granted_slots` no host) e resolução determinística `ResolveRemoteEquippedWeapon` preservando `EquippedShotMatches`.
  3. **Envenenamento de cadência (`cadence`)**:
     - `ResolveShot` atualizava `a.last_shot = now` e consumia `a.shot_tokens -= 1.0f` antes de validar `entry`, `weapon_data` e `EquippedShotMatches`, e ainda sobrescrevia `last_shot` em rejeições por cadência.
     - **Correção:** Introduzido `ShotCadenceBucket::Consume` (aritmética `double`, invocado somente após validação de arma/equipamento e sem mutar estado em rejeições).
- **Contratos afetados e consumidores revisados:**
  - `PvpLoadoutCommand` (`EventState::reserved` em `flags == 1` para hint de slot mantido, validado por `Contains`; novo `flags == 5` para sincronização confiável de arma equipada, validado contra `granted_slots`). Consumidores revisados em `mp_match.cpp`, `mp_weapon.cpp`, `multiplayer.cpp`, `tests/test_coop_pvp.cpp`.
  - Nenhuma alteração em protocolo de campanha co-op (`src/game/seamless/*`).
- **Comandos executados / exit code / log:**
  - Pré-fix: `TestSameEndpointRejoinStateUpdate()` falhou com `coop session test failed: line 2326: sample.state.weapon_id == 6` (`EXIT=1`); probe pré-fix confirmou `not_granted` em rematch/3ª arma e `cadence` envenenada após `equipped_weapon`.
  - Pós-fix:
    - `bash tools/pvp_dev_check.sh` → `EXIT=0` (`PVP CHECK OK (10 executables)`, incluindo regressões `HIT-01` em `test_coop_pvp.cpp`).
    - `tests/test_coop_session.cpp`: todos os 6 testes unitários (incluindo `TestSameEndpointRejoinStateUpdate()`) e `scenario 0` passaram (`scenario 1` mantém falha pré-existente documentada em `tests/README.md`: `line 1082: network.GetPlayers().size() == 1`).
    - `bash tools/check.sh core` → 20/20 testes TDM core ASan/UBSan passaram (aborta em `test_tdm_audio:76` por ausência de `assets/Black.iso` em `b21f`, `EXIT=134`).
    - `tests/test_tdm_config.cpp` (ASan/UBSan com `tomlplusplus`) → `EXIT=0`.
    - Link integrado WASM64 `out/v06/FINAL/boot-mp` → `EXIT=0`, 0 erros.
- **Build e hash do artefato (ou: não gerado):**
  - `out/v06/FINAL/boot-mp/black-boot-probe.wasm`: `e067cc7ea6e97cf7f269c6c3babc0d735a5618f25b089b09bd9fac37ec8f90a3`
- **Manual: caso, passos, esperado, observado, PASS/FAIL/NAO_EXECUTADO:**
  - `M02` (troca AK/pistola/respawns/minutos) e `M17` (rotação/rematch com 2 clientes reais): `NAO_EXECUTADO` (pendente ambiente com `assets/Black.iso` e 2 clientes humanos).
- **Pendências, riscos e bloqueios:**
  - `HIT-01` (reprodução/causa raiz) está concluída; `HIT-02` permanece `MANUAL` até homologação em partida real com 2 clientes (`M02`, `M17`).
- **Revisão independente:** Auditoria forense (`auditor_r1`) concluiu `CLEAN` (autoridade do servidor preservada, zero `bc87a2d`, zero regressões nas suítes).
- **Próximo passo exato e como reproduzir:** Executar `bash tools/pvp_dev_check.sh` e `TestSameEndpointRejoinStateUpdate()` em `tests/test_coop_session.cpp`; agendar validação manual `M02`/`M17` com 2 clientes em build jogável com `assets/Black.iso`.
- **Reserva liberada/transferida por:** Coordenador (`8c8a2a2b`) após integração e auditoria.
