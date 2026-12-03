# Plano de refinamento: v0.3.1 → v0.5

Consolidado de 11 auditorias somente leitura, feitas em 2026-11-03 sobre o `45c4167` (v0.3): gameplay, interface, rede, segurança, estabilidade, server browser, áudio, visual e mapa, desempenho e input, instalação e testes.

Regras do projeto:
- **Todo texto do jogo, do servidor e das releases é em inglês.** Não haverá tradução.
- **Não haverá bots nas partidas.** Bots só existem nos testes automatizados (T3), no WSL.

Legenda:
- **[S]** muda só o servidor e sai sem cliente novo.
- **[C]** precisa de cliente novo.
- **[P4]** precisa do protocolo 4, com cliente e servidor juntos.
- Esforço: P (pequeno), M (médio) e G (grande).

---

## v0.3.1: só servidor (hotfix de estabilidade e segurança)

O servidor é público e hoje qualquer pessoa consegue derrubá-lo. Esta etapa vem primeiro.

### Estabilidade
| ID | Item | Onde | Esf. |
|---|---|---|---|
| A1 | **Crash do vidro (a queda de 03/11):** o host quebra o vidro e depois desenha o decal no objeto que já quebrou, e o `sub_00165AD0` lê um stage nulo. Fazer a apresentação antes do shatter, ou limpar `hit+0x24` quando o objeto já está quebrado. No host, o raio do puppet passa a ser só cosmético. O mesmo código roda no cliente, então a correção também entra na v0.4. | `mp_impact_system.cpp:81-129` | P |
| A2 | O dedicado deixa de fazer trabalho de áudio: não carrega o banco de vozes, não roda `TickRemoteAudio` e não abre o dispositivo de som (`SDL_AUDIO_DRIVER=dummy`). Também deixa de fazer os traces de linha de visão para o HUD. | `mp_match.cpp:49`, `mp_puppet.cpp:576`, `sdl3.cpp:145`, `mp_match.cpp:1597` | P |

### Segurança
| ID | Item | Onde | Esf. |
|---|---|---|---|
| A3 | **Granadas:** exigir valores finitos, a posição a até 2,5 m da que o host conhece, o jogador vivo em Playing, uma contagem de granadas no host e um intervalo mínimo de ~1 s. Se falhar, a granada não é criada nem retransmitida. | `mp_match.cpp:1335-1378` | P |
| A4 | **Comandos co-op no TDM:** o `OnCoopCommand` passa a aceitar só os tipos `Pvp*` e `GrenadeThrow`. Hoje o `TriggerIntent` faz o host chamar código nativo num endereço que o guest escolhe, e o `ObjectHitIntent` destrói objetos de qualquer distância. | `coop_session.cpp:1455`, `mp_world.cpp:4373,3710` | P/M |
| A5 | **Limites de taxa por cliente** (pacotes/s, chat 2/s, comandos 64/s, JoinRequest 1/s e CoopReady 2/s), teto de ~4096 no `unacked_` e log com limite de frequência. | `network.cpp HandlePacket`, `coop_session.cpp:530` | P/M |
| A6 | **Join forjado:** a vaga só vale depois que o cliente devolve um Pong com valor aleatório (~2 s), e cada IP ocupa no máximo 2 vagas. | `network.cpp:822-916` | M |
| A7 | **Trapaça por valores do cliente:** a arma do tiro tem que ser a que o host concedeu; a cadência vira por arma, em token bucket (ver B2); a velocidade entre estados tem limite e a posição respeita os limites da arena; o spawn ack usa o id do remetente e geração igual. | `mp_match.cpp:630,621,1315`, `network.cpp:949` | P/M |
| A8 | **Senha:** bloquear o IP depois de 5 erros por minuto e esconder o argumento de `password` no log do console. | `network.cpp:834`, `mp_server.cpp:244` | P |

