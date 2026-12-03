# O que a co-op já faz, e o que falta

> **Retomando o co-op?** Leia primeiro [COOP-PLANO.md](COOP-PLANO.md): as decisões
> vigentes (o movimento do parceiro é do convidado, o host valida) e a ordem do
> trabalho.

Estado medido em duas instâncias de verdade do jogo (`tools/coop_run.sh`).
A especificação é `docs/COOP.md`; os offsets verificados são
`.agents/teamwork/coop/LAYOUT.md`; o contrato da rede é
`.agents/teamwork/coop/PROTOCOL.md`.

# O que a co-op faz, e o que falta

> A especificação é `docs/COOP.md`. Ela tem **seis afirmações erradas** sobre
> o motor, corrigidas aqui e em `LAYOUT.md` — leia estes dois antes de seguir
> a spec.

## 1. O que funciona

| peça | como se sabe |
|---|---|
| A sessão de rede | `tests/test_coop_session.cpp`: a barreira de carga, a sala, a sequência, o acuse de recibo, o timeout que sobrevive ao carregamento e duas threads publicando ao mesmo tempo |
| O formato da rede | `tests/test_coop_protocol.cpp`: ida e volta, os limites, o tamanho do datagrama |
| A camada de mundo | `tests/test_coop_world.cpp`: a identidade, o emparelhamento, a ordem dos eventos |
| A camada de missão | `tests/test_coop_mission.cpp`: o nome do evento, os objetivos, o fim da missão |
| A intenção de input | `tests/test_coop_protocol.cpp` (a ida e volta do `PlayerInput` e do `InputAccepted`, com as rejeições) e `tests/test_coop_session.cpp` (o convidado envia, o host drena no tick, o ACK volta) |
| A pose do parceiro | o host integra a intenção drenada em uma pose que ele possui e a publica em uma mensagem dedicada e versionada (`PlayerPose`, `MsgType::CoopPose = 17`): o mais novo ganha, uma pose de outra rodada, de outra sala ou mais velha é recusada e contada. A mensagem diz de quem é a pose (`player=0` é o host, `player=1` é o convidado) e o host publica as duas. A matemática pura tem teste em `tests/test_coop_world.cpp` (o stick normalizado, a diagonal, o limite do pitch, o embrulho do yaw, as flags) e o transporte tem teste em `tests/test_coop_session.cpp` |
| O tiro do host | o convidado manda o `HitIntent` e **não** aplica o dano; o host valida a geometria, resolve o catálogo nativo de armas (`0x002D12D0`) e chama a rotina de impacto `0x001E74B0`. Só a parte de protocolo tem teste: nenhuma execução de duas instâncias acertou um inimigo do host |
| A barreira da saída | a rotina nativa `0x001BA430` é interceptada e retida até que os dois jogadores peçam a saída por conta própria; o resumo pessoal (`MissionProgress`) cruza e o host publica `MissionEnded` só depois dos dois pedidos. Implementado, sem prova de execução |
| O corpo do parceiro | o mesmo `Body::Create()` roda no host e no convidado: o ator entra na lista de vivos, a identidade fica 0/0 e o hook de `0x001CDDE0` tira o collider do corpo dos raycasts. Numa execução de duas instâncias os dois lados criam o corpo (`mode=host` e `mode=client`, o mesmo ator e a mesma unidade) e o clip do corpo troca dezenas de vezes. O corpo segue a pose que o host confirmou — a local no host, a publicada no convidado — e o log diz qual delas: `pose=host` ou `pose=net` |
| As duas instâncias | `tools/dev_check.sh coop`: `epoch=1 snapshots=386 events=23 unpaired=0 divergent=0` (medição de uma execução anterior à fusão) |

O gate de log (`tests/coop/assert_coop_log.py`) compara as duas cópias do log:
a mesma rodada, nenhum ator sem par, nenhuma divergência, nenhum erro, as
sequências em ordem, o convidado nunca como fonte e a memória que o convidado
tomou do motor devolvida. Ele tem os seus próprios casos, porque um portão
que não pode falhar não é um portão. Depois da fusão ele também olha o corpo
do parceiro nos **dois** lados: quem fez o corpo tem que estar animando, o
corpo tem que trocar de clip, e o corpo que recebeu o tiro do outro tem que
ter segurado o estado do disparo. E agora olha a **pose**: o corpo do
convidado (`pose=net`) tem que estar onde o host publicou que o jogador do
host está (`pose player=0`), com a pose publicada mais próxima em frame (a
tolerância é de 30 frames, porque os dois logs têm contadores próprios) e uma
distância no máximo de 3 unidades. A regra tem os seus casos em
`tests/coop/test_assert_coop_log.py`.

O que o gate **não** prova: que um jogador se move, que o convidado acerta um
inimigo, ou que a fase termina. Esses três ainda não têm execução de duas
instâncias depois da fusão. O que ele prova da pose é que a autoridade
atravessou: o corpo do convidado está onde o host publicou que o host estava,
e o corpo do host está onde o host integrou a intenção do convidado — não onde
o cliente reportou estar.

