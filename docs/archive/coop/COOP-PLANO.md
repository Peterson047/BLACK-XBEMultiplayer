# Co-op: decisões, estado e o que falta

**Comece por aqui** se você é um agente retomando o co-op. Este documento diz
o que foi decidido, por quê, o que está pronto (e como foi medido) e o que
falta. Os detalhes de motor estão em [achados](COOP-FINDINGS.md) e em
`.agents/teamwork/coop/LAYOUT.md`; a spec original em [COOP.md](COOP.md).

Última atualização: 2026-10-22, branch `coop-zcode`, commit `bdf241b`.
Estado: **MVP jogável da fase 1** — ver §3.

**Validação de 23/10/2026:** as divergências de destrutíveis da sessão jogada
foram reproduzidas e corrigidas, incluindo transições sem mudança de HP e
partes que mudam de índice. A regressão e o reinício passaram com 45/45
eventos de objetos, sem divergência. Veja o [relatório e os limites da
validação](COOP-VALIDACAO-2026-10-23.md) e o [estado da arma e dos
efeitos](COOP-PROXIMO-ARMA.md). Isso não substitui a partida humana completa
da fase 3 abaixo.

## 1. Decisões

### D1 — O movimento do parceiro é do convidado; o host valida

*Decidida pelo usuário em 2026-10-22.*

O convidado move o próprio protagonista nativo (colisão, escada, agachar) e
reporta os pés a 30 Hz. O host **não** integra o stick do convidado: ele
valida o que chega (`CheckGuestStep`, `src/game/coop_world_pure.h`) e
posiciona o pawn ali. O host é a autoridade de **dano aos inimigos, IA,
mortes, ativação de atores e missão**.

Por quê: integrar o stick no host dava uma trajetória diferente da que o
convidado anda de verdade, e a IA do host atiraria num fantasma. Corrigir o
convidado a partir do host daria rubber-band. **Não reintroduza** a
integração do stick em `World::UpdatePartnerPose`.

### D2 — Só tiro de soldado acerta o pawn

O hook de `sub_001CDDE0` (callback do broadphase) deixa passar pelo corpo do
parceiro todo raio que não seja de um soldado (`ray+0x24`, tipo 1): o tiro
do protagonista (sem fogo amigo) e o raio com que o host valida o tiro do
convidado. O retorno antecipado é `esp += 4` (cdecl, `ret` simples).

### D3 — Vida local, morte compartilhada

*Revista na F2, com medição.* Cada jogador é ferido pelos soldados da **sua**
cópia do level, pelo dano nativo, na vida do próprio protagonista
(`player+0x2F0`, 1200 cheia; o objeto do jogador tem o layout de um ator).
Funciona porque os soldados do convidado seguem o plano do host, que mira no
pawn, que está onde o convidado está. A **morte** de qualquer um perde o
co-op dos dois lados (`Mission::ProtagonistDied`; a do convidado viaja no
`MissionProgress`, bit 1 de `object_type`). O pawn **não tem vida própria**
(era uma segunda vida para o mesmo jogador): o acerto nele é só contado
(`body what=hit`). A vida mostrada na tag do parceiro é a do protagonista
dele, que viaja no `PlayerStateData.health` (em %).

### D4 — Nada de combate é afirmado sem combate medido

Um run parado no spawn não tem combate. Use o harness (§4).

### D5 — O corpo tem o seu próprio registro de colisão (`actor+0xB4`)

`actor+0xB4` é um registro de um pool de 20 (`[0x002D45F4] + 0x2320`, passo
0x50, bytes de uso em `+0x2960`), um por ator. O corpo toma o seu com a
chamada da fábrica (`sub_000DF400`), depois de conferir que o pool tem lugar.
Emprestar o de um soldado era use-after-free.

### D6 — O convidado testa o próprio tiro; o host decide

Os raios nativos do convidado não acertam os soldados espelhados (26 de 28
tiros em `hit=0`: os colisores não ficam onde o snapshot põe o ator). O
convidado testa o raio do olho contra uma cápsula em volta de cada soldado
que vê (`World::GuestRayHit`) e pede o acerto ao host (`HitIntent`, com o
índice da arma no catálogo nativo). O teste roda **no disparo**
(`sub_001DBD50`, uma vez por tiro), não no impacto: o despachante de impacto
(`sub_001D89E0`) só é chamado quando o raio nativo do convidado encontra
alguma coisa, e o impacto longe vai para a fila do tempo de voo
(`sub_001BAA40`) e é traçado de novo depois (`sub_001E1630`). Um tiro com o
céu atrás do soldado, ou um impacto da fila que passou pelo colisor fora do
lugar, nunca pedia nada ao host — só o host matava fora do harness. Um
impacto nativo do mesmo tiro no mesmo soldado (até 0,5 s depois) não pede
uma segunda vez (`source=shot` / `source=native` no log; o erro do teste
sai como `coop: guest_shot result=miss`). O host valida com o **raio nativo dele**
— geometria, alcance, direção, e o primeiro objeto atingido tem que ser o
alvo. A checagem de parede usa a máscara 2 (a 3 incluía os corpos dos
jogadores em `world+0x49D8`, e o protagonista do host bloqueava o tiro) e o
próprio alvo não conta como parede (`coop: hit_block` loga o bloqueio real).
A favor de quem atirou (atraso de rede): quando o ponto do convidado está a
até 2,5 unidades na horizontal do soldado do host, o host traça do olho do
convidado até o peito (1,25) e depois a cintura (0,9) do soldado, máscara 6,
e o raio nativo decide. Medido em 120 s: 24–25 tiros aplicados, 0–2
recusados por parede, o resto em soldado que acabou de morrer no host. O dano
sai do catálogo do host, não do convidado.

