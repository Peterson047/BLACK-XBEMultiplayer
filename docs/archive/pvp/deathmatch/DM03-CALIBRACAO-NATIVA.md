# DM03 — Calibração do rig local pelo tronco nativo

Incremento de 27/10/2026, sobre `3a571bd`. Objetivo: reduzir a diferença entre o rig de acerto local do host e o corpo que o convidado vê, preservando o tronco nativo e o slot de animação 2 aprovados pelo usuário.

## Problema medido

A configuração anterior desenhava o tronco nativo do soldado, mas usava `rifle_hold` como base do proxy local. Compartilhar agachamento/mira/recoil/recarga não elimina diferenças entre essas bases. A captura anterior de100s registrou medianas de aproximadamente18,3cm na cabeça e28–29cm nos braços. Isso não comprova a causa dos13misses de uma sessão manual: o tiro do host contra o convidado usa diretamente os ossos desenhados, enquanto o proxy local é usado para o alvo host.

## Implementação

`Drive`, em `coop_pose.cpp`, continua desenhando o mesmo corpo. Antes de aplicar a postura compartilhada e a escala da raiz, ele pode guardar uma referência neutra do tronco que acabou de avaliar no motor. Só aceita essa referência em PvP, antes do combate, com fonte nativa, velocidade abaixo de0,15m/s, sem agachamento/recarga/recoil e após0,25s estáveis.

A referência não recebe matrizes de rede. É calculada pelo motor do próprio processo, usando o ator remoto já existente. Não cria ator oculto nem usa o slot do protagonista. Depois de capturada, fica fixa durante as vidas/revanches daquela carga; movimentos e disparos do adversário não passam a animar diretamente o hitbox local.

`NativeUpper` guarda a orientação e posição dos ossos do tronco em relação ao quadril. Ao montar o proxy local, reaplica esses ossos sobre o quadril da locomoção local e então aplica a mesma postura compartilhada: agachar, mirar, recoil e recarga. Posição mundial do ator de referência não é copiada. As pernas continuam vindo da locomoção local.

A referência é identificada por epoch da carga e esqueleto. Um dado de outra carga/esqueleto não é entregue ao rig local; o próximo corpo precisa produzir nova amostra. A geração de vida continua reiniciando os estados de postura, sem depender de uma nova calibração a cada respawn. Matrizes não finitas são recusadas.

Antes de existir referência válida, preserva o fallback anterior de clips/gait/bind. Sem arquivo de clips, continua montando um rig de bind: não torna o host imortal. O log identifica `base=native_reference` quando a calibração está ativa e registra `rig_reference result=captured` com epoch/esqueleto.

A tag de compatibilidade PvP agora é0x83 no byte alto do Ready. As revisões0x81/0x82 não liberam partida com esta build. O coop mantém a tag anterior; usar a mesma build nos dois participantes PvP.

## Arquivos

| Arquivo | Papel |
| --- | --- |
| `src/game/coop_pvp_rig.h` | Referência relativa ao quadril, validação e aplicação antes da postura |
| `src/game/coop_pose.cpp/.h` | Captura estável e consulta na thread do motor, com chave de carga/esqueleto |
| `src/game/coop_body.cpp` | Usa referência validada na construção do rig local |
| `src/net/coop_protocol.h` | Tag de compatibilidade da nova geometria local |
| `tests/test_coop_pvp_rig.cpp` | Referência de cabeça/mão, invariância à translação, pés preservados e rejeição de NaN/fallback |
| `tests/test_coop_session.cpp` | Recusa de Ready da revisão anterior |

## Como conferir

```bash
BLACK_PVP_HITBOXES=1 ./tools/coop_window.sh
```

A calibração acontece automaticamente durante a preparação/contagem. Conferir cabeça e braços ao trocar os papéis, agachar, mirar e reaparecer. Não é necessário ligar variável para usar a correção.

Diagnóstico de ossos:

