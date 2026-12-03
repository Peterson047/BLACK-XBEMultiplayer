# Testes, aceitação manual e deploy da 0.6

Todos os casos começam **NAO_EXECUTADO para a candidata 0.6**. Resultados anteriores orientam investigação; não aprovam uma nova release. O revisor não testou runtime nesta revisão documental.

## 1. Identificar exatamente o que está sendo testado

Registrar candidato/revisão, hash da fonte incluindo alterações locais/não rastreadas, SHA-256 dos artefatos web/WASM/nativo, configuração sem segredos, versão de protocolo, mapas, dev hooks, navegador/SO/GPU/dispositivo, URLs/portas do ambiente isolado e data/fuso.

HEAD sozinho não identifica um worktree sujo. Preferir checkpoint local revisado e build limpo; se usar snapshot, incluir manifesto verificável de todas as fontes usadas. Não publicar diff com tokens, ISO/XBE, saves ou código comercial gerado. Artefato testado deve ser o mesmo promovido, sem rebuild silencioso depois do aceite.

## 2. Automatização por tarefa

Executar somente os comandos pertinentes durante desenvolvimento; rodar a integração completa sobre a candidata. Dependência ausente, sandbox, ausência de GPU ou teste legado não significam PASS.

```bash
# Regras e regressões C++: atualmente 10 executáveis, incluindo regen e idioma
bash tools/pvp_dev_check.sh
# Gate amplo: TOML/dependências e alguns testes com sockets
bash tools/check.sh
# Alternativa parcial, apenas enquanto a dependência TOML estiver ausente
bash tools/check.sh core
# Testes locais JS/Python
node tests/test_interface_language.mjs
node tests/test_web_input.mjs
node tests/test_web_touch.mjs
node tests/test_match_music.mjs
node tests/test_web_disc_readahead.mjs
python3 tests/test_discord_notify.py
# Relé local: requer websockets e permissão para abrir sockets
python3 tests/test_coop_relay.py server/web_bridge.py
```

`core` não substitui o gate completo. Registrar comando, código de saída, log, dependências e versão das ferramentas. Testes de idioma isolados não provam export/link WASM. Não rodar testes que enviem notificações reais ou atinjam produção sem instrução apropriada.

Browser real em ambiente exclusivo: `test_web_language_browser.mjs`, `test_web_launcher_browser.mjs`, `test_web_input_browser.mjs`, `test_web_rotation_browser.mjs`, `test_web_slow_join.mjs`. Conferir variáveis no próprio teste: `BLACK_WEB_URL`, `BLACK_PROBE_BRIDGE`, `BLACK_PLAYWRIGHT_MODULE`, `BLACK_CHROME` conforme aplicáveis. Exigem página/bridge/servidor servidos e browser com WebGPU/GPU. Slow join requer correlacionar logs do servidor. Não assumir que um teste que só abriu o launcher validou uma partida.

**Teste legado:** `tests/test_web_bridge.py` ainda envia protocolo 3 fixo e referencia 0.4.1. Atualizar/validar contra o protocolo atual em BASE-02 antes de usá-lo como gate; não enfraquecer protocolo para fazer passar.

Para identidade/API, criar testes reais de allow/deny por operação e usuário, incluindo grants/RLS/Edge Functions/backend e canal de jogo. Fixtures/credentials devem ser efêmeras. Nenhuma policy é homologada por leitura de código apenas.

## 3. Builds e empacotamento

- Nativo: `./build.sh` depende dos arquivos próprios do jogo/toolchain e pode oferecer instalação de pacotes. Inspecionar ambiente antes; não instalar dependências ou alterar host automaticamente por copiar um comando histórico. Candidata de servidor deve ser compatível com Ubuntu 24.04, com `BLACK_DEV_HOOKS=OFF`; usar a receita de `deploy/release/Dockerfile.native-build` após revisão.
- Web jogável: archives de recomp/kernel e host com configurações compatíveis. Consultar `web/build-recomp.py`, `web/build-kernel.py`, `web/build-boot.py`; target `BLACK_WEB_TARGET=wasm64`, host `BLACK_WEB_MULTIPLAYER=1`, modo de exceções/threads consistente. Registrar variáveis e origem dos archives. Não reutilizar objetos de outra revisão como prova de build limpo.
- `web/build.sh` é bootstrap: não é build jogável completo.
- **Bloqueador de idioma atual:** `web/build-boot.py` não inclui `src/common/translations.cpp`; `src/web/prompts_web.cpp` define `app::Ui` passthrough. Reconciliar esse stub com `SetInterfaceLanguage` sem duplicar símbolos. Exigir link WASM completo e teste do F10 no navegador.
- `python3 deploy/web/package.py <build-dir> <dist-novo>`: só após runtime e recursos completos. O script remove destino existente; fornecer sempre pasta nova, exclusiva, conferida previamente.
- **Bloqueador de release:** `deploy/release/build-bundle.py` aceita `v0.5.*`, escreve referências 0.5 e usa HEAD no manifesto. REL-01 deve adaptar e verificar versão, identidade de fonte suja, schema de config e checksums antes de gerar 0.6.
- A receita histórica de `deploy/release/README.md` não descreve necessariamente a VPS atual. Não usar portas/serviços antigos sem inventário autorizado do ambiente.