## 2. As três coisas que a spec errou

A spec `docs/COOP.md` tem seis afirmações que a verificação no código
recompilado refutou. Todas estão corrigidas em `LAYOUT.md`:

1. o bloco de atores está em `manager + 0xA0`, não em `0x002D12E8` (que é a
   base do arena);
2. a lista de atores vivos cabe **16**, não 32 (o bloco tem 32 slots);
3. `actor+0x39C` é um id de **grupo**, não a chave do ator;
4. no raycast, `out+0x24` é o objeto **estático**; o ator dinâmico é
   `out+0x30`;
5. `0x001DA4F0` ativa atores e IA, mas não gatilhos;
6. o script da missão **não está em `StLevel.bin`** (é asset de stage): a
   missão está em `LevelDat.bin` e o "script" é um bus de eventos nomeados.

A sexta é a que mais muda o desenho: a tabela de objetivos não precisa
cruzar a rede, porque os dois processos carregam o mesmo `LevelDat.bin`. O
que cruza é o **evento**, e cada lado avança o objetivo dele com os eventos
dele. Depois da fusão das duas linhas de trabalho a missão ficou **pessoal**:
cada jogador tem a sua tabela, o que cruza é um resumo por jogador
(`MissionProgress`) e a saída nativa é uma barreira de dois.

## 3. O que a tentativa anterior errou, e o que mudou

Os logs de `logs/coop-*.log` são de execuções reais de duas instâncias.

- **A geração do ator era um contador local.** A geração real é
  `actor+0x374`, o valor do contador do gerenciador (`manager+0x8524`) no
  momento da ativação. Dois processos que rodam o mesmo script ativam os
  mesmos objetos na mesma ordem, então ela concorda sozinha. A tentativa
  anterior a tratava como local, e o par deixava de casar: de 15 registros no
  convidado, 10 casaram.
- **O estado do corpo do dano não viajava.** A rotina de dano lê a parte do
  corpo do controlador (`controller+0xCA8`) e **ignora o dano** para as
  partes 29, 30 e 31. Sem o estado, o convidado reproduzia a chamada e o dano
  não acontecia. O estado viaja agora e é restaurado depois.
- **A identidade tinha de ser lida antes da chamada.** A morte limpa o par
  em `actor+0x08` e `actor+0x0C`; um evento publicado depois da chamada
  carregava uma identidade de zero.
- **A geração se permuta entre os processos.** O contador de ativação é
  compartilhado, mas a ordem de ativação não é: o script reage a onde o
  jogador está, e os dois jogadores estão em lugares diferentes. O par
  (a chave do motor para o objeto de script) continua igual, então o
  emparelhamento tem uma segunda chance por posição.

## 4. A ativação dos atores (resolvida)

Medido numa execução real: às 25 s o convidado tinha **2** atores e o host
tinha um terceiro que o convidado nunca teve. No fim da execução, com o
nível todo carregado, os dois lados tinham **7** e casavam **7 de 7**.

Ou seja: **as duas cópias do level não ativam os mesmos objetos ao mesmo
tempo.** O script de level decide quem nasce, e ele reage a onde o jogador
está. As duas cópias do mundo não são o mesmo mundo enquanto isso não for
replicado.

**O que se descobriu** (as provas estão em `LAYOUT.md` §5):

- a ativação é `0x001DA4F0(actor, descriptor, third, ...)`: **nove**
  argumentos na pilha e o `third` no registrador EAX. A identidade do ator
  **não sai do descritor**: a rotina a recebe nos argumentos 4 e 5 e a
  escreve no ator (`actor+0x08` e `actor+0x0C`);
- o **descritor é uma unidade do level**, e as unidades moram na tabela do
  manager, em `manager + 0x7A20 + índice * 0x40`. A tabela é a mesma nos
  dois processos (o mesmo level carregado, o mesmo gerenciador no mesmo
  lugar da arena), e o **endereço do descritor é o mesmo nos dois** —
  verificado em execução de verdade;
- o caminho do spawn **não é só a ativação**: depois dela o motor ainda dá
  ao ator o seu lugar na tabela de controladores da IA e prepara o cérebro
  dele. Um ator criado só com a ativação fica sem o controlador e **crasha
  o convidado** na rotina de dano do motor.

**O que foi feito:**

- o host publica a ativação como um **evento** (`ActorActivated`), com a
  identidade, a geração, o tipo, a posição, a **posição do descritor na
  tabela de unidades** (e não o endereço, que só vale dentro de um
  processo), o `third`, os outros argumentos e o **conteúdo** do transform
  do spawn (ele mora na pilha de quem chamou);
- o convidado não cria o ator — deixa o script do level dele criar, pelo
  caminho do motor inteiro — e usa a palavra do host para dizer **qual
  geração** aquele ator tem. As gerações do host são uma fila, porque o
  host ativa o mesmo objeto mais de uma vez;