```bash
BLACK_PVP_RIG_TRACE=1 ./tools/coop_window.sh
python3 tools/pvp_rig_report.py HOST_LOG GUEST_LOG
python3 tools/pvp_rig_report.py --moving HOST_LOG GUEST_LOG
```

O relatório exige as duas instâncias na mesma máquina para parear relógios monotônicos. Compara posições relativas ao ator, filtrando proximidade temporal, espacial, pitch, geração e postura/recarga. As distâncias são diferenças médias dos endpoints por região, não a distância da trajetória de um tiro à pele do modelo. Não se deve interpretar a mediana estática como limite de erro de todo disparo.

## Limites e próximos objetivos

A referência é neutra e específica do corpo/arsenal atual de Veblensk. Não substitui um avaliador nativo de terceira pessoa independente para cada jogador. Novas armas podem exigir referências distintas por arma/postura; DM06 deve tratar isso antes de homologar outros equipamentos.

Ainda podem divergir fase de marcha, transições do torso nativo, recarga e recoil, especialmente em movimento/latência. Não corrigir esses efeitos aumentando indiscriminadamente o tamanho das cápsulas. DM03.1 e o aceite completo de DM03.2 permanecem abertos até a matriz dinâmica e suas tolerâncias estarem homologadas.

Relatórios e logs deste incremento ficam em `out/pvp-validation/20261027-native-reference/`, ignorado pelo Git. Os resultados por cenário são registrados abaixo após concluir as capturas.

## Resultados deste incremento

| Cenário | Cabeça: mediana / p95 | Braços: mediana / p95 | Pares por jogador |
| --- | --- | --- | --- |
| Parado em pé,35s |0,25–0,28cm /0,55–0,59cm |0,25–0,26cm /0,58–0,63cm |78 /78 |
| Agachado,40s |0,23cm /0,51–0,53cm |0,22–0,23cm /0,49–0,57cm |56 /94 agachados |
| Perfil de combate,100s, todos os pares |0,53–0,59cm /2,80–4,03cm |1,23–1,36cm /5,88–6,54cm |287 /303 |
| Somente em movimento nesse perfil |1,69–2,75cm /4,65–5,69cm |3,62–5,19cm /5,90–8,36cm |45 /24 |

A referência anterior (`out/pvp-validation/20261027-current-retest/`) usa o mesmo perfil de input/câmera/seed de combate, mas as trajetórias não são idênticas após diferenças de hit/respawn. As medianas anteriores nesse perfil eram18,30–18,32cm na cabeça e28,23–28,76cm nos braços. A melhora foi confirmada também por cenários separados sem disparo, em pé e agachado. Esses números não são garantia de precisão sob latência de internet.

As pernas em movimento ainda apresentaram medianas de18,67–28,16cm e p95 de43,02–48,40cm. O padrão é compatível com fase de marcha diferente entre integração local de deslocamento e velocidade remota suavizada; a investigação deve registrar/sincronizar essa fase antes de homologar o corpo inteiro. A calibração deste incremento não altera a locomoção.

Build Release e nove testes C++ aprovados. Combate nativo:6acertos/1eliminação em cada sentido, respawn bilateral, zero NPCs nas amostras e gate PvP aprovado;1737snapshots326eventos, zero divergências. Os dois processos capturaram uma referência por carga e registraram recarga e ciclo death/start → hold → reset. Coop40s:534snapshots18eventos, zero divergências.

Revanches/headshots75s: três partidas completas com o gate de ciclo aprovado;1309snapshots211eventos, zero divergências. Headshots nativos de52HP confirmados contra os dois rigs (`animated` e `local_proxy`); placar/resultados coincidiram e a referência foi capturada uma vez por processo, permanecendo válida nas revanches. Não houve novo ensaio de retirada do arquivo de clips: o fallback foi coberto pelos testes C++ e seu caminho anterior foi preservado.