## 4. Matriz manual obrigatória

Testes de quota, exclusão, migração interrompida e corrupção usam exclusivamente perfis de navegador isolados e dados descartáveis/fixtures. Nunca o perfil pessoal, saves ou cache original do usuário. Preparar cópias de teste e registrar hashes antes/depois para comprovar preservação.

Executar com **dois clientes reais conectados**, não somente dois sockets de protocolo. Rodar TDM em Veblensk e Cemetery; co-op em ao menos duas fases representativas com passagem de checkpoint/fase. Registrar dispositivos físicos quando usados; emulação de viewport não comprova toque/controle físico. Cada caso registra PASS/FAIL/BLOQUEADO/NAO_APLICAVEL com justificativa, esperado e observado.

| Caso | Procedimento mínimo | Esperado |
| --- | --- | --- |
| M01 — primeira entrada/cache | Perfil limpo e cache existente; disco local/remoto; rede lenta/indisponível; retry; quota; duas abas/versões. Interromper migração/move de teste. | Entra ou apresenta recuperação clara; cache ainda legível após erro de gravação; saves/cópia de origem preservados. |
| M02 — dano AK/pistola | Dois jogadores alternam tiro parado/movendo, AK↔pistola rápido e durante reload; vários respawns; pelo menos 20 min cumulativos de sessão, identificando partidas/respawns, com atraso/jitter documentados. Se exigir uma única partida longa, registrar tempo/frag limit específicos de homologação e restaurá-los antes de promover. | Ambos causam dano; nenhuma imunidade persistente/arma indevidamente autorizada. Logs explicam rejeições. |
| M03 — regen | Iniciar sem chave e com false: ferir/esperar. Ativar TOML/reload e comando; ferir e medir 5 s/10 HP/s; interromper por tiro/coronhada/granada própria; desligar durante cura. Testar morto, spawn pendente, fim de partida e reload inválido. | Default off; só host cura, ≤100, ambos veem HP; sem ressurreição/cura fora do TDM; erro de config preserva regra anterior. |
| M04 — equipamento co-op | Host/convidado trocam sem atirar, fazem pickup/descarte/troca rápida com armas disponíveis; entram tarde e repetem revive/checkpoint/fase. | Arma correta na mão, recursos atrasados recuperam; sem arma antiga fixa, sem corrupção de primeira pessoa/NPCs. |
| M05 — animação/FX | Observar parceiro idle→walk→run→strafe→crouch→jump→land→reload→switch→death, também com input solto; rampas/escombros/paredes e FPS/jitter diferentes. | Pés/torso/arma coerentes; recarga não reinicia por pacote; FX no cano, sem deslocar colisão para disfarçar pose. |
| M06 — áudio | Tiros próximos/distantes, recarga, passos, rádio/locutor simultâneos e diálogos da campanha; morte/reset. | Espacialização e prioridades claras; sem duplicação/voz antiga vazando entre modos. |
| M07 — spawn/equipe/mapa | Entradas/saídas assimétricas, mortes perto do spawn, rotação completa repetida nos dois mapas e aproximação do limite Cemetery medido. | Times/dano/chat/spawns consistentes; proteção termina corretamente; placar/kit/estado reiniciam conforme contrato. |
| M08 — ciclo co-op | Criar/entrar por código; objetivos, NPCs, down, revive interrompido, espectador, checkpoint e fase; host sai e parceiro perde conexão. | Estado compartilhado consistente; recuperação/erro honestos; sem promessa de migração de host não implementada. |
| M09 — isolamento | TDM→sair→co-op→sair→TDM por pelo menos três ciclos; repetir após falha de conexão. Usar reinício limpo quando exigido pelo contrato. | Sem ator, arma, vida/regen, locutor, câmera, UI ou input da sessão anterior. |
| M10 — F10/HUD | Abrir/fechar em jogo e fullscreen; usar sessão/servidores/sala/configuração/arsenal/placar/resultado; comparar com design aprovado. | Interface interna e estilo comuns; dados reais; sem entrada automática ou menu duplicado; F10 não pausa sessão online nem concede equipamento. |
| M11 — idioma | Navegadores en, pt-BR, pt-PT e idioma não suportado; manual EN/PT/Auto, reload, runtime retry e storage bloqueado. | Inglês fallback, preferência manual prioritária, troca chega ao F10/HUD; campanha/chat/nick intactos; sem texto faltante crítico. |
| M12 — input/acessibilidade | Texto/paste/chat/remapeamento, alt-tab/perda de foco, fullscreen, teclado/controle/toque físico, telas estreitas e escala maior/redução de movimento. | Sem disparo/pulo ao fechar menu, tecla presa ou mouse fugindo por objetivo; foco visível, controles acessíveis/legíveis. |
| M13 — identidade | Primeira entrada, apelido alterado, sessão expirada/revogada, outro aparelho e perda de armazenamento; recuperação apenas se implementada. | Sem se passar por outro hash/nick; perda/recuperação explicadas; sem elevação de perfil para admin. |
| M14 — API/admin | Tokens inválidos/expirados; jogador A tenta ler/alterar B; admin tenta outro servidor; replay/slot reutilizado; configuração concorrente e restart. | Negação por padrão; MFA/escopos; revisão/ack/auditoria corretos; sem console/shell/Docker ou segredos expostos. |
| M15 — eventos/serviços | Discord indisponível/429, destino inválido/interno, replay/duplicado, reinício da fila e banco fora do ar; privacidade do código da sala. | Jogo continua sem bloqueio; fonte autorizada, entrega limitada/idempotente; sem SSRF, segredo/IP ou convite privado indevido. |
| M16 — estabilidade integrada | Ao menos 60 min de sessão representativa, três rotações TDM, mortes/reconexões e ciclos co-op; medir CPU/memória/rede e comparar baseline no mesmo ambiente. | Sem crash, crescimento não explicado, backlog descontrolado ou regressão de frame/tick. Registrar medidas; não inventar limite sem baseline. |

