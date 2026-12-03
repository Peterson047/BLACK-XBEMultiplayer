# WPN-01 / WPN-02 — Arma real persistente do parceiro na campanha co-op

- **ID / executor / data e fuso:** `WPN-01` (serviço compartilhado de bancos privados + contrato de equipamento co-op) e `WPN-02` (replicação persistente + atualização visual no ator nativo) / coordenador `8c8a2a2b` / `23/11/2026, America/Sao_Paulo`
- **Base HEAD / branch / worktree:** `bf09d85` / `codex/v0.6` / `/home/peterson/.codex/worktrees/b21f/BLACK-Coop`
- **Objetivo e critérios aceitos:** Substituir a arma fixa do parceiro na campanha co-op por equipamento persistente replicado no snapshot (mesmo sem disparar), reutilizando os bancos privados isolados do TDM (`mp_weapon.cpp`) sem corromper texturas de primeira pessoa ou NPCs e preservando integralmente o ator nativo e as animações do co-op.
- **Arquivos criados/alterados:**
  - Novo: `src/game/seamless/coop_weapon_pure.h` (`kSeamlessCoopProtocol = 19` e máquina de estados pura `PartnerWeaponSync`).
  - Alterados: `src/game/mp/combat/mp_weapon.{h,cpp}` (`EnsureRemoteWeaponBanksForWorld(uint32_t)` neutro por modo), `src/game/seamless/coop.{h,cpp}` (`kProtocol = 19`, campo `State::weapon_id`, captura via `WeaponWireId(R32(player + 0x29C))`, `PartnerWeapon()`, `ResetRemoteWeaponBanks()` em `StopSession`), `src/game/seamless/coop_npcs.cpp` (`BodyState::weapon_sync`, `SyncBodyWeapon()` em `MakeBody()`/`BodyTick()`, limpeza em `ReleaseBody()`/`LevelReset()`), `tests/test_v06_wave2.cpp`, `tools/pvp_dev_check.sh`.
- **O que mudou / por quê:**
  - `kProtocol` elevado de `18` para `19` (atualiza também a string de compatibilidade do relé online `"black-coop-19-<sha1>"`), garantindo que clientes antigos sem `weapon_id` não interpretem pacotes desalinhados.
  - `State::weapon_id` carrega apenas o ID neutro de catálogo (`0` = sem arma/desconhecido, `1..N` = `WeaponWireId`), nunca ponteiros guest.
  - `EnsureRemoteWeaponBanksForWorld()` permite ao co-op carregar sob demanda os 3 bancos isolados de terceira pessoa (`Level_03`, `Level_04`, `Level_06` `guns.bin`) sem depender de `pvp::Enabled()` e sem publicar nomes duplicados nos dicionários da primeira pessoa.
  - `SyncBodyWeapon()` mantém o ator nativo `g_body` (preservando corpo/mão/animações da campanha) e atualiza o slot de anexo visual `R32(g_body + 0x258) + 0xC`: se `weapon_id == 0` ou o modelo ainda não estiver disponível, limpa o anexo (nunca retendo a arma antiga errada) e agenda retry após `500 ms`; revalida automaticamente após revive, checkpoint, troca de fase ou novo ator.
- **Comandos executados / exit code:**
  - `bash tools/pvp_dev_check.sh` → `EXIT=0` (`PVP CHECK OK (11 executables)`, incluindo `test_v06_wave2.cpp` cobrindo spawn, troca sem disparo, modelo atrasado com retry 500 ms, estado sem arma, troca de ator pós-revive e `LevelReset`).
  - Link WASM64 completo (`out/v06/FINAL/boot-mp`) → `EXIT=0`, 0 erros.
- **Manual:** `M04` (host e convidado observando pistola/AK/shotgun, troca sem disparo, troca rápida, pickup/descarte, revive/checkpoint/fase e primeira pessoa íntegra): `NAO_EXECUTADO` (`WPN-01` = `CONCLUIDA`, `WPN-02` = `MANUAL` até playtest em 2 abas com `Black.iso`).
- **Reserva liberada/transferida por:** Coordenador (`8c8a2a2b`).
