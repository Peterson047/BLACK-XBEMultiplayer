# BASE-02 — Toolchain, pipelines de build e baseline de testes

- **ID / executor / data e fuso:** `BASE-02` / `orchestrator_v06` (pesquisa: `explorer_base_r1`; verificação e documentação: `worker_board_r1`) / `22/11/2026, America/Sao_Paulo`
- **Base HEAD / branch / worktree:** `bf09d85` (`fix(web): latch the co-op camera in timing.cpp's own 0x176F60 hook`) / `codex/v0.6` / `/home/peterson/.codex/worktrees/b21f/BLACK-Coop`
- **Objetivo e critérios aceitos:** Verificar toolchains instaladas no ambiente, reproduzir os scripts de verificação e inspecionar os pipelines de build web, registrando fielmente códigos de saída, mensagens literais, dependências ausentes e testes legados sem ocultar falhas nem mascarar `core` como suite completa.
- **Arquivos reservados e alterações herdadas preservadas:**
  - Escopo de escrita exclusivo: `docs/v0.6/evidencias/BASE-01.md`, `docs/v0.6/evidencias/BASE-02.md`, `docs/v0.6/TAREFAS.md`.
  - Nenhum arquivo de código-fonte ou teste foi modificado nesta tarefa.
- **O que mudou / por quê:** Criação deste registro factual de baseline de toolchain, pipelines web e resultados reais de testes (`BASE-02.md`).
- **Contratos afetados e consumidores revisados:**
  - `tools/check.sh` e `tools/tdm_dev_check.sh` (`TOML_INCLUDE_DIR` e `assets/Black.iso` em `tests/test_tdm_audio.cpp:76`).
  - `tests/test_web_bridge.py` vs `src/net/network.h:23` (`kProtocolVersion = 4`).
  - `web/build-recomp.py:22` vs `web/build-kernel.py:21` / `web/build-boot.py:23` (`BLACK_WEB_EXCEPTIONS`).
  - `web/build-boot.py:58,87,89` vs `src/web/prompts_web.cpp:17` e `src/common/translations.cpp` (`LNG-00`).
- **Comandos executados / exit code / log:** Detalhados nas seções abaixo.
- **Build e hash do artefato (ou: não gerado):** Não gerado nesta tarefa (`BASE-02` apenas reproduziu e documentou o baseline antes de `LNG-00`).

## 1. Toolchains e dependências observadas

| Ferramenta / Variável | Status | Caminho / Versão / Observações |
| --- | --- | --- |
| `clang++` | Instalado | `/usr/bin/clang++` — `Ubuntu clang version 21.1.8 (6ubuntu1)` |
| `g++` | Instalado | `/usr/bin/g++` — `g++ (Ubuntu 15.2.0-16ubuntu1) 15.2.0` |
| `cmake` | Instalado | `/usr/bin/cmake` — `cmake version 4.2.3` |
| `ninja` | Instalado | `/usr/bin/ninja` — `1.13.2` |
| `make` | Instalado | `/usr/bin/make` — `GNU Make 4.4.1` |
| `python3` | Instalado | `/usr/bin/python3` — `Python 3.14.4` (com `websockets 16.0`) |
| `node` / `npm` | Instalado | `/usr/bin/node` `v22.22.1` / `/usr/bin/npm` `9.2.0` (nota: `Node v24.19.0` disponível em `/home/peterson/.local/share/emsdk/node/24.19.0_64bit/bin/node` e `149a/out/web-tools/node24`) |
| `docker` | Instalado | `/usr/bin/docker` — `Docker version 29.9.3, build 5457199` |
| `pkg-config` | Instalado | `/usr/bin/pkg-config` — `2.5.1` |
| `google-chrome` | Instalado | `/usr/bin/google-chrome` — `Google Chrome 157.0.8103.78` |
| `playwright` (npm) | Ausente no `PATH` / repo | `node -e "require.resolve('playwright')"` falha; **porém** existe módulo irmão em `/path/to/playwright/index.mjs` (`BLACK_PLAYWRIGHT_MODULE`) e binários em `~/.cache/ms-playwright/chromium-1255` e `chromium_headless_shell-1255` |
| `em++` / `emcc` | Ausente no `PATH` padrão | Emscripten `4.0.19` (`4.0.19-git (08e2de1031913e4ba7963b1c56f35f036a7d4d56)`) disponível em `/home/peterson/.codex/worktrees/149a/BLACK-Coop/out/web-tools/emscripten-4.0.19/emscripten/em++` com `EM_CONFIG=/home/peterson/.codex/worktrees/149a/BLACK-Coop/out/web-tools/emscripten-4.0.19/black-emconfig` (e também em `/home/peterson/.local/share/emsdk/upstream/emscripten/em++`). Nota: apenas `source 149a/out/web-tools/emsdk/emsdk_env.sh` ainda deixa `emcc` fora do `PATH`; usar `EMXX` + `EM_CONFIG` explícitos funciona diretamente |
| `EMSDK` / `BLACK_*` | Não definidas | Nenhuma variável ativa no shell padrão |

