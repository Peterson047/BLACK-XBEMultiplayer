# PvP: revisão e correções pedidas

Revisão de 27/10/2026 sobre o branch `codex/pvp-arena` em `81a253c`, mais o
trabalho ainda sem commit no checkout (o rig `src/game/coop_pvp_rig.h`, a
`DrivePvp` em `coop_pose.cpp`). Feita só lendo o código; nada foi alterado.
As linhas citadas são desse estado e podem ter se movido.

O trabalho está bom no essencial: o modo negociado sem mudar o tamanho dos
pacotes (com teste de sessão real), o tiro com autoridade do host (rodada,
gerações, proteção, cadência, arma equipada, origem, alcance, parede, dano
pelo catálogo), o acerto por cápsulas de osso com teste, o sorteio de spawn
sem viés e com falha fechada, o bloqueio dos spawners da campanha e a
auditoria de NPCs. Os hooks de dano ignorados (`sub_001ED990`, `sub_001ED2B0`)
limpam a pilha certo (`ret 0x1C`). `test_coop_pvp` e `test_coop_anim` passam.

**Estado em 27/10/2026, mais tarde:** os itens 1, 2 e 4 foram corrigidos
junto com a DM03.2 (ver [DM03](deathmatch/03-COMBATE-E-AUTORIDADE.md)); os
demais continuam abertos.

As correções abaixo estão por prioridade. Cada uma traz onde está, por que
importa, o que fazer e como provar que ficou certo.

## 1. Alta: sem o arquivo de animações, o host fica imortal (corrigido)

- **Onde:** `Body::LocalHitBones` (`coop_body.cpp` ~669) retorna falso se
  `anim::Default()` é nulo, e `pvp::rig::Build` (`coop_pvp_rig.h` ~55)
  retorna falso se falta o clipe `rifle_hold`. Em `ResolveShot`
  (`coop_pvp.cpp` ~353) isso vira `reject("hit_rig_unavailable")`.
- **Por quê:** `assets/anim/body.bca` não está no git e os clipes que ele tem
  (`rifle_hold`, `death`, a locomoção) vêm de um pacote com licença própria
  (Kevin Iglesias). Numa máquina sem o arquivo, ou com outro arquivo sem
  `rifle_hold`, **todo tiro do convidado é recusado** e o host não leva dano.
  A `DrivePvp` também sai sem escrever, e o corpo fica na pose do jogo.
- **Fazer:** um rig de reserva que não dependa de clipe: a pose de bind do
  esqueleto (`anim::BindFromInverse` do `skeleton+8`, uma A-pose de pé) com o
  agachar e a mira por cima. Usar quando a biblioteca ou um clipe faltar, no
  hitbox e no corpo desenhado. Registrar uma vez no log que o rig de reserva
  está em uso.
- **Provar:** renomear `assets/anim/body.bca`, rodar duas instâncias e o
  `tools/pvp_check.py`: o convidado tem que causar dano no host
  (`pvp: shot shooter=1 ... result=hit`) e nenhum `hit_rig_unavailable`.

## 2. Alta: o código da camada de animação foi copiado para o rig (corrigido)

- **Onde:** `coop_pvp_rig.h` repete `kAimSpine`, `kAimLimit`, `kCrouchDrop`,
  `kCrouchLean`, a tabela da recarga (`kReloadKeys`) e os blocos de agachar e
  mira que estão em `coop_pose.cpp`. O limiar do agachado (1,35 m de olho)
  está repetido em `LocalHitBones` e em `multiplayer.cpp`.
- **Por quê:** a mira do coop é ajustável (`BLACK_COOP_ANIM_AIM`) e os números
  ainda vão ser mexidos (recarga por arma, por exemplo). Com duas cópias, o
  corpo do coop e o do PvP divergem, e no PvP o hitbox pode deixar de bater
  com o que se vê.
- **Fazer:** uma fonte só. Expor da camada de pose (`coop_pose.h`) funções
  `Crouch(out, parents, hips, amount)`, `Aim(out, parents, pitch)` e a
  recarga, ou movê-las para um cabeçalho puro usado pelos dois
  (`coop_anim_pure.h` já tem o IK e o retarget). O limiar do agachado vira
  uma constante compartilhada.
- **Provar:** `grep` por `0.32f`, `0.26f`, `1.35f` e pela tabela da recarga
  encontra uma definição só; com `BLACK_COOP_ANIM_AIM=0.3,0.3,0.3` o hitbox
  desenhado (`BLACK_PVP_HITBOXES=1`) acompanha o corpo.

## 3. Média: o `coop_window.sh` virou só PvP (em parte: `PVP=0` abre coop)

- **Onde:** `tools/coop_window.sh` sempre lança o host com
  `BLACK_PVP_ARENA=1`, apaga todas as `BLACK_COOP_TEST_*` (linha ~37) e não
  roda mais o relatório do coop (`tools/coop_report.py`).
- **Por quê:** é o lançador de todo teste do coop (animação, recarga, tiro).
  Hoje não dá para abrir duas janelas de coop por ele, nem usar as variáveis
  de teste do coop (`BLACK_COOP_TEST_RELOAD`, `BLACK_COOP_TEST_AIM`...).