- o **dano** que chega para um ator que o convidado ainda não tem **espera**
  por ele, em vez de ser descartado. Sem isso a morte do host não cruzava:
  o convidado recebia o dano do host milissegundos antes de o script dele
  ativar o ator, e o dano morria no caminho.

**O que ainda não está resolvido:** o convidado continua nascendo ~2 s
depois do host, porque o script do level do convidado reage aonde o
jogador **dele** está. A replicação da ativação alinha a **identidade**
(qual ator é qual), não o **quando**.

**Depois (D7 em `COOP-PLANO.md`):** o convidado não deixa mais o próprio
script criar soldados. O spawn completo é uma chamada do script
(`sub_001B3030`, `sub_001B3130` ou `sub_001EB150`) sobre um objeto que está
no mesmo endereço nos dois processos; o host publica a chamada e o convidado
a faz no mesmo objeto, pelo caminho inteiro do motor (controlador e cérebro
incluídos). Isso resolve o **quando** e o **quem**: o convidado tem os
soldados do host, e só eles.

## 4.1 A IA não segura o jogador num ponteiro

Há uma sonda de leitura para a decisão da IA (`BLACK_COOP_AI_PROBE=1`): ela
olha o controlador do ator que está decidindo e conta quantas referências
diretas ele tem ao protagonista local (`world+0x30`) e ao corpo do parceiro.
A varredura é de um controlador inteiro (0x1FE0 bytes, o passo da tabela de
controladores do motor) e roda duas vezes por segundo, porque a decisão da
IA acontece muitas vezes por frame e a varredura são duas mil palavras.

A primeira medição, numa execução de duas instâncias, deu **zero** para os
dois lados: `protagonist_refs=0` e `partner_refs=0`. Ou seja, o controlador
da IA **não** guarda um ponteiro para o protagonista nem para o corpo do
parceiro. A IA não persegue o jogador por um ponteiro guardado no
controlador; o alvo é escolhido por outro caminho (percepção, posição, ou o
próprio registro do ator). Isso importa para o próximo marco: dar ao
convidado um ator de verdade no mundo do host — o ator que vai seguir a pose
que o host já publica — não é "fazer a IA mirar nele", é fazê-lo passar pelo
mesmo caminho de percepção que o protagonista usa.

## 5. A animação de osso: por que o corpo desliza congelado

As duas chamadas que o mundo já faz para colocar um ator no lugar —
`sub_001CE600` (a direção) e `sub_001CE660` (a posição) — **não tocam a
animação**. Não escrevem o registro de estado, não escolhem o clip, não
chamam o tick da animação. O corpo desliza pelo chão com a pose congelada:
é o que se vê quando os jogadores aparecem sem a animação de osso.

A animação de um personagem é:

```
ator
 ├─ +0x328   o controlador de animação (outro objeto)
 ├─ +0x32C   o registro de estado (5 campos)   <- o que a rede escreve
 ├─ +0x324   o controlador de IA (outro objeto) <- tem que não ser nulo
 └─ +0x278   o corpo de movimento
```

**A decisão é do lado da IA, a execução é do lado da animação.** O número
do estado escolhe o tipo de locomoção, o conjunto de animação do tipo de
personagem escolhe o clip, e o controlador de animação só toca: faz a
transição, avança e escreve os onze ossos. Então quem escreve `actor+0x32C`
decide a pose — é aí que a rede entra.

A tabela foi **medida no jogo de verdade**
(`.agents/teamwork/coop/anim/STATE_TABLE.md`):

| o quê | o estado | o clip |
|---|---|---|
| a pose de pé | 1 | `SH_AR_S_540/541/560` e companhia |
| a mira | 13 (`0x0D`) | `SH_AR_S_150/151/160/161`, `SH_AR_C_160/161` |
| a arma pronta / no ombro | 10 e 11 | `SH_AR_U_101`, `SH_AR_U_SHO` |
| o disparo | 7 | o estado que a arma escreve |

**O registro não carrega a velocidade.** Os quatro parâmetros ficaram
constantes enquanto o personagem andava; o que muda é o *estado*. E o clip
da caminhada (`SH_AR_S_MOV`) **não vem do registro**: vem da escolha do
próprio conjunto de animação (`0x0017E280`), que olha o corpo de movimento
(`actor+0x278`).

Ou seja: **o registro diz o que o corpo está fazendo, e o conjunto de animação
diz como ele está se movendo.** Por isso o corpo do parceiro precisa de duas
coisas — o registro com a pose, e o movimento — ou o clip pedido pelo nome
(`0x0017F990`).

Três coisas que a investigação mediu e que mudam o desenho:

- **Sem arma, o estado é respeitado.** Um ator sem arma (`actor+0x29C = 0`)
  vai direto à escolha do clip, porque o caminho do corpo e da arma é o que
  sobrescreveria o estado. É o caminho mais curto da rede até os ossos.
