# Teste do cemiterio — nivel nativo 5

Retomada em 04/11/2026 a partir do commit `d54bfb6` do Claude.

O probe salvo na worktree `map2-cemetery-spike-d30fcd`, em
`out/build/win-release/logs/probe_level5.log`, observou 12 objetivos,
protagonista nativo presente e colisao em `(98.480, 0.731, -316.224)`.
Isso confirma carregamento e observacao do mundo, sem validar uma partida.

O teste host `host_level5.log` tentou carregar
`D:\Levels\Level_05\fpguns\bg1_p90.db`, ausente. A janela exibiu o erro
de disco do jogo. A ausencia precisa ser resolvida antes de calibrar spawns:
o arsenal do TDM inclui armas que a missao original nao oferece.

`tools/test_cemetery.ps1` prepara os pares de armas do arsenal na pasta do
nivel 5 usando a ISO local, com a ferramenta existente, e abre um host solo
com o gravador. Requer build com `BLACK_DEV_HOOKS=ON` (padrao de desenvolvimento).
O ponto inicial de investigacao usa a colisao observada pelo probe; nao e
um spawn homologado. Execute `powershell -File tools/test_cemetery.ps1`.

F5 grava a posicao atual sem pular; Espaco tambem grava quando um pulo
e aceito. F7 alterna a equipe do gravador. F6 retorna ao ponto provisorio
do cemiterio neste teste. Os pontos ficam em
`out/build/win-release/out/recorded_spawns.txt`.

Pendente: confirmar navegacao, registrar spawns por equipe, definir limites,
neutralizar eventos de campanha e testar host/guest. O registro ativo e os
spawns de partida continuam sendo os de Veblensk fora do modo de levantamento.
Com o gravador ativo e `BLACK_TDM_TEST_LEVEL=5`, o spawn e substituido por
um unico ponto provisorio no nivel 5. Este teste nao habilita o mapa 2 no
produto nem valida a rotacao. O ponto provisorio e compartilhado entre as
equipes e serve apenas para investigacao local, nunca para partidas.

## Validacao da retomada

Build Windows concluido com sucesso (7 etapas). Preparacao do arsenal
executada duas vezes, validando tambem a repeticao sem sobrescrita divergente.
`git diff --check` passou.

A execucao local em `out/build/win-release/logs/black_002.log` confirmou
`Starting level 5` e 12 objetivos, sem repetir a ausencia da P90. Ainda
aplicou o spawn `BO Roadway Center` de Veblensk em
`(-30.39, -3.54, 70.64)`: a flag de nivel nao altera o MapRegistry.
Nao houve confirmacao do warp solicitado pelo launcher.

Aos 18.791 segundos ocorreu `C0000005`, imagem + `0xa6089`.
`llvm-symbolizer` com o executavel/PDB desse build resolveu o endereco para
`kernel::CurrentContext()`, `sdk/runtime/kernel/threads.cpp:128`.
Sem stack completo, nao foi possivel atribuir esse crash a um chamador.
A investigacao encontrou um caminho inseguro: F6 e o botao do gravador
chamavam `Teleport` diretamente da thread SDL/ImGui, sem contexto guest.

## Correcao e teste interativo

F6 agora apenas enfileira um pedido atomico. `Frame()` executa o teleporte
na thread do jogo, dentro da missao. F5 usa o mesmo mecanismo para registrar
um ponto. Os pedidos sao descartados no reset da partida.

O gravador agora exporta `{x, y, z, yaw, nome}`, incluindo a altura no
inicializador em vez de deixa-la apenas em comentario.

Build Windows concluido apos as alteracoes. O teste `black_003.log` durou
82 segundos, aplicou `Cemetery survey anchor`, aceitou F6 e encerrou com
`Exit (0)`. Uma segunda execucao (`black_004.log`) durou 490 segundos e
tambem encerrou com `Exit (0)`.

Na validacao interativa seguinte, F5 salvou:

```cpp
{98.48f, 0.74f, -316.22f, 0.0f, "BO Point 1"},
```

A leitura do arquivo confirmou a persistencia. F6 exibiu retorno ao ponto
de teste do cemiterio e F7 selecionou Seventh Wave, sem crash durante essas
acoes. O ponto salvo e uma amostra de validacao do gravador, nao um spawn
aprovado. O jogo foi mantido aberto para levantamento manual.

Ainda falta escolher e verificar pontos distintos para cada equipe, testar
movimentacao por toda a arena e validar host/guest. A estabilidade dessas
execucoes nao substitui esses testes.

## Spawns escolhidos pelo usuario

O levantamento terminou com 11 pontos Black Ops e 8 Seventh Wave. Foram
copiados sem alteracao de coordenadas/direcao para `mp_cemetery_spawns.h`,
excluindo somente a amostra automatizada anterior ao levantamento.
O mapa experimental de id 2 no MapRegistry possui essas duas tabelas.
`BLACK_TDM_TEST_LEVEL=5` seleciona esse mapa durante a inicializacao.