| M17 — arsenal TDM completo | Nos dois mapas, percorrer as 11 armas do catálogo: DC3 Elite, Magnum, Glock, Uzi, MAC10 Elite, P90, MP5, AK47, G36C, M16 A2 e Walther 2000. Equipar pela janela autorizada, disparar/recarregar, alternar para secundária, morrer/respawn e repetir após rotação. | Selecionada/confirmada/equipada, primeira pessoa e modelo remoto coincidem; textura/áudio/dano corretos. Arma indisponível não passa sem decisão registrada. |

Casos de recurso não implementado não podem ser simplesmente marcados NAO_APLICAVEL para liberar o escopo completo. O coordenador registra adiamento e obtém decisão de escopo quando necessária; não oculta tarefas. Um teste manual pode ser realizado por QA/agente com ferramentas adequadas, mas o aceite final da candidata deve registrar revisão humana do usuário/responsável.

## 5. Registro da candidata e aceite

Criar `evidencias/RC-<id>.md` só quando existir candidata. Modelo:

```text
Candidata / fonte completa / artefatos e hashes:
Ambiente/configuração sem segredos / protocolos / dev hooks:
Comandos e logs automáticos / resultado / limitações:
M01–M17: executor, data/fuso, PASS/FAIL/BLOQUEADO/NAO_APLICAVEL,
          passos, esperado, observado, evidência e justificativa:
Revisão independente de código/segurança:
Bugs abertos, severidade e decisão de escopo:
Aceite humano: responsável, data, candidata exata, observações:
Autorização operacional existente para staging/produção:
Rollback: artefato anterior/config/schema compatíveis e procedimento testado:
Decisão: NAO_LIBERADA / STAGING / PRODUCAO (com justificativa):
```

Nunca pré-preencher PASS, aceite, hash ou autorização. Mudança no código/config relevante depois do teste invalida os casos atingidos e exige repetir integração conforme impacto.

## 6. Portas antes de deploy

**Antes de qualquer deploy, inclusive staging:** fonte/artefato identificados, build real, gates pertinentes, manual local M01–M12/M16/M17 (e M13–M15 se serviços incluídos), revisão de segurança e rollback preparados. Staging é ação externa e exige autorização para o ambiente específico; este plano não a fornece.

**Antes de produção:** staging isolado da versão pública, sem derrubar jogadores existentes; manual/smoke no domínio e proxy reais; candidato inalterado; aceite humano registrado; rollback validado. Verificar versões de cliente/bridge/nativo, gzip/cache, CSP/COOP/COEP, origem do disco/WS, portas, secrets externos e permissões dos arquivos.

Migrações de banco exigem backup/restore e compatibilidade de rollback explícitos; voltar só o container não desfaz um schema incompatível. Não reenviar comandos/mensagens reais como “teste” sem autorização.

**Depois da promoção autorizada:** smoke de entrada TDM/co-op/F10/idioma/regen conforme configurada, monitorar erros/timeouts/tick/memória/fila e manter responsável pelo acompanhamento. Definir janela e gatilhos de rollback na RC com a baseline real; rollback em caso de P0, perda/corrupção de dados, falha de autenticação ou impossibilidade generalizada de entrar. Não apagar a versão anterior antes da janela acordada.