- **Sem controlador de IA, o ator vivo não anima.** O tick do ator volta
  antes do tick da animação quando `actor+0x324` é nulo. O corpo precisa de
  um slot do gerenciador de IA com o índice do cérebro em −1, para a IA não
  pensar.
- **Com o par de identidade em 0/0, o corpo não é um objeto de script.** O
  script nunca pega o handle dele, e o matcher de objetivos, que só percorre
  o bus de eventos e a tabela de objetivos, nunca o casa. A missão não vê o
  corpo.

## 6. O que o portão encontrou (a corrida e os enganos)

O portão das duas instâncias é o que mede o comportamento de verdade, e ele
achou coisas que a leitura do código não achou. Todas estão corrigidas:

- **A sessão publicava de duas threads ao mesmo tempo.** O dano de um ator é
  publicado da thread do motor, dentro da rotina de dano, e os eventos do
  script do level são publicados da thread que desenha. A lista do que não
  foi acuse de recibo e o número da sequência são compartilhados, e não
  estavam sob uma trava: duas threads empurrando para o mesmo vetor
  corrompem o heap. O teste que publica de duas threads ao mesmo tempo
  aborta com `double free or corruption` contra o código antigo.
- **O convidado descartava o evento repetido sem responder.** O host reenvia
  o que não viu ser acuse de recibo, então um acuse perdido virava um
  reenvio eterno, e o contador de eventos descartados crescia sem parar.
- **A inbox da missão encheu com dano.** A missão enfileirava todo evento do
  host e jogava fora o que não usava; o dano de um ator ocupava o lugar do
  evento de uma missão, e sessenta e quatro acertos eram suficientes para
  empurrar o evento de uma missão para fora.
- **O convidado vazava a memória do motor.** Cada evento replicado tomava
  272 bytes do espaço do guest e não devolvia. O motor copia o nome, o texto
  e a posição para o slot dele, então o bloco pode voltar para a heap do
  guest. A missão conta o que tomou e o que devolveu, e o portão compara os
  dois números.
- **O gancho do frame tick da missão era código morto.** A função que só
  incrementa o contador de frames (`0x000BE550`) nunca é chamada: quem
  conta os frames é o laço principal (`0x0020F6A0`). Hookar a função morta
  não dava tick nenhum, e a missão dependia de outro caminho.
- **Um evento existia fora da rodada.** O host publicava a mudança do
  estado dos objetivos enquanto o level ainda carregava; o convidado aplicava
  e contava, e o host não. As duas sides discordavam do número de eventos e
  o portão acusava divergência onde não havia.
- **O próprio portão media a execução errada.** Ele escrevia em caminhos
  fixos de `/tmp` e usava uma porta e um display X fixos: duas execuções ao
  mesmo tempo se misturavam, e uma derrubava a janela da outra no meio da
  fase. Agora cada execução tem um diretório temporário, uma porta e um
  display seus.

## 6b. O crash: a corrida entre duas threads

O co-op morria em cerca de **um run em quatro**, com o heap corrompido. A
assinatura enganava: o crash caía no **cache de shaders** do renderizador
(`src/d3d/d3d8.cpp:104`) e no **texto dos prompts**
(`src/game/prompts.cpp:44`), a léguas do código que o causou. Um heap
corrompido aparece longe da causa.

A causa: a camada de mundo e a de missão guardam estado que **duas threads**
tocam — a thread do motor publica o dano e as ativações, e a thread que
desenha monta o snapshot e aplica o que chega. O pior era
`World::host_activations_`: um `std::vector` de `std::vector`, crescido pelo
script do level do convidado na thread do motor **e** pela palavra de
ativação do host chegando na thread de desenho. Dois threads empurrando no
mesmo vetor corrompem o heap. Era o mesmo bug que a sessão tinha, um vetor
mais abaixo.

A correção: contadores e flags atômicos, os contêineres compartilhados sob o
lock, e o publicador **copiado** sob o lock e **chamado** com ele solto, para
a ordem de locks nunca cruzar (mundo → sessão → rede).

E uma correção de segurança de memória de verdade: o *set-position* do motor
escreve na matriz do ator **e na sua caixa**, então só é chamado num ator
**vivo**. O slot de um ator morto ou reciclado pode já pertencer a outro
objeto.

O segundo crash, pego no gdb: o convidado morre no *attach* da animação do
motor (`0x0017E420`) lendo `+0x14` do **descriptor** do ator
(`actor+0x320`) sem teste de nulo — o descriptor é zero. É o mesmo crash do
corpo do parceiro, e ele diz o que falta: **o corpo precisa de uma unidade do
level de verdade**.

## 6c. A revisão

Um agente leu o código do co-op commitado e procurou o que estava errado.
Onze achados, e a maioria era séria:

