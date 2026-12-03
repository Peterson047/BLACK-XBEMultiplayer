# Co-op: engenharia reversa com o Ghidra

O que a descompilação do BLACK mostrou e que serve ao co-op. Cada item diz a
função de onde veio; as provas estão no pseudo-C que o script gera. O plano e
as decisões estão em [COOP-PLANO.md](COOP-PLANO.md); os offsets antigos, em
[achados](COOP-FINDINGS.md) e em `.agents/teamwork/coop/LAYOUT.md`.

Data: 2026-10-22. Feito numa sessão paralela à principal, só com leitura: nenhum
código do jogo foi alterado.

## 0. As ferramentas

| O quê | Onde |
|---|---|
| O PE do jogo para o Ghidra, com as 15042 funções recompiladas como exports (`sub_XXXXXXXX`) | `out/ghidra/black.exe` (`python3 -I <recomp>/tools/symbols/xbe2pe.py config/game.toml out/ghidra/black.exe`) |
| O projeto do Ghidra, já analisado | `out/ghidra/proj` (ignorado pelo git) |
| O repositório oficial do recomp, com o `xbe2pe.py` e o harness headless | `/home/peterson/Documentos/GitHub/XboxXBERecomp` |
| Descompilar funções e ver quem as chama | `tools/ghidra/decompile.sh 0x001AB2F0 0x001AB380` |
| Achar strings e quem as usa | `tools/ghidra/strings.sh '(?i)objective'` |

O Ghidra é o 12.2, em `/home/peterson/Downloads/ghidra_12.2_PUBLIC_20261016/ghidra_12.2_PUBLIC`
(`GHIDRA_HOME` muda o caminho), com o `openjdk-25-jdk`. Os scripts rodam em
modo headless e somente leitura, então podem rodar ao mesmo tempo que um build.

Cuidado ao ler o pseudo-C: as funções recompiladas usam registradores como
argumento, e o Ghidra os mostra como `unaff_EDI`, `in_EAX` e afins. Os offsets
que o Ghidra calcula com índice (`param_2 * 0xc + 0xfb0`) às vezes saem
desalinhados (`+0xfaf`, `+0xfb3`): leia como o campo alinhado mais próximo.

## 1. A percepção da IA (o que a sonda `ai_target` lia errado)

**A IA não guarda um ponteiro para o alvo.** Ela guarda o *lugar* do ator numa
tabela global e uma máscara de bits com esses lugares.

### A tabela de lugares (`ai = [0x002D1988]`)

- `sub_001880C0` aloca um lugar: a máscara de ocupados fica em `ai+0xFA8`, e cada
  lugar `i` é um registro de 12 bytes em `ai+0xFAC + i*12`: `+4` é o tipo da
  entrada (0 = ator) e `+8` é o **ator**. Ou seja: `kind = ai+0xFB0+i*12`,
  `actor = ai+0xFB4+i*12`.
- **São 32 lugares** (`while (i < 0x20)`), e a alocação devolve `-1` quando a
  tabela enche. O índice é o que vai para `actor+0x378`. (O corpo aceita `slot < 64`,
  mas o alocador nunca passa de 31, então não há colisão de bits.)

### O sensor do controlador (`sensor = controller + 0x160`)

`sub_001A7930` (pôr um alvo no sensor) e `sub_001A7810` (tirar) mostram:

| Campo | Offset no sensor | No controlador | O quê |
|---|---|---|---|
| 3 registros de alvo, 0x60 bytes cada | `+0x000` | `+0x160` | `rec+0x00` = lugar do alvo (−1 vazio), `rec+0x0C` = pontuação (float), `rec+0x06` / `rec+0x07` = flags (`+7` = é o jogador, tipo 2), `rec+0x10` = tempo |
| índice do alvo atual (0..2, −1 nenhum) | `+0x120` | **`+0x280`** | o registro que o soldado está atacando |
| máscara de lugares no sensor | `+0x124` | `+0x284` | o bit `1 << lugar` |
| modo do sensor | `+0x12C` | `+0x28C` | ver abaixo |
| o controlador dono | `+0x130` | `+0x290` | |

Portanto o alvo de um soldado é:

```
idx  = controller+0x280            ; -1: sem alvo
slot = controller+0x160 + idx*0x60 ; o lugar
alvo = [0x002D1988] + 0xFB4 + slot*12
```

A sonda atual lê `controller+0x1EF0+0x10`, que não é nada disso: é por isso que
deu `target=0` em todas as execuções, mesmo com os soldados atirando (§4 do
plano mediu dano real no protagonista).

`controller+0x280 != -1`, que `COOP.md` usa para "confirmar o par ator e
controlador", é na verdade **"este soldado tem um alvo"**.

### Quem entra no sensor

`sub_001AB2F0` (visão) e `sub_001AB380` (som) testam o candidato (`EDI` / `ECX`):

1. outro time: `candidato+0x39C != (controller+0x8C)+0x39C`;
2. vivo: `candidato+0x384 == 0`;
3. visão: dentro do volume do sensor (`sub_0018B140`: a caixa em
   `ator+0x130..0x148`, transformada pela matriz `ator+0x70`); som: o bit em
   `controller+0x72C`.

E `sub_001A7BD0`, que procura o lugar do candidato e o põe no sensor, filtra
pelo **modo do sensor** (`controller+0x28C`) e pelo tipo do candidato
(`+0xC4`):

| modo | quem entra |
|---|---|
| 1 | **só atores de tipo 2** (o protagonista) |
| 2 | todos **menos** o tipo 2 |
| outro | todos |

**Consequência para o pawn:** o corpo do parceiro é criado com `actor+0xC4 = 1`
(soldado). Um soldado no modo 1, que caça só o jogador, **nunca** vai mirar no
pawn. Para a IA tratar o parceiro como trata o jogador, o pawn precisa ter tipo
2 ao menos enquanto a IA decide, ou o filtro precisa ser estendido para ele.
Isso precisa de medição: o tipo também decide caminhos de render e de dano
(`sub_000DF120` e `sub_001CDDE0` tratam os tipos 3, 4 e 7 à parte; o tipo 2 é o
protagonista).

## 2. O crash do clip (o soldado que morria a cada `SH_AR_S_003`)

### O mecanismo

`sub_0009AA80` é um **nó seletor da árvore de blend** de uma animação:

```c
n = *(char*)(node+1);                 // quantos filhos
for (each child) sub_000986F0(...);   // avalia os filhos
value = *sub_0009B3B0(*node->param);  // o parâmetro de seleção, um float
child = node->children[ftol(value)];  // SEM conferir o índice
return child->...;                    // filho nulo -> lê o endereço 2 ou 4
```

O índice do filho vem de um parâmetro float convertido em inteiro, sem
conferência. Os parâmetros moram num vetor de até 70 floats (`sub_0009B3B0`:
`this+id*4`, contagem em `this+0x118`, zerado ao crescer), e os nós escrevem
neles o próprio resultado (`sub_000986F0`). Um parâmetro de seleção com valor
fora da faixa do nó escolhe um filho que não existe. É a assinatura de todos os
crashes da F0 e da F2 (`host address 0x100000002` / `0x100000004`).

### De onde vem a variação ociosa

`sub_0017E280`, a escolha do anim set:

- só roda com `anim+0x234 != 0`;
- lê o controlador do ator (`actor+0x324`); um soldado (`+0xC4 == 1`) vivo, com
  um pedido de "fidget" em `controller+0x5C` ou parado (velocidade em
  `actor+0x2D8` abaixo de `[0x00288EBC]`), chama o método `+0x14` do anim set,
  que escolhe a variação pelo nome, e zera `controller+0x5C`;
- o clip é tocado pelo nome em `sub_0017E130`.

A correção da F2 (o corpo parado não chama a escolha) corta exatamente esse
caminho. O que **não** se sabe ainda: por que o seletor fica fora da faixa no
**soldado** e não no corpo. A hipótese é que o vetor de parâmetros que o nó lê é
o do controlador "atual" da tabela de animação (`[0x002D12C8]+0x8F8`), e o corpo,
ao tocar a variação pelo slot de outro tipo, deixa o parâmetro de seleção com o
valor da árvore dele. Para fechar: descompilar `sub_0009B360` / o chamador de
`sub_0009AA80` e ver qual `this` é passado.

### A construção do clip

