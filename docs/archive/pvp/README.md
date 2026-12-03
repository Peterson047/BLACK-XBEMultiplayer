# Multiplayer: TDM e base PvP

O [projeto ativo é o TDM](../../tdm/README.md). O texto a seguir registra a base do duelo; não define o escopo atual.

Estado em 27/10/2026, branch `codex/pvp-arena`. Duelo funcional para dois jogadores na rua inicial de Veblensk, validado manualmente pelo usuário após os ajustes de morte e regiões de acerto. Esta pasta reúne a documentação da evolução PvP; os documentos históricos do coop permanecem na pasta superior.

- [Calibração nativa do rig](deathmatch/DM03-CALIBRACAO-NATIVA.md): alinhamento do proxy local preservando o tronco visual aprovado e limites da validação.
- [Primeira fase jogável](deathmatch/M1-ENTREGA.md): ciclo sincronizado, resultado e revanche F6, com evidências e pendências.
- [Projeto Deathmatch V1](deathmatch/README.md): nove objetivos macro, tarefas micro, marcos jogáveis e aceite do produto consolidado.
- [Como foi implementado](PVP-IMPLEMENTACAO.md): negociação, isolamento, combate, ossos, morte e spawn.
- [Scripts e diagnóstico](PVP-SCRIPTS.md): ferramentas criadas/adaptadas, parâmetros, variáveis e logs.
- [Como iniciar e testar](PVP-TESTAR.md): duas janelas, computadores separados, controles de validação e limitações.
- [Implementação e evidências](PVP-PLANO.md): funcionalidades entregues, verificações e refinamentos pendentes.
- [Investigação inicial](PVP-INVESTIGACAO.md): diagnóstico histórico que orientou a implementação.

## Comportamento entregue

O host anuncia o modo PvP e exige dois participantes compatíveis antes de carregar. Os spawners da campanha ficam bloqueados; o corpo remoto usa recursos residentes do mapa sem depender de um bot ativo.

O disparo nativo produz uma intenção de tiro. O host verifica rodada, gerações de vida, arma, cadência, origem, direção, alcance, proteção e paredes. Resolve dano, vida e placar e publica os resultados de forma confiável. Não aceita um valor de dano ou uma região de acerto declarados pelo convidado.

As regiões usam cápsulas nos ossos: cabeça ×2, tronco ×1 e membros ×0,75. O alvo remoto usa sua pose animada no host. O alvo local do host usa um proxy de terceira pessoa, pois o protagonista nativo possui apenas braços em primeira pessoa; a correspondência de mira e agachamento ainda precisa de refinamento. O HUD informa a região confirmada. `BLACK_PVP_HITBOXES=1` mostra os volumes para inspeção.

Na eliminação, o modelo remoto executa o clip `death` de `assets/anim/body.bca`, com duração de aproximadamente 0,733 s, e mantém a pose caída. Movimento e disparo são bloqueados. O controlador nativo permanece vivo internamente para evitar a derrota da campanha. O respawn restaura a pose, 100 HP e o carregador observado da arma atual, após cerca de 2,2–3,2 s, com dois segundos de proteção.

O menu de [armas ao nascer](deathmatch/DM06-MENU-DE-ARMAS.md) permite escolher gratuitamente pistola ou AK. O host confirma a escolha por vida e libera o combate após o equipamento nativo. A lista inicial ainda preserva o inventário nativo de dois slots; não constitui inventário PvP completo.

O host sorteia um dos oito pontos candidatos, verificando piso, folga e distância mínima de cinco metros do adversário. Sem ponto elegível, aguarda. Sair dos limites da rua provoca retorno imediato e conta uma morte sem ponto ao adversário.

## Mapa do código

| Arquivo | Responsabilidade |
| --- | --- |
| `src/game/coop_pvp.cpp` | Vida, placar, tiro, proteção, limites e respawn no host; aplicação dos eventos no convidado |
| `src/game/coop_pvp_pure.h` | Interseção raio/cápsula, regiões, multiplicadores e escolha aleatória |
| `src/game/coop_body.cpp` | Pose remota, ossos de acerto, proxy local e apresentação do corpo morto |
| `src/game/coop_pose.cpp` | Reprodução e retenção do clip de morte; restauração da animação |
| `src/game/multiplayer.cpp` | HUD, indicação de acerto e overlay dos volumes |
| `src/common/game_info.cpp` | Bloqueio do input durante eliminação |
| `src/net/coop_protocol.h`, `src/net/coop_session.cpp` | Negociação do modo, barreira e eventos confiáveis PvP |
| `tools/coop_window.sh`, `tools/pvp_play.sh` | Inicialização manual |
| `tools/pvp_check.py`, `tests/test_coop_pvp.cpp` | Verificação dos logs nativos e testes de geometria/seleção |

## Validação e limites

O usuário confirmou o funcionamento do duelo e, depois, dos ajustes de morte e acertos. A validação automatizada registrou dano e eliminações nos dois sentidos, respawn, ausência de NPCs e ciclo de morte/pose final/restauração. Um headshot nativo com pistola causou 52 HP. Oito testes C++, build Release e regressão do coop passaram; números e capturas estão no documento de implementação.

As capturas em `out/pvp-validation/20261027-death-hits/` são locais e ignoradas pelo Git. Os testes de logs são reproduzíveis, mas não substituem partidas manuais prolongadas.

Este estágio cobre balas, dois jogadores e uma área da missão 1. Ainda não inclui ragdoll, compensação de latência, simulação integral de movimento/inventário no host, reconexão ou regras completas de partida. A evolução está planejada em [Projeto Deathmatch V1](deathmatch/README.md): dois jogadores e equipamento inicial igual com armas/munição no mapa, conforme decisões do usuário.
