# A animação do parceiro: a camada de pose

Trabalho de 2026-10-26 e 2026-10-27. O corpo do jogador remoto passou de "um
soldado tocando as animações de NPC" para uma pose montada por nós a cada
frame, no esquema do CS 1.6: as pernas tocam a locomoção, o tronco segura a
arma, a mira vertical é procedural. Tudo vale nos dois lados (o host vê o
guest e o guest vê o host) e vem ligado por padrão desde 2026-10-27;
`BLACK_COOP_ANIM=0` desliga.

Resumo:

- **Onde:** um hook logo depois do tick de animação do próprio corpo
  (`Body::Animate`), escrevendo no buffer de pose que o render vai ler
  (`[clip+0x50]`). Nada reescreve a pose depois (medido: 0 escritas de fora
  em todas as execuções).
- **Pernas:** clipes de qualquer glTF/FBX, com retarget para os 25 ossos do
  soldado; andar e correr em 4 direções (diagonais por blend), uma fase só
  avançada pela distância percorrida (o pé não desliza).
- **Tronco e braços:** a pose que o jogo calcula para o soldado (o fuzil, o
  tiro, a troca de arma), presa ao quadril dos clipes. As armas do jogo
  encaixam porque a pose é a do próprio jogo.
- **Agachar:** procedural; o corpo desce pelo quadril e um IK de dois ossos
  dobra as pernas mantendo os pés no lugar. Vale em todas as direções.
- **Mira vertical:** procedural; a coluna dobra pouco, os braços giram nos
  ombros, a cabeça um pouco mais.
- **Rede:** nada novo. Usa velocidade, direção, pitch e a flag de agachado
  que já chegavam.

## 1. Como usar

```bash
tools/coop_window.sh 900
```

O arquivo de clipes é `assets/anim/body.bca` (fora do git, ver §6), achado
ao lado do executável ou numa pasta acima. Sem o arquivo, a camada não faz
nada e o corpo fica como antes.

| Variável | O quê |
|---|---|
| `BLACK_COOP_ANIM=0` | desliga a camada de pose (pernas, tronco, agachar, mira), ligada por padrão |
| `BLACK_COOP_ANIM_FILE=caminho` | outro arquivo de clipes |
| `BLACK_COOP_ANIM_UPPER=native\|<clipe>\|none` | o tronco: o do jogo (padrão), o de um clipe, ou o da própria locomoção |
| `BLACK_COOP_ANIM_AIM=coluna,braços,cabeça` | a divisão do pitch (padrão `0.12,0.64,0.4`) |
| `BLACK_COOP_ANIM_CLIP=nome` | toca um clipe só, no tempo dele (inspeção) |
| `BLACK_COOP_ANIM_TEST=vel,graus[,pitch[,agachado[,giro]]]` | força um caso: velocidade, direção no corpo (0 frente, 90 esquerda), pitch, agachado (1) e o corpo girado (para fotografar de lado) |
| `BLACK_COOP_ANIM_LOG_EVERY=n` | a linha `coop: anim what=drive` a cada n frames (padrão 120) |
| `BLACK_COOP_TEST_RELOAD=1` | o jogador local "recarrega" 2 s a cada 6 (o parceiro mostra) |
| `BLACK_COOP_BODY_TEST_UPPER=nome,…` | o parceiro toca clipes da camada de cima, um a cada 4 s (`=1`: os candidatos a recarga) |
| `BLACK_COOP_ANIM_LOG_HANDS=1` | as mãos no log (a pose do jogo e a recarga) |
| `BLACK_COOP_ANIM_CLIPS=1` | os clipes de cada anim set e cada clipe que começa a tocar (§3.2) |
| `BLACK_COOP_POSE_DUMP=1` | o esqueleto do corpo no log: pais, bind, posições |
| `BLACK_COOP_POSE_TEST=<osso>[:eixo[:graus]]` | o teste da etapa 1: gira um osso e os filhos |