O launcher agora abre o teste de respawns sem gravador por padrao.
Use `powershell -File tools/test_cemetery.ps1 -RecordSpawns` para voltar
ao levantamento. O arquivo bruto de gravacao foi preservado.

## Apresentacao de campanha no TDM

A supressao de apresentacao foi estendida aos filmes sem fundo de menu,
acoes de fala de campanha (`001CE930`), dicas (`0012B3C0`), anuncios de
objetivos (`0012B8E0`, `0012C250`) e registros `new_primary_objective` /
`new_secondary_objective` do bus. As rotinas seguem o caminho original
fora dos modos arena. O carregamento da tabela de objetivos permanece ativo.
As vozes de multiplayer usam o VoiceManager separado.

O HUD de campanha tambem e suprimido no host legado (`pvp::Enabled`),
incluindo a lista que desenha o cartao de titulo e sua tela preta. Antes,
esse filtro cobria apenas os runtimes nativos de TDM. As conversas de radio
usam ainda o agendador `001548E0` e a reproducao `001539A0`, agora bloqueados
no modo arena. O nome original do evento e `new primary objective`, com
espacos; os logs antigos o normalizavam para underscores.

Build concluido. `black_009.log` confirma:

- 3.531 s: `campaign_presentation blocked=speech_scheduler`;
- 3.556 s: spawn aplicado em `BO Point 1`;
- 9.858 s: `campaign_presentation blocked=objective name=new primary objective`;
- 54.727 s: `Exit (0)`.

Na inspecao visual dessa execucao o cenario e o HUD do TDM estavam visiveis,
sem a camada de HUD da campanha. Ainda falta percorrer os triggers de toda
a arena e confirmar auditivamente que nenhuma outra via de fala e usada.

## Primeiro teste host/guest do mapa 2

O host anuncia o id do mapa ativo na descoberta LAN e envia seu indice
nativo em `Room.mission_id`. O convidado aguarda a sala, seleciona o mapa
correspondente e carrega o mesmo nivel. Nomes no browser usam o catalogo
comum. Missao desconhecida e recusada pelo adapter com erro visivel de
conexao. Isso ainda nao negocia capacidades com executaveis antigos.

Validacao executada:

- Build Windows concluido.
- `test_tdm_discovery` no WSL passou, incluindo round-trip de map=2 e
  rejeicao de ids 0, 3 e 255 tanto na codificacao quanto na decodificacao.
- Consulta UDP ao host real: map=2, players=2, port=15161.
- Host em `black_011.log`: mission=5; carregamento do nivel 5; spawn local
  `BO Point 1`; convidado recebeu `SW Point 3`.
- Convidado em `black_012.log`, sem `BLACK_TDM_TEST_LEVEL`: selecionou
  map=2/native_level=5 antes do carregamento e entrou na partida (phase=2,
  relogio de 10 minutos contando). A janela mostrou a area do cemiterio.

As instancias de teste foram mantidas abertas apos detectar interacao do
usuario. Este resultado valida entrada local no mesmo mapa, sem homologar
combate, todos os respawns, clientes antigos ou rotacao de mapas.

## Modelo Black Ops no cemiterio

O nivel 5 nao contem os recursos dos descritores Black Ops 29/30 de
Veblensk. O convidado tentava criar o jogador 0 e retornava `no_soldier`,
deixando seu corpo invisivel. O ponteiro inicial do descritor podia ser
nao nulo mesmo sem um recurso compativel, portanto a validacao agora cobre
indice, tipo e quantidade de meshes.

`mp_character_bank.cpp` carrega as tres dictionaries imutaveis de texturas,
modelos e definicoes do StLevel.bin original do nivel 0 em memoria persistente.
Nao importa geometria, spawners ou scripts de Veblensk. Texturas sao vinculadas
temporariamente, restaurando a tabela do mundo; os materiais e o descritor
guardam ponteiros diretos, sem consumir vagas permanentes (o nivel 5 ja
ocupava as onze vagas). A inicializacao preserva o contexto nativo em
descriptor+0x3C do gerenciador real de atores, que deve ser diferente por mundo.

Build Windows passou. `black_020.log` e `black_022.log` confirmam registro do
banco e selecao do descritor 30 para player=0/team=0. No segundo teste,
com personagens proximos, a janela Guest mostrou visualmente o jogador
ModelHost com corpo, uniforme e arma. Os testes de posicionamento/camera
foram apenas variaveis de ambiente das instancias de diagnostico.

Ainda requer homologacao apos morte/respawn, troca de equipe e reload do
mapa. A fonte local `level_00/stg_0001/StLevel.bin` e necessaria para suprir
esse modelo quando a missao carregada nao o contem.
