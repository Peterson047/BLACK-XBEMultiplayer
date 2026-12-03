# Como o PvP foi implementado

Marco funcional da branch `codex/pvp-arena`, commit inicial `398dca3`, validado manualmente em 27/10/2026. Este documento descreve o caminho implementado; [PVP-INVESTIGACAO.md](PVP-INVESTIGACAO.md) preserva o diagnóstico anterior e [PVP-SCRIPTS.md](PVP-SCRIPTS.md) explica as ferramentas.

## 1. Reaproveitamento do coop e negociação da sala

O PvP usa transporte, carga de missão, snapshots e corpo remoto já existentes no coop. Não foi criado um segundo motor de multiplayer. O modo da sessão separa as regras: `GameMode::Coop = 0` e `GameMode::PvpArena = 1`.

O host ativa o modo com `BLACK_PVP_ARENA=1`. O anúncio de sala transporta o modo no byte `RoomState.reserved`. O convidado o adota antes de carregar e confirma no byte alto de `ReadyState.reserved`; o byte baixo mantém os pedidos anteriores. O tamanho desses pacotes não mudou. O host exige a máscara de presença dos dois participantes e confirmação do modo: um convidado legado que só confirme coop não libera a partida PvP.

Implementação: `src/net/coop_protocol.h`, `src/net/coop_session.h/.cpp` e integração em `src/game/coop_adapter.cpp`.

## 2. Arena sem bots, com corpo remoto

Os hooks de criação de ponto, grupo e template da campanha (`sub_001B3030`, `sub_001B3130`, `sub_001EB150`) consultam `pvp::BlockCampaignSpawn`. Em PvP, encerram o caminho antes da criação dos NPCs. Caminhos de replay também são suprimidos. Não se apagam pools de atores nem se escondem bots por teleporte.

O problema seguinte foi que o corpo remoto do coop dependia dos recursos de um soldado ativo. `Body::FindBodyResources` passou a resolver os recursos residentes de Veblensk: descritor 30 no gerenciador de atores (`manager + 0x7A20 + index * 0x40`), tipo de animação 6 e mesh 2. São conferidos descritor, tipo, quantidade de meshes, tabela de clips e slots. O slot emprestado para criar o corpo é restaurado. Essa seleção é específica da missão 1.

`pvp::AuditFrame` enumera atores e verifica separadamente o corpo remoto. Os registros `pvp: arena ... npcs=0 ... body_live=1` permitem conferir que a remoção de NPCs não removeu o parceiro. A auditoria observa o estado; não o corrige destruindo atores.

## 3. Disparo e autoridade do host

O hook do disparo nativo (`sub_001DBD50`, em `coop_world.cpp`) identifica o tiro da arma local e chama `pvp::LocalShot`. O código encontra o índice da arma no catálogo e captura origem/direção do protagonista. O host resolve seu tiro diretamente; o convidado envia o comando confiável `PvpShot` (tipo 26).

A thread de rede entrega eventos ao adaptador. `pvp::Queue` guarda uma fila protegida por mutex, limitada a 128 entradas; `pvp::Frame` a consome na thread do jogo. Assim, acesso à memória nativa e resolução do combate permanecem na thread do motor. O HUD lê os estados publicados em atomics.

Antes de aplicar dano, `ResolveShot` confere:

1. Epoch da rodada, identidade da partida e gerações de vida do atirador e alvo; ambos precisam estar vivos. A identidade do tiro em `event_id` deve ser não zero e posterior à última consumida nessa vida.
2. Confirmação de spawn e proteção dos dois jogadores. Durante os dois segundos de proteção, o participante também não causa dano.
3. Intervalo mínimo de 90 ms entre intenções processadas e dados válidos do catálogo da arma.
4. Arma reportada pelo convidado compatível com seu último estado equipado.
5. Origem do tiro a no máximo três metros dos pés observados do atirador.
6. Interseção do raio normalizado com os ossos do alvo dentro do alcance da arma.
7. Ausência de parede antes do impacto, com tolerância de 0,2 m junto ao alvo.

