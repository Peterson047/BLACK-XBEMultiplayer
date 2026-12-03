# REG-01 — Auditoria e endurecimento da regeneração de vida opcional TDM

- **ID / executor / data e fuso:** `REG-01` / coordenador `8c8a2a2b` / `23/11/2026, America/Sao_Paulo`
- **Base HEAD / branch / worktree:** `bf09d85` / `codex/v0.6` / `/home/peterson/.codex/worktrees/b21f/BLACK-Coop`
- **Objetivo e critérios aceitos:** Revisar a implementação herdada de regeneração de vida opcional TDM (`health_regeneration = false` default no TOML, validação estrita de tipo, `reload` atômico preservando configuração anterior em falha, `healthregen on/off`, `status`, reset do temporizador em qualquer dano incluindo granada própria/coronhada, teto 100 HP, sem ressurreição, isolamento da campanha co-op).
- **Arquivos alterados e preservados:**
  - Endurecido: `src/game/mp/server/mp_server.cpp` (`LoadConfig()` agora parseia em `Config fresh` local e só substitui `config` e `config_path` após sucesso completo, igual ao comando `reload`).
  - Auditados e preservados: `src/game/mp/match/mp_health_regen.h`, `src/game/mp/match/mp_match.cpp`, `tests/test_mp_health_regen.cpp`, `server/server.toml.example`, `server/README.md`.
- **O que foi verificado no código:**
  - `mp_match.cpp`: `g_health_regeneration{false}` por padrão; cura roda somente no host (`LocalId() == 0`) em `GameMode::Tdm` e fase `Playing`, excluindo mortos (`!p.has_death`), `awaiting_spawn`, loadout não pronto e campanha co-op; todos os caminhos de dano (tiro, coronhada e explosão radial/granada própria) chamam `regeneration.Damaged(now)`; cura é publicada autoritativamente via `Publish(id, false)`.
  - `mp_server.cpp`: `health_regeneration` exige booleano estrito (`!value->is_boolean() || !enabled`); `reload` e `LoadConfig` preservam estado anterior em erro; `healthregen on|off` aplica ao vivo e anuncia no chat; `status` reporta `health_regeneration=on|off`; `Stop()` reseta para `false`.
  - Novo menu F10 (`src/common/menu.cpp`): exibe o estado autoritativo (`ENABLED BY SERVER` / `DISABLED BY SERVER` / `TDM ONLY RULE`) estritamente em leitura.
- **Comandos executados / exit code:**
  - `bash tools/pvp_dev_check.sh` → `EXIT=0` (`test_mp_health_regen.cpp` PASS).
  - `tests/test_tdm_config.cpp` (ASan/UBSan) → `EXIT=0`.
- **Manual:** `M03` (dois clientes reais em partida TDM com `healthregen on/off` e `reload` no servidor dedicado): `NAO_EXECUTADO` (`REG-01` permanece `MANUAL` até homologação em partida TDM com 2 clientes).
- **Reserva liberada/transferida por:** Coordenador (`8c8a2a2b`).