- `StartRound` limpava a lista de eventos não-confirmados e zerava o
  contador de sequência **sem o lock**, enquanto a thread do motor publica
  sob ele — a mesma corrupção de heap que já tinha sido paga uma vez, e
  ainda podia rolar a sequência para trás e fazer o convidado descartar um
  evento para sempre;
- o dano que ficava esperando o ator era reenfileirado **no fim**, e o
  convidado aplicava os eventos fora de ordem — e a cadeia de morte do
  motor não é segura fora de ordem;
- o casamento do "gêmeo" na camada de missão olhava só a **cabeça** da fila:
  um evento local sem par envenenava a fila para sempre, o convidado
  contava cada objetivo **duas vezes** e terminava a fase sozinho;
- o hash do nome cobria `length-1` bytes; o motor hasha o nome inteiro;
- o contador de divergência contava um buraco que o reenvio fechava, e o
  gate reprovava a rodada por isso;
- o *fallback* do dano casava atores pelo **ponto de impacto**, que não é
  onde o ator está;
- a barreira de carga dependia de **um único datagrama**: perdido, o par
  ficava no lobby para sempre, e o timeout não salvava, porque o convidado
  continuava dando ping;
- um snapshot que não cabia era enviado **truncado**, e os atores que
  faltavam ficavam faltando para sempre.

E uma correção de fundo: **a memória do motor é lida na thread do motor e
copiada** — a thread que desenha trabalha sobre a cópia.

O que a revisão confirmou como certo: **todos os offsets** do motor
(reverificados um a um no código recompilado), e as invariantes do
protocolo — o convidado nunca é fonte, o lock nunca é segurado durante um
envio, um evento repetido é aplicado uma vez e reconfirmado, a camada de
mundo nunca escreve num ator morto ou reciclado, e as guardas de
`Current()` impedem que a memória do motor seja tocada na thread de
desenho.

## 7. O que está Explicitamente fora de escopo ainda

- **Nenhum ator real se move: o parceiro ainda é cinemático.** O convidado
  manda os eixos, o host drena a intenção no tick, responde com a sequência
  aceita e o frame, e integra a mesma intenção numa **pose que o host
  possui**: o delta do mouse vira ângulo uma vez (o pitch limitado a ±70° e
  o yaw embrulhado em ±180°, que são limites do motor), e o stick vira
  velocidade e deslocamento a cada frame, com o vetor normalizado para que a
  diagonal não ganhe velocidade. O host publica as **duas** poses — a dele
  (`player=0`, lida do jogador do motor, com a velocidade medida da posição
  porque a velocidade do motor está em `actor+0x2D8` e o jogador local não é
  um ator do manager), a cada frame da missão, e a do convidado (`player=1`,
  a integração), quando muda e pelo menos a cada 15 frames — e o corpo do
  parceiro segue a que é dele, nos dois lados. **Medido:** numa execução
  de duas instâncias, o host publicou `pos=-4.228,-0.333,52.602` e o corpo
  do convidado estava em `pos=-4.228,-0.333,52.602`, e o portão passa. O
  parceiro, porém, é um **participante cinemático**: não é um ator do motor,
  não colide, o gerenciador de atores não o conhece e o script do level não o
  vê. E a velocidade de um stick cheio (6,24 unidades/s) é **provisória**: o
  código que transforma o pad na velocidade do protagonista não foi encontrado
  na imagem recompilada, e o número é a caminhada que a sonda de animação
  mediu (0,208 unidades por frame a 30 FPS). Os graus que um count do mouse
  vale (0,05°) são da recompilação, não do motor; o zoom da mira do parceiro
  é desconhecido do host, então a pose usa a escala um; e a polaridade de um
  pad físico não está confirmada pelo código de polling, então o host segue o
  caminho do teclado. E a IA não tem um caminho guardado para o parceiro: a
  sonda mediu zero ponteiro para o protagonista e zero para o corpo do
  parceiro no controlador da IA (§4.1) — o alvo da IA é escolhido por outro
  caminho (percepção, posição, ou o próprio registro do ator), então o ator
  novo precisa passar pelo mesmo caminho de percepção que o protagonista usa.
  Falta criar no host um ator de verdade
  para o convidado — com corpo de física e com identidade de script, para
  que ele passe por esse mesmo caminho — e fazer esse ator
  **obedecer à pose**.
- **O tiro do host não foi exercitado em uma partida.** O caminho existe e o
  convidado não aplica mais o dano do próprio tiro, mas nenhuma execução de
  duas instâncias mostra o convidado acertando um inimigo do host e a morte
  atravessando. Também falta o que a etapa pede: verificação de cadência e de
  munição.
- **A barreira da saída não foi exercitada em uma partida.** A rotina nativa
  é retida e só se abre quando os dois pedem; nenhuma captura mostra os dois
  na saída e a fase terminando pela chamada nativa.