*Nota de autoria:* a máscara 2 e a segunda tentativa de 2,5 u são da sessão
paralela de engenharia reversa (detalhes em `docs/COOP-RE.md` §4b). Elas
entraram nos commits `413726f` e `f025ba7` porque as duas sessões editavam o
mesmo checkout; as mensagens desses commits não as citam. Duas sessões não
devem editar o mesmo arquivo do mesmo checkout ao mesmo tempo.

### D7 — Quem nasce é o host que diz

Os dois processos carregam a fase e rodam o script inteiro, mas **só o
script do host cria soldados**. Antes, cada script criava os seus no próprio
ritmo, porque o script reage a onde está o jogador **dele**. O resultado era
bot que só um lado via, e soldados do convidado com a geração errada (o host
recusava o tiro do convidado por `no_live_target`). Numa sessão real: 16 de
18 tiros recusados, e 8 de 23 ativações do host que nunca viraram ator no
convidado.

Todo soldado nasce por uma de três chamadas do script, as únicas que chamam
o despachante de spawners `sub_001B2BC0` (→ `sub_001AF880` →
`sub_001DF440` → ativação `0x001DA4F0`):

| Chamada | Objeto | Onde fica o ator |
|---|---|---|
| `sub_001B3030` (ESI = ponto), `ret` | ponto de spawn (o reforço de `sub_001B3070`) | `ponto+0x24` |
| `sub_001B3130(grupo)`, `ret 4` | grupo de até 4 | `grupo+0x74`…, com a chave da vaga |
| `sub_001EB150(lista, modelo)`, `ret 8` | lista por modelo | `item+0x24` |

