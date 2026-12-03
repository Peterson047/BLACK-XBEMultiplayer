# Evidência — AUD-01 (Música e sons no multiplayer + controles no menu F10)

- **ID / executor / data e fuso:** `AUD-01` / `8c8a2a2b` / 23/11/2026, America/Sao_Paulo
- **Base HEAD / branch / worktree:** `bf09d85` / `codex/v0.6` / `/home/peterson/.codex/worktrees/b21f/BLACK-Coop`
- **Objetivo e critérios aceitos:**
  - Integrar o pacote de músicas DavidKBD (`assets/audio/music/*.ogg` — 8 faixas completas + 17 mini loops, ~25 MiB) no multiplayer TDM com carregamento sob demanda (zero download no boot) e atribuição (`Music by DavidKBD`).
  - Manter a campanha Solo e a campanha Co-op 100% com a trilha e o áudio originais do BLACK.
  - Permitir ligar/desligar música multiplayer, ajustar volume, ligar/desligar música em combate, avançar faixa e ligar/desligar sons/locutor multiplayer diretamente no menu interno F10 (`Configurações` e atalho rápido em `Partida`), sincronizado bidirecionalmente com o diálogo `#audio-dialog` e persistido em `localStorage['black-music']` (web) / `black.toml` (desktop).
  - Ao desativar sons multiplayer, silenciar locutor, chamadas de rádio e efeitos 2D de abate/headshot sem remover passos 3D (`VoiceChannel::Footstep`) nem efeitos nativos do jogo.
- **Arquivos modificados e alterações herdadas preservadas:**
  - `src/game/mp/audio/mp_voice_manager.h`, `src/game/mp/audio/mp_voice_manager.cpp`, `src/game/mp/audio/mp_footsteps.cpp`
  - `src/common/options.h`, `src/common/game_info.cpp`, `src/common/menu.cpp`, `src/common/translations.cpp`
  - `src/web/browser_multiplayer.cpp`, `src/web/browser_bindings.cpp`
  - `web/build-boot.py`, `web/game-worker.mjs`, `web/match-music.mjs`, `web/app.mjs`, `web/index.html`, `web/locales.mjs`
  - `deploy/web/package.py`
  - `tests/test_tdm_audio.cpp`, `tests/test_match_music.mjs`
  - Symlink gitignored `assets/audio -> /home/peterson/Documentos/GitHub/BLACK-Coop/assets/audio` (nenhum binário grande commitado no Git).
- **O que mudou / por quê:**
  1. `VoiceChannel::Footstep` + `VoiceManager::SetSoundsEnabled(bool)` / `SoundsEnabled()`: desabilita instantaneamente locutor, rádio e efeitos 2D do multiplayer mantendo passos 3D de outros jogadores (`mp_footsteps.cpp`).
  2. `game::Options` + `menu.cpp`: adicionou seção `MULTIPLAYER AUDIO` em F10 `SETTINGS` (`MULTIPLAYER MUSIC`, `MUSIC VOLUME`, `COMBAT MUSIC`, `MULTIPLAYER SOUNDS`) habilitada na web e no desktop, além de barra rápida (`MUSIC: ON/OFF`, `NEXT TRACK`, `MP SOUNDS: ON/OFF`) na aba `MATCH` do F10 durante TDM.
  3. Ponte bidirecional Wasm↔Página: `_black_web_music_options` (página→Wasm na inicialização e ao editar `#audio-dialog`) e `native-music-options` / `native-music-next` (F10→página sem loop de feedback).
  4. `deploy/web/package.py`: empacota `assets/audio/music/*.ogg` (sem gzip redundante) e gera `assets/audio/music/index.json` (`8 tracks`, `17 loops`, `Music by DavidKBD`) quando o diretório existe.
  5. `web/match-music.mjs`: busca `index.json` sob demanda somente ao conectar em TDM; toca mini loops no lobby/resultados, vinhetas curtas nas transições (`start`/`victory`/`defeat`/`draw`) e faixas completas embaralhadas em combate (quando `combatMusic` está ligado), com atenuação automática (`speechActive`) e parada imediata ao desconectar, alternar para co-op/solo ou desativar no F10.
- **Comandos executados / exit code:**
  - `git diff --check` → `EXIT 0`
  - `node tests/test_match_music.mjs` → `EXIT 0`
  - `node tests/test_server_probe.mjs && node tests/test_web_input.mjs && node tests/test_web_mode_isolation.mjs && node tests/test_interface_language.mjs && node tests/test_web_touch.mjs` → `EXIT 0`
  - `bash tools/pvp_dev_check.sh` → `EXIT 0` (`PVP CHECK OK (11 executables)`)
  - `TOML_INCLUDE_DIR=out/web-tools/native-deps/tomlplusplus-src/include bash tools/check.sh` → `EXIT 0` (`MULTIPLAYER CHECK OK`, incluindo novo caso em `test_tdm_audio.cpp`)
  - Build Wasm64 `out/v06/FINAL/boot-mp` → `EXIT 0` (`99 exports`, `music_options: true`, `server_info: true`, `ui_language: true`)
  - Build servidor nativo `out/v06/FINAL/native-server/BLACK` → `EXIT 0`
  - Empacotamento `deploy/web/package.py out/v06/FINAL/boot-mp out/v06/FINAL/web-dist-local-ui5` → `EXIT 0` (`86.5 MiB, 43 precompressed files`, `tracks: 8, loops: 17`)
  - `node tests/test_web_disc_cache.mjs` → `EXIT 0` (18/18)
  - `python3 tests/test_discord_notify.py` → `EXIT 0` (8/8)
  - Playwright/Chromium contra `http://localhost:8103/`:
    - `tests/test_web_language_browser.mjs` → `EXIT 0`
    - `tests/test_web_launcher_browser.mjs` → `EXIT 0` (`peak: 0.0299`, `duck: 0.0499`, `muted: 0`)
    - Verificação ao vivo de streaming OGG DavidKBD + WS probe em Chromium → `EXIT 0` (`probe.online: true`, `BLACK 0.6 Local`, `peak: 0.1047`, `afterMute: 0`)
- **Manual:** `PASS` — aprovado pelo usuário ao vivo em `http://localhost:8103/` ("ficou bom, pode seguir").
- **Pendências / riscos:**
  - Confirmar em teste humano ao vivo o equilíbrio de volume entre a trilha DavidKBD (padrão 25%), tiros/passos e o locutor de abate/headshot.
  - Em builds desktop nativos (`main_sdl.cpp`), o toggle de `mp_sounds_enabled` já funciona integralmente no `VoiceManager`; reprodução desktop de `.ogg` para música fica fora do escopo browser-first atual (o menu desktop persiste a preferência sem quebrar nada).
- **Reserva liberada por:** `8c8a2a2b`