- **O corpo do parceiro** (camada 3): o corpo **existe e anima** nos dois
  lados — ele nasce com o seu próprio controlador de animação, escolhe o seu
  clip, e troca para o clip do disparo (`SH_AR_S_103`, estado 7) no instante em
  que o tiro do parceiro chega. Ele é feito com o ator do pool do manager e
  **entra na lista de vivos do motor**, então o motor o desenha, e a
  identidade fica 0/0, para o script nunca pegar o handle dele e o matcher de
  objetivos nunca o casar. O que falta: como ele é um ator de verdade, o
  broadphase tem o collider dele, e os callbacks de raycast não honram
  `actor+0x3AF` — o hook de `0x001CDDE0` exclui só o collider do corpo, e os
  atores de campanha mantêm o comportamento completo do motor. **Observado:**
  numa execução de duas instâncias os dois lados criam o corpo — o mesmo
  ator, o mesmo anim set e a mesma unidade — e o clip do corpo troca dezenas
  de vezes. O que falta: o corpo é apresentação, ele segue a pose que o host
  confirmou (a local no host, a publicada no convidado) e não há volta ao
  relato do cliente — mas ele não tem corpo de física, não colide, a
  identidade 0/0 o esconde do script do level, e o controlador da IA não
  guarda ponteiro para ele. Nenhum
  ator de verdade obedece à pose.
- **O clip do corpo não é o clip do motor**: o motor inicializa os treze
  registros de osso do clip com `1.0f` nos dois campos de escala
  (`sub_00016300` → `sub_00091BA0`), e o corpo só o zera. O tamanho do clip
  é o do motor (foi o que matava o processo), e o attach inicializa a pose e
  o estado da mistura, mas os registros de osso ficam com valores diferentes
  dos do motor. Isso é um risco de valor errado, não de falha: o corpo
  sobreviveu a execuções de quatro minutos.
- **A vida do jogador**: hoje é local em cada processo, com o PvP desligado.
  É uma decisão, não um acidente, e está escrita em `MODE.md`. A vida dos
  **atores** da campanha é outra coisa: no convidado ela é do host, e quem a
  escreve é o evento de dano, não o snapshot (ver §8).
- **O tempo**: o convidado continua nascendo uns dois segundos depois do
  host, porque o script do level do convidado reage a onde o jogador **dele**
  está. A replicação da ativação alinha a **identidade** (qual ator é qual),
  não o **quando**.
- **A reconexão**: se um par cai no meio da fase, a sessão acaba. É o
  comportamento natural e ainda não foi decidido o outro.

## 7.3 Como testar o pawn

O portão (`tools/dev_check.sh`) prova que as duas instâncias concordam. O
script `tools/coop_pawn.sh` prova o pawn:

```
tools/coop_pawn.sh                              # a caminhada e a parede
BLACK_COOP_TEST_DAMAGE=150 tools/coop_pawn.sh   # a perda do co-op
```

O primeiro mostra o partner com o lugar na tabela da IA e com o corpo de
física, a pose avançando enquanto a posição do ator fica parada na parede
(`blocked=1`), e a vida inteira. O segundo mostra a vida acabando, a missão
dizendo que o co-op se perdeu nos dois lados, e a rodada acabando.

Os instrumentos são os do projeto e valem para o que estiver rodando:

| a variável | o que faz |
|---|---|
| `BLACK_COOP_TEST_STICK=x,y` | empurra o stick do convidado, para o parceiro andar |
| `BLACK_COOP_TEST_DAMAGE=n` | o parceiro leva `n` de dano, uma vez |
| `BLACK_COOP_AI_PROBE=1` | a sonda da decisão da IA, com o alvo de cada controlador |
| `BLACK_COOP_PROBE_SOLDIERS=1` | os atores do level, com modelo, anim set, unidade e time |
| `BLACK_COOP_PROBE_DRAW=1` | o desenho dos personagens, e por que o portão não os mostra |
| `BLACK_COOP_BODY_PHYSICS=0` | desliga o pawn e deixa o fantasma |

**O que não se vê nos runs do portão:** os personagens **não são desenhados**
nesses runs (a flag do contexto de render é zero e o laço os pula), então o
parceiro aparece no log e não na tela. Ver o parceiro exige um run com o
render ligado.

## 7.2 O pawn: o parceiro como jogador no mundo do host

O parceiro deixou de ser um fantasma. No mundo do **host** — que é o mundo
onde a decisão importa — ele é um participante com corpo de física, com
colisão e com vida.

**O corpo de física não é um objeto de RenderWare e não precisa de modelo.**
É uma cápsula de dois floats no ator (`actor+0x308` e `actor+0x30C`), e o
tick do ator chama a física do motor com ela. E o tick **volta antes de ler
o modelo** quando o ator não tem controlador de IA — o corpo não tem, e o
tick do corpo é chamado com o controlador fora. Medido: com a cápsula e o
tick, nenhuma das duas instâncias caiu, e a física roda.

