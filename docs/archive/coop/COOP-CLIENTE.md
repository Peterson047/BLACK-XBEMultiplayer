# Co-op: o convidado é um cliente

Branch `coop-guest-client`, a partir de `coop-zcode` (`cc734e7`). Data: 2026-10-23.

## A decisão

Até aqui o co-op foi "duas cópias sincronizadas": cada processo roda a fase
inteira, o convidado segura o que o host decide e reproduz os eventos do host
pelas rotinas nativas. A lista de divergências não fecha. Medido em 23/10 com
`BLACK_COOP_PROBE_WORLD` + `tools/coop_world_diff.py`:

- os itens que os soldados derrubam (tipo 7, classe `0028C640`) caem em
  lugares diferentes em cada lado (26 de 26 em 90 s);
- um objeto tipo 3 que vira corpo de física (`+0xB4`) é simulado por cada
  lado, e o tick dele (`sub_001E4050`) o remove sozinho, sem dano: numa rodada
  o host perdeu 2 objetos com chave e ganhou 18 pedaços que o convidado nunca viu;
- a física tem 110 lugares e, cheia, descarta o corpo mais longe da câmera
  (`sub_000DC2A0`): depende da câmera de cada lado.

O modelo novo é o de um servidor de CS: **um mundo só, o do host.** O convidado
mostra esse mundo e manda o que o jogador dele fez.

## A base é refeita, não adaptada

O mecanismo do modelo antigo é *o convidado simula, e a gente segura e
reproduz*. Ele não é a base do modelo novo. Em particular:

| Modelo antigo | Modelo novo |
|---|---|
| O convidado roda o laço do mundo e cada rotina que diverge é segurada (dano, queda, spawn, sinal, objeto) | O convidado **não simula o mundo**. O laço é desligado por padrão e só o que está na lista roda |
| A verdade chega como sequência de eventos reproduzidos, que exigem o mesmo estado antes (vida anterior, identidade do estágio, partes que mudam de índice) | **Estado é a verdade, evento é apresentação.** O host manda o estado das entidades; um evento só serve para tocar efeito e som, e um evento perdido não quebra nada |
| Identidade = mesmo endereço / mesma chave nos dois processos, com busca quando não bate | **Id de rede dado pelo host** e um mapa id → objeto local. O convidado não precisa alocar no mesmo lugar |
| O script e os spawns do convidado rodam e são segurados | O script não roda no convidado. Atores e objetos existem lá porque o host mandou |
| Testes: pareamento de eventos (`assert_coop_log.py`) | Teste: o diff de mundo (zero diferenças) e, no fim, entrar no meio da partida |

O que se aproveita do código atual é o que é independente do modelo: rede e
sessão, o corpo e a apresentação do parceiro, a entrada, os offsets e os
achados de engenharia reversa. O resto (as retenções e reproduções em
`coop_world.cpp`) é referência, não base.

## O que o motor oferece para isso

O laço do mundo, `sub_001F1080`, em ordem:

```
world+0x354 vtable+0, sub_001B3420, sub_001F6280, sub_0017A690
protagonista: world+0x30 vtable+0
sub_001CCBB0 (atores), sub_001BE710, sub_001E28C0
para cada objeto (tipo != 1, 2): vtable+0x00            ; tick
sub_001D0500, sub_000E0AA0 (física)                      ; passo
para cada objeto: vtable+0x10                            ; corpo -> objeto
sub_001E7FF0 (gatilhos do script)
sub_001780B0, sub_002069F0, sub_000D0450, sub_001EAF40, sub_0012C3A0, sub_0015FEA0
```

Cada chamada é simulação (desliga no convidado), apresentação (roda) ou
mistura (precisa ser separada). Classificar essa lista é o primeiro trabalho.

- **A física segue a matriz do objeto:** no início do passo, `sub_000E0AA0`
  copia `obj+0x70..+0xAC` para o corpo (`sub_0001FB30`). Escrever a matriz do
  host e não simular é suficiente para um objeto do convidado ficar onde o host
  o tem.
- **O que se move cabe em 110 lugares** da física (`mgr+0x22B0` ocupado,
  registro de 0x50 bytes, corpo em `+0x34`), mais um segundo vetor em
  `mgr+0x2960` (não identificado). Portas, caixas soltas, itens e pedaços
  entram aí, qualquer que seja a classe.
