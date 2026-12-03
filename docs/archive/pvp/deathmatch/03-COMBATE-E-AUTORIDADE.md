# DM03 — Combate, movimento e autoridade

> **Referência histórica do duelo.** Para o trabalho TDM, consultar a [revisão DM01–DM09](../../tdm-fases/REVISAO-DM01-DM09.md) e o [plano ativo](../../../tdm/TDM-PLANO-DE-EXECUCAO.md). Regras e checkboxes abaixo registram o escopo antigo e não aprovam entregas TDM.

Status: em execução. Postura compartilhada e calibração neutra integradas; homologação dinâmica de DM03.1/DM03.2 ainda aberta. Ver [calibração nativa](DM03-CALIBRACAO-NATIVA.md).

## Objetivo macro

Reduzir diferenças entre host e convidado e tornar os acertos coerentes com o corpo apresentado.

## Base atual

Tiros são resolvidos pelo host com cápsulas de ossos. O próprio host usa proxy aproximado; cadência mínima é global e inventário/movimento ainda dependem parcialmente do cliente.

## Dependências

DM01 para regras e DM02.2 para identidade da partida. Ajustes de corpo podem começar sobre o protótipo.

## Objetivos micro

### DM03.1 — Medir divergências de pose

- [ ] Criar cenários de pé, agachado, andando, correndo, mirando e recarregando. Capturar ossos, câmera, pés e impactos dos dois papéis. Definir tolerâncias de alinhamento antes do ajuste.

Entrega/aceite: Matriz de poses e medidas reproduzíveis, separando diferença visual, hitbox e origem do tiro.

### DM03.2 — Unificar rig de acerto

- [ ] Extrair a construção de pose/hit rig para um modelo compartilhado de estado, evitando proxy independente divergente. Verificar orientação, altura, agachamento e transições. Se pose nativa impedir equivalência exata, registrar tolerância e solução escolhida.

Entrega/aceite: Mesmo estado de pose produz volumes equivalentes para host e convidado; cobertura/cabeça sem deslocamento sistemático.

Feito, com aceite completo ainda pendente:

- `src/game/coop_pvp_rig.h` monta o proxy local e o fallback do corpo remoto. O corpo visível padrão usa `Drive`, preservando o tronco nativo. A atualização de calibração usa uma referência neutra desse tronco na base local antes da postura compartilhada; isso reduz a assimetria estática sem substituir a animação aprovada. A marcha agora recebe fase/velocidade/direção sincronizadas (Ready0x85), e a retenção da mira durante movimento/recarga foi validada visualmente pelo usuário. A matriz completa e os limites de homologação seguem abertos.
- **Corpo desenhado (decisão do usuário, 27/10/2026):** no teste manual, a base do rig (`rifle_hold`, do pacote) mostrou o fuzil baixo. O corpo do adversário no PvP voltou a ser desenhado como no coop validado (`Drive`: pernas dos clipes, tronco e braços do jogo com o fuzil apontado e as armas encaixando, a postura compartilhada por cima). O rig canônico desenha o corpo só sem o arquivo de clipes (base de bind). O acerto no convidado continua usando a pose desenhada (`HitBones`); o do host usa o rig local, que tem os braços do `rifle_hold`: cabeça, tronco e pernas seguem a mesma postura, os braços diferiam do tronco nativo desenhado. A calibração posterior usa uma referência neutra capturada no motor; os resultados atuais estão no documento de calibração. Medir de novo com `pvp_rig_report.py` antes de considerar a DM03.1 fechada.
- A postura sobre a base (agachar, mira, recuo, recarga) é **uma fonte só**, `src/game/coop_stance_pure.h`, usada também pelo corpo do coop (`coop_pose.cpp`). As proporções da mira vêm de `pose_layer::Tuning()` (`BLACK_COOP_ANIM_AIM`), e o limiar do agachado (`stance::kCrouchEyeHeight`, 1,35 m de olho) é o mesmo no envio da flag (`multiplayer.cpp`) e no rig local.
- Sem o arquivo de clipes (`assets/anim/body.bca`, fora do git) ou sem o `rifle_hold`, a base é a pose de bind do esqueleto (do jogo, `skeleton+8`); o log diz a base usada (`pvp: rig source=... base=clips|gait|bind`). Antes, sem o arquivo, o host não podia ser atingido (`hit_rig_unavailable`).
- Revisão PvP 4 (`ReadyModeTag` 0x83): um peer da revisão anterior, de rig assimétrico, não inicia partida.
- Testes: `tests/test_coop_pvp_rig.cpp` (pés no lugar ao agachar, mira com os braços como um conjunto, recuo, recarga, reset por vida, base de bind sem biblioteca, a mesma postura que `stance::Apply`, proporções da mira vindas de quem chama).
- Medida histórica (DM03.1, parcial, antes da restauração do tronco nativo visível; não usar esta tabela como homologação da configuração atual): `BLACK_PVP_RIG_TRACE=1` registra os ossos dos dois lados, e `tools/pvp_rig_report.py` compara o rig local de cada jogador com o corpo que o outro lado desenha (mesma máquina, relógio monotônico comum). Duas capturas de 70 s, `/tmp/coop-run-nAL1kh` (de pé, parado e andando) e `/tmp/coop-run-K82Ngf` (agachado, `BLACK_COOP_TEST_CROUCH=1`); erro médio por região, em metros:

  | Situação | Cabeça mediana / p95 | Tronco | Braços | Pernas |
  | --- | --- | --- | --- | --- |
  | De pé, todos os pares | 0,004–0,006 / 0,024–0,027 | 0,002 / 0,011–0,019 | 0,003–0,004 / 0,033–0,060 | 0,001–0,003 / 0,12–0,32 |
  | Andando (0,5–10 m/s) | 0,012–0,017 / 0,030–0,044 | 0,008 / 0,024–0,026 | 0,018–0,029 / 0,09–0,53 | 0,076–0,124 / 0,40–0,44 |
  | Agachado | 0,009–0,010 / 0,023 | 0,004 / 0,008–0,009 | 0,006–0,007 / 0,019–0,020 | 0,003–0,023 / 0,020–0,098 |

  Cabeça e tronco ficam dentro de ~1,7 cm (mediana) e ~4,4 cm (p95) em todas as situações, sem deslocamento sistemático. As pernas em movimento divergem na **fase do passo**: o rig local mede a velocidade pelos pés, o remoto usa a velocidade da rede suavizada. Os braços andando têm p95 alto num jogador (0,53 m), compatível com recuo/recarga fora de fase entre os lados. Próximo passo, se for preciso: mandar a fase da marcha (ou a velocidade já suavizada) na pose, ou alargar as cápsulas das pernas durante o movimento.
