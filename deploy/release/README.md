# Lançamento paralelo (0.5 / 0.6) com rollback imediato

A versão ativa anterior permanece intacta em seu projeto Docker / serviço systemd. A nova candidata (ex.: `v0.6.0-rc.1-<sha>`) usa outro projeto Docker (`black-v06-<sha>`), três imagens com tag de release (`native`/`web`/`bridge`), estado próprio e HTTP loopback `8090`. O `native` só é alcançável pela ponte na rede interna Docker: não é necessário liberar outra porta no firewall. A ISO e o XBE existentes na VPS são montados somente para leitura, fora das imagens e fora dos bundles.

## Artefato

Compile o native no ambiente `Dockerfile.native-build` (Ubuntu 24.04, como a VPS), com `BLACK_DEV_HOOKS=OFF`. Defina `BLACK_SOURCE_COMMIT` com o SHA real da fonte para preservar a procedência no build isolado. O binário do host Ubuntu mais novo não deve ser enviado à VPS. Gere o web com hooks OFF e rode `deploy/web/package.py <build> <pasta-nova-exclusiva>`.

`build-bundle.py --native BINARIO_UBUNTU24 --web out/v06/FINAL/web-dist-<id> --release-id v0.6.0-rc.1-SHA --output out/releases/ID` produz diretório novo e imutável, `release.json` (incluindo `commit`, `dirty`, `source_tree_sha256`, versões de protocolo e hashes), `LICENSES/`, `deploy/discord-notify/` (sem segredos `.env`) e `SHA256SUMS`. Nunca inclui ISO, XBE ou `.env`. O client recebe endpoints `/releases/ID/disc/Black.iso` e `/releases/ID/black` (e `.gz` atualizado), mantendo os clientes antigos isolados durante a transição.

## Homologação, promoção e Discord notifier

1. Verificar `sha256sum -c SHA256SUMS` após transferência. Conferir `release.json` (`retail_files_included: false`, `secrets_included: false`, `native_dev_hooks: false`).
2. Subir a candidata isolada via `stage.py --release-dir /opt/black-releases/ID` e anexar `/releases/ID/` com `route.py stage`.
3. Validar a matriz manual (`docs/v0.6/VALIDACAO.md`) diretamente em `/releases/ID/`.
4. Restaurar os limites de produção no `server.toml` (`health_regeneration = false` por padrão, `frag_limit = 50`, `time_limit = 10`).
5. Promover somente após aceite humano via `route.py promote` (que exige `evidence/acceptance.json` da URL exata) e atualizar `BLACK_NOTIFY_PROJECT=black-v06-<sha>` em `/etc/black/discord-notify.env` (fora do Git, modo `600`) seguido de `systemctl restart black-discord-notify`.

## Rollback

Executar `route.py rollback --release-dir /opt/black-releases/ID` (valida `nginx -t` e recarrega atomicamente com backup em `route-history/`). Restaurar `BLACK_NOTIFY_PROJECT` para o projeto anterior se já tiver sido alterado. Nunca usar `docker compose down` sem env/project/arquivo explícitos nem apagar volumes ou estado da versão anterior.