- **Banda:** ~32 bytes por entidade em movimento; o pior caso, 110 corpos, são
  3 pacotes de 1200 bytes por envio, e só o que mudou é enviado.

## O que o convidado faz sozinho

- o próprio jogador (entrada, câmera, animação, previsão do movimento);
- a apresentação: desenho, animação das entidades que o host manda, som,
  partículas, e o efeito previsto do próprio tiro.

Toda ação do convidado (tiro, granada, coleta, uso) é um pedido. O host a
executa pelas rotinas nativas com o corpo do parceiro como autor.

## Fase 1 — o laço do mundo, chamada por chamada (23/10)

O código fica em `src/game/coop_client.{h,cpp}`. O escopo `client::WorldUpdate`
envolve `sub_001F1080` no convidado. `BLACK_COOP_GUEST_SIM=1` devolve a
simulação (para comparar), e `BLACK_COOP_CLIENT_KEEP=nome,...` mantém chamadas
específicas (para bissectar).

| Chamada | Registradores / pilha | O quê | No convidado |
|---|---|---|---|
| `sub_001EDBC0` ×2 | ESI | antes da pausa; não identificada (câmera/viewport?) | roda |
| `sub_001B8D50` | ESI = `[0x2D45D0]`, `ret 4` | objetos do script em estado 3 (`vtable+0x4C` contra o protagonista) | **cortada** (`script_state`) |
| `sub_001BF030` | ESI = `[0x2D19C0]` | interpolação do ambiente pelo tempo | roda |
| `[world+0x354]->vtable+0` | ECX | não identificada | roda |
| `sub_001B3420` | EBX = `[0x2D1988]` (tabela da IA), `ret` | atualização global da IA | **cortada** (`ai`) |
| `sub_001F6280` | EAX = `[0x2D19B0]` | 8 registros de 0x590 com tick; não identificada | roda |
| `sub_0017A690` | EAX = `[0x2D12C8]` | contadores | roda |
| `world+0x30 vtable+0` | ESI, `ret 4` | o protagonista | roda |
| `sub_001CCBB0` | ESI = `[0x2D1980]`, `ret 4` | o tick dos atores (`vtable+0x44`) | **cortada** (`actors`); só o corpo do parceiro é tickado |
| `sub_001BE710` | EAX = `[0x2D12D4]` | 2 grupos de registros de 0x60 com tick; não identificada | roda |
| `sub_001E28C0` | pilha, `ret 4` | voo das balas (36) e dos projéteis (16): raio, impacto, dano | **cortada** (`bullets`) |
| laço `vtable+0x00` dos objetos | ECX = objeto, `ret 4` | o tick de cada objeto | **cortado**: a vtable do objeto aponta para uma cópia com `+0x00` vazio durante a atualização |
| `sub_001D0500` | EAX = `[0x2D0D7C]`, `ret 4` | 10 registros, `sub_001CB0C0`; não identificada | roda |
| `sub_000E0AA0` | pilha = `[0x2D45F4]`, `ret 4` | o passo da física | **roda**: o controlador do protagonista vive nela |
| laço `vtable+0x10` dos objetos | ECX, `ret 4` | corpo → objeto | **cortado** (a mesma cópia, `+0x10` vazio) |
| `sub_001E7FF0` | ESI = `[0x2D45D0]`, `ret 8` | gatilhos, temporizadores e objetos do script | **cortada** (`script`) |
| `sub_001780B0` | EAX = `[0x2D1990]` | efeitos (partículas, marcas) | roda |
| `sub_002069F0` | ESI = `[0x2D19B8]` | sequência (câmera de evento); dormente sem script | roda |
| `sub_000D0450` | ESI = `world+0x4960` | fila de tarefas adiadas; não identificada | roda |
| `sub_001EAF40` | EAX = `[0x2D0D64]`, `ret` | coletas perto do protagonista | **cortada** (`pickups`) |
| `sub_0012C3A0` | pilha | lista de ouvintes (`vtable+4`) | roda |
| `FUN_0015FEA0` | EAX = `[0x2D67F4]` | fade da tela | roda |