- Validação nativa: regressão do coop (30 s) aprovada; combate PvP de 90 s (`pvp_check.py` aprovado, 8 acertos host→convidado e 12 convidado→host, base `clips`) e o mesmo **sem o arquivo de clipes** (`BLACK_COOP_ANIM_FILE` inexistente: aprovado, 11 acertos do convidado no host, base `bind`, nenhum `hit_rig_unavailable`). Nove testes C++ aprovados (`tools/dev_check.sh cpp`). A espera do spawn com tempo limite não disparou nessas capturas (o convidado sempre foi visto no ponto).
- Arma do corpo remoto na arena: no coop, o corpo recebe o fuzil e aprende a mão (osso 23 e o deslocamento do localizador) de um soldado do nível; a arena não tem soldados, então o corpo ficava sem arma e o evento do tiro (clarão, fumaça) saía nos pés. No PvP o corpo recebe a arma pela chave da arma do parceiro, sem soldado, e a mão usa o deslocamento medido em Veblensk (`TM_AR_S_001`, igual nas duas instâncias; log `what=gun_hand from=default`). Validado: gate PvP aprovado, `gun_sound ... generic=0`; o coop continua aprendendo do soldado.
- Arma em primeira pessoa piscando no PvP: o corpo do parceiro pegava emprestado o slot de animação 0, que é o do protagonista, e animava os braços em primeira pessoa. Agora usa o slot 2, o do tipo soldado, como no coop. Validado: gate PvP aprovado, coop sem diferenças e teste do usuário (a arma parou de piscar).
- `tools/coop_window.sh` ganhou `PVP=0` para abrir coop (mantém `BLACK_COOP_WARP`), o que permite comparar um lugar nos dois modos.

### DM03.3 — Validar tiro e arma por vida

Em execução: o comando de tiro passa a levar identidade semântica em `event_id`, independente de `event_seq` do transporte. O host recusa sequência zero, repetida ou anterior dentro da vida. A sequência é consumida antes da proteção/cadência, de modo que uma intenção recusada não se torne válida ao ser repetida mais tarde. Spawn reinicia o filtro; epoch/partida/gerações continuam sendo verificados antes. Ready0x86 exige essa semântica nos dois peers.