## 2. Resultados dos comandos de baseline

| Comando | Exit Code | Saída / Resultado |
| --- | --- | --- |
| `node tests/test_interface_language.mjs` | `0` | `PASS`: `Interface language: browser priority, manual override and English fallback passed` |
| `node tests/test_web_input.mjs` | `0` | `PASS`: `Native campaign bindings, opposing keys, pause edge, menu/game differences and gamepad report passed.` |
| `node tests/test_web_touch.mjs` | `0` | `PASS`: `Touch stick, look scaling, button codes, pad mapping and pad change detection passed.` |
| `node tests/test_match_music.mjs` | `0` | `PASS`: `Match music: transitions, teams, draw, late join, disconnect and epoch isolation passed.` |
| `node tests/test_web_disc_readahead.mjs` | `0` | `PASS`: `Cache persistente indisponível; usando cache limitado em memória: no opfs` ... `read-ahead ok` |
| `python3 tests/test_discord_notify.py` | `0` | `PASS`: `Ran 8 tests in 0.001s` — `OK` |
| `bash tools/pvp_dev_check.sh` | `0` | `PASS`: todos os 10 executáveis passaram em execução combinada (`PVP CHECK OK (10 executables)`), incluindo `test_mp_health_regen` e `test_interface_language` |
| `bash tools/check.sh` | `1` | `FAIL`: `Set TOML_INCLUDE_DIR to the toml++ include directory (existing build dependency), or use core.` / `TDM full gate failed (or toml++ missing: set TOML_INCLUDE_DIR, or run 'tools/check.sh core')` |
| `bash tools/check.sh core` | `134` | `PARTIAL/FAIL`: 20/21 testes `test_tdm_*` passaram; abortado em `tests/test_tdm_audio.cpp:76`: `test_tdm_audio: tests/test_tdm_audio.cpp:76: int main(): Assertion 'loaded && "VoiceBank failed to initialize from config/tdm/voice_catalog.csv and assets/Black.iso"' failed.` (`assets/Black.iso` está ausente em `b21f`, existindo apenas no checkout principal `/home/peterson/Documentos/GitHub/BLACK-Coop`) |
| `test_tdm_config.cpp` ad-hoc com `tomlplusplus` de `149a` (executado por `explorer_base_r1`) | `0` | `PASS`: `TDM config/Admin: strict schema, staged reload, default denial and revocation passed` |
| 8 testes puros finais de `tools/check.sh` ad-hoc (executado por `explorer_base_r1`) | `0` | `PASS`: `test_coop_{anim,pose,world,combat,protocol,replication,mission}` e `test_tdm_discovery` saíram com `0` |

## 3. Auditoria dos scripts de build web e testes legados