As fotos de verificação usaram `tools/coop_shot.sh` com `LOOK=1 STICK=0,0` e
`BLACK_COOP_WARP=-6.5,-0.338,56.8` (os dois jogadores a 3 m; sem o warp os
dois nascem no mesmo ponto e a câmera fica dentro do corpo do outro).

## 2. O que se descobriu no jogo

Endereços do `out/ghidra/decomp/all.c` e de `generated/game/x86_recomp.*.cpp`.

### 2.1 A pose não é a do RenderWare

O XBE não tem nenhuma string de RpHAnim, RpSkin ou do RenderWare. O
esqueleto e a pose ficam no **clip** do controlador de animação
(`actor+0x328` → `anim+0x54`), num formato do próprio motor:

- **Dois buffers de pose.** `sub_000925F0` (o construtor do clip) aloca
  `nº_ossos × 0x80` bytes: dois buffers de N matrizes 4x4 (0x40 bytes),
  iniciados na identidade. `clip+0x54` é o início fixo, `clip+0x50` o buffer
  que a última avaliação escreveu, `clip+0x5E` (short) o nº de ossos.
  `sub_00091EB0` alterna `clip+0x50` antes de cada avaliação (medido: um flip
  por frame).
- **O avaliador da hierarquia** é `sub_00097410(clip, locais)` (cdecl): para
  cada osso, a rotação e a translação locais (0x20 bytes) viram matriz
  (`sub_0009C5E0`) e são multiplicadas pela do pai. A saída já está
  concatenada, **no referencial do ator**, vetor-linha (as linhas 0–2 são os
  eixos, a linha 3 a posição). O osso 0 é a raiz, com a escala uniforme de
  `clip+0x60`.
- **O esqueleto:** `[[clip+4]+0x1C] + (short)[clip+8] * 0x10` → `{nº de
  ossos, ponteiro para entradas de 8 bytes {pai, flags}, bind inverso,
  outro bloco}`. Os pais vêm sempre antes dos filhos.
- **O bind inverso** está em `skeleton+8`: 25 matrizes rígidas (0x40 cada).
  Invertidas, dão a pose de bind: uma **A-pose** simétrica, 1,62 de altura,
  frente +z, a mão da arma (23) no lado −x. `skeleton+0xC` é outra coisa (não
  são matrizes). `animset+0x34`, que o render também passa ao skinning,
  também não.
- **O render** (`sub_001C6150`) entrega `[clip+0x50]` aos materiais
  skinnados (tipos 5, 6 e 7 em `actor+0x34C`) **por ponteiro**; a malha vai
  para a lista de desenho em `sub_001C5B40` → `sub_0015A820`. Não foi achada a
  função que sobe a paleta para o shader; não precisou.
- **Só o tick escreve a pose.** `sub_00097410` só é chamado via
  `sub_00091EB0` ← `sub_00092190`, que tem quatro chamadores: o tick
  (`sub_001801B0`, que o corpo já bloqueia fora do próprio `Animate`), o
  attach (`sub_0017E420`, só na criação), `sub_00180180` e `sub_001BBCA0`.
  Um wrapper de `sub_00097410` contou as avaliações da pose do corpo fora do
  tick dele: **zero**, em todas as execuções, nos dois lados.

### 2.2 O esqueleto do soldado (25 ossos)

| osso | pai | o quê | bind (y) |
|---|---|---|---|
| 0 | – | raiz | 0 |
| 1 | 0 | pelve | 0,985 |
| 2 | 1 | base da coluna (no lugar da pelve) | 0,985 |
| 5 → 8 → 11 | 2 → 5 → 8 | coluna, coluna 2, peito | 1,07 / 1,19 / 1,32 |
| 14 → 15 → 18 | 11 → 14 → 15 | pescoço, cabeça, topo da cabeça | 1,48 / 1,54 / 1,62 |
| 3 → 6 → 9 → 12 | 1 → … | perna direita (−x): coxa, joelho, tornozelo, pé | 0,92 / 0,53 / 0,12 / 0,03 |
| 4 → 7 → 10 → 13 | 1 → … | perna esquerda (+x) | |
| 16 → 19 → 21 → 23 | 14 → … | braço direito: clavícula, ombro, cotovelo, mão (a arma) | |
| 17 → 20 → 22 → 24 | 14 → … | braço esquerdo | |