### Gameplay (host)
| ID | Item | Onde | Esf. |
|---|---|---|---|
| B1 | Atirar cancela a proteção de spawn também no host; hoje os tiros dos primeiros 2 s se perdem. | `mp_match.cpp:619,929` | P |
| B2 | A cadência de 90 ms, igual para todas as armas e medida na chegada, descarta tiros legítimos. Trocar por token bucket com o intervalo de cada arma e uma folga para rajada. | `mp_match.cpp:621` | P/M |
| B3 | **Revanche:** recomeça sozinha em ~15 s ou por maioria; depois de 30 s sem todos prontos, começa sem quem faltou; um Abandoned recomeça quando alguém entra; a partida só começa com os dois times preenchidos; um time que esvazia durante a partida pausa ou encerra. | `mp_match.cpp:497-529,1510` | P |
| B4 | Times equilibrados ao entrar: o host escolhe a vaga livre com a paridade do time menor. | `network.cpp:849` | P |
| B5 | **Spawn:** pontuar cada ponto pela distância aos inimigos (≥ 15 m) e pela linha de visão deles; manter 1,5 m entre colegas; aceitar a posição só perto do spawn sorteado; usar os limites da arena que já existem (`ValidateVeblenskSpawnPhysics`). | `mp_match.cpp:375-407,1563` | M |
| B6 | **Hitbox:** o pescoço passa a contar como torso e a cabeça do fallback encolhe. | `mp_match_pure.h:37,46`, `mp_match.cpp:686` | P |
| B7 | **Abismo:** respawn com o atraso normal, a kill vai para o último atacante dos 5 s anteriores, e o teste passa a rodar a cada quadro em vez de a cada segundo. | `mp_match.cpp:1556-1588` | P |
| B8 | O arsenal reabre quando a partida começa; hoje a contagem regressiva consome a janela. | `mp_loadout_pure.h:32` | P |
| B9 | Registrar no log os valores nativos de dano e alcance de cada arma, para montar depois uma tabela de PvP. | `mp_match.cpp:625` | P |

### Rede e operação (host)
| ID | Item | Onde | Esf. |
|---|---|---|---|
| C1 | **Rede numa thread própria no host:** Ping/Pong e o relay de State e Shoot saem na hora. Hoje esperam o próximo quadro renderizado, que roda a ~8-12 fps. É o maior ganho de ping. | `network.cpp`, `vulkan.cpp:3183`, `menu.cpp:953` | M |
| C2 | O reenvio de eventos vai só para quem ainda não confirmou. | `coop_session.cpp:982` | P |
| C3 | **Custo de CPU do dedicado:** Xvfb pequeno, limite de quadros e MSAA/SMAA desligados (já). Depois, um renderizador nulo no `--dedicated`. | `run.sh`, `vulkan.cpp` | P / G |
| C4 | **Compensação de lag:** guardar ~1 s de histórico de ossos e recuar o alvo pelo RTT/2 + interp do atirador, até 200 ms. | `mp_match.cpp:651` | M |
| C5 | **Serviço:** usuário próprio, proteções do systemd, `SERVER_VERBOSE` desligado, rotação do log ativo (ou journald com `SystemMaxUse`), UFW fechando a 1510, Xvfb com `-nolisten tcp`, `server.toml` com permissão 0600. | `black-server.service`, `run.sh` | P |
| C6 | **MOTD da VPS em inglês** (hoje está em português). | `server/server.toml` na VPS | P |

---

## v0.4: cliente novo + protocolo 4

### Release engineering (antes de qualquer release)
| ID | Item | Esf. |
|---|---|---|
| R1 | **Release com `BLACK_DEV_HOOKS=OFF`.** A v0.3 publicada saiu com as chaves de teste ligadas (tiro automático etc.). | P |
| R2 | Runtime do VC++ estático (`CMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded`); hoje um PC sem o redistribuível nem abre o jogo. | P |
| R3 | Um `release.bat` com `git archive`, `SHA256SUMS`, tag e recusa quando há mudanças sem commit. A pasta local tem a ISO e o `black.toml`, que não podem entrar no zip. | P |
| R4 | `BLACK_VERSION` aparecendo no título, no menu e na primeira linha do log, e enviada no JoinAck e no Info, para dizer "servidor v0.4.0, você tem v0.3.0, baixe em …". | P/M |
| R5 | **Primeira execução visível:** janela "Preparing multiplayer files…", Python via `CREATE_NO_WINDOW`, `logs/setup.log`, lock contra duas instâncias, stamp de versão para refazer os arquivos quando as ferramentas mudam e erro claro quando falta a ISO. Atualizar `setup.bat` e o `README.txt`. | M |
| R6 | Mensagens claras quando falta Vulkan, quando a pasta não tem permissão de escrita (OneDrive, Program Files) e quando o caminho tem caracteres especiais (usar `wstring`). | P/M |
| R7 | **Crash:** minidump, janela "BLACK crashed — Open logs folder", `latest.log`, e versão e GPU no topo do log. | M |