O corte dos laços de objetos não depende da classe: vale para qualquer fase.
A cópia é a vtable inteira (64 palavras) com `+0x00` e `+0x10` apontando para
`sub_001B7720`, o método vazio do próprio motor (`ret 4`). A troca vale só
durante a atualização e é desfeita no fim.

**A física continua rodando, e isso não move o mundo.** Medido: com o passo
cortado, o protagonista do convidado posto em y=0,3 fica no ar; com o passo
rodando, ele cai até o chão (y=-3,58). Os corpos do mundo não escapam: o passo
começa copiando a matriz de cada objeto para o corpo, e a volta (`+0x10`) está
vazia. Um corpo que o passo move é recolocado no passo seguinte.

No convidado, `World::ApplyEvent` não reproduz mais dano, ativação, spawn,
destruição nem sinal. Esses eventos são contados e descartados
(`replays_dropped`). As retenções antigas de `coop_world.cpp` continuam
compiladas, mas no convidado congelado quase nada chega a elas.

### Medido

`HOST_ENV="BLACK_COOP_WARP=-70,0.3,25 BLACK_COOP_LOOK_AT=enemy BLACK_COOP_TEST_TRIGGER=1 BLACK_COOP_PROBE_WORLD=900" GUEST_ENV="BLACK_COOP_WARP=-60,0.3,30 BLACK_COOP_TEST_STICK=0,1 BLACK_COOP_PROBE_WORLD=900" tools/coop_run.sh 120 <porta>`

- 120 s e 180 s sem erro no convidado. Por atualização: 325 objetos congelados
  e 6 chamadas puladas. Na tela de falha (o host morre no combate do harness),
  só a primeira chamada roda, como no jogo.
- O convidado anda com o stick: de (-60; 30) até (-76,8; 53,3), onde a
  parede o para.
- `tools/coop_world_diff.py`: **zero diferença** nos objetos que existem dos
  dois lados. Só aparecem os que o host criou: 6 no primeiro despejo e 26 no
  último (itens derrubados e pedaços). Nenhum objeto com chave mudou no
  convidado.

### O que a fase 1 deixou para a fase 2

- **O corpo do parceiro não nasce no convidado** (`body what=create
  reason=no_soldier`). Ele copia o rig de um soldado já animado, e no convidado
  nenhum soldado tickou. É o mesmo problema dos soldados do host: mostrar um
  ator com animação e sem IA.
- **A porta do início que abre com tiro** (teste jogado de 23/10) é um objeto
  tipo 3 com chave `669C4800/90CD810C`, em (-5,67; 0,67; 61,71) e com vida 10.
  O tiro de escopeta zera a vida dela (7 balins de 1,52), e aí ela abre. No
  convidado congelado ela não abre, porque a `Destruction` é descartada. É o
  primeiro caso da fase 3 (destrutível como estado).
- **Atores:** sem o script, o convidado só tem os atores do início da fase, e
  o pareamento do snapshot antigo não acha nada (`missing=4`). A escrita do
  transform do host também ficava no tick do ator (`AfterActorTick`), que não
  roda mais.
- O stick sintético com `BLACK_COOP_TEST_STICK_DELAY` não moveu nem o host
  nesta medição; sem atraso, ele move. Ainda não investigado.
- Mandar tecla pelo xdotool para a janela no Xvfb não moveu o jogador nem
  com a simulação ligada (o SDL não recebeu a tecla).

## Fase 2 — o parceiro e os soldados do host no convidado (23/10)

### O corpo do parceiro: o molde do host

Os dados de nível carregam nos mesmos endereços nos dois processos (medido:
animset `0x816039B8` e unit `0x8169DAA0` iguais no host e no convidado). O
host publica o molde do seu próprio corpo do parceiro uma vez por rodada
(`EventType::BodyTemplate = 18`): animset, unit, slot dos controladores de
animação e máscara de malhas. O molde vai junto com as palavras que o
convidado confere antes de usar: a tabela de clips do animset e o recurso da
unit. No convidado-cliente, `Body::FindSoldier` usa o molde do host antes de
qualquer soldado local. O molde sai do corpo do host, e não do primeiro
soldado da lista: um soldado da lista tinha máscara zero, e um corpo feito
dele seria desenhado vazio.

