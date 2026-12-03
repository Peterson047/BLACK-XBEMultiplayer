# Segundo mapa e rotação — plano e inventário técnico

Registrado em 04/11/2026. Este documento não declara nenhuma fase concluída; é o ponto de partida para decidir e depois implementar um segundo mapa jogável no TDM e uma rotação entre partidas. Precedência: [plano de execução](TDM-PLANO-DE-EXECUCAO.md) e [pendências](TDM-PENDENCIAS.md) continuam valendo para tudo que não é mapa/rotação.

## Achado central

### Estado da implementacao em 04/11/2026

O inventario abaixo descreve a base anterior ao segundo mapa. A Fase B foi
mesclada no PR #4. O cemiterio (nivel 5, map id 2) tem 11 spawns Black Ops e
8 Seventh Wave gravados pelo usuario, integrados ao registro. A apresentacao
de campanha foi suprimida no teste TDM.

O primeiro incremento da Fase C cobre o host/guest legado: anuncio LAN com
mapa ativo, nome no browser, missao nativa enviada na sala e selecao do mapa
pelo convidado antes de carregar. O catalogo de descoberta aceita ids 1 e 2
e rejeita desconhecidos. O adapter recusa missao TDM desconhecida com erro
de conexao. A selecao ativa e publicada atomicamente para a thread do jogo.

Validacao: build Windows; teste de descoberta LAN no WSL; consulta UDP ao
host real retornou map=2, players=2, port=15161. Duas instancias Windows
carregaram o nivel 5 e iniciaram a partida. O convidado nao recebeu a flag
de teste; recebeu o mapa do host. Evidencia em `black_011.log` e
`black_012.log`, detalhada no relatorio do cemiterio.

Ainda nao encerram os gates: limites/passagens da arena, playtest de todos
os spawns, selecao de mapa no menu normal, recusa de clientes antigos que
nao seguem a missao anunciada, config/handshake do dedicado e troca de mapa
com nivel ja ativo. A Fase D (rotacao) ainda nao foi implementada.

Hoje não existe "mapa" no sentido de asset de nível do mod. O TDM roda inteiramente sobre a missão 1 da campanha original ("Veblensk City Street", índice nativo `0`), acessada por engenharia reversa: escrita direta na memória do processo do jogo base e chamadas a funções do binário original por endereço. Não há geometria própria do mod — o que existe em `assets/levels/level_mp00` é uma cópia limpa dos arquivos da missão 1 extraídos do ISO ([tools/extract_mp_map.py](../../tools/extract_mp_map.py)), não um mapa novo.

Isso tem uma consequência direta: **um "segundo mapa" só pode ser outra missão que já existe no jogo base**, não um mapa desenhado do zero. As sete candidatas, na ordem canônica da campanha ([docs/archive/coop/ARQUITETURA-IMPLEMENTACAO-COOP.md:329-332](../archive/coop/ARQUITETURA-IMPLEMENTACAO-COOP.md)):

| Índice | Missão |
| --- | --- |
| 0x01 | Trenches |
| 0x05 | Nasran Silo |
| 0x03 | Tivliz Asylum |
| 0x04 | Veblensk Port |
| 0x06 | Graznei Bridge |
| 0x07 | Spetriniv Gulag |
| 0x08 | Trenches 2 / Final Spetriniv |

## Decisão: mapa 2 é a missão do cemitério (índice 0x05)

Atualizado em 04/11/2026. O usuário pediu especificamente "o mapa do cemitério" como segundo mapa, não a candidata inicialmente escolhida por tamanho (Spetriniv Gulag, 0x07 — descartada). O rótulo "Nasran Silo" para o índice 0x05 nesta tabela vem de `ARQUITETURA-IMPLEMENTACAO-COOP.md` e pode estar impreciso ou incompleto (fontes externas sobre a campanha original mencionam "Naszran Town"/"Naszran Foundry" como possivelmente duas fases distintas, não necessariamente uma única missão) — não confiar nesse nome para decisões de produto, só no dado objetivo abaixo.

Confirmação objetiva, não especulativa: busca por nomes de objeto em `assets/levels/level_05/LevelDat.bin` (já extraído localmente) encontra `graverubble` e `gravestone` — nenhum outro `level_0N` extraído localmente tem esses termos. **O segundo mapa do TDM passa a ser o índice nativo `5` (pasta `level_05`)**, qualquer que seja o nome oficial da missão. O spike da Fase A (viabilidade de engenharia reversa) deve ser refeito para este índice — o trabalho de pesquisa anterior (ranking por tamanho de ISO) não cobriu esta missão com profundidade e não deve ser reaproveitado como evidência de viabilidade.