**A flag `anim+0x234` é o que faz o corpo andar.** O clip da caminhada não
vem do registro: vem da escolha do anim set, e a escolha só roda quando essa
flag está ligada — o construtor do motor liga, o corpo zerava. Sem ela o
corpo nunca pegava o clip da caminhada, e é a caminhada que é o movimento
da raiz que move um ator.

**A colisão é resolvida pelo mod.** `World::ResolveMove` lanza o raycast
estático do próprio motor entre onde o corpo está e onde a pose pede, e o
corpo para na parede. Medido: com o stick empurrado, a pose continua
avançando e a posição do ator fica parada na parede (`blocked=1` no log).

**A vida é do mod.** A vida do parceiro não é a saúde do ator: a saúde fica
presa em cem, para que o motor nunca mate o corpo e a rotina da morte — que
mexe nas flags da missão — nunca rode. O dano que chega ao pawn vem do
caminho de dano do mundo. Quando a vida acaba, a missão diz que o co-op se
perdeu (`Mission::Fail`, o evento novo `MissionFailed = 13`), o convidado
é avisado, e a rodada acaba dos dois lados. Medido de ponta a ponta com o
tiro sintético: o host diz `state=failed`, o convidado diz o mesmo, e a
rodada do host acaba.

O evento da falha sai pelo mundo (`World::PublishWorldEvent`) para que os
dois lados contem os eventos do mesmo jeito — foi um bug de verdade que o
portão achou, dizendo `host=8 guest=9`.

**O parceiro tem um lugar na tabela da IA e o time do protagonista.** O
lugar vem do alocador do próprio motor (`sub_001880C0`), e o time é o do
protagonista (`actor+0x39C`), para que os soldados tratem o parceiro como
tratam o jogador. A IA **não** procura o que atirar no mundo: a lista de
candidatos é feita à mão, em dois lugares só, e o mod oferece o parceiro
depois de o motor oferecer os seus, com a rotina do próprio motor.

**O que o level não diz.** Os soldados de Veblensk **nunca têm alvo** — nem
o protagonista, nem o parceiro — em noventa segundos de execução (medido: o
log de `ai_target` diz `target=0` para todo controlador). A oferta está lá e
não quebra nada, mas **este level não exercita o combate da IA**, então a
oferta não tem evidência nem num sentido nem no outro. A identidade 0/0 do
corpo fica: a IA nunca a lê, e ela mantém o script do level e o matcher dos
objetivos longe do parceiro.

**E o desenho.** Nos runs do portão os personagens **não são desenhados** — a
flag do contexto de render é zero e o laço os pula. Então o que o parceiro
parece não é uma pergunta que o portão responde.

## 7.1 O parceiro como ator de verdade: o que se mediu

O parceiro ainda é um fantasma: o motor não o ticka como ator, ele não tem
corpo de física e a IA não o percebe. O passo seguinte é um ator de
verdade no mundo do host. As três coisas que faltam são o corpo de
física, um movimento que o motor resolva, e a percepção da IA. O que
estava medido:

**O corpo de física não é um objeto de RenderWare.** É uma cápsula de dois
floats no ator (`actor+0x308` e `actor+0x30C`), e o tick do ator chama a
física do motor com ela. **O corpo do parceiro pode ter a física do motor
sem modelo nenhum**: o tick volta antes de ler o modelo quando o ator não
tem controlador de IA, e o corpo não tem. Medido: com a cápsula e o tick
ligados, nenhuma das duas instâncias caiu, e a física roda.

**Os ossos não estão no modelo.** Estão no controlador de animação e no
clip, por ator. Então dois atores com o mesmo modelo não brigariam pelo
esqueleto — mas o modelo **não deve** ser emprestado: o carregador escreve
o ponteiro do dono de volta no modelo, e a morte de um soldado soltaria o
modelo do corpo. (Emprestado, o corpo do parceiro usaria o modelo de um
soldado: a execução de 40 s não caiu e o level continuou andando, mas é um
duplo-livre esperando.)

**A flag que faz o corpo andar.** O clip da caminhada (`SH_AR_S_MOV`) não
vem do registro: vem da escolha do anim set, e a escolha só roda quando a
flag `anim+0x234` está ligada — o construtor do motor liga, o corpo
zerava. Com a flag ligada e a velocidade acima do limiar, o corpo escolhe o
clip da caminhada (medido: `SH_AR_S_MVI` entrou na linha do log).

**O movimento de ponta a ponta já existe.** Com o stick sintético
(`BLACK_COOP_TEST_STICK`), a intenção do convidado atravessa, o host
integra, a pose ganha a velocidade (6,24 unidades por segundo, o número
provisório da caminhada), e o corpo **anda pelo level** — de
`pos=-6.037,-0.333,50.060` até `pos=-27.746,-0.333,19.557`, a velocidade
constante. O que falta é o corpo de movimento (`actor+0x278`), que é o
que a escolha do anim set olha: é ele que o motor resolve contra o chão.

