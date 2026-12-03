# T0.1/T0.4 — auditoria de identidade e múltiplos clientes

Investigação estática em 29/10/2026, base `c4be97f`, branch `codex/tdm`. Resultado: o transporte tem armazenamento para oito participantes, mas a sessão e o gameplay entregam um duelo. Não foi testada capacidade N nesta tarefa.

## Transporte, identidade e compatibilidade

| Evidência | Limite concreto | Migração necessária |
| --- | --- | --- |
| `src/net/network.cpp`, `StartHost`, `IsConnected`, `JoinRequest`/`JoinAck` | Host cria jogador ativo 0; aloca clientes 1–7; cliente rejeita ID 0. Nome de resposta “Black Dedicated Server” não demonstra servidor independente | Separar identidade/papel do servidor de PlayerId; oito slots de clientes, sem avatar do servidor |
| `network.cpp`, validação após JoinRequest | ID do header só é aceito se slot ativo e endereço coincidem | Preservar vínculo endpoint/peer; adicionar geração de conexão para distinguir saída/reentrada no mesmo slot. Endpoint não autentica administrador |
| `src/net/network.h`, PacketJoinRequest/PacketJoinAck | Handshake inicial contém nome e capacidade, sem versão de protocolo/autenticação | Novo contrato versionado antes de alocar/liberar gameplay; recusar incompatíveis explicitamente |
| `network.cpp`, StateUpdate/Shoot | Fan-out já percorre clientes, mas dados de movimento/equipamento são fornecidos pelo cliente; vida tem caminho separado | Não confundir relay com simulação autoritativa; preservar autoria e validar estado por jogador |
| `network.h`, `GetPresentMask`; `coop_protocol.h`, RoomState | Máscaras uint8 suportam oito bits, mas bit 0 hoje representa host jogador | Oito bits podem representar clientes, desde que nenhum bit seja reservado ao servidor; revisar todos os produtores/consumidores |
| `coop_protocol.h`, ReadyModeTag; `coop_session.cpp`, OnCoopReady | Compatibilidade PvP atual é Ready0x8C, após handshake de transporte | Não reutilizar Ready antigo para anunciar TDM compatível; protocolo novo deve distinguir produto/versão/capacidades |

## Sessão: pontos que impedem concorrência

| Evidência | Falha ao apenas ampliar capacidade | Fronteira proposta |
| --- | --- | --- |
| `coop_session.cpp:32`, kGuestPlayerId; SendPose | Destinatário fixo 1 | Destinatário identificado pelo peer autenticado da conexão |
| `coop_session.cpp:753`, TryStartRound | PvP só inicia com máscara exata 3 | Prontidão de sala/mapa separada de mínimo por facção e de entrada tardia |
| `coop_session.h`, kPosePlayers=2; `coop_protocol.cpp:132`, validação de pose | IDs de pose acima de 1 são recusados, independentemente do array do transporte | Pose indexada por participante válido, com geração de conexão/vida e sequenciamento |
| `coop_session.cpp`, OnCoopInput/ConfirmRemoteInput | Aceitam somente peer 1; fila e último input aceito são únicos | Input mailbox/última sequência/retorno por peer; orçamento por cliente e global |
| `coop_session.h`, queued_accepted_ e queued_accepted_player_ | Uma confirmação pendente sobrescreve outra | Retorno independente por cliente |
| `coop_session.cpp`, OnCoopCommand/PumpCommands | Aceita apenas 1; commands_/last_command_ únicos; CommandHandler recebe Event sem remetente | Envelope de comando com remetente derivado do transporte; deduplicação e recibo por conexão |
| `coop_session.cpp`, OnCoopAck | Descarta player_id e remove unacked_ global até ack.event_seq | Entrega confiável por destinatário; confirmação de A nunca libera pendências de B |
| `coop_session.h`, unacked_/srtt_ms_; ResendUnacked | Fila/estimativa de retransmissão únicas para o convidado | Cursor/RTT/retry/limites por peer; evento compartilhado só é liberado quando destinatários necessários concluírem ou saírem |
| `coop_session.cpp`, SendSnapshot/SendWorldParts | Broadcast sem contrato de baseline individual de entrada tardia | Snapshot completo/baseline por cliente antes de ações; depois deltas/eventos conforme versão conhecida |
| `coop_session.cpp`, resets de round/Enable/OnCoopRoom | Limpeza global escrita para uma dupla | Separar reset de conexão, vida, partida e carga de mapa; desconectar um cliente não reseta os demais |

Assembleia única de snapshots no cliente é coerente com uma única autoridade; não deve ser multiplicada por oito sem necessidade. Arrays de vetores XYZ, matrizes e máscaras de mesh não são arrays de participantes. Nenhuma substituição textual genérica de `[2]` é segura.

## Gameplay e apresentação

