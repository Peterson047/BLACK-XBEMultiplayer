# Evidência — REL-01 (Empacotamento 0.6, manifesto/procedência, nginx MIME, checksums e rollback)

- **ID / executor / data e fuso:** `REL-01` / `8c8a2a2b` / 23/11/2026, America/Sao_Paulo
- **Base HEAD / branch / worktree:** `bf09d85` / `codex/v0.6` / `/home/peterson/.codex/worktrees/b21f/BLACK-Coop`
- **Objetivo e bloqueadores resolvidos (`docs/v0.6/VALIDACAO.md` seção 3):**
  1. `deploy/release/build-bundle.py`: aceita `v0.6.*` (e `v0.5.*`), corrige reescrita de `black-disc` e `black-bridge` em `index.html` + `index.html.gz` para caminhos relativos ou absolutos, grava `server.toml` da 0.6 (`health_regeneration = false`, `maps = ["veblensk"]` padrão configurável via `--maps`), empacota `deploy/discord-notify/` (excluindo `.env`) e `LICENSES/`, bloqueia qualquer arquivo `.iso`/`.xbe`/`.env` e gera `release.json` schema v2 com `commit`, `branch`, `dirty`, `source_tree_sha256`, `protocol_version: 4`, `coop_protocol_version: 19` e todos os SHA-256 + `SHA256SUMS`.
  2. `deploy/release/route.py` e `deploy/release/stage.py`: suportam prefixo `/releases/v0.6.*/` e projeto Docker `black-v06-<sha>` mantendo promoção condicionada a `evidence/acceptance.json` e rollback atômico com backup em `route-history/`.
  3. `deploy/web/nginx/black.conf.template`: adicionados tipos MIME `audio/ogg ogg;`, `audio/wav wav;`, `image/png png;` para streaming de músicas DavidKBD, sons de kill e marcas sob `X-Content-Type-Options: nosniff`.
  4. `web/index.html`: badge atualizado para `Online 0.6 · WebGPU`.
  5. `deploy/release/README.md`: atualizado com fluxo de staging, promoção, atualização do `BLACK_NOTIFY_PROJECT` e rollback para a 0.6.
- **Comandos executados / exit code:**
  - `git diff --check` → `EXIT 0`
  - `python3 tests/test_release_bundle.py` → `EXIT 0` (`Ran 2 tests ... OK`)
  - `python3 deploy/web/package.py out/v06/FINAL/boot-mp out/v06/FINAL/web-dist-local-ui7` → `EXIT 0` (`86.5 MiB, 43 precompressed files`)
  - `python3 deploy/release/build-bundle.py --native out/v06/FINAL/native-server/BLACK --web out/v06/FINAL/web-dist-local-ui7 --release-id v0.6.0-rc.1-bf09d85 --output out/v06/FINAL/release-v0.6.0-rc.1-20261123160832` → `EXIT 0`
  - `sha256sum --quiet -c SHA256SUMS` → `EXIT 0` (`287 files`)
- **Artefato de ensaio local gerado:**
  - Diretório: `out/v06/FINAL/release-v0.6.0-rc.1-20261123160832`
  - `source_tree_sha256`: `768cf873c5d24ccd5637bb01db0cb33d848a203628b1518ee771ad746ba3a816`
  - `web_wasm_sha256`: `2aadd4d6547d8fcd24cb5b36b3dcd7c27e8afa35b13ab82cad6ddf8a6e8e2567`
  - `native_sha256`: `d73982d0a7728c1d5fef0a7044affa181c9c98079d4985d2f94448402cc5d189`
- **Pendências honestas antes de staging/produção:**
  - O binário nativo usado neste ensaio local foi compilado no host atual; antes de enviar à VPS Ubuntu 24.04, gerar o binário nativo limpo via `deploy/release/Dockerfile.native-build` com `BLACK_DEV_HOOKS=OFF` e commitar/taggear a fonte limpa (para `dirty: false`).
- **Reserva liberada por:** `8c8a2a2b`