As clavículas são filhas do **pescoço**, não do peito. A arma pendura do
osso 23 (medido antes no `PlaceGun`).

### 2.3 As armadilhas da pose do jogo

- **A 4ª coluna das matrizes não é (0,0,0,1).** O jogo guarda outro valor ali
  (medido: `w=0,772` no osso 5, `0,419` no 14). Uma rotação em torno de um
  pivô feita com essas matrizes gira em torno do ponto errado: foi isso que
  dobrou e esticou o tronco na mira vertical quando o tronco passou a vir do
  jogo (com os braços de um clipe, matrizes nossas, a mira funcionava). A
  camada zera a coluna ao copiar a pose nativa. O `PlaceGun` já fazia isso
  (`Affine`).
- **O desfazer de NaN do tiro devolve a nossa pose ao buffer.** O clipe de
  tiro (`SH_AR_S_103`) gera NaN; o `Animate` restaura o buffer salvo antes do
  tick, que contém o que a camada escreveu no frame anterior (com a mira). Na
  sessão de jogo isso aconteceu frame após frame enquanto o jogador atirava,
  a camada lia a pose restaurada como se fosse a do jogo e somava a mira de
  novo: o tronco girava 360°. Agora o `Animate` avisa (`PoseRestored`) e a
  camada usa a última pose nativa limpa. Por que o tiro gera NaN (o tempo do
  clipe chega a 61,6 no primeiro frame) **não foi investigado**.
- **Nem todo tick avalia a pose.** Numa execução, 1051 avaliações em 1200
  frames. Sem avaliação, o buffer guarda o que a camada escreveu; ler de novo
  somaria. A camada guarda a última pose nativa limpa (pelo contador de
  avaliações) e trabalha sempre a partir dela.
- **A mira nativa escolhe o clipe; não inclina pelo pitch.** O método do
  estado 13 é `sub_0017CAF0` (vtable do anim set em `0x28D0B8`, `+0x28`; o
  tiro 7 é `+0x30` → `sub_0017B740`, `S_103`). O `+0x08` do registro (`P08`)
  não é o pitch: é o ângulo até o alvo na horizontal (−180..180), e só
  escolhe a variante (faixas em 55°, 115° e 120°, constantes em
  `0x295EEC/EE0/C98`). A variante depende do controlador: `+0x40`
  (agachado) dá `C_160/161`; `+0x4A` (em movimento) dá `S_150/151/160/161`,
  o fuzil apontado; sem os dois, `S_162/163`, o fuzil baixo na cintura.
  O `Body` escrevia o pitch ali, o que só trocava de variante; com a camada
  ativa vai 0 (`DrivesAim`), que é `S_160`, à frente. A suspeita antiga de
  "pitch aplicado duas vezes" não era isso: era a 4ª coluna das matrizes.
- **O tronco do jogo vem girado.** A pose de pé do soldado tem o tronco ~40°
  girado na vertical em relação aos pés e inclinado para a frente. Com as
  nossas pernas apontando para a frente, a cintura torce; ficou aceitável.

### 2.4 Bugs antigos achados no caminho (corrigidos)

- **`PlaceGun`/`PlaceHead` liam `clip+0x54`**, que em metade dos frames é a
  pose do frame anterior, e percorriam 80 ossos num buffer de 25. Agora leem
  `clip+0x50` com a contagem real (`clip+0x5E`).
- **Estouro de heap no desfazer de NaN.** O `Animate` salvava e restaurava 80
  ossos (0x1400 bytes) a partir de `clip+0x54`, num buffer de 2 × 25 ossos
  (0xC80): 0x780 bytes escritos além da alocação a cada `clip_nan_undone`.
  Agora usa o tamanho real.

## 3. A camada, passo a passo

Em `pose_layer::AfterBodyTick` (`src/game/coop_pose.cpp`), chamado no
`Body::Animate` logo depois do tick, quando o tronco é o do jogo:

1. **Locomoção** (`anim::Locomote`, `src/game/coop_anim.cpp`): a velocidade da
   rede é seguida em ~1/6 s (ela pula entre amostras: 4,4 → 0,2 → 2,2), a
   direção do movimento no referencial do corpo em ~1/10 s. Parado abaixo de
   0,3 u/s, andando pleno acima de 0,9. Peso por direção entre frente,
   esquerda, trás e direita; andar ↔ correr pela velocidade natural de cada
   clipe. Uma fase só para todos os clipes em movimento, avançada por
   `distância / passada misturada`. Um clipe que falta cai no `_fwd` do
   mesmo passo e depois em `walk_fwd`.
2. **Retarget** (`anim::BuildPose`, `src/game/coop_anim_pure.h`): para cada
   osso guiado, o giro do osso da fonte desde o repouso dela, no mundo
   (`delta`), aplicado sobre o bind do soldado, depois de alinhar a direção
   do osso no repouso da fonte com a do bind (`align`: uma T-pose guia a
   A-pose). As posições são as do soldado: cada osso pendura do pai no
   offset do bind, então as proporções não mudam. A altura do quadril vem do
   clipe, em proporção.
3. **Tronco do jogo:** os ossos 2, 5, 8, 11, 14, 15, 16–24 vêm da pose nativa
   (sem a escala da raiz, com a 4ª coluna limpa), deslocados para que a
   pelve nativa caia na pelve do clipe.
4. **Agachar:** a flag de agachado (bit 2 de `flags`, a altura do olho abaixo
   de 1,35 m) é seguida em ~1/8 s; o corpo desce `0,32 × altura do quadril`,
   o IK de dois ossos (`anim::TwoBoneIK`) leva cada tornozelo de volta para
   onde o clipe o pôs (o joelho dobra para o lado em que já dobra, o pé
   mantém o giro) e o tronco inclina 15°.
5. **Mira vertical:** o pitch é seguido em ~1/20 s e limitado a ~70°. A
   coluna gira 12% por osso (5, 8, 11; ~25° no limite); os dois braços giram
   64% em torno da linha entre os ombros (19 e 20), então o fuzil gira com as
   duas mãos; a cabeça gira 40% a mais. Medido de lado: a mira inteira na
   coluna deitava o tronco; girar o pescoço com as clavículas esticava o
   peito.
6. **Recuo do tiro:** cada tiro que o corpo mostra (o pulso do `Body`,
   `BodyMotion::shots`) soma um tranco que decai (10/s, ~metade em 70 ms) e
   se acumula numa rajada até 1,6. Uma unidade dobra o tronco ~6° para trás
   a partir do meio da coluna (osso 8) e o deixa voltar, sobe o cano ~2° e
   empurra os braços 1,5 cm para trás — tudo nos eixos do próprio tronco (a
   linha entre os ombros e a frente perpendicular a ela). O tronco do jogo
   fica girado ~40° na postura de tiro; um tranco no eixo lateral do ator o
   rolava de lado (visto no jogo: um balanço lateral depois de cada tiro).
7. **Recarga procedural** (a mesma para toda arma, por enquanto): com a
   flag de recarga (bit 3), o fuzil rola ~20° e baixa o cano ~10° na mão
   direita (os dois braços giram nos ombros), e a mão esquerda, pelo IK de
   dois ossos (20, 22, 24), sai do guarda-mão, vai ao pente (um terço da mão
   direita até o guarda-mão, 6 cm abaixo), puxa 16 cm, vai ao cinto, volta
   com o pente, encaixa e volta ao guarda-mão (`kReloadKeys`, 2 s). Se a
   recarga dura mais, a mão espera no pente; quando a flag acaba, o peso
   (8/s) traz tudo de volta. Medido headless (`BLACK_COOP_TEST_RELOAD=1`):
   a mão chega aos alvos (erro < 4 mm) e sai até 42 cm do guarda-mão.
8. Tudo vai para debaixo da raiz do jogo (o osso 0) e é escrito em
   `[clip+0x50]`. Um frame com algum número não finito não é escrito.