## Ajuste posterior: topo da cabeça e overlay

O usuário mostrou o topo do capacete fora da cobertura vermelha na visualização próxima. A cápsula15–18 passou de raio10,5cm para11,5cm e seu extremo superior ganhou8cm na direção15→18. Essa extensão segue a inclinação da cabeça, inclusive agachado; não desloca os ossos nem o volume inferior14–15 do pescoço. Os multiplicadores de dano permanecem iguais.

`HitVolumeSegment` é usado pelo teste de tiro e pelo desenho. O overlay anterior projetava círculos e limitava seu raio a60pixels, subestimando a forma de perto. O novo overlay projeta segmentos do cilindro e dos hemisférios em3D, sem esse limite em pixels. É uma malha de diagnóstico aproximando a cápsula analítica, não o contorno exato da mesh do capacete.

A revisão de compatibilidade passou para0x84. Testes de geometria verificam acerto no novo topo, erro acima dele, extensão acompanhando cabeça inclinada, pescoço inalterado e cobertura agachada. Build e nove testes C++ passaram. Evidências específicas em `out/pvp-validation/20261027-head-crown/`.

Captura nativa75s após o ajuste: três partidas completas, gate de ciclo aprovado;1285snapshots201eventos, zero divergências. Dois headshots de52HP registrados pelo host contra o corpo remoto, incluindo eliminação. O overlay foi inspecionado em captura durante a contagem com ambos vivos; o ajuste fino em aproximação equivalente à imagem do usuário ainda deve ser confirmado manualmente.

Regressão de combate normal100s após o ajuste de cabeça: gate PvP bilateral aprovado,1514snapshots314eventos, zero divergências. O gate bilateral não passou no cenário de8s por falta de eliminação do convidado antes do prazo; o cenário normal foi usado para verificar esse requisito, separado do gate de partidas/headshots.


## Sincronização da passada (revisão 0x85)

O usuário validou visualmente a cobertura da cabeça após o ajuste de capacete. Esse ajuste foi preservado.

O rig local integrava a marcha pelo deslocamento dos pés; o corpo remoto integrava outro relógio a partir da velocidade suavizada. Os dois podiam representar pernas em fases diferentes. Agora o rig local publica sua fase, velocidade já filtrada e direção local nos bits livres dos flags de pose: bits0–4 preservam ações; bits5–14 carregam fase em1024passos; bits15–22 velocidade0–10m/s em256passos; bits23–30 direção em256passos; bit31 marca amostra válida.

`Body::LocalHitBones` publica um inteiro atômico após construir o rig. `MultiplayerManager` o inclui no estado enviado a30Hz. `World` já transporta os flags nos dois caminhos: estado do convidado para o corpo no host, e pose publicada do host para o corpo no convidado. Não se enviam ossos ou matrizes, nem se alteram tamanhos dos pacotes. O modo coop mantém os flags antigos e a integração local da marcha.

`anim::Locomote` usa a amostra válida diretamente para escolher a fase e a mistura da marcha; não integra novamente a fase recebida. Sem amostra válida mantém o comportamento anterior. A pose recebida é mantida até a próxima atualização, sem extrapolação. O torso nativo, a postura e a morte continuam nos caminhos existentes. O estado local da marcha também é reiniciado quando muda o epoch. A compatibilidade PvP exige0x85; a sessão rejeita0x84.

Arquivos alterados: `coop_anim.h/.cpp` codificam e consomem a passada; `coop_body.h/.cpp` publicam a amostra e a entregam ao animador remoto; `coop_pose.h/.cpp` a aplicam tanto ao corpo nativo quanto ao fallback; `multiplayer.cpp` a inclui no envio. Os testes existentes de rig e sessão cobrem quantização, preservação dos bits de ação, amostra inválida, reprodução com relógios diferentes e recusa da revisão anterior. Não foi necessário criar um novo script: `pvp_rig_report.py --moving` mede a diferença usando os logs existentes.