| Área | Evidência | Trabalho obrigatório |
| --- | --- | --- |
| Identidade | `coop_pvp.cpp:177`, LocalId retorna 0 para host e 1 para qualquer cliente | Remover equivalência papel de processo = PlayerId |
| Vida/equipamento | `coop_pvp.cpp:140–142`, players e views com dois elementos | Estado por participante e ciclo de vida por conexão/vida |
| Combate | `coop_pvp.cpp:366`, victim=1-shooter; rig escolhe Body remoto ou protagonista local | Consultar todos os alvos elegíveis, resolver oclusão/primeiro impacto e fogo amigo conforme equipe; servidor não depende de vítima local |
| Spawn | `coop_pvp.cpp:267`, outro jogador por 1-id; candidatos na rua | Perfil por facção, ocupação de todos os jogadores e reservas simultâneas |
| Partida | `coop_pvp_match.h`, frags/deaths[2], killer/victim<2, suicídio -1 | Pontuação de equipe separada de estatística individual; regras TDM e espera |
| Corpo | `coop_body.h`, Body::Get singleton e um actor_; `coop_body.cpp:419/2635/3360`, parceiro 0/1 | Registro de representações por PlayerId; criação/teardown seguros e recursos por facção; nenhuma arma funcional/IA no proxy cosmético |
| Pose/rig | `coop_pose*`, `coop_pvp_rig.h`, Body::HitBones/LocalHitBones | Separar estado por jogador e acesso à pose da consulta de corpo único |
| HUD | `multiplayer.cpp`, DrawCoopHUD/DrawPartnerTag/DrawPvpHitVolumes: 1-me e 0/1 | Enumerar participantes, facção, TAB/kill feed e visibilidade; sem inventar único inimigo |
| Admin | `multiplayer_debug.cpp:17`, host e IsInGame concedem acesso | Permissão autenticada no servidor; F8 apenas apresentação do resultado de autorização |
| F10 | `src/common/menu.cpp:696` chama DrawImGuiMenu em multiplayer.cpp | Navegador pertence a esse fluxo; options_menu.cpp trata menus nativos e não é sozinho a entrada Multiplayer |
| Áudio | `coop_pvp_audio.cpp:11`, remote_context/remote_weapon globais; Body controla efeitos do parceiro | Contexto por emissor/arma e eventos identificados; revisar lifetime de vozes antes de generalizar |
| Adaptador | `coop_adapter.cpp:42`, CommandHandler sem peer; Tick aguarda alguém além do host para iniciar carga | Propagar autoria até handlers; servidor deve carregar/simular sem jogador local e manter sala vazia |
| Clock/UI | `src/common/menu.cpp:928–930`, Adapter::Tick e MultiplayerManager::Update chamados em DrawUi | Retirar transporte/sessão do requisito de desenho; relógio monotônico independente de FPS |
| Engine | `coop_world.cpp:3243`, pvp::Frame em hook nativo; Frame depende de mundo/protagonista/Body | Provar simulação sem protagonista jogável antes de eliminar host jogador |
| Launchers | `coop_window.sh`, host+guest, default15161; main_sdl.cpp usa hdd_host/hdd_guest | Controlador de processos com identidade/config/log/hdd por instância, padrão1508 e handshake real |

## Ordem de extração proposta

1. Contrato de identidade e handshake: ServerId/papel separados de PlayerId, geração de conexão, versão e destinatário.
2. Estado por peer: comandos/inputs/recibos/acks/retry/limites; preservar ordem de locks e não chamar engine em callbacks do transporte.
3. Registro de participantes + baseline de entrada; limpar apenas o peer que saiu e invalidar pacotes da conexão anterior.
4. Registro de corpos/poses/equipamento e enumeração de alvos/emissores; manter duelo executável enquanto migra.
5. Autoridade sem jogador local, regras TDM e UI consumindo o mesmo estado por participante.

## Critérios de aceite para a implementação posterior

Dois clientes enviam sequência 1 sem colidir; ACK de um não libera eventos do outro; cliente lento não bloqueia o saudável; saída/reentrada em slot reutilizado recusa mensagens antigas; oitavo cliente ocupa vaga real e nono é recusado; baseline precede spawn/ações; servidor vazio persiste; todos os participantes válidos têm representação, alvo/equipamento/áudio associados à própria identidade.

## Status e limites

T0.1/T0.4: inventário estático registrado, sem implementação ou validação multicliente. Falta investigar construção simultânea de proxies nativos, disponibilidade dos modelos das facções e prova Server. Esta auditoria orienta tarefas; não é aprovação do gate da fase 1.

## Validação da base nesta tarefa

`bash tools/pvp_dev_check.sh` executado em 29/10/2026: cinco executáveis aprovados (regras/dano/partida, rig, pulo, kill feed e wire). Não executa missão/gameplay co-op. Resultado confirma a base unitária antes da refatoração; não valida oito clientes ou servidor independente. Runtime permaneceu inalterado.