O `PlaceGun` e o `PlaceHead` rodam depois e leem a pose final, então a arma
e a etiqueta do nome seguem a mão e a cabeça.

### 3.1 Mirar e atirar em movimento

Antes, enquanto o corpo andava, o `Body::Animate` pulava a troca de estado
nativa e pedia a caminhada (`SH_AR_S_MOV`, o fuzil carregado na corrida):
correndo e atirando, o tronco era o da corrida. Com a camada ativa
(`DrivesAim`) as pernas são dos clipes, então o jogo só dá o tronco:

- atirar usa o estado de mira (13), não o de tiro (7): o clipe de tiro
  `SH_AR_S_103` vai a NaN e o desfazer dele devolvia a pose da camada ao
  buffer; o "chute" do tiro é o recuo procedural (passo 6);
- mirando ou atirando, a troca de estado roda também andando, e a escolha de
  caminhada nativa não é pedida (ela poria o fuzil da corrida de volta);
- o controlador fica marcado em movimento (`+0x4A`) antes da troca, para a
  mira escolher o fuzil apontado (`S_160`) também parado: parado, o jogo
  escolhia `S_162`, o fuzil na cintura (visto no jogo: atirava em guarda
  baixa);
- o clipe de mira fica no primeiro quadro enquanto a mira dura: o `S_160`
  é a mira andando e balança o tronco com o passo (medido: a linha dos
  ombros em 47, 35, 48, 46, 38° ao longo do clipe; visto no jogo como um
  balanço lateral depois do tiro). Não depois que a mira acaba e o clipe
  ainda é o atual: congelado ali, ele nunca chega ao ponto que a troca para
  a pose de pé espera, e o corpo ficava em mira;
- a camada segue o giro horizontal do tronco nativo em ~1/3 s
  (`kTorsoYawRate`), o que apaga o balanço do passo dos clipes do jogo (na
  saída da mira: 47→34→46° antes, 47→43→47° depois) e ainda deixa uma troca
  de postura de verdade girar o tronco;
- a mira fica 1 s depois do último tiro (`kAimHoldSeconds`): a flag de tiro
  da rede é um pulso de 0,12 s, e sem isso a cada tiro de uma rajada o
  tronco entrava na mira e cortava de volta para a guarda baixa.

Medido headless (`BLACK_COOP_TEST_AIM=1`, `BLACK_COOP_TEST_STICK=0,0.7`): a
4,25 u/s com as pernas andando, o tronco ficou em `SH_AR_S_160/162`
(estado 13) o tempo todo, nunca em `S_MOV`, e nenhum `clip_nan_undone`.

### 3.2 Os clipes do soldado (para a recarga e o resto)

`BLACK_COOP_ANIM_CLIPS=1` lista no log o dicionário de clipes de cada anim
set e cada clipe que começa a tocar (nome, estado do registro, quem chamou).
O dicionário (`animset+0x5C`, lido por `sub_000B3430`): contagem em `+0`,
ponteiros para os nomes em `+4`, um byte por nome em `+8` (o nome casa com o
final do nome pedido, `sub_00179670`), entradas de 0x30 bytes em `+0xC` com a
**camada** em `+0x20`. O controlador nativo tem duas camadas: 0 o corpo, 1
por cima dele (dois pares de slots em `anim+0x90/0x94` e `+0x98/0x9C`, nomes
em `anim+0x5C` e `+0x69`).