## Dois tipos de trabalho, com risco muito diferente

1. **Engenharia reversa da missão escolhida (risco alto, esforço desconhecido).** Descobrir geometria/colisão jogável, objetivos a neutralizar/desarmar, triggers de script e confirmar que os hooks de combate/animação do TDM funcionam lá — o mesmo trabalho que já foi feito para Veblensk (ver `docs/archive/reverse-engineering/`). Não há garantia de que outra missão funcione sem esse trabalho; é o maior risco do projeto, não um problema de configuração.
2. **Engenharia de software para parametrizar por mapa (previsível).** Extrair para uma estrutura `MapDef` o que hoje é `constexpr`/hardcoded fixo em Veblensk, e destravar os pontos que hoje recusam qualquer valor diferente de `1`/`0`.

A maior parte do encanamento de rede/UI do item 2 **já existe e já está pensado para múltiplos valores** — só falta alguém produzir/aceitar um valor diferente do atual. Isso reduz bastante o item 2; o item 1 é que decide se o projeto vale a pena.

## Pontos de código hoje hardcoded em "mapa 1"

| Área | Local | O que trava |
| --- | --- | --- |
| Seleção de nível nativo | [multiplayer.cpp:2483](../../src/game/mp/ui/multiplayer.cpp) `DirectMapLaunchTick` | Escreve `0` direto na memória do jogo (`game_obj + 0x2020C`) — único ponto real de "carregar mapa" |
| Gate do hook nativo (host) | [tdm_native_session.cpp:294](../../src/game/mp/native/tdm_native_session.cpp) `ObserveWorld()` | Recusa operar se o nível carregado não for `0` |
| Gate do hook nativo (client) | [tdm_client_runtime.cpp:576](../../src/game/mp/ui/tdm_client_runtime.cpp) | Mesma recusa do lado cliente |
| Spawns por time | [mp_match_pure.h:206](../../src/game/mp/match/mp_match_pure.h) `kVeblenskSpawnPoints[16]` | 16 pontos `constexpr`, calibrados manualmente para Veblensk (índices 0–7 Black Ops, 8–15 Seventh Wave) |
| Bounds físicos de validação | [mp_match_pure.h:280](../../src/game/mp/match/mp_match_pure.h) `ValidateVeblenskSpawnPhysics` | Corredor jogável `[-145,-10] x [20,85]` hardcoded |
| Faixas de spawn por modo | [mp_mode_tdm.cpp:70](../../src/game/mp/modes/mp_mode_tdm.cpp) `TdmGameMode::GetSpawnRange` | **Inversão de posse:** o modo devolve índices dentro do array de spawn do mapa, ou seja, o modo "conhece" a forma dos dados do mapa. Com N mapas isso duplica/entrelaça dados que deveriam ser só do mapa — ver seção de design abaixo |
| Config do servidor dedicado | [server_config.h:82-85](../../src/net/tdm/server_config.h) | Parser TOML rejeita qualquer `map` != 1 (`"server: only TDM/map1/capacity8/team_capacity4 supported"`) |
| Validação do beacon LAN | [discovery.cpp:84](../../src/net/tdm/discovery.cpp) `Valid()` | Exige `metadata.map == 1` |
| Rótulo de sessão (cosmético, não lido por ninguém) | [network.h:387](../../src/net/network.h) `map_name_ = "Veblensk City Street"` | Campo nunca atribuído dinamicamente |
| UI do server browser | [tdm_menu.cpp:195](../../src/game/mp/ui/tdm_menu.cpp), [multiplayer.cpp:2248](../../src/game/mp/ui/multiplayer.cpp) | Já tratam `map != 1` como `"Map %u"` / `"City"` — só falta um nome real |
| UI de texto fixo | [tdm_menu.cpp:258](../../src/game/mp/ui/tdm_menu.cpp), [multiplayer.cpp:2142](../../src/game/mp/ui/multiplayer.cpp), [multiplayer.cpp:2173](../../src/game/mp/ui/multiplayer.cpp) | "Veblensk" escrito direto, sem seletor |

## Plumbing que já existe e já é genérico