`sub_000925F0(clip, clip_table, anim, flag)` aloca as matrizes da pose (16 floats
por osso, iniciadas com a identidade), a tabela de tracks (`clip+0x58`, 0x78
bytes) e o vetor de ossos (`clip+0x70`). Ela lê `clip+4` (a tabela de clips do
anim set) e `[clip+4]+0x18/+0x1C/+0x30` (número de tracks, tracks, duração).

## 3. A missão

### Os objetivos

O registro de um objetivo tem 12 bytes: `+0` o descritor, `+4` a contagem
feita, `+8` o estado (0 inativo, 2 ativo, 3 feito).

O descritor:

| Offset | O quê |
|---|---|
| `+0x00`, `+0x04` | a chave do objetivo (o par que o script usa para achá-lo) |
| `+0x10` | o texto |
| `+0x14` | a contagem alvo (`char`) |
| `+0x15` | flags: bit 0 = **primário que termina a fase**; bit 1 = texto do mundo (`[0x002D45D8]`); bits 2..5 = os tipos de aviso do HUD (`sub_0012B8E0`) |

- `sub_001C2290` é um **método de uma ação do script do level** (vtable em
  `0x0028EB34`). A ação carrega `{chave_a, chave_b, valor, modo}`: o modo 0
  chama `sub_001BA770(a, b, 1)` (ativa o objetivo); o modo 1 chama
  `sub_001BA710(a, b, valor)`, que procura o objetivo com essa chave e chama
  `sub_001BA430` (avança).
- `sub_001BA710` só age com o modo de jogo de gameplay ativo
  (`[0x002D45F0]+0x21070 == [0x002D45F0]+0x20F78`).
- `sub_001BA430` conta, publica os avisos (`sub_0012C250` feito,
  `sub_0012C1D0` progresso) e, num primário com o bit 0, chama o método `+0x18`
  do modo de jogo atual: **é o fim da fase**, a chamada que a barreira de saída
  segura.

**Consequência:** um objetivo avança por uma *ação do script*, que é disparada
pelo script do level de cada processo. Para os dois lados avançarem juntos,
basta replicar a chamada `sub_001BA710(a, b, valor)` com a chave: a chave é a
mesma nos dois processos (o mesmo `LevelDat.bin`). É mais estreito e mais
confiável que replicar o barramento de eventos inteiro.

### O barramento de eventos nomeados

`sub_0012B790` põe um evento no barramento: nome (0x7F bytes) em
`bus+0x10E4 + i*0x100`, texto em `bus+0x1164 + i*0x100`, posição em
`bus+0x940 + i*16`, contagem em `bus+0x9C0 + i*4`. **É um anel de 8 entradas**
(`+0x1964` início, `+0x1966` próximo, `+0x1968` quantos): o nono evento antes
do consumo sobrescreve o mais antigo. Um replay do host que injete muitos
eventos de uma vez perde eventos. Quem chama: os avisos de objetivo
(`sub_0012B8E0`, `sub_0012C1D0`, `sub_0012C250`) e outros cinco.

### Os modos de jogo e a falha nativa

- O modo atual é `[0x002D45F0]+0x21070`. O de gameplay é `+0x20F78`; o do
  front-end, `+0x20220`.
- `sub_0020C630` é a entrada do estado **MissionFailed** (vtable em
  `0x002952F4`): escreve `[0x002D45F0]+0x210C0 = 3`, marca `[0x002D45D4]+0x922`
  e abre a tela `MissionFailed` do front-end (`sub_00122330(menu, 4)`). O jogo
  pausa: é o convidado "congelado" que a F2 viu depois de morrer.
- As opções da tela são `RestartMission`, `ContinueMission` e
  `QuitFromMissionFailed` (`sub_00124810`).

**Consequência:** hoje o co-op declara a falha no log (`Mission::Fail`), mas só
o lado que morreu mostra a tela nativa. Para os dois lados mostrarem a mesma
coisa, o outro lado deve entrar no mesmo estado. O caminho é chamar a mesma
transição que leva a `sub_0020C630`, que ainda não foi achada. E o reinício
(`RestartMission`) recarrega a fase num lado só: precisa virar uma decisão do
host.

## 4. A "interação" que é impacto de bala

