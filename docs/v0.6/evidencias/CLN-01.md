# Evidência — CLN-01 (Inventário classificado e revisão de licenças/links)

- **ID / executor / data e fuso:** `CLN-01` / `8c8a2a2b` / 23/11/2026, America/Sao_Paulo
- **Base HEAD / branch / worktree:** `bf09d85` / `codex/v0.6` / `/home/peterson/.codex/worktrees/b21f/BLACK-Coop`
- **Classificação verificada do repositório (sem deleções especulativas):**
  - **Ativo (core 0.6):** `src/common/*`, `src/game/mp/*`, `src/game/seamless/*`, `src/net/*`, `src/web/*`, `web/*`, `server/*`, `deploy/web/*`, `deploy/release/*`, `deploy/discord-notify/*`, `tests/*`, `tools/*`.
  - **Compartilhado / necessário (NÃO remover):** `src/game/legacy/campaign/*` e `src/net/coop_*` (consumidos diretamente pelo TDM e pelo build Wasm64 em `web/build-boot.py`).
  - **Histórico / evidências (NÃO remover):** `docs/archive/`, `docs/v0.6/*`, `docs/tdm/AUDITORIA-0.6-TDM.md`.
  - **Gerado / ignorado pelo Git (nunca versionado):** `out/`, `assets/Black.iso`, `assets/default.xbe`, `assets/audio/` (symlinks gitignored no worktree).
  - **Remoções executadas:** `0` arquivos de runtime/docs removidos — todos os arquivos rastreados e não rastreados em `git status --short` foram auditados e confirmados como código, teste ou documentação ativa da 0.6.
- **Licenças e atribuições verificadas e incluídas nos bundles:**
  - `src/game/seamless/LICENSE` (`black-seamless-coop`, Murilo D'agustin — MIT) → copiado automaticamente para `LICENSES/black-seamless-coop-MIT.txt` em `deploy/release/build-bundle.py` e mantido na UI de co-op.
  - `sdk/LICENSE` → copiado para `LICENSES/sdk-LICENSE.txt`.
  - `src/common/ui_font_data.h` (`Roboto-Medium.ttf`, Apache 2.0) — atribuição no cabeçalho.
  - `out/web-tools/slang-2026.21/LICENSE*` — copiados por `deploy/web/package.py`.
  - Música multiplayer DavidKBD — atribuição em `assets/audio/music/index.json` (`"attribution": "Music by DavidKBD"`) e no diálogo `#audio-dialog`.
- **Reserva liberada por:** `8c8a2a2b`