- **Fazer:** um modo, sem perder o outro: `tools/coop_window.sh [--pvp]
  [segundos] [porta]` (ou `PVP=1`). Sem `--pvp`, o comportamento de
  `152fb66` (coop, variáveis de teste preservadas, `coop_report.py`, logs em
  `out/coop-sessions/`). Com `--pvp`, o que existe hoje. O `pvp_play.sh`
  continua para máquinas separadas.
- **Provar:** `tools/coop_window.sh 30` abre coop e imprime o relatório do
  coop; `tools/coop_window.sh --pvp 30` abre o PvP e imprime HP/KD.

## 4. Média: a espera do spawn do convidado não tem tempo limite (corrigido)

- **Onde:** `coop_pvp.cpp` ~507: com `awaiting_spawn`, o host espera ver o
  convidado a menos de 1,5 m do ponto, e até lá recusa os tiros dele e contra
  ele (`spawn_protection`, ~332).
- **Por quê:** se a colisão empurrar o convidado para longe do ponto, ou o
  teleporte falhar, ele fica **para sempre** sem levar e sem causar dano. O
  reenvio do mesmo evento não resolve (o convidado só aplica geração maior).
- **Fazer:** guardar quando a espera começou; passados ~4 s sem observar,
  sortear um spawn novo (`Spawn(1)`, geração nova) e registrar no log
  (`spawn result=retry reason=not_observed`). Depois de algumas tentativas,
  aceitar a posição atual do convidado se ela estiver dentro da arena.
- **Provar:** com um warp de teste logo depois do spawn do convidado, o log
  mostra a nova tentativa e, em seguida, `spawn result=observed`.
- **Feito:** depois de 4 s sem ver o convidado no ponto, o host sorteia um
  spawn novo (`spawn result=retry reason=not_observed`); depois de três,
  aceita o convidado onde ele está, se estiver dentro da arena
  (`spawn result=accepted`); fora da arena, recomeça as tentativas.

## 5. Média: o corpo do PvP usa os braços do pacote, não o tronco do jogo

- **Onde:** `pvp::rig::Build` põe o `rifle_hold` (braços do pacote) por cima
  da locomoção, para o corpo desenhado e para o hitbox.
- **Por quê:** no coop, o usuário recusou os braços do pacote porque as armas
  do Black não encaixam neles; o tronco do jogo foi escolhido por isso. No PvP
  a escolha foi a coerência entre o desenho e o acerto, o que faz sentido,
  mas a arma pode ficar fora da mão.
- **Fazer:** confirmar com o usuário qual vale mais. Se for o encaixe da arma,
  o hitbox do convidado pode vir da pose desenhada (`HitBones`, já é assim no
  host para o corpo do convidado), e só o do host (sem corpo nativo, primeira
  pessoa) fica com um rig de aproximação.
- **Provar:** no jogo, a arma na mão do corpo do PvP parado, andando, mirando
  e recarregando.

## 6. Baixa: cadência mínima fixa de 90 ms

- **Onde:** `coop_pvp.cpp` ~333.
- **Por quê:** armas acima de ~660 tiros por minuto têm tiros legítimos
  recusados (`reject("cadence")`), o que aparece como tiro que não acerta.
- **Fazer:** a cadência da arma, se o catálogo tiver o intervalo; senão, um
  limite menor com orçamento por janela (por exemplo, no máximo N tiros por
  segundo por arma).
- **Provar:** rajada longa com a arma mais rápida do nível sem nenhum
  `reject("cadence")`.

## 7. Baixa: estilo e organização

- O código novo é muito compactado (várias instruções por linha, sem espaços,
  `if(...)return`), diferente do resto do repositório, e difícil de revisar.
  Vale formatar ao menos os arquivos novos (`coop_pvp*.h/.cpp`, o rig, os
  testes) no estilo dos arquivos vizinhos.
- `#include "game/coop_pvp.h"` foi posto antes do cabeçalho do próprio arquivo
  em `coop_actors.cpp`, `coop_adapter.cpp`, `coop_combat.cpp` e
  `coop_mission.cpp` (no `coop_combat.cpp`, antes até do comentário de
  abertura). O cabeçalho do próprio arquivo vem primeiro.
- `Body::PartnerHitBones` só serve ao desenho dos hitboxes de diagnóstico;
  deixar isso dito no comentário.

## 8. Processo: checkout compartilhado

O Codex e o Claude Code trabalham no mesmo checkout. Mudar de branch, `stash`
ou editar os mesmos arquivos com trabalho sem commit do outro já quase causou
conflito. Sugestão: commits pequenos e frequentes no `codex/pvp-arena`, ou um
`git worktree` próprio para o PvP.

## Atualização posterior: calibração da base local

O tronco nativo continua desenhado como aprovado pelo usuário. A diferença da base local apontada no item5 foi reduzida por uma referência neutra capturada no motor antes do combate, aplicada ao proxy local antes da postura. Não se trata de voltar aos braços do pacote no corpo visível. Medições e limites atuais estão em [DM03-CALIBRACAO-NATIVA.md](deathmatch/DM03-CALIBRACAO-NATIVA.md). O aceite completo do rig foi reaberto para homologar também a marcha dinâmica, cujas fases ainda divergem.