O soldado com fuzil (prefixo `SH_AR_`) tem 161 clipes. Os da camada 1:
`U_001`, `S_005`, `SH_S_100`, `SD_DF_S_100`, `ET_DF_S_100`, `U_SHO`, `S_120`,
`U_101`, `U_112`, `U_113`, `SK_DF_S_591` e `600`–`640`. Os soldados do level
usam: estado 13 (mira) `S_150/151/160/161`, `C_160/161`; 11 `U_SHO` (fuzil
no ombro); 10 `U_101` (arma pronta); 1 `S_540/560`; 5 `S_501/503/591…593`.
Medido tocando cada um no corpo (`BLACK_COOP_BODY_TEST_UPPER`, com a
trajetória das mãos em `BLACK_COOP_ANIM_LOG_HANDS=1`): `U_112` (201 quadros)
saca a arma (evento `0x7DB30CD0`, liga `arma+0x108`), `U_113` (173) a guarda
(`0x7DB30BA2`, desliga), `U_101` (85) é a arma pronta, `U_SHO` (70) o fuzil
ao ombro; `S_005`, `S_120` e `S_600`…`S_640` são poses de 1 quadro (e uma
delas prende a camada no fim). **O soldado não tem clipe de recarga**: para
a IA, `sub_001BB340` enche o pente na hora. Daí a recarga procedural.

### 3.3 A recarga do jogador e os eventos de clipe

- O estado da arma é `arma+0xD8` (a máquina em `sub_001EEFD0`):
  `sub_001BB340` começa a recarga com 4 (pente) ou 5 (um cartucho por vez,
  escopeta; 6 entre cartuchos); o evento de clipe `0xE6600000/0xB12FC567`
  (`sub_001E8830`) enche o pente (`sub_001BAF70`) e põe 8; 8 volta a 0. O
  jogador local manda o bit 3 de `flags` com 4, 5, 6 ou 8
  (`multiplayer.cpp`; `BLACK_COOP_TEST_RELOAD=1` simula 2 s a cada 6).
- Os eventos de clipe (`sub_001E8830(lo, hi, anim)`, cdecl) mexem na arma do
  ator (`ator+0x29C`). O corpo do parceiro não tem arma: um clipe com evento
  (`U_113`) derrubava os dois lados. Os eventos do corpo não são executados.

### 3.4 Uma fonte só para a postura

O agachar, a mira, o recuo e a recarga (os passos 4 a 7 acima) e os seus
números estão em `src/game/coop_stance_pure.h` (`stance::Apply`), usados pelo
corpo do coop (`coop_pose.cpp`) e pelo rig canônico do PvP
(`coop_pvp_rig.h`, o corpo desenhado e o rig de acerto do host). As
proporções da mira vêm de `pose_layer::Tuning()` (`BLACK_COOP_ANIM_AIM`), e o
limiar do agachado é `stance::kCrouchEyeHeight`. Mudar um número ali muda os
dois modos juntos.

## 4. O pipeline de clipes

A fonte dos clipes é trocável sem mudar o jogo: um mapa de nomes de ossos por
esqueleto e uma importação em lote.

```bash
# FBX (binário) -> glTF, sem Blender
tools/anim/fbx_to_gltf.py -o assets/anim/src/kevin_male.gltf <clipes.fbx...>
# glTF/GLB -> o arquivo do jogo, com os nomes que a locomoção procura
tools/anim/gltf_to_bca.py --map tools/anim/maps/kevin_soldier.json \
    -o assets/anim/body.bca --rename "HumanM@Walk01_Forward [RM]=walk_fwd" ... \
    assets/anim/src/kevin_male.gltf
```

- `tools/anim/fbx_to_gltf.py`: leitor de FBX binário escrito a partir da
  descrição pública do formato, só stdlib (sem código de importadores GPL).
  Lê os ossos (`Model` LimbNode/Null), as transformações locais completas
  (pré/pós-rotação, pivôs, ordem de rotação), as curvas de translação e
  rotação e o sistema de eixos do arquivo; converte para glTF (+Y para cima,
  metros). `--dump` lista a árvore de um arquivo.
- `tools/anim/gltf_to_bca.py`: o lado da fonte do retarget. Lê `.gltf`/`.glb`,
  amostra a 30 fps e grava, por osso do soldado, o giro desde o repouso da
  fonte e a direção do osso no repouso; por frame, a altura do quadril; por
  clipe, a passada. Clipes com deslocamento (*root motion*) dão a passada
  exata; clipes feitos no lugar têm a passada estimada pelo pé de apoio
  (bom para andar, ruim para correr) e o mapa pode declarar a velocidade
  (`speeds`).