1. **`web/build-recomp.py` — armadilha `BLACK_WEB_EXCEPTIONS=js` (`web/build-recomp.py:22`):**
   - `web/build-recomp.py` usa default `'js'` (`-fexceptions`) para `BLACK_WEB_EXCEPTIONS`, enquanto `web/build-kernel.py:21` e `web/build-boot.py:23` usam default `'wasm'` (`-fwasm-exceptions`) quando `BLACK_WEB_TARGET=wasm64`.
   - Ao construir para `wasm64`, é obrigatório passar explicitamente `BLACK_WEB_EXCEPTIONS=wasm` para `web/build-recomp.py` para evitar incompatibilidade de ABI de exceções no link.
2. **`web/build-kernel.py` e `web/build-boot.py`:**
   - `web/build-kernel.py` compila `sdk/runtime/kernel/*.cpp`, `sdk/runtime/core/log.cpp` e `src/web/address_space.cpp` para `<BLACK_WEB_KERNEL_OUT>/libblack-kernel.a`.
   - `web/build-boot.py` requer `EMXX`, `BLACK_WEB_RECOMP_SOURCE`, `BLACK_WEB_RECOMP_ARCHIVE` e `BLACK_WEB_KERNEL_ARCHIVE`; quando `BLACK_WEB_TARGET=wasm64`, invoca `web/prepare-emdawn.py`; quando `BLACK_WEB_MULTIPLAYER=1`, requer `imgui-src`, `tomlplusplus-src/include` e `BLACK_WEB_XBE`.
   - `web/build.sh` é apenas bootstrap (`out/web64/black-bootstrap.mjs`) e **não** constitui build jogável completo.
   - **Bloqueador baseline de idioma (`LNG-00`):** no estado herdado, `web/build-boot.py:89` exportava `_black_web_ui_language` sem compilar `src/common/translations.cpp`, deixando `app::SetInterfaceLanguage(bool)` sem definição e mantendo `app::Ui` passthrough duplicado em `src/web/prompts_web.cpp:17`.
3. **`tests/test_web_bridge.py` — lacuna de protocolo legado:**
   - `tests/test_web_bridge.py:3,33,36,68` envia versão de protocolo fixa `3` (legado `0.4.1`), enquanto `src/net/network.h:23` define `constexpr uint16_t kProtocolVersion = 4;` (`JoinReject::Version` rejeita versão `3`). Não usar como gate sem atualização do teste (sem enfraquecer a checagem de versão no servidor).

- **Manual: caso, passos, esperado, observado, PASS/FAIL/NAO_EXECUTADO:** `NAO_EXECUTADO` (M01–M17 permanecem pendentes de candidata 0.6 integrada e validação humana).
- **Pendências, riscos e bloqueios:**
  - `TOML_INCLUDE_DIR` não configurado no shell padrão de `b21f` (`tools/check.sh` sai com `1`).
  - `assets/Black.iso` ausente neste worktree `b21f` (`tools/check.sh core` aborta com `134` em `test_tdm_audio`).
  - `playwright` ausente no `node_modules` padrão (usar `BLACK_PLAYWRIGHT_MODULE=/path/to/playwright/index.mjs` quando aplicável).
  - `tests/test_web_bridge.py` preso ao protocolo `3` legado.
- **Revisão independente:** Toolchain (`clang++`, `g++`, `cmake`, `node`, `python3`, `google-chrome`, `em++ 4.0.19`, ausência de `playwright` no `require.resolve`, existência do módulo Playwright externo), os 6 testes JS/Python, `tools/pvp_dev_check.sh` (10 executáveis), `tools/check.sh` (`EXIT=1`), `tools/check.sh core` (`EXIT=134`), `tests/test_web_bridge.py` e `web/build-recomp.py` foram verificados diretamente por `worker_board_r1` após a análise de `explorer_base_r1`.
- **Próximo passo exato e como reproduzir:** Concluir `LNG-00` (link WASM completo com `BLACK_WEB_TARGET=wasm64`, `BLACK_WEB_EXCEPTIONS=wasm`, `BLACK_WEB_MULTIPLAYER=1` em `out/v06/LNG-00/`), `HIT-01`, `WEB-01` e `ISO-01`.
- **Reserva liberada/transferida por:** `worker_board_r1` (entrega de `BASE-02.md`; reserva liberada após registro no quadro).