### Os soldados: entidades do host (`src/game/coop_actors.{h,cpp}`)

- **Identidade:** a chave e a geração do host.
- **Criação:** o `ScriptSpawn` do host entra numa fila. No topo da
  atualização do mundo, o convidado chama o mesmo spawner nativo
  (`0x001B3030` por ponto, `0x001B3130` por grupo, `0x001EB150` por molde)
  no mesmo objeto do script, conferindo a impressão que o host leu. O soldado
  que nasce recebe a geração do host. Uma criação sem lugar no pool espera,
  mantendo a ordem do host.
- **Estado:** o snapshot do host escreve posição e direção pelas rotinas do
  motor (`World::WriteActorState`), a partir do frame seguinte ao nascimento.
- **Dano e morte:** o `ActorDamaged` do host é mostrado no convidado pela
  rotina nativa (`World::PlayHostDamage`, que usa o `ReplayDamage`), com a
  vida de antes e a direção do golpe: a reação e a morte são as do motor.
- **Cadáveres:** um ator morrendo ou morto (estados 4 e 2) é do motor. O
  convidado tica esses atores (em `coop_client.cpp`, além do corpo do
  parceiro), e o tick nativo faz a queda e a reciclagem. Um soldado **vivo**
  que some do snapshot por 60 frames é liberado por fora (`0x001DA1A0`).
- **Animação dos vivos, sem tick e sem IA:** a cauda do tick
  (`kStateSwitch` → `kAnimChoice` → `kAnimTick`) com o controlador de
  animação do próprio soldado, posto no slot dele durante as chamadas. A
  velocidade é estimada das posições do host. `BLACK_COOP_ACTORS_ANIMATE=0`
  desliga.
- **O cérebro:** `controller+0x280 = -1`. Pela engenharia reversa
  (`docs/COOP-RE.md`, seção 1), esse campo é o índice do alvo atual; com −1,
  o soldado não tem alvo.

### Erros achados no caminho

- **Registradores:** a escrita de estado no topo da atualização deixava
  `ctx.eax` no scratch, e a atualização do mundo começava lendo
  `world+0x5AE0` de lá. `actors::Frame` agora guarda e devolve o contexto
  inteiro.
- **Ordem dos argumentos da liberação:** `0x001DA1A0` lê o gerenciador em
  `[esp+4]` e o ator em `[esp+8]` (`mov ebp, [esp+0x10]` depois de dois
  `push`). O `Body` chama na ordem trocada nos caminhos de falha dele, que
  quase nunca rodam; ainda não foi corrigido.
- **Endereço reaproveitado:** o motor recicla um cadáver e dá o mesmo
  endereço ao próximo soldado. Um boneco é o endereço mais a identidade, e
  deixa de ser aquele boneco quando a identidade muda.
- **Liberar cadáver por fora derruba o jogo:** a morte desliga o objeto de
  render, e a liberação lia ponteiros nulos.

### Medido

`HOST_ENV="BLACK_COOP_WARP=-70,0.3,25 BLACK_COOP_LOOK_AT=enemy BLACK_COOP_TEST_TRIGGER=1" tools/coop_run.sh 150 <porta>`

- Duas rodadas de 150 s, sem crash: criações 26 = 26 e 26 = 26; mortes
  16 = 16 e 15 = 15; no fim, todos os soldados do host pareados no convidado
  (`missing=0`).
- Os bonecos trocam de clip: de pé (`SH_AR_S_001`), movendo
  (`SH_AR_S_MOV`), atirando (`SH_AR_S_103`).
- Imagens (`tools/coop_shot.sh` num Xvfb): o convidado vê o host como
  soldado, com a tag, e vê os soldados do host em poses nativas.
- `tools/dev_check.sh`: passou por inteiro, inclusive o portão de duas
  instâncias.

### O que ainda falta nos atores

- Os efeitos do combate (fumaça, estilhaços, sangue, marcas) não cruzam a
  rede: o convidado vê os soldados atirando, mas não os impactos.