- `tools/anim/make_test_gltf.py`: um humanoide e clipes procedurais nossos
  (idle, andar e correr nas 4 direções), para testar o pipeline sem asset de
  ninguém.
- Mapas em `tools/anim/maps/`: `humanoid_basic.json` (o de teste),
  `quaternius_ual.json` (Quaternius UAL, Rigify), `kevin_soldier.json`
  (Kevin Iglesias, ossos `B-`). Um mapa diz qual osso da fonte guia qual osso
  do soldado; os dedos não são guiados.
- O formato `BCA1` está descrito no cabeçalho do `gltf_to_bca.py`. Um arquivo
  tem um esqueleto de fonte só.

Nomes que a camada procura: `idle`, `walk_{fwd,back,left,right}`,
`run_{fwd,back,left,right}` (esquerda = +x, o lado esquerdo do corpo). As
diagonais (`*_fwd_left` etc.) são importadas mas ainda não usadas; o blend
das vizinhas cobre.

## 5. A matemática e os testes

- `src/game/coop_pose_pure.h`: matrizes vetor-linha, giro de uma subárvore em
  torno de um pivô.
- `src/game/coop_anim_pure.h`: quaternions, bind a partir do bind inverso,
  `BuildPose`, pesos de direção e de passo, `TwoBoneIK`, `ShiftSubtree`.
- `tests/test_coop_pose.cpp`, `tests/test_coop_anim.cpp` (compilam sozinhos,
  veja a primeira linha de cada): retarget com ossos girados no bind (pega
  erro de eixo), T-pose guiando A-pose, pesos de direção, IK (pé no alvo,
  comprimentos, joelho para a frente, pé mantém o giro, alvo fora do
  alcance).
- O portão de duas instâncias (`tools/coop_run.sh`) passa com a camada
  ligada. Com `BLACK_COOP_TEST_BODY_SHOT=1` ele acusa "o corpo
  nunca trocou de clipe", o que é esperado (o tiro fica preso).

## 6. Assets e licenças

Nada de asset vai para o repositório. `assets/` é ignorado pelo git.

- **Kevin Iglesias, Human Soldier Animations 2.0 FREE** (o que está em uso):
  `assets/anim/src/kevin_soldier_free/`. Licença do autor: royalty-free,
  uso em jogos e projetos inclusive comerciais e inclusive os downloads
  grátis; **proibido** distribuir os assets sozinhos ou "onde os arquivos
  originais fiquem acessíveis ou extraíveis para reuso"; no itch.io/Gumroad,
  para uma pessoa ou entidade. Decisão do dono do projeto: serve para o mod.
  Vai dentro do mod só o `.bca` convertido; se isso conta como "não
  extraível" é interpretação (o autor atende em support@keviniglesias.com).
- **Quaternius, Universal Animation Library (Standard)**: CC0 (o `License.txt`
  do zip). Testado e trocado pelo pacote acima (genérico demais, sem
  locomoção lateral na versão grátis). Fica em `assets/anim/quaternius_ual.bca`.
- **Os clipes sintéticos** do `make_test_gltf.py` são nossos.
- **Do Black**, só o que o jogo carrega em tempo de execução (a pose nativa do
  tronco). Nenhum dado do jogo vai para o `.bca` nem para o repositório.

## 7. O que falta

- A estimativa de passada para correr em clipes feitos no lugar; com o
  pacote em uso não importa (os clipes de locomoção têm *root motion*).
- As diagonais dedicadas (já importadas) no blend; o sprint.
- O NaN do clipe de tiro nativo (tempo 61,6 no primeiro frame); com a
  camada ativa o clipe não é mais usado.
- A recarga por arma: hoje uma trajetória genérica; ajustar o pente, os
  tempos e o caso da escopeta (estado 5/6, um cartucho por vez).
- O IK do braço esquerdo na arma, se algum caso pedir: hoje o braço vem da
  pose do jogo e acompanha.
- A torção na cintura entre o tronco nativo (girado ~40°) e as pernas.