- `discovery::Metadata.map` (1 byte) já viaja no beacon UDP de LAN discovery e já é exibido com rótulo dinâmico no server browser.
- `CoopSession::HostStartMission(uint8_t mission_id)` e `room.state.mission_id` ([coop_session.cpp:698](../../src/net/coop_session.cpp), [coop_protocol.h:290](../../src/net/coop_protocol.h)) já propagam um id de missão pela rede host/guest de forma genérica — hoje chamado só com `0` em todo o repo, nunca exercitado com outro valor.
- `ModeManager` ([mp_mode_manager.h:15-16](../../src/game/mp/modes/mp_mode_manager.h)) já é um registro genérico de modos (`RegisterMode`/`SetActiveMode` por string id) — hoje só `TdmGameMode` está registrado, mas o mecanismo em si já suporta N modos sem mudança. **Isso significa que "outros modos" (FFA, CTF, ...) não é um problema de arquitetura hoje** — é um problema de implementar um segundo `IGameMode` quando/se for pedido. Não há necessidade de redesenhar nada nesse lado agora, especulativamente.
- O que **não** está pronto para N é o mapa: não existe `MapRegistry` equivalente, e o único dado "de mapa" que existe (`kVeblenskSpawnPoints`) é consumido de dentro do modo, não de uma fonte própria. É esse ponto que o design abaixo resolve.
- Mesmo padrão de trava de 1 valor também existe para `mode`: `server_config.h:81` exige literalmente `server.mode == "tdm"`. Fica registrado como débito a resolver **junto** de `server.map`, no mesmo formato de lista homologada — mas não é escopo deste documento redesenhar o lado de modos, só anotar que a trava existe e usa a mesma técnica de correção.

## Design proposto

A pergunta que guia esta seção não é "como automatizar a calibração de um mapa" — isso não tem como, cada mapa precisa de spawns, limites e bloqueios de passagem levantados manualmente, mapa por mapa, igual foi feito para Veblensk. A pergunta é **onde esse trabalho manual mora**, para que entrar com um mapa novo seja só "adicionar dados novos num registro", nunca "editar código genérico de novo e arriscar quebrar os mapas que já funcionam".

### Inversão de posse: o mapa possui os dados, o modo só consome

Hoje `TdmGameMode::GetSpawnRange` devolve índices dentro de `kVeblenskSpawnPoints` — ou seja, **o modo conhece a forma dos dados do mapa**. Isso é o inverso do que precisa ser: o modo (TDM, e qualquer modo futuro) não deveria saber nada sobre coordenadas, nomes de base ou quantidade de spawns de um mapa específico. Ele só deveria perguntar "me dá um spawn do time X no mapa ativo" e receber uma resposta — o mapa é quem sabe quantos spawns tem e onde.

Com essa inversão, `IGameMode::GetSpawnRange(player_id, &start_idx, &end_idx)` deixa de existir nessa forma; o modo passa a chamar algo como `MapRegistry::Active()->SpawnFor(team_id)`, e é o `MapDef` do mapa ativo que resolve a posição. Isso é o que garante que um mapa novo **nunca** exige tocar em `mp_mode_tdm.cpp` — só em dados do novo `MapDef`.

### `MapDef`: onde mora o trabalho manual de cada mapa

```cpp
struct SpawnPoint { float x, y, z, yaw; const char* name; };

// Um volume simples para fechar uma passagem/área da missão original que não
// faz parte da arena de TDM. Vários por mapa; a forma mais simples que resolver
// (AABB) evita reinventar colisão — o jogo já tem a própria para a geometria real.
struct BlockedVolume { float min[3], max[3]; const char* reason; };

struct MapDef {
    uint8_t id;                            // mesmo valor que discovery::Metadata.map e server.map
    const char* name;                       // rótulo no server browser / UI
    uint8_t native_level_index;             // valor a escrever em game_obj + 0x2020C

    float bounds_min[2], bounds_max[2];     // corredor jogável (x,z) — mesmo papel do atual [-145,-10]x[20,85]
    float abyss_y_min, abyss_y_max;         // faixa de Y válida; fora disso é "abyss_fall" (já existe, hoje fixo)

    std::span<const SpawnPoint> team_spawns[2]; // [0]=time A, [1]=time B — cada mapa com seu próprio tamanho
    std::span<const BlockedVolume> blocked;      // passagens/áreas fechadas manualmente para este mapa
};
```

`kVeblenskSpawnPoints` (renomeado para um nome neutro, ex. `kVeblenskSpawns`) continua existindo exatamente como hoje — só passa a ser referenciado de dentro de um `MapDef{id=1, ...}`, em vez de direto pelo modo. Nada no comportamento de Veblensk muda; só a dona do dado.