### Correções rápidas no cliente
| ID | Item | Esf. |
|---|---|---|
| D1 | O contador de respawn volta a contar; hoje mostra sempre 3 s. | P |
| D2 | O TAB deixa de mostrar o HP dos inimigos (é um wallhack). | P |
| D3 | A tag "Enemy: nome" aparece através de parede; passar a exigir linha de visão. | P |
| D4 | O TAB não abre o placar com o chat aberto. As mensagens do servidor ganham uma cor neutra. | P |
| D5 | Mostrar o `HitFeedback()`, que hoje nunca é desenhado, junto com o hit marker e um som de acerto. | P |
| D6 | Trocar as strings em português do chat ("[TIME]", "CHAT DE GRUPO", "Enviar", "Alternar Canal") por inglês. | P |
| D7 | **Áudio:** cooldown no grunhido de pulo e coronhada; limite global no rádio, só para inimigos; a fala de HP baixo uma vez por vida; o empate deixa de tocar a fala de vitória; o aviso de granada inimiga passa a funcionar; a recarga do inimigo deixa de ser anunciada; "enemy spotted" com cone de visão e distância máxima; prioridade e ducking no anunciador; travamento ao fechar (ordem dos locks). | P/M |
| D8 | **Minimizar/alt-tab:** o caminho `VK_ERROR_OUT_OF_DATE` sai sem submeter; o swapchain é recriado com tamanho 0×0. | M |

### Rede no cliente
| ID | Item | Esf. |
|---|---|---|
| E1 | O estado é enviado de fato a 30 Hz (acumulador em `steady_clock`); hoje fica em 20-29 Hz, dependendo do FPS. | P |
| E2 | O comando de tiro sai no quadro seguinte; hoje espera até 100 ms. | P |
| E3 | **Interpolação:** um buffer de snapshots de ~100 ms, que corrige os saltos, as pernas tremendo e o deslize dos pés. | M |
| E4 | Ping consistente: suavizar no cliente, ou mostrar o valor do roster para todos. | P |
| E5 | Ler input a ~1 kHz (`SDL_WaitEventTimeout`); hoje o loop dorme ~15 ms. | P |

### Interface e server browser
| ID | Item | Esf. |
|---|---|---|
| F1 | **Server browser novo:** abas Internet/Favorites, History, LAN e Host; uma tabela com cadeado, jogadores, mapa, ping e versão; filtros; duplo clique para entrar; janela de senha só quando o servidor tem senha; motivo da recusa na lista; consultas via `InfoRequest` (`ServerQuery`, não bloqueante); `tdm-history.txt`. | G |
| F2 | Juntar as duas abas e os dois campos de nome; o "Join Selected" passa pelo `ConnectDirect`; o "Server Name" do host passa a ter efeito; tirar a árvore TLS do menu do jogador; uma faixa só de sliders da partida. | P/M |
| F3 | Escala da UI em 1080p e acima (um helper de `ui_scale`); as dicas de teclas sem sobrepor o topo. | M |
| F4 | Um `DisplayName(id)` único; sem textos fixos ("VEBLENSK", "TDM 4v4", "both players"); placar do time vindo só de `state.frags`. | P |
| F5 | **Tela de fim de partida:** vencedor, top 3 e MVP, prontos "3/6", contagem para a próxima e um F6 só. | M |
| F6 | **Arsenal:** teclas numéricas, barra com o tempo restante e zona de compra de ~3 m por 10-15 s. | P/M |
| F7 | Chat com *DEAD*, marca de time na cor do nome, quebra de linha e histórico. | P/M |
| F8 | Killfeed: suicídio, ícones de headshot e melee, 6 s. | P |
| F8b | **Killmarks no estilo CrossFire** (`assets/mark`, feito): um badge no centro inferior da tela a cada kill sua, com sequência de 1 a 6 na mesma vida, headshot (dourado a partir da segunda kill da sequência), melee de 1 a 3 e granada. Acima do badge aparece FIRST KILL, LAST KILL ou REVENGE. Sem as imagens, cai para texto. | P |
| F9 | **Configurações:** mira (estilo, tamanho e cor), volume das vozes e do anunciador, ping e FPS no HUD, sensibilidade de ADS, cores para daltônicos. O MSAA/SMAA/AO/HDR do Vulkan engana e precisa ser renomeado ou escondido. | M |
| F10 | Teclas fixas passam para a tabela de bindings (TAB, chat, B, F6, M, F8); o T conflita com o supressor; navegação por gamepad no placar, chat e arsenal. | M |
| F11 | O padrão de FPS e vsync sai do 60 fps com vsync; o pacing passa a recuperar depois de um engasgo. | P |