Limites: isso sincroniza a apresentação da marcha, sem rewind histórico ou autoridade nova de movimento. A latência entre amostras e a suavização da posição continuam existindo. O relatório compara posições de ossos em pares compatíveis, não prova sozinho o encaixe da cápsula na mesh. A fluidez de pernas e arma precisa de validação visual manual; DM03.2 continua aberto até essa aceitação e a revisão dos demais critérios.


Validação da passada: Release e nove testes C++ aprovados. Captura PvP100s com movimento e tiro nativos passou no gate bilateral de acerto/eliminação/respawn/entrega ao convidado/zeroNPCs:1433snapshots304eventos, zero divergências. Nos pares móveis, pernas do jogador0:29pares, mediana4,11cm, p9516,44cm; jogador1:26pares, mediana4,94cm, p9514,41cm. A captura anterior sem sincronização tinha mediana18,67/28,16cm e p9543,02/48,40cm. São capturas distintas do mesmo perfil de teste, com diferentes pares de poses aceitos pelo relatório; não constituem um replay idêntico. Evidências: `out/pvp-validation/20261027-gait-sync/`, incluindo logs, gate e `rig-moving.log`.

Regressão coop40s aprovada:411snapshots18eventos, zero divergências. O aceite visual da passada continua pendente; iniciar com `BLACK_PVP_HITBOXES=1 ./tools/coop_window.sh`.


## Mira durante movimento entre disparos

Após a sincronização das pernas, o usuário confirmou melhora, mas observou retornos intermitentes à guarda ao atirar andando. Na sessão manual `out/pvp-sessions/20261027-204931-53519/host.out`, os registros alternavam `SH_AR_S_160`/estado13 (mira) e `SH_AR_S_MOV`/estado1 (guarda em movimento). O temporizador de mira durava apenas1segundo após cada disparo; intervalos entre rajadas e recargas podiam deixá-lo expirar durante a caminhada.

`Body::Update` agora renova uma mira já ativa no PvP enquanto a velocidade apresentada for pelo menos0,25m/s ou o jogador estiver recarregando. Caminhar sozinho não ativa a mira. Após parar sem novos disparos ou recarga, o temporizador expira em1segundo; morte limpa a retenção imediatamente. A mudança é apenas na seleção do torso nativo: preserva a passada sincronizada, os volumes de acerto, o slot2 e o comportamento anterior do coop. Não muda o protocolo/Ready0x85. É uma retenção de postura de combate, não um novo evento de tiro: som, flash e dano continuam associados aos disparos confirmados.


Validação: Release aprovado; captura nativa100s `/tmp/coop-run-tF9SIh` passou no gate bilateral de acerto/eliminação/respawn/entrega/zeroNPCs,798snapshots258eventos, zero divergências. No host, o clip de mira entrou aos40,670s e ficou sem transição para guarda até o corpo parar (stand aos60,674s). No convidado, mira aos49,013s até stand aos61,093s, também sem transição intermediária para `S_MOV`. Movimento anterior ao primeiro disparo permaneceu em guarda, como previsto. Isso confirma seleção de estado/clip nos logs; a aparência final ainda depende do teste visual do usuário. A captura rodou aproximadamente14fps; os segundos dos logs são tempo de parede, enquanto o atraso de retenção usa o tempo da simulação. Mediana das pernas móveis5,09/4,43cm,15/19pares. Evidências preservadas em `out/pvp-validation/20261027-moving-aim/`. Não foi repetida a suíte C++: a alteração está na seleção de estado da engine, validada pela captura nativa.

Aceite manual posterior: o usuário confirmou “tudo ok” após a correção de retenção da mira em movimento e autorizou seguir. Cabeça, melhora da marcha e postura de tiro ficam aceitas para o incremento atual; isso não homologa por si só toda a matriz de DM03.1/DM03.2.