O segundo mapa (e qualquer mapa depois dele) ganha sua própria tabela de spawns, calibrada manualmente com o **Spawn Recorder** que já existe no jogo (`RecordSpawnPointOnJump`, `ToggleSpawnRecorderTeam` — [mp_match.h:57-67](../../src/game/mp/match/mp_match.h)), e sua própria lista de `BlockedVolume` para fechar partes da missão original que não fazem sentido na arena — esse levantamento (onde bloquear, que bounds vale, quais spawns) é sempre trabalho manual por mapa, a arquitetura só garante um lugar fixo para guardá-lo.

### `MapRegistry`: o mesmo padrão que `ModeManager` já usa

```cpp
class MapRegistry {
public:
    static MapRegistry& Get();
    void RegisterMap(const MapDef& map);   // uma chamada por mapa, em um único ponto de inicialização
    const MapDef* Find(uint8_t id) const;
    bool SetActiveMap(uint8_t id);
    const MapDef* ActiveMap() const;
};
```

Mesmo espírito de `ModeManager::RegisterMode`/`SetActiveMode` ([mp_mode_manager.h:15-16](../../src/game/mp/modes/mp_mode_manager.h)), que já existe e já funciona para modos. Adicionar um mapa passa a ser: escrever um novo `MapDef` com seus dados calibrados e chamar `RegisterMap` — sem tocar em `mp_match.cpp`, `mp_mode_tdm.cpp` nem nos gates de rede, que passam a ler sempre o mapa ativo do registro.

### Destravar os gates em 1 valor

- `ObserveWorld()` e `tdm_client_runtime` passam a checar `nível carregado == MapDef::native_level_index` do mapa ativo da sessão, não um literal `0`.
- `server_config.h` passa a aceitar qualquer `map` presente numa lista de mapas homologados (não "qualquer número"), continuando a rejeitar valores desconhecidos — mesma postura defensiva atual, só com a lista maior que `{1}`.
- `discovery.cpp::Valid()` idem: aceitar o conjunto homologado, não só `1`.

### Rede: anunciar e negociar o mapa ativo

- `DirectMapLaunchTick` passa a escrever `MapDef::native_level_index` do mapa decidido pelo host, em vez do literal `0`.
- O host decide o mapa (ou o próximo da rotação) e propaga via o mesmo canal que `mission_id` já usa — reaproveitar `room.state.mission_id` (ou um campo irmão dedicado, já que o comentário atual `// 0 is Veblensk` sugere que esse campo foi desenhado exatamente para isso) em vez de inventar um canal novo.
- Guest que não reconhece o `map_id` recebido recusa e mostra erro, no mesmo espírito do versionamento de protocolo que já existe para coop/PvP/TDM (`ReadyModeTag`, [coop_protocol.h:77-84](../../src/net/coop_protocol.h)) — nunca tentar carregar um mapa desconhecido silenciosamente.
- `discovery::Metadata.map` e `server.map` no config do dedicado passam a refletir o mapa da partida em andamento (ou o primeiro da rotação, antes de começar).

### UI

- Trocar os textos fixos "Veblensk" (`tdm_menu.cpp:258`, `multiplayer.cpp:2142`, `multiplayer.cpp:2173`) por `MapDef::name` do mapa ativo.
- Adicionar uma lista de mapas homologados com nome real no lugar do fallback genérico `"Map %u"`/`"City"`.
- Tela de host: se houver mais de um `MapDef`, um seletor (mapa fixo da sala, ou "seguir rotação") — ver abaixo.

## Rotação de mapas

Com `MapDef` existindo para 2+ mapas, a rotação é a parte mais simples deste plano:

1. **Lista ordenada de mapas da sessão**, decidida pelo host (ou pelo arquivo de configuração do servidor dedicado): `[map_id, map_id, ...]`. Sequencial por padrão; aleatório sem repetição imediata fica para depois, como variação do mesmo mecanismo — produto decide se vale.
2. **Avanço no fim de partida.** O ponto certo é onde o fim de partida já reinicia estado hoje: `Reset()`/`RequestHostResetMatch()`/`RequestRematch()` ([mp_match.h:48-54](../../src/game/mp/match/mp_match.h)). Ao final (vitória por tempo ou por eliminações), o host avança o índice da rotação antes de montar a próxima partida, em vez de recarregar o mesmo mapa.
3. **Handshake de troca de mapa.** Reaproveita o mecanismo de "mission named" que já existe para troca de nível em coop ([mp_adapter.cpp:165-177](../../src/game/mp/world/mp_adapter.cpp) `RequestDirectMapLaunch`): host anuncia o próximo `map_id`, ambos os lados recarregam o nível nativo, e só então a nova partida começa — mesma barreira de `LevelLoaded()` que já sincroniza host/guest numa troca de nível hoje.
4. **Anúncio durante a espera.** O beacon de LAN discovery e o server browser devem mostrar o mapa **atual** da partida em andamento (não um valor fixo da sala), para quem está escolhendo servidor saber o que vai encontrar.
5. **Admin/F8.** Expor no Admin (quando existir o menu dedicado) a lista de rotação e, opcionalmente, "trocar mapa agora" — mesmo princípio do Reset manual já confirmado no plano de execução (edição vale a partir da próxima partida, sem interromper a atual).

