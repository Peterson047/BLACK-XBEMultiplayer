# Arquitetura multiplayer

## Dois caminhos de rede

| Caminho | Entrada | Estado |
| --- | --- | --- |
| **Host/guest** (build de teste) | `--host [porta]` / `--connect ip:porta`, ou F10 › MULTIPLAYER | Jogável. Um jogador hospeda e é a autoridade. Transporte UDP em `src/net/network.cpp` + `coop_session.cpp` + `coop_protocol.h`; modo TDM em `src/game/mp/modes`. |
| **Servidor dedicado** | `--tdm-session-server <cfg>` / `--tdm-session-client <cfg>` (TLS com `-DBLACK_TDM_TLS=ON`) | Experimental. Contratos em `src/net/tdm/*` (identidade, autoridade, disparo, arsenal, social), bootstrap nativo em `src/game/mp/native`. Ver [docs/tdm](tdm/README.md). |

O prefixo `coop_` no transporte host/guest é histórico: ele vem do co-op de campanha e hoje carrega PvP e TDM.

## Mapa do código (`src/game`)

| Pasta | Conteúdo |
| --- | --- |
| `engine/` | Hooks do port (HUD, mouse, menus, FPS, layout de memória do jogo). Não é multiplayer. |
| `mp/world/` | `mp_world` (estado replicado, spawns, hooks de mundo) e `mp_adapter` (liga a sessão de rede ao jogo e escolhe o modo). |
| `mp/player/` | Corpo remoto (`mp_puppet*`: pose, animação, render, postura) e pulo. |
| `mp/combat/` | Tiro, dano, armas remotas, áudio de combate e hitscan TDM. |
| `mp/match/` | Partida: placar, kill feed, loadout, câmera de morte, respawn e regras. |
| `mp/modes/` | `GameMode`/`TdmGameMode` (times, fogo amigo, pontuação) e o gerenciador. |
| `mp/audio/` | Vozes das facções (`voice_catalog.csv`, extraídas do ISO). |
| `mp/impact/` | Impactos e efeitos de bala. |
| `mp/ui/` | Menu MULTIPLAYER, HUD, câmera, painel de debug (F8) e os runtimes do servidor dedicado (`tdm_runtime`, `tdm_client_runtime`). |
| `mp/native/` | `tdm_native_session`: bootstrap nativo do caminho dedicado e dono dos corpos nativos (`Body::MakeNativeBody`). Nunca é ativado no host/guest. |
| `mp/diagnostics/` | Probes opcionais (`BLACK_COOP_ANIM_PROBE`, `BLACK_TDM_PROBE_*`, `--tdm-*-probe`). Só registram em log. |
| `legacy/campaign/` | Co-op de campanha. **Ainda é usado** pelo `mp_world` (registro de atores, pickups, replicação). Desacoplar é a próxima refatoração estrutural. |

## Host da aplicação

Linux e Windows usam `src/common/main_sdl.cpp` (SDL3 + Vulkan + áudio SDL3). O host Win32/D3D12 original só entra com `-DBLACK_WIN32_HOST=ON`, que define `XBE_WIN32_HOST`. Código de janela/cursor/teclado/monitor checa `XBE_WIN32_HOST`, e código de sistema (sockets, threads, arquivos) checa `_WIN32`. Ver [Build no Windows](BUILD-WINDOWS.md).

## Hooks de teste

As variáveis que mudam o gameplay (`BLACK_*_TEST_*`, `BLACK_COOP_WARP*`, `BLACK_COOP_LOOK_AT*`, `BLACK_TDM_INTEGRATION_FIXTURE`, …) passam por `dev::Env` em `src/common/dev_hooks.h`. Com `-DBLACK_DEV_HOOKS=OFF` (a build de teste) elas são ignoradas. As variáveis que só registram em log (`*_TRACE_*`, `*_PROBE_*`, `BLACK_COOP_VERBOSE`) continuam valendo em qualquer build.

## Dívidas conhecidas

- `src/net/network.cpp` inclui `mp_mode_manager.h`: a camada de rede depende do jogo.
- `mp_world.cpp` e `mp_puppet.cpp` passam de 4 mil linhas cada.
- `tests/test_coop_session.cpp` falha no cenário 1 (o guest não conecta).