### Visual dos outros jogadores
| ID | Item | Esf. |
|---|---|---|
| G1 | A animação passa a avançar localmente, mesclando com o gait recebido (as pernas tremem a 30 Hz). | P |
| G2 | O reset de respawn não roda nos corpos remotos (`pvp_life_` é atualizado antes da hora). | P |
| G3 | A recarga da escopeta trava a mão; o crouch no ar afunda o corpo; a morte salta e flutua; os corpos não somem aos poucos. | P/M |
| G4 | Pose do tronco por arma (pistola e escopeta são seguradas como fuzil) e recarga por arma. | M/G |

### Protocolo 4
| ID | Item | Esf. |
|---|---|---|
| H1 | **Token de sessão** aleatório no JoinAck, usado em todo pacote: acaba com a falsificação de Disconnect/Chat e mantém o placar ao reconectar. | M |
| H2 | Confirmação de comando pequena, por jogador, no lugar do `CommandAccepted` de 304 bytes para todos; ou eventos agrupados. | M |
| H3 | Tabela de times no `MatchState`: troca de time, balanceamento ao sair e embaralhar na revanche. | G |
| H4 | Fase de aquecimento (tiro livre, sem placar). | M |
| H5 | Dispersão por arma (movimento, crouch, rajada); hoje a mira é um laser. | M |
| H6 | Chat de time com flag; hoje o prefixo "[TEAM] " pode ser forjado digitando. | P |
| H7 | Flag de "no ar" no estado, para a animação de pulo e aterrissagem dos outros. | M |
| H8 | O Info ecoa a sequência da consulta e, opcionalmente, traz a lista de jogadores. | P/M |

---

## v0.5: recursos maiores
- Escolha de time e modo espectador enquanto morto.
- Indicador de direção do dano.
- Passos, recarga e troca de arma dos outros, e oclusão com filtro passa-baixa na distância.
- Lista de servidores pela internet: master server ou um `servers.txt` hospedado.
- Votações (votekick, restart), estatísticas persistentes e checagem de versão nova no GitHub.
- Glass replicado; animações por arma e por região da morte.
- Simulação independente do FPS (hoje fica em câmera lenta abaixo de ~30 fps).

---

## Testes (transversal)
| ID | Item | Esf. |
|---|---|---|
| T1 | Os ~40 testes de `tools/check.sh` passam a rodar via CTest. | P |
| T2 | Extrair o parse e a admissão de `network.cpp` para um header puro e testável (join, versão, senha, cheio, roster), mais fuzzers (libFuzzer) dos decoders. | M |
| T3 | `tools/smoke_match.sh`: servidor e 2 bots no WSL, com asserts no log (join, MOTD, kill, kick, ghost, recusa por senha e por versão, sem `Caught signal`). Novas chaves: bot que procura o inimigo, deadline de saída e versão falsa. | G |
| T4 | CI no GitHub Actions: Linux com unitários, sanitizers e fuzz de 60 s; build Windows; smoke só num runner próprio, porque os arquivos do jogo não podem ir para o CI. | M |
| T5 | Checklist de release: placa AMD, dois PCs pela internet, atualização vinda de uma versão antiga, `BLACK_DEV_HOOKS=OFF`. | P |

## Ordem sugerida
1. **v0.3.1:** A1–A8 e B1–B3. Depois B4–B9, C2, C5 e C6, e por fim C1 e C4. Testar no WSL e subir quando você decidir.
2. **v0.4, release engineering primeiro (R1–R4).** Depois as correções rápidas (D, E1, E2, E5), o server browser (F1, F2), a interpolação (E3) e o protocolo 4.
3. **v0.5:** o resto.