- A animação de andar é a escolha do anim set pela velocidade, sem o vetor
  de blend da locomoção (que só a IA preenche): falta conferir de perto se o
  passo fica natural.
- Os tiros dos soldados no convidado são só a pose: o som, o clarão e o
  rastro dos tiros dos soldados do host ainda não aparecem.
- A ativação de atores fora do script (`ActorActivated` sem `ScriptSpawn`)
  não é tratada: em Veblensk toda criação veio do script.

## Fase 3 — as ações do convidado e as consequências no mundo (23/10)

O teste jogado mostrou o caso que junta tudo: na porta do início, só o host
pegava a escopeta e derrubava a porta, e o convidado ficava preso.

### O que abre a porta

A porta é um objeto tipo 3 com vida 10 (`669C4800/90CD810C`), e o estágio
dela só aceita dano de escopeta (os bits `0x400/0x800/0x1000` do impacto
conferem a classe da arma). Zerar a vida **não** abre a porta, nem no host
(medido com o fixture). Quem abre é o impacto (`sub_001E8F20`): depois do
dano, se a vida **antes** do tiro já estava abaixo do limiar do estágio
(`vida <= (1 - estágio+0x30) × estágio+0x28`; o da porta é 0), ele solta o
objeto para a física (`sub_001DDF50`) e empurra (`sub_000DCF80`: EAX = o
corpo, ECX = a direção, `[esp+4]` = o ponto, XMM0 = a força). A força é a
do tiro, e o dano é força × 0,04 (`[0x289B14]`): a escopeta dá 38 → 1,52.
Então a porta cai num tiro que chega com a vida já em zero.

### Movimento dos objetos (`src/game/coop_objects.{h,cpp}`)

- **Host:** a cada 3 frames, cada objeto com chave (tipos 3, 4 e 7) cuja
  matriz mudou desde a última palavra manda `ObjectMotion` (evento 19, até
  24 por vez).
- **Convidado:** solta o mesmo objeto para a física, uma vez, se o do host
  tem corpo e o dele não tem. A cada frame, escreve a matriz do host pelo
  "set matrix" do motor (`sub_001CE6C0`: EAX = o objeto, ECX = 16 floats),
  que também atualiza a esfera e a lista de render. O passo da física
  começa copiando a matriz para o corpo, então a colisão segue a porta.
- **Medido:** a pose da porta derrubada é idêntica nos dois despejos. O
  convidado parado na porta fechada (z = 61,3) passa assim que o host a
  derruba (z = 70,4).

### Tiro do convidado

- **As balas voam no convidado:** o voo e o impacto são apresentação dele;
  nenhum soldado tica no convidado, então as balas em voo são as dele.
  Corte removido de `coop_client.cpp`.
- **As consequências são pedidos:** em ator vira `HitIntent`; em objeto
  vira `ObjectHitIntent`. O impacto num objeto de vida já zerada não chega
  à rotina de vida, mas é ele que derruba: o convidado intercepta o impacto
  (`sub_001E8F20`) e manda um pedido marcado "só impacto"
  (`activation.arg9 = 1`).
- **No host:** o pedido de tipo 3 passa pela rotina de vida (a menos que
  seja "só impacto") e depois pela parte do impacto que solta e empurra, na
  direção do olho do convidado para o objeto.
- **A `Destruction` do host volta a ser mostrada no convidado** pela rotina
  nativa (sai da lista de descartes).
- **Identidade dentro da atualização congelada:** `client::OriginalVtable`
  devolve a vtable da classe. O carimbo dos pedidos (`StampObject`, coleta)
  lia a cópia, e o host recusava o pedido por "item".

### Coleta (`src/game/coop_pickups.{h,cpp}`)

- **O que pegar quer dizer no motor:** `sub_001BED90` (ESI = o item,
  ECX = `[0x2D0D64]`, `[esp+4]` = som, `ret 4`) marca o item como pego
  (`obj+0x154`) e libera o lugar dele. Quem dá a arma, a munição ou a vida
  é quem chama.
- **Host:** cada item que o motor consome vira `PickupTaken` (evento 20), e
  o convidado consome o mesmo item, sem som.