**`sub_001BAA40` não é "o jogador usou um objeto".** O mod a trata assim
(`coop_mission.cpp`, `OnInteraction`), mas ela só é chamada de `sub_001DB910`,
que é o trajeto e o impacto de um projétil (`sub_001E2520` / `sub_001E2630` →
`sub_001DB910`, com raycast, perda de dano pela distância e penetração). Ela
enfileira até 36 impactos de 0x30 bytes em `obj+0x20`: posição (16), direção
(16), `+0x20` o objeto, `+0x24` o dano escalado, `+0x28` o tipo, `+0x2C` ativo.

Por isso os logs da F2 mostram `coop: interaction epoch=1 type=0 pos=<vetor
unitário>` a cada tiro: o "pos" é a direção da bala. **O co-op está replicando
impactos de bala como se fossem interações.** Isso precisa sair, ou virar o que
realmente é (o impacto em destrutíveis, que o co-op talvez queira replicar).

O uso de objetos de verdade não foi achado nesta passada. No BLACK quase tudo
o que avança a fase é morte, gatilho de posição e destruição; as strings não
mostram um verbo de "usar" (o que existe são as coletas `FE_PICKUP*`).

## 4b. Os tiros do convidado que o host recusava

O raio nativo (`sub_001DAFF0(mundo, máscara, ignorado, ?, saída)`): o bit 1
da máscara testa os corpos dos dois jogadores (`world+0x49D8`, `sub_001C78D0`);
os bits `0x6F` percorrem os objetos do mundo com o callback `sub_001CDDE0`; o
terceiro argumento é o ator que o raio ignora (`raio+0x24`).

Medido numa execução de 120 s com o harness de combate, antes da correção, de
43 tiros do convidado o host aplicou 13 e recusou 14 por `blocked_by_world`, 13
por `no_live_target` e 3 por `host_trace_missed`. A correção em
`World::ProcessGuestHits`:

- a checagem de parede usa a máscara 2 (sem os corpos de jogador) e ignora o
  pawn, e o próprio alvo não conta como parede (o ponto do convidado fica no
  eixo do soldado, e o raio encontra a caixa dele antes);
- quando o raio do convidado não acerta o soldado onde o host o tem, o host
  tenta do olho do convidado até o peito e depois a cintura do soldado, desde
  que o ponto do convidado esteja a até 2,5 unidades dele, com a máscara 6. O
  raio nativo e a caixa de acerto continuam decidindo.

Depois, em duas execuções: 24 e 25 aplicados, 0 a 2 recusados por parede ou
erro, e 15 a 20 por `no_live_target`. As 19 mortes do host chegaram todas ao
convidado; o `no_live_target` que sobra são tiros num soldado que acabou de
morrer no host e cuja morte ainda está a caminho.

## 5. O que fazer com isto

| Achado | Ação no co-op | Fase |
|---|---|---|
| alvo = `controller+0x280` → sensor → tabela de lugares | refazer a sonda `ai_target` | F3 |
| sensor no modo 1 só aceita tipo 2 | medir o modo dos soldados de Veblensk; se for 1, o pawn precisa passar pelo filtro como tipo 2 | F3 |
| `sub_001BAA40` é impacto de bala | parar de publicar como interação | F6 |
| objetivos avançam por `sub_001BA710(a, b, valor)` | replicar essa chamada, com a chave | F6 |
| o barramento é um anel de 8 | não injetar rajadas de eventos | F6 |
| MissionFailed é um estado do modo de jogo | levar os dois lados ao mesmo estado; o reinício decide o host | F6 |
| o seletor da árvore de blend não confere o índice | fechar a hipótese do vetor de parâmetros antes de ligar o slot emprestado | F4 |

## 6. O que ainda falta olhar

- Quem chama a transição para `sub_0020C630` (a morte do protagonista →
  MissionFailed), para provocar a mesma transição no outro lado.
- O `this` de `sub_0009AA80` (o vetor de parâmetros), para fechar o crash do clip.
- O modo do sensor dos soldados de Veblensk em execução (`controller+0x28C`).
- O caminho de dano do protagonista (o tipo 2) e onde a vida chega a zero.
- As outras ações do script (a vtable em `0x0028EB34` e vizinhas): as que
  ativam atores e as de gatilho de posição, que são a fonte da divergência de
  tempo entre os dois lados.