## Fases propostas

### Fase A — Decisão de produto e spike de viabilidade (bloqueante)

- Decidir com o usuário qual missão é a candidata a segundo mapa (tabela acima).
- Spike de RE: confirmar que a missão escolhida carrega, que os objetivos/triggers de campanha podem ser suprimidos como foi feito para Veblensk, e que os hooks de combate/animação existentes funcionam lá sem mudanças grandes.
- Gate: nível carrega em host+guest fora da campanha, sem travar o jogo, com os hooks TDM observando corretamente. Sem isso, nada abaixo vale a pena.

### Fase B — `MapRegistry`/`MapDef` e migração do mapa 1

- Introduzir `MapDef`/`MapRegistry` e migrar `kVeblenskSpawnPoints`/bounds para `MapDef{id=1}`, sem mudar nenhum comportamento observável de Veblensk.
- Trocar `TdmGameMode::GetSpawnRange` por uma consulta ao mapa ativo (`MapRegistry::ActiveMap()->team_spawns[...]`), removendo a posse de dados de mapa do modo.
- Gate desta fase, isolado do segundo mapa: TDM em Veblensk continua jogável e idêntico ao de hoje, só reorganizado por dentro. Esse é o ponto certo para confirmar que a refatoração não quebrou nada, antes de somar a complexidade de um mapa novo.

### Fase B.1 — Dados do segundo mapa

- Calibrar spawns do segundo mapa com o Spawn Recorder existente e levantar os `BlockedVolume` necessários para fechar partes da missão que não são arena de TDM.
- Registrar `MapDef{id=2, ...}` no `MapRegistry`.
- Gate: os dois mapas carregam localmente (host sozinho), cada um com seus próprios spawns válidos e sem acesso às áreas bloqueadas.

### Fase C — Rede, config e server browser

- Negociação de `map_id` entre host/guest, com recusa explícita em divergência.
- `server_config.h`/`discovery.cpp` aceitando a lista homologada.
- Server browser e textos de UI dinâmicos por `MapDef::name`.
- Gate: dois clientes reais entram numa sala anunciando o mapa certo; cliente com mapa desconhecido recebe erro claro, não trava.

### Fase D — Rotação automática

- Lista de rotação configurável (host e/ou `server.toml` do dedicado).
- Avanço automático no fim de partida reaproveitando `Reset()`/`RequestDirectMapLaunch`.
- Gate: duas partidas seguidas trocam de mapa sem intervenção manual, placar/estado zerados, nenhum jogador preso na troca.

## O que a arquitetura garante, e o que continua manual por mapa

Resumo direto da pergunta que gerou esta revisão: **sim, com `MapDef`/`MapRegistry` (fase B), adicionar o terceiro, quarto, N-ésimo mapa passa a ser só escrever dados novos e chamar `RegisterMap` — nunca editar `mp_match.cpp`, `mp_mode_tdm.cpp` ou os gates de rede de novo.** O que a arquitetura garante:

- Um lugar fixo por mapa para spawns, bounds e volumes bloqueados — nunca espalhado em `constexpr` soltos pelo código de modo/combate.
- O modo (TDM hoje, qualquer outro depois) nunca precisa saber a forma dos dados de nenhum mapa específico.
- Os gates de rede/config (`server_config.h`, `discovery.cpp`, protocolo) leem o mapa ativo de uma lista homologada, não um literal — então homologar um mapa novo é adicionar uma entrada, não reescrever a validação.

O que continua — e sempre vai continuar — manual, mapa por mapa, porque é trabalho de nível, não de software:

- Calibrar as coordenadas de spawn de cada time com o Spawn Recorder.
- Levantar e testar os `BlockedVolume` que fecham passagens/áreas da missão original fora da arena.
- A engenharia reversa da missão em si (Fase A) — confirmar que aquela missão específica roda sob os hooks de combate/animação do TDM.