O dano usa base, alcance e fator mínimo do catálogo, com queda linear pela distância, multiplicador da região e limite final de 1 a 100 HP. O cliente não envia o dano calculado nem a região acertada.

O host publica `PvpPlayer` (tipo 27): jogador, geração, HP, kills, deaths e posição de spawn ou morte. Flag 1 identifica spawn; flag 2 leva a região de um acerto e a identificação do atirador para o feedback. Eventos de outra rodada ou geração antiga são descartados. O convidado aplica o teleporte que recebeu, sem sortear seu próprio ponto.

## 4. Regiões de acerto no modelo

O cilindro inicial foi substituído por 15 cápsulas ligadas ao esqueleto de 25 ossos. A geometria pura está em `coop_pvp_pure.h`: `RayCapsule`, `RayBones`, `HitRegion` e `RegionDamage`.

| Região | Pares de ossos e raios em metros | Multiplicador |
| --- | --- | --- |
| Cabeça/pescoço | 15–18: 0,115; 14–15: 0,085 | ×2 |
| Tronco | 1–5: 0,18; 5–11: 0,19; 11–14: 0,14 | ×1 |
| Braços | 19–21 e 20–22: 0,085; 21–23 e 22–24: 0,075 | ×0,75 |
| Pernas | 3–6 e 4–7: 0,105; 6–9 e 7–10: 0,09; 9–12 e 10–13: 0,075 | ×0,75 |

A cápsula15–18 estende seu extremo superior em0,08m ao longo do eixo animado da cabeça para cobrir a coroa do capacete. O extremo inferior e a cápsula do pescoço não mudam. `HitVolumeSegment` fornece os mesmos extremos ao tiro e ao overlay, que projeta um wireframe3D sem limitar o raio a60pixels.

`Body::HitBones` lê as matrizes finais da pose remota e as transforma para o mundo. Para tiros contra o próprio host, `Body::LocalHitBones` monta um proxy de terceira pessoa com bind pose, locomoção, postura de arma, mira e ajuste de agachamento. Isso é necessário porque o protagonista nativo tem braços em primeira pessoa, sem um corpo completo equivalente ao remoto. O proxy é aproximado; simetria de mira/agachamento ainda precisa de refinamento.

Se o rig não estiver disponível, o tiro é recusado (`hit_rig_unavailable`); não há retorno silencioso ao cilindro antigo. A interseção seleciona a cápsula mais próxima. Os testes cobrem também raios paralelos, origem dentro do volume, entradas inválidas e espaços entre membros.

Para desenhar os volumes sem ler memória nativa na thread de renderização, o corpo publica um cache atômico dos ossos com sequência de leitura. `DrawPvpHitVolumes` projeta esse cache quando `BLACK_PVP_HITBOXES=1`. Corpos mortos não exibem volumes ativos nem a etiqueta em pé. O HUD mantém o feedback de região por aproximadamente 1,4 s.

## 5. Morte lógica, queda e respawn

O HP PvP pertence ao host e começa em 100. As rotinas de dano nativo ao protagonista e o envio de hurt do coop são bloqueados nesse modo. A vida nativa é mantida positiva, acompanhando a vida lógica enquanto possível; a campanha não deve executar a derrota ou reinício da missão.

Ao zerar o HP, o host registra os pés da vítima, incrementa kills/deaths e agenda o respawn para pelo menos 2.200 ms depois. O corpo remoto congela posição e yaw. O input local perde movimento/disparo durante a eliminação, e o controlador é mantido na posição da morte.

A animação reaproveita `death`, já presente em `assets/anim/body.bca`; nenhum asset novo foi gerado. `DeathPose`, em `coop_pose.cpp`, captura a raiz ao entrar, reconstrói a pose pelo esqueleto e amostra o clip de aproximadamente 0,733 s. O tempo é limitado ao último frame, mesmo se o asset indicar repetição. A pose final permanece até o respawn e substitui locomoção, mira, recarga e recoil.