**A percepção pela IA é o bloqueio de verdade.** A IA só age sobre os
controladores da tabela dela (`ai+0x2B00`, 16 lugares). O controlador do
corpo está fora dela, e **ninguém do motor ticka o corpo** — o único
chamador direto do tick de ator é o tick do próprio jogador. Para a IA
perceber o parceiro, o corpo precisa de um lugar naquela tabela, e aí a
IA pode passar a atirar nele: a equipe do parceiro é uma decisão que ainda
não foi tomada.

## 8. Os cinco bugs que a fusão encontrou e corrigiu

**O clip do corpo era menor que o clip do motor.** O corpo dava ao
controlador de animação um clip de 0x200 bytes. O clip do motor tem 0x9D0: é
o passo do pool de clips do motor (`imul ecx, ecx, 0x9D0`,
`x86_recomp.39.cpp:17412`) e é o tamanho que o construtor do controlador de
animação pede (`mov edi, 0x9D0`, `x86_recomp.39.cpp:23276`). O clip não é um
registro pequeno: as doze matrizes da pose ocupam `clip+0x1D0` (12 x 0xA0 =
0x780 bytes, `x86_recomp.14.cpp:23408-23420`), a tabela dos tracks do clip
está em `clip+0x8C` (8 x 0x28, `x86_recomp.15.cpp:9656`) e o estado da
mistura em `clip+0x950..+0x9C8` (`x86_recomp.15.cpp:12731`). Com um clip
menor, o motor escrevia essas 0x780 bytes de matrices sobre as alocações que
vinham depois do clip, a cada frame; e o avanço do clip lia os ponteiros dos
seus tracks dessa memória corrompida — um deles era zero e o processo morria
ao dereferenciá-lo (`mov eax, [edx+0x118]` com `edx = 0`,
`x86_recomp.15.cpp:24654`). As duas instâncias caíam por volta de 35 s, e o
`LAYOUT.md` §12.5 atribuía a morte aos estados 10 e 11, o que a medição
desmentiu: o corpo estava no estado 1, o estado de pé, em todo frame. O clip
passou a ser alocado com o tamanho do clip do motor.

**A vida no convidado vinha do snapshot.** A camada de mundo escrevia a vida
do ator a partir do estado do host, a cada snapshot. Isso é uma corrida: o
snapshot pode chegar antes do evento de dano dele (e o dano entra duas vezes)
ou depois (e a vida volta atrás). Agora o snapshot **não** escreve mais a
vida: quem escreve é o evento de dano, que carrega a vida de antes e a de
depois do acerto, e o replay põe os dois valores em volta da chamada nativa.
Ou seja, no convidado só o evento de dano muda a vida de um ator.

**O corpo tomava o lugar de outro personagem na tabela do motor.** O attach
do controlador de animação registra o controlador na tabela global dos
controladores de animação, no lugar que o controlador reivindica
(`anim+0xAC`). O corpo não tem lugar nenhum: a tabela tem dezesseis
entradas e o level ocupa todas, e o corpo dirige a própria animação, então
não precisa de um lugar. Mas o attach escrevia assim mesmo, no lugar zero:
a medição mostrou o controlador do tipo de personagem que morava ali
(`2200177968`) trocado por outro, e o "controlador atual" do anim set
caindo de 3 para 0. O que o attach mexe na tabela é posto de volta
depois dele — o corpo é um fantasma que o motor não ticka, e a tabela
pertence aos personagens do level.

A outra ponta do problema é que o corpo não pode usar o construtor do
motor para o controlador (`sub_0017EAE0`): ele lê o global `[0x002D164C]`,
que é nulo no momento em que o corpo é feito, e morre nele. A medição
confirmou: `ctx=0x00000000` na criação do corpo.

**O controlador do corpo era menor que o do motor.** O corpo dava ao ator
um controlador de 0x284 bytes, com três campos escritos nele. Mas o bloco é
entregue ao código nativo: o ator o carrega em `actor+0x324` enquanto o
corpo anima, e a escolha do anim set o lê ali. Um controlador do motor tem
0x1FE0 bytes — é o passo da tabela de controladores do motor (`ai_manager +
0x2B00`, 16 lugares) — e a decisão da IA o lê em `+0x1DB0`. Um bloco menor
que isso é lido para fora, do mesmo jeito que o clip era. O controlador do
corpo passou a ter o tamanho do do motor.

**O corpo do parceiro é um ator de verdade, e o raycast batia nele.** Como o
corpo entra na lista de vivos do motor, o broadphase ganha o collider dele, e
os callbacks de raycast não honram `actor+0x3AF`: um raio entraria na
travessia do esqueleto de um ator que é só apresentação. O hook de
`0x001CDDE0` exclui **apenas** o collider do corpo (o dono está em
`collider+0x34`) antes de o callback ler o modelo, e os atores de campanha
mantêm o comportamento completo do motor. É o que permite ao host validar o
tiro do convidado sem que o corpo do próprio convidado barre o raio.
