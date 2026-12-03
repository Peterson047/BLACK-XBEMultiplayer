# MAP-01 — Atribuição autoritativa de times TDM por ocupação

- **ID / executor / data e fuso:** `MAP-01` / coordenador `8c8a2a2b` / `23/11/2026, America/Sao_Paulo`
- **Base HEAD / branch / worktree:** `bf09d85` / `codex/v0.6` / `/home/peterson/.codex/worktrees/b21f/BLACK-Coop`
- **Objetivo e critérios aceitos:** Substituir a atribuição de times por paridade de slot (`player_id % 2`) por atribuição autoritativa por ocupação no host, mantendo times estáveis em combate, reequilibrando apenas entre partidas e garantindo que HUD, placar, killfeed, chat de time, dano/fogo amigo, spawns, vozes e ponte web consumam exatamente o mesmo bitmask autoritativo.
- **Arquivos criados/alterados:**
  - Novo: `src/game/mp/modes/mp_team_pure.h` (`ChooseTeamByOccupancy`, `RebalanceTeamsMask`, `CountActiveTeams`, `TeamOfMask`, `SetTeamInMask`).
  - Alterados: `src/game/mp/modes/mp_game_mode.h`, `src/game/mp/modes/mp_mode_tdm.{h,cpp}` (`team_mask_` atômico, `AssignTeamByOccupancy`, `RebalanceTeams`, `ApplyTeamMask`, `ResetTeams`), `src/net/network.{h,cpp}` (`team_mask` anexado a `PacketJoinAck` e `PacketRoster` com checagem de tamanho retrocompatível, alocação de qualquer slot livre + `AssignTeamByOccupancy`, `RequestRosterBroadcast()` thread-safe), `src/game/mp/match/mp_match.cpp` (reequilíbrio entre partidas em `PrepareMatch()` + correção de `TeamName(id)`), `src/game/mp/world/mp_adapter.cpp` (`ResetTeams()` em `Disable()`), `src/game/mp/ui/multiplayer.cpp`, `src/web/browser_multiplayer.cpp` (correção de chamadas `GetTeamName(player_id)` → `GetTeamName(GetTeam(player_id))`), `tests/test_v06_wave2.cpp`, `tools/pvp_dev_check.sh`.
- **Bugs sutis eliminados:**
  - `TdmGameMode::GetTeamName(team_or_player)` confundia `player_id == 1` com `team == 1` assim que o slot 1 podia receber Time 0 (`Black Ops`) por ocupação; todos os chamadores que passavam `player_id` agora passam `GetTeam(player_id)`.
- **Comandos executados / exit code:**
  - `bash tools/pvp_dev_check.sh` → `EXIT=0` (`PVP CHECK OK (11 executables)`, validando servidor dedicado 1/2/3 → 0/1/0, fogo amigo, bloqueio de spawn, estabilidade em saída no meio da partida, reequilíbrio entre partidas 2v0 → 1v1, host fixado 3v0 → 2v1 e replicação `ApplyTeamMask`).
  - `tests/test_coop_session.cpp` → 6/6 testes unitários + `scenario 0` PASS (compatibilidade `PacketJoinAck`/`PacketRoster`).
  - Link WASM64 completo (`out/v06/FINAL/boot-mp`) → `EXIT=0`, 0 erros.
- **Manual:** Validação com 2+ clientes em partida TDM real (`M02`/`M17`) pendente (`MAP-01` = `MANUAL` para validação ao vivo; contrato/código/testes concluídos; `MAP-02` contorno real Cemetery permanece `ABERTA`).
- **Reserva liberada/transferida por:** Coordenador (`8c8a2a2b`).