Ou seja: o **dado** de cada mapa é sempre manual; o **código** que lê esse dado deixa de mudar a cada mapa novo depois da Fase B.

## Débitos técnicos observados (revisão pós-mapa 2)

Revisão feita após o primeiro incremento da Fase C (negociação host/guest do mapa 2) já mesclado. Nenhum dos dois pontos bloqueia o estado atual; registrados para não se perderem antes da Fase C/D avançarem.

### Duas fontes de verdade para id/nível nativo/nome do mapa

- `MapRegistry::Init()` ([mp_map_registry.cpp:41-61](../../src/game/mp/map/mp_map_registry.cpp)) registra `id`, `name` e `native_level_index` de cada `MapDef` (hoje Veblensk `{1,0,"Veblensk City Street"}` e cemitério `{2,5,"Naszran Cemetery"}`).
- `net::tdm::kMaps[]` ([map_catalog.h:6](../../src/net/tdm/map_catalog.h)) repete os mesmos três campos numa tabela independente, usada por `discovery.cpp::Valid()` e pela negociação de mapa em `mp_adapter.cpp` (`FindNativeMap`/`FindMap`).
- Motivo da duplicação: `src/net/` não depende de `src/game/`, então a camada de rede não pode enxergar `MapDef` diretamente (que carrega spans de spawn, bounds etc. — dados que `net/` não precisa). A separação em si é uma decisão de camada razoável.
- Risco: ao registrar um mapa novo no `MapRegistry` e esquecer de espelhar a entrada em `kMaps[]` (ou vice-versa), o sintoma é sutil — o host pode anunciar um `map_id` que a descoberta local aceita mas que o catálogo de rede não resolve, ou um guest recusa uma sessão cujo `MapDef` já existe no registro.
- Mitigação já existente: `tests/test_tdm_discovery.cpp` exercita ids desconhecidos contra `discovery::Valid()`, mas não compara as duas tabelas entre si.
- Sugestão para quando aparecer um mapa 3: um teste que itere `MapRegistry` e `net::tdm::kMaps[]` e falhe se as duas listas de `(id, native_level_index, name)` divergirem, ou gerar uma das tabelas a partir da outra.

### Bounds do cemitério ainda são só o envelope dos spawns gravados

- Para Veblensk, `MapDef::bounds_min/max` espelham o corredor `[-145,-10]x[20,85]` que `ValidateVeblenskSpawnPhysics` ([mp_match_pure.h:280](../../src/game/mp/match/mp_match_pure.h)) já valida há tempo — testado e com a geometria da missão 1 conhecida.
- Para o cemitério, o comentário em `mp_map_registry.cpp:48-49` já é explícito: os bounds são só a caixa que envolve os pontos de spawn gravados pelo Spawn Recorder, "com uma pequena margem" — não o limite real pretendido para a arena, e nenhum `BlockedVolume` foi levantado ainda para fechar passagens/áreas da missão do cemitério que não fazem parte do TDM.
- Isso já está coberto pelo backlog da Fase B.1 ("levantar os `BlockedVolume` necessários") e pela nota existente na seção "Estado da implementação": **"Ainda não encerram os gates: limites/passagens da arena..."** — este item só deixa explícito que, tecnicamente, o campo `bounds_*` do mapa 2 hoje não carrega a mesma garantia que carrega para Veblensk, então não deve ser tratado como "já homologado" em código que vier a consultá-lo (ex. uma futura validação de física por mapa, hoje inexistente).
- Pré-requisito antes de abrir o mapa 2 para jogadores reais (fora de `BLACK_TDM_TEST_LEVEL=5`): o levantamento de campo citado acima, não uma mudança de código.

## Perguntas residuais ao usuário

- Qual das sete missões é a candidata ao segundo mapa? Recomenda-se escolher a que tiver menos objetivos/triggers de script e geometria mais compacta, para minimizar o risco da Fase A — isso exige olhar os registros de RE de cada missão antes de decidir, não é uma escolha só de tema.
- Rotação sequencial fixa é suficiente para a primeira versão, ou já é necessário suporte a aleatória/votação?
- A rotação deve ser igual nos dois caminhos de rede (host/guest e servidor dedicado) desde o início, ou o dedicado pode ficar com um único mapa fixo por mais tempo (ele já está marcado como experimental em [docs/ARQUITETURA-MULTIPLAYER.md](../ARQUITETURA-MULTIPLAYER.md))?