Este incremento ainda não entrega catálogo PvP versionado, cadência específica, inventário nem munição autoritativa. A cadência global de90ms permanece provisória. Próxima etapa: mapear e validar as regras do arsenal inicial antes de consumir munição no host.

- [ ] Catálogo PvP versionado com arma, cadência específica, munição, recarga e alcance. Host mantém estado de arma e consome munição; atribuir sequência única ao tiro, eliminando duplicatas e intents antigas.

Entrega/aceite: Sem tiro aceito durante recarga, sem munição, antes da cadência, por arma inexistente ou geração incorreta.

Sequência de entregas deste objetivo:

1. Identidade semântica de tiro por vida, independente do transporte (incremento atual).
2. Catálogo versionado do arsenal inicial: IDs, intervalo de tiro, capacidade, reserva, duração/fases de recarga e alcance, com valores nativos comprovados.
3. Estado de arma no host por vida: equipar, consumir carregador, autorizar recarga e repor pelo prazo; replicar confirmação ao proprietário e corpo remoto.
4. Matriz negativa de duplicata, vida antiga, arma inválida, sem munição, recarga e cadência; confronto bilateral com o HUD/inventário nativo. Só então fechar DM03.3.


### DM03.4 — Validar movimento e colisão

- [ ] Definir envelope de velocidade, salto, agachamento, teleporte autorizado e limites. Investigar execução do controlador/colisão no host para o remoto; separar validação incremental da simulação integral. Testar correção e suavização sem atravessar paredes.

Entrega/aceite: Host recusa deslocamento impossível; caminhos normais em escadas e cobertura funcionam sem correções persistentes. Autoridade parcial restante documentada.

### DM03.5 — Definir política de latência

- [ ] Medir com RTT/jitter/perda controlados antes de adicionar rewind. Proposta: histórico limitado de poses no host, timestamps validados e teto de compensação configurado; confrontar oclusão e cobertura antes de habilitar.

Entrega/aceite: Política de tiro atrasado explícita e limite de histórico; se rewind ficar fora da V1, perfil de rede suportado e limitação publicados.

### DM03.6 — Balancear dano e feedback

- [ ] Tabela por arma/região/distância, testes bilaterais e playtest. Manter multiplicadores atuais como ponto de partida, sem tratá-los como balanceamento final. Feedback de hit/kill só após confirmação do host.

Entrega/aceite: Tabela inicial revisada com tempos de eliminação observados e resultados equivalentes ao trocar papéis.

## Critério de conclusão do macro

Atirar no corpo exibido funciona de modo consistente nos dois papéis, dentro das tolerâncias e do perfil de rede acordados; regras de arma pertencem ao host.

## Validação

Matriz bilateral de pose/região, tiro em parede/borda, arma/cadência/munição inválidas, eventos duplicados e testes sob latência. Registrar tolerâncias reais, sem inventar garantias competitivas.

## Riscos e limites

Não declarar servidor competitivo antes de provar movimento e inventário autoritativos. Rewind não corrige uma pose errada; deve vir depois do alinhamento.

## Evidência do incremento de identidade de tiro

Release e nove testes C++ aprovados, incluindo sequências zero/repetidas/anteriores, lacunas, reset e rollover; sessão recusa Ready0x85 e aceita0x86.

Primeiro nativo100s com movimento (/tmp/coop-run-SRTmqf):880snapshots245eventos0divergências; gate bilateral não passou, convidado terminou sem eliminação/respawn (22HP após último hit).25intenções host/34guest,8acertos, IDs únicos e vinculados ao emissor. Resultado insuficiente preservado separadamente; não é evidência de aprovação bilateral.

Repetição100s sem stick, seed27 (/tmp/coop-run-RSeOuv): gate bilateral aprovado,897snapshots271eventos0divergências.25intenções host (vidas3/4),32guest (vidas1/2);23acertos com identidade única e ligada ao disparo do emissor. Isso valida integração normal e continuidade após respawn; rejeição de replay é coberta no núcleo C++, não houve injeção de ataque nativo nesta captura. Sem novo teste coop nativo por mudança restrita ao PvP; suite UDP cobre compatibilidade normal.

Evidências preservadas em `out/pvp-validation/20261027-shot-sequence/`. A sequência está entregue; o objetivo DM03.3 completo permanece aberto.