Medido: 24 chamadas para 24 ativações, e **os objetos do script estão no
mesmo endereço, com o mesmo conteúdo, nos dois processos**. O host publica
cada chamada que deu soldados (`ScriptSpawn`: função, objeto, impressão
digital, chave e geração de cada um, dentro do `text` do evento). O
convidado bloqueia as chamadas do próprio script (a resposta nativa de "sem
vaga", que o script já trata) e faz a do host, no mesmo objeto, no topo da
atualização do mundo (`sub_001F1080`), onde os spawners nativos rodam e
nenhuma lista está sendo percorrida. O soldado nasce pelo caminho inteiro, e
o script do convidado fica com o mesmo handle que o do host. A ativação do
host vem antes na fila, então a geração certa já está lá; o dano do soldado
espera atrás do nascimento. O log: `coop: spawn side=host` /
`side=guest result=born|held|refused|waiting|other`.

**Um nascimento encerra o frame.** Um soldado que o convidado faz de novo
ainda não teve o primeiro tick, e a forma de colisão dele não está pronta:
uma consulta sobre ele no mesmo frame (a morte dele, ou o corpo do parceiro
criado ao lado, no início de uma rodada) lia uma contagem de planos de nada
e escrevia além da pilha (`sub_00069930` via `sub_0006A6F0`; duas quedas
medidas, uma numa sessão jogada depois de um reinício). Depois de um
nascimento reproduzido, o resto da fila e a criação do corpo esperam o
frame seguinte (`World::BornThisFrame`).

**A queda do convidado.** `sub_001DF630` é o pouso de um ator: um raio para
baixo e, se a velocidade vertical passa do limite, vida zero e morte
(`sub_00205B20`, que só ela chama). A velocidade vem de quanto o ator andou
no frame (`sub_001DFD90`). No convidado o snapshot põe o soldado onde o host
o tem, e o salto conta como queda: os soldados morriam nos primeiros
segundos, sem dano do host, e o dano seguinte ficava esperando um ator que
não existia mais, segurando a fila inteira. No convidado a morte é do host:
a queda só passa na reprodução de um dano, e a vida volta (`coop: fall
side=guest result=held`).

**O limite.** O host decide quem nasce, e o script do host reage ao jogador
do host. Um encontro que só o convidado alcança não é criado enquanto o host
não chegar perto. Os dois lados veem o mesmo mundo; o gatilho ainda é do host.

### D8 — O que quebra, quebra para os dois

As portas, janelas, caixas e barris da fase são objetos de tipo 3 (uma vida)
e 4 (várias partes), e ficam **no mesmo endereço, com a mesma chave
(`+0x08`/`+0x0C`), nos dois processos** (medido). A bala chega pelo
despachante de impacto (`sub_001D89E0` → `vtable+0x20` do objeto:
`sub_001E8F20` para o tipo 3, `sub_001E5710` para o 4), que confere as flags
do estágio (quem pode danificar, a classe da arma). A explosão chega por
outros chamadores. Todos terminam em duas rotinas:

| Rotina | Objeto | Vida | Convenção |
|---|---|---|---|
| `sub_001E8C50(dano)` | ESI, tipo 3 | `obj+0x1A0`, estágio `+0x1A4` | `ret 4` |
| `sub_001E5070(parte, dano, flag)` | EAX, tipo 4 | `[obj+0x1A0] + parte*12`: vida, estágio | `ret 0xC` |

As quebras são os limites da vida (frações do máximo do estágio, na tabela
`[obj+0x118]+0x48`, 0xD0 por estágio). Uma parte passa por vários estágios,
e cada um tem vida própria: **o mesmo dano a partir da mesma vida dá a mesma
quebra.** Então:

- o host publica cada dano que mudou uma vida (`EventType::Destruction`:
  objeto, chave, parte, dano, flag e a vida de antes);
- o convidado segura o próprio dano em objetos (`coop: object side=guest
  result=held`). O da bala do próprio jogador vira um pedido ao host
  (`ObjectHitIntent`). O host confere objeto, chave, vida, estágio e parte
  livre (o que o impacto nativo confere antes de danificar; sem isso a
  rotina nativa não retornava) e se o convidado está onde o host o tem, e
  aplica pela mesma rotina, no topo de `sub_001F1080`;
- o convidado reproduz o dano do host: põe a vida de antes e chama a mesma
  rotina, no topo de `sub_001F1080` (uma quebra solta pedaços: não é coisa
  de dentro do tick de um ator).

**A identidade.** Um objeto da fase tem chave e fica no mesmo endereço nos
dois lados. Um objeto que a fase cria ao carregar (os carros, em
`0x8205xxxx`) tem chave 0/0 e quase sempre o mesmo endereço — mas numa
sessão jogada um desses endereços tinha outra coisa no convidado, sem a
tabela de estágios (`obj+0x118`), e a leitura através dela derrubou o
convidado. O evento leva a classe (vtable) e a posição (`+0xA0`) do objeto:
sem chave, é o mesmo objeto quando a classe é a mesma e está a menos de 2
unidades; senão é recusado. A tabela de estágios é conferida antes de ler.

A explosão de um barril que o convidado pediu explode no host, e o dano dela
nos vizinhos é publicado como qualquer outro; a explosão própria do
convidado fica segurada. **Limite:** a granada do convidado não vira pedido
(só a bala do jogador local).

### D9 — O grafo do script é o do host

O script de uma fase é **um grafo de objetos que se sinalizam**:
`sub_001B48A0` (ECX = o emissor, `[esp+4]` = o ativador, `ret 4`) chama o
`vtable+8` de cada alvo do emissor (`+0x10`, a contagem em `+0x14`). Um
gatilho de área (classe `0x28EF88`, 60 em Veblensk) é testado pelo tick do
script (`sub_001E7FF0`, o contêiner em `[0x002D45D0]`) contra **o
protagonista local** (`world+0x30`, a posição em `world+0xD0`;
`sub_001C9370` → `sub_001C9270`), e o disparo (`vtable+4`, `sub_001BF670`)
sinaliza portas, spawners, objetivos, temporizadores e outros gatilhos
(`0x28EB40` liga um gatilho). Cada processo rodava o seu grafo, disparado
pelo seu jogador: medido, os quatro gatilhos do início disparavam só no
lado cujo jogador estava lá, e era por isso que uma porta abria de um lado
só. Os objetos do script ficam no mesmo endereço nos dois processos.

- o host publica cada sinal de objeto de script **de nível de topo**
  (`ScriptSignal`: emissor, chave, classe, ativador); os sinais que um sinal
  manda dentro dele acontecem de novo na reprodução;
- o convidado segura os próprios sinais de objetos de script; um sinal
  **cujo ativador é o jogador do convidado** foi causado por ele (área,
  botão, coleta, qualquer classe) e vira um pedido (`TriggerIntent`). O
  host dispara o gatilho de área pelo `vtable+4` dele e o desliga como o
  laço nativo faria num gatilho de disparo único (um que o host já disparou
  é recusado como `done`); qualquer outra classe é sinalizada pela própria
  rotina de sinal, e é recusada (`recent`) se o host mandou o mesmo sinal
  nos últimos 2 s. Nada disso é de Veblensk: é o grafo de qualquer fase;
- o convidado reproduz os sinais do host no mesmo emissor, no topo de
  `sub_001F1080`, com o seu protagonista como ativador;
- os sinais de atores, do protagonista e dos objetos que quebram ficam
  locais: as causas deles (mortes, dano) já cruzam.

O volume é baixo (10 a 20 sinais por minuto de combate).
`BLACK_COOP_PROBE_SIGNALS=1` registra cada sinal, e `BLACK_COOP_PROBE_OBJECTS=1`
os objetos do mundo que se movem e o inventário do contêiner do script.

### D10 — Uma falha é dos dois, e o reinício é do host

A tela de falha é um **estado dentro do estado de gameplay** (`jogo+0x20F78`,
o tick `sub_0020EB60`): o atual em `+8`, os pedidos em `+0xC` (bit 0 a falha,
`jogo+0x2103C`, entrada `sub_0020C630`; o setter nativo é `sub_001F45C0`). A
entrada lê o que a morte nativa monta (quem morreu, `world+0x5AF0`, e a vaga
do jogador, `world+0x49D0+i*0x880`): entrar nela a frio lia um nulo. Por isso:

- o co-op perdido (a morte de qualquer um, D3) faz **o protagonista do lado
  vivo morrer pela rotina de dano dele mesmo** (`vtable+0x2C`,
  `sub_001ED2B0`; a dos soldados, `sub_001DF830`, faz um cadáver de soldado
  e caía), com um golpe muito acima da vida (o dano do jogador é reduzido:
  1300 deixava 160); o motor faz o resto — a câmera da morte e a tela, como
  no jogo de um jogador. Se em 3 s a falha não entrou, o co-op a pede pelo
  setter nativo. O dano não é publicado (`g_silent_damage`);
- as escolhas da tela (`sub_00124810` as registra): `sub_00124190` Reiniciar,
  `sub_001240D0` Continuar (no co-op vira Reiniciar: uma fase que segue de
  lugares diferentes são dois jogos), `sub_00124750` Sair. A do host é a da
  sala; a do convidado vai ao host no campo reservado da mensagem de pronto
  (`ReadyState::reserved`, 1 reiniciar, 2 sair), que circula depois do fim da
  rodada, e o handler dele só roda quando a sala muda;
- **Reiniciar**: `CoopSession::HostRestartMission` volta a sala ao carregamento
  e limpa os carregados; o convidado, na mudança Ended → Loading, deixa de
  estar carregado antes de responder; cada lado roda o handler nativo no
  frame do jogo (`sub_0020F6A0`, roda em qualquer modo); a fase está de volta
  quando o gameplay é o estado atual sem falha e os objetivos estão lidos
  (`coop: level reloaded`), e a barreira abre a rodada 2;
- **Sair**: a sala vai ao lobby e os dois lados rodam o handler nativo (o
  front end).

Os contadores de eventos do resumo e a ordem das sequências no gate são por
rodada. Harness: `BLACK_COOP_TEST_DIE=host|guest` com
`BLACK_COOP_TEST_RESTART=host|guest` ou `BLACK_COOP_TEST_QUIT=host|guest`.

## 2. O que está pronto, e como foi medido

| Peça | Estado | Medição |
|---|---|---|
| Sessão, protocolo, identidade dos atores, ativação, dano replicado | pronto (anterior) | testes C++ e gate |
| Movimento do convidado (D1) | pronto | 60 s andando: `accepted=1433 refused=0` |
| Corpo do parceiro nos dois lados | pronto, **visível** (soldado 3D) | criado nos dois lados, anima (de pé, andando, tiro), 4 min sem crash |
| Tag do parceiro (nome, distância, vida) | pronto | screenshot: "CoopGuest (3.0m)" sobre o parceiro a 3 unidades |
| Combate do host | pronto | ~12 soldados mortos em 150 s, as mortes atravessam |
| Tiro do convidado (D6) | pronto | 24–25 tiros aplicados pelo host em 120 s |
| IA fere os jogadores (D3) | pronto | vida 1200 → 1174 / 1148 nos dois lados |
| Morte de um jogador perde o co-op | pronto | `BLACK_COOP_TEST_DIE=guest|host`: `state=failed` nos dois, a rodada acaba |
| Saída da missão (barreira de dois) | pronto | `BLACK_COOP_TEST_EXIT=900`: espera, libera, saída nativa e desmontagem nos dois, sem crash |
| Inimigos no convidado | suavizado | snapshot a 20 Hz + suavização por frame |
| Falha e reinício compartilhados (D10) | pronto | `TEST_DIE` + `TEST_RESTART`/`TEST_QUIT`, os quatro casos (quem morre × quem escolhe): os dois lados na tela de falha, reinício com a rodada 2 nos dois, saída ao menu nos dois, sem crash, gate ok |
| O grafo do script é o do host (D9) | pronto, falta a porta numa sessão jogada | host no encontro e convidado no início: 11 sinais do host = 11 reproduzidos, 4 gatilhos do convidado pedidos (1 aplicado, 3 já disparados no host); combate: 10 = 10; spawns e mortes em par, sem crash |
| O que quebra, quebra para os dois (D8) | pronto | `BLACK_COOP_TEST_BREAK=host`: 14 danos do host = 14 aplicados no convidado, com a mesma vida antes e depois; `=guest`: os pedidos aplicados pelo host voltam e quebram no convidado, e a explosão de um barril se espalha pelos dois lados |
| Quem nasce é o host (D7) | pronto | 150 s de combate: 29 spawns do host = 29 nascidos no convidado, 24 mortes = 24, 38 tiros do convidado aplicados; host longe do convidado: 9 = 9, 0 crash |

`tools/dev_check.sh` passa (sintaxe, testes C++, e2e, gate de duas
instâncias).

### Os crashes que a sessão achou e corrigiu

- **Soldado morre no avanço do clip** (`sub_0009AA80`, track nulo): toda vez
  logo depois de o corpo tocar a variação ociosa `SH_AR_S_003`. O corpo não
  chama mais a escolha do anim set parado (`Body::Animate`).
- **O render animava o corpo** fora das chamadas dele (`0x0007120A` → tick de
  animação): o hook de `sub_001801B0` pula o tick do controlador do corpo
  fora de `Body::Animate` (`Body::ForeignAnimTick`).
- **Registro de render com argumentos invertidos** (`0x000C4240`: lista em
  `[esp+4]`, dono em `[esp+8]`).
- **Desmontagem do level** (`sub_001DA3A0`) caía duas vezes no corpo: o slot
  de IA (`actor+0x378`) e o nó de render nunca ligado. O corpo larga o slot
  antes (`Body::OnLevelTeardown`) e o nó aponta para si mesmo.
- **Intenções de tiro paradas**: o host só as processava no tick de um ator.
- **As dicas que pausam o jogo congelavam o host** (sem crash). Cinco dicas
  da fase (`sub_0012B3C0`, `HINT_INGAME_%d`; ids 12, 13, 23, 87 e 24, em
  `0x28AA80`) põem o jogo no modo 3 (`[0x2D45F0]+0x21098`) até o jogador
  fechá-las: a atualização do mundo (`sub_001F1080`) só roda as câmeras, e
  os atores param. No co-op isso congelava o mundo compartilhado de um lado
  só — os soldados do host paravam para os dois e os pedidos do convidado
  esperavam. A dica 23 aparecia no host em cerca de metade dos runs de
  combate (por volta do frame 930), e a fase nunca saía da pausa no harness.
  No co-op, `sub_0012A900` ("esta dica pausa?") responde não, e toda dica
  aparece como as outras (`coop: hint side=… id=… pausing=…`). Achado com
  o vigia (`BLACK_COOP_WATCHDOG=1`: `9c=3` e os ticks parados).
- **Os soldados que a fase faz na carga não chegavam ao convidado.** O
  motor do host roda a fase enquanto espera o convidado ficar pronto, e o
  grupo do início nascia ~50 ms antes da rodada: a sessão descarta eventos
  fora da rodada, e o convidado nunca tinha aqueles soldados. Na fase de
  carga a sessão guarda ativação, `ScriptSpawn` e `Destruction` e os publica
  primeiro quando a rodada começa (`coop: early events=`).
- **Bala de soldado no corpo do parceiro** (`sub_001E74B0`): o corpo não tem
  controlador fora de `Body::Animate`, e a rotina nativa lê
  `controller+0x90` (null+0x90, o host caía no combate). O hook só conta o
  acerto (`Body::ApplyDamage`), como a rotina genérica já fazia.

### O gate

`tests/coop/assert_coop_log.py` agora também reprova: um lado que tentou
fazer o corpo e não fez; um corpo que andou ou levou tiro e nunca trocou de
clip (parado, ele fica no clip de pé — não é erro). E tolera o convidado com
**um** evento a mais que o host (o último evento em trânsito no fim da
rodada); o host espera até 1 s pelos últimos acuses antes do resumo.

## 3a. O plano até a versão jogável

**Alvo:** duas pessoas jogam a fase 1 (Veblensk) do começo ao fim, sem
travar e sem divergir, e uma falha leva os dois ao mesmo reinício. Cada fase
fecha com um critério medido e um commit.

| Fase | O quê | Saída medida |
|---|---|---|
| 1 | **Portas e gatilhos do script.** O que o script do host abre ou ativa, abre no convidado: sondar as ações do script nos dois lados, achar a porta que não abriu numa sessão real, e a receita de D7/D8 (o host publica a ação, o convidado segura a sua e faz a do host no mesmo objeto). Um harness de rota (`BLACK_COOP_TEST_WALK`) leva o host pelos gatilhos | o host atravessa os gatilhos e cada ação dele tem par no convidado; nenhuma ação própria do convidado sem par |
| 2 | **Falha e reinício compartilhados.** O lado que não morreu entra no mesmo estado `MissionFailed` (`sub_0020C630`); `RestartMission` é decisão do host e recarrega a fase nos dois | `BLACK_COOP_TEST_DIE=guest/host`: as duas telas em falha, o reinício abre a rodada 2 e o gate passa nela |
| 3 | **Partida completa jogada**, duas pessoas, com as sondas ligadas e uma lista de conferência do log por trecho da fase. O `coop_window.sh` guarda os logs em `out/coop-sessions/<data-hora>/` e imprime `tools/coop_report.py`: por rodada, soldados, mortes, tiros do convidado, objetos, sinais do script, gatilhos pedidos, objetivos, falha e escolha; no fim, os pares da sessão inteira e o que olhar | duas partidas seguidas até a saída da missão, sem travar, relatório sem nada a olhar |
| 4 | **Polimento:** a arma na mão do parceiro, a granada do convidado vira pedido ao host, a queda da conexão fecha a rodada limpa nos dois lados | conferência visual e gate sem regressão |
| 5 | (depois da jogável) **a IA do host enxerga o convidado:** o pawn com um controlador permanente e o tick dele contido (item 5 abaixo) | soldados do host com o pawn no sensor e atirando nele, sem crash |

## 3. O que falta

Em ordem de valor para o jogador:

1. **Ver o parceiro como modelo 3D — feito, ligado por padrão.** O motor
   desenha o parceiro como soldado, de pé, andando e atirando, onde a tag
   está. Foram cinco coisas, todas medidas no desenho (`sub_001C6150` →
   `sub_001C5B40`) e em screenshots em sequência (Xvfb):
   - a máscara das malhas desenhadas (`actor+0x368`, 64 bits): o desenho só
     desenha a malha i com o bit i; o corpo tinha 0 e copia a do soldado;
   - a luz do personagem (`sub_001D6410` → `actor+0x2C8`), na criação e a
     cada 15 frames;
   - o registro de render com os argumentos certos;
   - **a memória própria do clip** (hook de `sub_00093F50` durante o attach
     do corpo): o construtor do clip (`sub_000925F0`) pede toda a memória de
     trabalho ao alocador em `[0x002CE6B4]`, e na criação do corpo ele
     entregava memória viva de um **soldado** — as duas poses (`clip+0x54`,
     `clip+0x50`), os tracks (`clip+0x8C`…) e os parâmetros das árvores de
     blend (`clip+0x98C`). Era o "pisca, em pé, cai no chão e reseta": o
     corpo e o soldado animavam a mesma memória. Agora vem da memória do
     sistema, zerada, só do corpo;
   - **a caminhada**: o clip de movimento é escolhido pelo anim set
     (`sub_0017FDF0`) a partir do controlador de IA do ator — `+0x4A` ligado
     escolhe `S_MOV` (desligado, `S_MVI`), `+0x20` diferente de zero dá a
     caminhada reta em vez das variantes por direção (`+0x70`). O corpo liga
     os dois enquanto anda; a troca de estado (`sub_0017F270`) não roda
     enquanto ele anda (o registro diz "de pé" e ela punha o de pé por cima
     da caminhada); a flag `anim+0x234`, que o motor limpa depois que o clip
     começa, é religada a cada frame; o andar tem histerese (entra acima de
     0,6 u/s, sai após 8 frames abaixo de 0,25), porque a velocidade que
     chega pela rede oscila; e na espera da histerese o clip recebe a última
     velocidade de caminhada (a zero ele virava o parceiro de ponta-cabeça);
   - **a orientação**: o "set direction" do motor não gira um ator (quem
     gira é o tick nativo, que o corpo não tem): a matriz do corpo ficava na
     identidade e o parceiro aparecia de lado. As linhas de `actor+0x70`
     (direita, cima, frente) são escritas a partir do yaw;
   - **os parâmetros das árvores de blend ao andar**
     (`Body::BorrowBlendParameters`): o motor preenche ~70 parâmetros de um
     soldado a partir da IA dele; o corpo não tem IA e ficava com 3, e ao
     andar tombava. Enquanto anda (e por 1 s depois de parar) o corpo usa o
     vetor de um soldado **do mesmo anim set** que está andando (os aliados
     são outro tipo de personagem, e com os deles ele tombava), guardado para quando não houver
     nenhum por perto; parado, volta ao vetor que tinha antes do primeiro
     passo, valores e contagem. (Medido depois: esses "parâmetros" são em
     boa parte saídas dos próprios nós — o andar fica em pé também sem o
     empréstimo, `BLACK_COOP_BODY_BORROW` não existe mais; o empréstimo
     ficou porque não atrapalha, mas não é o que segura o corpo de pé);
   - **o clipe de ficar parado** (`kStandClip`): o estado 1 com o registro
     do corpo pede `SH_AR_S_560`, que **não** é uma pose de pé — é o
     rolamento para trás dos soldados (127 frames que terminam no chão).
     Toda vez que ele recomeçava (ao parar de andar, depois de um tiro) o
     parceiro dava a cambalhota, ficava 2 s deitado e "pulava" de pé quando
     o clipe acabava. Parado, o corpo agora toca `SH_AR_S_001`, o idle de
     combate, pelo nome (`sub_0017E130`, com **EAX e EDI** = controlador:
     o `sub_0017DE10` lê o controlador em EDI). `TM_AR_S_001` (o idle dos
     soldados calmos) não serve: de um clipe `SH_*` (o tiro `103`) o motor
     recusa a troca direta para um `TM_*` e o corpo ficava 10 s no tiro.
     A tabela `.agents/teamwork/coop/anim/STATE_TABLE.md` chama o 560 de
     "pose de pé": está errado. Conferido com captura da janela
     (`import -window` em loop, ~30 fps) nas paradas e depois de tiros;
   - o seletor da árvore de blend (`sub_0009AA80`) protegido contra um
     parâmetro fora da faixa de filhos (o convidado caía ao começar a andar).
   Desligar: `BLACK_COOP_BODY_RENDER_REG=0` (só a tag) e
   `BLACK_COOP_BODY_LEND_SLOT=0` (anima pelo slot 0).
2. **Arma na mão do parceiro** (`actor+0x29C`), depois do item 1.
3. **Interações** (portas de script, coletas) e o inventário dos eventos do script; os destrutíveis estão em D8
   — nunca mapeados. Cada lado roda o próprio script; a ativação do convidado
   chega ~2 s depois da do host.
4. **Uma partida real até o fim da fase**, com duas pessoas. A saída foi
   medida pelo harness, não jogando.
5. **A IA do host nunca mira no pawn — medido, e por quê.** Com
   `BLACK_COOP_PROBE_TARGET=1` (os três registros do sensor de cada soldado,
   o alvo atual e o modo): todos os sensores estão no **modo 0** (aceitam
   qualquer um), há dois times (inimigos 1, aliados 0) e **nenhum registro
   jamais segurou o pawn**. O caminho de visão (`sub_001AD040`, onde o mod já
   oferece o pawn) **nunca roda em Veblensk**. Os candidatos vêm de
   `sub_001AEF40`, o tick de cada sensor: o ator em `controller+0x704` (quem
   chamou atenção, quase sempre vazio), o **alvo do time** (`sub_001AB6B0`:
   `[[0x2D1988]+0x22C40+time*4]+0x2C`, um lugar por time, para os inimigos o
   protagonista do host) e o alvo de um companheiro (`sub_001AB600`); a
   pontuação (`sub_0019F6E0`) escolhe. Oferecer o pawn como segundo alvo do
   time pela mesma rotina (`sub_001A7930`) funciona, mas o pawn no sensor é
   lido como ator completo — a pontuação e a mira leem o controlador dele
   (`+0x324`, null+0x90, o host caiu) — e o corpo não tem controlador fora
   de `Body::Animate` de propósito. **Para a IA mirar no convidado, o pawn
   precisa de um controlador permanente**, com o tick nativo dele contido.
   No convidado, os soldados (que seguem a pose do host) miram e atiram no
   protagonista do convidado com a IA local (`target=protagonist`), e é por
   isso que o convidado é ferido (D3).
6. As linhas `coop: interaction` que o host publica a cada tiro são impactos
   de bala (`sub_001BAA40` é a fila de impactos), não uso de objeto. O
   avanço de objetivo é `sub_001C2290 → sub_001BA710(chave_a, chave_b,
   valor) → sub_001BA430`, um ponto mais estreito para replicar.
7. Reconexão.

## 4. Como testar

```
tools/dev_check.sh                      # tudo
tools/coop_run.sh <segundos> <porta>    # duas instâncias headless
```

Os instrumentos (variáveis de ambiente, valem para as duas instâncias):

| Variável | O que faz |
|---|---|
| `BLACK_COOP_WARP=x,y,z` | põe o protagonista lá no frame 300 (o convidado 3 u ao lado). `-70,0.3,25` é um encontro de Veblensk |
| `BLACK_COOP_LOOK_AT=enemy` | a câmera mira o soldado inimigo vivo mais perto |
| `BLACK_COOP_LOOK_AT_PARTNER=1` | a câmera mira o parceiro |
| `BLACK_COOP_TEST_TRIGGER=1` | puxa o gatilho em rajadas |
| `BLACK_COOP_TEST_STICK=x,y` | empurra o stick (só sem pessoa no teclado: tecla ou botão segurado desliga) |
| `BLACK_COOP_TEST_STICK_DELAY=s` | segura o stick por s segundos desde o início do processo (para ver o arranque a partir de parado) |
| `BLACK_COOP_TEST_STICK_FOR=s` | solta o stick s segundos depois de empurrá-lo (para ver o parceiro parar); ex.: `BLACK_COOP_TEST_STICK_DELAY=15 BLACK_COOP_TEST_STICK_FOR=3 LOOK=1 tools/coop_shot.sh 30` |
| `BLACK_COOP_TEST_DIE=guest\|host` | zera a vida daquele protagonista no frame 900 |
| `BLACK_COOP_TEST_EXIT=<frame>` | conclui o objetivo de saída nos dois lados naquele frame |
| `BLACK_COOP_PROBE_SOLDIERS=1` | os atores do level e o protagonista (posição, time, vida) |
| `BLACK_COOP_BODY_RENDER_REG=0` | não desenha o corpo (só a tag) |
| `BLACK_COOP_TEST_BREAK=host\|guest` | a cada 4 s, aquele lado quebra uma parte de um objeto que as balas acertaram, pelo caminho dele |
| `BLACK_COOP_PROBE_IMPACT=1` | os objetos que as balas acertam (classe, método de impacto) e cada dano em objeto |
| `BLACK_COOP_WATCHDOG=1` | a cada 5 s: atualizações do mundo, ticks de ator, frame e modo do jogo |
| `BLACK_COOP_PROBE_SIGNALS=1` | cada sinal do script (emissor, classe, ativador, profundidade) |
| `BLACK_COOP_PROBE_OBJECTS=1` | o inventário do mundo e do contêiner do script, e os objetos que se movem |
| `BLACK_COOP_TRACE_SPAWN=1` | cada criação e liberação de ator, com quem liberou (`caller`), a chave, a geração e a altura |

`HOST_ENV` / `GUEST_ENV` dão variáveis a um lado só:
`HOST_ENV="BLACK_COOP_WARP=-70,0.3,25 BLACK_COOP_LOOK_AT=enemy BLACK_COOP_TEST_TRIGGER=1" tools/coop_run.sh 150 <porta>`
põe só o host no encontro (o convidado fica no início da fase).

Combate: `BLACK_COOP_WARP=-70,0.3,25 BLACK_COOP_LOOK_AT=enemy
BLACK_COOP_TEST_TRIGGER=1 tools/coop_run.sh 150 <porta>`.

Para ver o pisca ou a pose ao longo do tempo, tire uma sequência: rode o
`coop_shot.sh` em segundo plano e faça `import -window root` em laço no mesmo
display; `montage` junta os quadros numa folha.

Screenshot sem ocupar a tela: `Xvfb :77 -screen 0 2560x900x24 &` e depois
`DISPLAY=:77 PORT=15377 LOOK=1 BLACK_COOP_WARP=-60,0.3,30 STICK=0,0
tools/coop_shot.sh 25 /tmp/coop-shot` (imagem em `/tmp/coop-shot/root.png`).

### Armadilhas do ambiente

- **Travamento do Vulkan no Xvfb.** De vez em quando uma instância para de
  avançar: a thread de render fica presa em `VulkanBackend::Present`, dentro
  do driver da NVIDIA. O log mostra `d3d: MakeRequestedSpace` e depois
  silêncio; o gate reprova com `unpaired` ou sem resumo. Não é o co-op: rode
  de novo.
- **Pilha de crash:** a do handler de sinal são palavras soltas e engana.
  Rode sob gdb (`gdb -batch -ex run -ex "bt 40" --args BLACK ...`, trocando o
  `BIN` de uma cópia do `coop_run.sh`). Para um travamento, mande `SIGINT` ao
  processo sob gdb com `-ex "thread apply all bt 14"`; anexar com `-p` é
  bloqueado pelo `ptrace_scope`.
- O combate varia muito entre runs (ordem de nascimento, IA). Conte mortes
  com `damage side=guest .* after=0.000` no convidado; no host, `after=0.0`
  também pega as linhas de `hit_intent ... result=applied`.

## 5. Notas

- O servidor MEMANTO (`localhost:8080`) estava fora do ar em 2026-10-22; D1
  também está na memória local do Claude Code do projeto.
- `.agents/` é ignorado pelo git. Este arquivo é a fonte versionada. O diff
  aberto que a F0 estabilizou está em
  `.agents/teamwork/coop/f0-open-diff-2026-10-22.patch`.
