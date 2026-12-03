# TDM — inventário inicial da fase 0

Data: 29/10/2026. Base: `c4be97f`, branch de trabalho `codex/tdm`.

Este registro inicia a fase 0; não declara seu gate concluído. Contratos de produto e precedência: [plano](TDM-PLANO-DE-EXECUCAO.md) e [pendências](TDM-PENDENCIAS.md). Os documentos foram copiados do checkout principal sem modificar os originais. A organização inicial transferiu o plano ativo para `teamdeathmatch/`; os caminhos antigos mantêm links de encaminhamento.

## Evidências e fronteiras

| Área | Código atual | Consequência para TDM |
| --- | --- | --- |
| Build | `CMakeLists.txt`: um alvo `Black`, saída `BLACK`, imagem recompilada e runtime gráfico | Ainda não existem alvos Server/Client. Separar autoridade de apresentação antes de prometer servidor CLI/headless. |
| Transporte | `src/net/network.h`: `kMaxPlayers=8`, porta 1508; `network.cpp`: host ID 0, clientes nos slots 1–7, cliente rejeita ID 0 | Capacidade declarada não significa oito clientes. Servidor precisa de identidade própria, fora dos oito participantes. |
| Sessão | `src/net/coop_session.h`: sequência de input remoto e mailbox compartilhados; snapshots, eventos e comandos no mesmo objeto | Auditar estado por peer, destinatários e confirmações antes de ampliar concorrência. Não basta aumentar arrays. |
| Partida | `src/game/coop_pvp_match.h`: duas pontuações, IDs <2, 20 frags, suicídio retira ponto e abandono encerra | Substituir por regras de equipe: 50 eliminações, suicídio sem ponto, espera por adversário e regras pendentes. Preservar referência DM durante migração. |
| Combate e spawn | `src/game/coop_pvp.cpp`: views de vida/placar/geração com dois elementos; pontos de spawn atuais | Vida por participante, facção, proteção, autoria e bases exigem contratos novos. Coordenadas atuais não comprovam bases do mapa 1. |
| Apresentação | `src/game/multiplayer.cpp`: adversário por `1-me` e seleção 0/1; `coop_body*`, `coop_pose*` | Enumerar corpos, equipamento, volumes e áudio por participante. Nomes `coop_*` não significam código inativo. |
| Armas/áudio | `coop_weapon*`, `coop_pvp_loadout_pure.h`, `coop_pvp_audio*` | Reutilizar catálogo e apresentação; investigar arsenal obrigatório, eventos por vida/arma e autoridade de munição. |
| UI/Admin | `multiplayer.cpp`, `multiplayer_debug.cpp`, `options_menu.cpp` | Inventariar comandos F8 e fluxo F10 antes de aplicar autorização remota, navegador, equipes e chat. |
| Launcher | `tools/coop_window.sh`: duas janelas, host jogador + convidado, default 15161 | Porta difere do transporte. Futuro launcher deve abrir servidor e N clientes isolados, confirmados por conexão real. |

## Sequência de tarefas da fase 0

| ID | Dependência | Trabalho e arquivos previstos | Resultado/validação | Risco |
| --- | --- | --- | --- | --- |
| T0.1 | Inventário inicial | Auditar `network.*`, `coop_protocol.*`, `coop_session.*`, wire e consumidores de IDs | Mapa completo de estado por peer, máscaras, handshake, limite e destinatários; rastrear cada pressuposto de dois jogadores | Vazamento ou confirmação cruzada de eventos |
| T0.2 | T0.1 | Investigar bootstrap em `CMakeLists.txt`, `src/common/main_sdl.cpp`, SDK, hooks e tick de `coop_pvp.cpp` | Proposta Server/Client com recursos necessários e prova mínima planejada de sala sem jogador; registrar dependências de mapa/render/input/áudio | Confundir processo sem interação com servidor independente |
| T0.3 | T0.1–T0.2 | Especificar identidade, handshake versionado, configuração e autorização Admin no servidor | Contrato revisável; rejeição de clientes incompatíveis e acesso negado por padrão; não conceder Admin por nome/IP | Identidade arbitrária permite escalada |
| T0.4 | T0.1 | Rastrear IDs e estado em corpo/pose/armas/dano/áudio/UI e launchers | Inventário complementar com pontos de migração, sem renomear infraestrutura em massa | Transporte funciona, mas gameplay só exibe um remoto |
| T0.5 | T0.2–T0.4 | Revisar DM01–DM09, regras de partida e backlog | Tarefas pequenas com dependências e aceite; propostas explícitas para precedência de eventos e desempate técnico; requisitos obrigatórios preservados | Reintroduzir regras antigas de duelo/pickups |

## Atualização da execução

- T0.1/T0.4: [auditoria estática registrada](AUDITORIA-MULTICLIENTE.md), incluindo handshake, IDs, máscaras, input, comandos, ACK/retry, pose, corpo, alvo, UI, áudio e launcher. Implementação e validação multicliente continuam pendentes.
- T0.2: [investigação inicial](SERVER-CLIENT-INVESTIGACAO.md) identifica bootstrap, dependência de DrawUi e protagonista/corpo remoto. Prova nativa ainda pendente; assets/generated/build não estão preparados neste worktree.
- Base: gate PvP existente aprovado, cinco executáveis, sem suíte de gameplay/missão co-op.
- T0.3: [proposta de identidade/configuração/Admin](IDENTIDADE-CONFIGURACAO-ADMIN.md) registrada, com tarefas ID01/ID02/AUTH01/CFG01/AUTH02/PEER01; escolha de transporte seguro e provisionamento ainda exigem prova.
- Próximo: ID01 isolado e spike AUTH01; detalhar prova Server e investigar proxies nativos. Não iniciar substituição do runtime antes dos contratos/provas.

O protocolo legado, runtime e build permanecem preservados. Novos núcleos e prova isolada estão descritos na [entrega ID02/AUTH01/CFG01](../archive/tdm-fases/ID02-AUTH01-CFG01-ENTREGA.md). Leitura de código não comprova viabilidade headless.