- **Convidado:** a coleta volta a rodar nele (corte removido): ele pega
  como previsão e manda `PickupIntent` (evento 21, comando). O host confere
  a identidade, se o item ainda está lá e se o parceiro está a até 4 m;
  então consome no mundo dele, e a palavra volta.
- **Limite:** se o host recusar (o item já tinha sido pego no host), o
  convidado fica com o que pegou. Para o deathmatch, a coleta precisa virar
  concessão com desfazer.
- **Medido:** o convidado pegou as duas peças junto da porta, e o host
  concedeu. O host pegou, e o convidado aplicou.

### O caso completo, só com o convidado jogando

`GUEST_ENV="BLACK_COOP_LOOK_AT_POINT=-5.67,0.67,61.71 BLACK_COOP_TEST_STICK=0,1 BLACK_COOP_TEST_USE=1 BLACK_COOP_TEST_TRIGGER=1" tools/coop_run.sh 60 <porta>`

O convidado anda até a porta, pega a escopeta (concedida) e atira. Os 7
balins são aplicados no host até a vida zerar, os impactos seguintes ("só
impacto") derrubam a porta com força 38, e a pose final é a mesma nos dois
lados.

### Ferramentas novas

| Variável | O que faz |
|---|---|
| `BLACK_COOP_TEST_USE=1` | aperta "usar" (analog 2) em pulsos, sem teclado |
| `BLACK_COOP_LOOK_AT_POINT=x,y,z` | a câmera olha para um ponto do nível |
| `BLACK_COOP_TEST_BREAK_OBJECT=a,b` | no frame 600, o host dá a um objeto tipo 3 o tiro de uma escopeta e solta/empurra como o impacto |

### Regressão

`dev_check` inteiro passou. Combate de 150 s com os dois atirando: sem
crash, criações 32 = 32, 34 tiros do convidado em soldados aplicados no
host, todos os soldados pareados no fim.

### O que fica

- Os objetos sem chave (pedaços do pool, itens derrubados pelos soldados) não
  têm movimento nem coleta compartilhados ainda.
- Objetos tipo 4 (várias partes) ainda não repetem a parte do impacto que
  solta e empurra (`sub_001E5710`).
- A granada do convidado não vira pedido.
- O convidado escreve, a cada frame, a matriz de todo objeto de que o host
  já falou, sem interpolar entre palavras de 10 Hz.

## Decisão em aberto: quem é dono da posição do convidado

Hoje o convidado é dono da posição e o host valida (decidido em 22/10, para o
co-op). Num deathmatch isso deixa o cliente mentir a posição. O modelo do CS é
o host autoritativo com previsão no cliente e correção. Não precisa ser
decidido antes das fases 1 a 4, mas precisa antes da 5.

## Fases

| # | O quê | Pronto quando |
|---|---|---|
| 0 | Portão: `BLACK_COOP_PROBE_WORLD=<frames>` e `tools/coop_world_diff.py` | existe |
| 1 | Classificar o laço do mundo e desligar a simulação no convidado; ele só desenha o estado congelado da fase e o próprio jogador anda | o convidado roda minutos sem simular nada, sem crash |
| 2 | Entidades do host: id de rede, criação, remoção e estado (atores, objetos, corpos de física, itens) num snapshot só, com delta e interpolação | zero diferenças no diff depois de 3 min de combate |
| 3 | Destrutíveis como estado (vida/estágio/partes), com o efeito da quebra tocado pela transição local | uma quebra perdida na rede se corrige no snapshot seguinte |
| 4 | Pedidos do convidado: tiro, granada, coleta, uso | cada ação do convidado acontece no mundo do host |
| 5 | Jogador contra jogador e autoridade da posição | base do deathmatch |
| 6 | Entrar no meio: quem conecta recebe o mundo inteiro | um convidado atrasado vê o mesmo mundo |

## Riscos

- Ticks que misturam simulação e apresentação (um objeto que anima e soa no
  mesmo tick) precisam ser separados; a fase 1 é onde isso aparece.
- Os efeitos de uma quebra (pedaços, poeira) saem da transição nativa; aplicar
  o estado do host pode exigir chamar essa transição só pela parte visual.
- O convidado vê o mundo com o atraso da rede mais a interpolação.
- O segundo vetor da física e os cadáveres ainda não foram identificados.