A geração de vida identifica o novo corpo lógico. Ao reaparecer, são reiniciadas apresentação e camadas de animação, impedindo que a pose caída vire a referência da postura normal. Logs `death_pose phase=start`, `hold` e `reset` registram o ciclo. Não há ragdoll nem câmera de morte; a queda é vista no modelo do adversário.

## 6. Sorteio e validação do spawn

Oito candidatos X/Z foram definidos na rua:

```text
0 (-70,25)   1 (-64,25)   2 (-70,31)   3 (-64,31)
4 (-58,25)   5 (-58,31)   6 (-52,25)   7 (-52,31)
```

Para cada candidato, o host consulta o piso de Y=1,5 até Y=-40. Aceita altura entre -35 e 1,5, aplica folga vertical de 0,08 m e verifica espaço acima e raios laterais de 0,5 m em duas alturas. Exclui candidatos a menos de cinco metros do adversário no plano X/Z.

As consultas usam máscara 3, incluindo geometria estática dos setores e objetos sólidos. A máscara 2 usada em experimentos anteriores não enxergava o piso necessário. As verificações atuais são amostragens geométricas, não uma cápsula física completa nem prova de navegabilidade.

`ChooseSpawn` usa xorshift e rejection sampling para evitar viés de módulo entre os elegíveis. A seed pode vir de `BLACK_PVP_SEED`; sem ela, usa `std::random_device`. Mesma seed só reproduz a seleção se posições e conjunto elegível também coincidirem. Sem candidato seguro, o host aguarda e tenta novamente.

O teleporte passa pela rotina nativa `001CE660`, limpa velocidade vertical e atualiza os pés anteriores. O spawn incrementa a geração, restaura 100 HP, repõe o carregador observado e ativa proteção por dois segundos. Para o convidado, o host espera observar sua posição perto do destino antes de liberar combate e limites, evitando tratar um snapshot anterior como fuga da arena.

Os limites são X[-82,-40], Z[12,43], Y[-38,5]. Sair conta morte sem kill adversário e solicita retorno imediato, sem aguardar o clip de eliminação. A verificação periódica de spawn explica o intervalo observado de aproximadamente 2,2–3,2 s após morte por tiro; falta de candidato pode prolongá-lo.

## Validação e refinamentos

A build Release e oito testes C++ passaram. Na captura bilateral de 90 s foram comparados 1.655 snapshots e 148 eventos, sem divergência; o gate PvP confirmou dano, eliminações e respawn nos dois sentidos. Outra captura confirmou headshot de 52 HP com pistola e eliminação na cabeça. Logs e inspeção visual confirmaram a pose caída e os resets. Regressão coop de 30 s: 392 snapshots, 17 eventos, zero divergências. O usuário confirmou o funcionamento manualmente.

O gate de logs não mede precisão visual das cápsulas nem testa automaticamente a animação de morte. Permanecem para refinamento o proxy local, agachamento/mira, latência, critérios completos de suporte do spawn e partidas prolongadas. Movimento e inventário ainda não são integralmente simulados no host; granadas, outros mapas, reconexão e regras completas de partida não fazem parte deste marco.


### Identidade de disparo (Ready0x86)

`PvpShot.event_id` identifica a intenção de disparo, enquanto `event_seq` continua pertencendo à fila confiável de comandos. Host e convidado incrementam um contador local não zero para cada disparo nativo; o host usa `ShotSequence` por jogador/vida, após validar epoch/partida/gerações e antes de proteção/cadência. Duplicatas e sequências anteriores são recusadas com `reason=shot_sequence`, mesmo se forem reenviadas em outro envelope confiável. Lacunas são aceitas e a comparação modular suporta rollover, reservando zero; saltos de meia faixa são recusados. Ao renascer, o filtro é limpo, e tiros da vida anterior continuam recusados pela geração. Uma intenção recusada por proteção/cadência já foi consumida e não pode ser reaplicada após o prazo. Logs de `fire` e `hit` incluem `shot=`. Tamanho e tipo do pacote permanecem iguais. A cadência e a munição ainda não são específicas/autoritativas por arma.
