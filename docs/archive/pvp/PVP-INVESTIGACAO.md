# PvP: investigação inicial

Data: 27/10/2026. Base: `152fb66`, branch `codex/pvp-arena`.
Diagnóstico histórico anterior à implementação. Corpo remoto, combate PvP, spawn aleatório, morte animada e regiões de acerto foram implementados posteriormente; o estado atual está em [PVP-PLANO.md](PVP-PLANO.md). As recomendações abaixo registram a investigação original.

## Estado atual confirmado no código

- Port C++20 do BLACK de Xbox, recompilado estaticamente, SDL3/Vulkan no Linux. Assets e código gerado existem localmente, mas não são versionados.
- Coop para host e convidado, com sessão UDP, rodada identificada por epoch, registro de entidades, snapshots e eventos de mundo. `coop_client.cpp` limita a simulação do convidado; não se trata somente de duas campanhas sincronizadas por posições.
- `coop_body.cpp` cria um corpo nativo do parceiro. No host pode funcionar como pawn; no convidado representa o host. A movimentação usa a colisão do protagonista local do convidado: não assumir que o host já valida colisão e deslocamento remoto.
- O corpo recebe a equipe do protagonista e sua vida nativa é mantida em `kGhostLife`. `Body::ApplyDamage` contabiliza impactos; não mantém uma vida PvP. `coop_combat.cpp` encaminha `PartnerHurt` para aplicar dano no protagonista do convidado.
- `coop_world.cpp::ProcessGuestHits` resolve identidades de atores vivos, exclui o corpo do parceiro e valida origem, direção, alcance e bloqueio. O caminho atual não oferece um contrato explícito para convidado atingir protagonista do host. O seletor local de alvo também filtra equipe.
- Há evolução de animação, mira, disparo, recuo e recarga até o HEAD. Parte da documentação descreve propostas antigas; a descrição de parceiro apenas visual não representa todos os caminhos atuais.
- O registro histórico de 23/10 relata validação nativa curta de mundo e reinício. Isso não comprova PvP, missão completa nem spawn aleatório nesta branch.

## Isolar uma arena sem bots

Começar com uma área residente da missão 1 (Veblensk). O extrator `tools/extract_mp_map.py` prepara recursos, mas não prova remoção de bots: ele preserva recursos da campanha e depende de hooks em runtime. Preservar tabelas de fala exigidas pelo carregador.

Pontos de intervenção existentes em `coop_world.cpp`:

| Hook | Papel |
| --- | --- |
| `sub_001B3030` | Spawn por ponto; retorno AL indica nascimento |
| `sub_001B3130` | Spawn por grupo; até quatro atores |
| `sub_001EB150` | Spawn por template; retorna ator |
| `sub_001DF340` | Construção nativa também usada pelo parceiro; não bloquear indiscriminadamente |

Proposta: modo de sessão PvP explícito, ativado antes do carregamento e acordado pelos peers, com bloqueio dos spawners da campanha em ambos os processos. Preservar convenções de retorno e pilha já tratadas pelos hooks. Impedir também aplicação de spawns da campanha recebidos por replay/snapshot no modo PvP.

Bloquear novos spawns não garante mapa vazio: instrumentar construção e lista de atores desde a carga inicial para detectar NPCs preexistentes ou caminhos adicionais. Só considerar remoção de NPC já vivo após verificar seu ciclo de destruição nativo. O histórico do projeto registra crashes ao alterar categoria/contadores ou teleportar NPCs para escondê-los.

Investigar separadamente gatilhos de vitória, derrota, checkpoint, transição e streaming: sem bots, objetivos podem ficar impossíveis ou encerrar a arena. Não desligar todo tick do mundo, pois colisão, objetos, recursos e apresentação dependem dele. Delimitar a área jogável antes de permitir spawn distante.

## Dois jogadores e dano

Reutilizar os dois protagonistas locais e o corpo remoto existente; não é necessário duplicar o protagonista embutido em `world+0x30`.

Adicionar identidade explícita de jogador (host 0, convidado 1), vida confirmada pelo host e regras por modo. A identidade nativa 0/0 não distingue esses participantes. Definir alvos de jogador separados dos alvos NPC.

1. Host atira no corpo do convidado: validar impacto, calcular dano uma vez no host e publicar resultado para ambos.
2. Convidado atira no host: enviar intenção; host verifica participante, rodada, sequência, arma/cadência, origem, direção, geometria e alvo antes de aplicar dano ao protagonista nativo.
3. Manter vida lógica e apresentação nativa coerentes. Não confiar no dano numérico enviado pelo cliente; calculá-lo pela arma validada. Evitar aplicar o mesmo impacto no caminho nativo e no evento recebido.
4. Morte PvP deve suspender dano/input relevante e levar ao respawn próprio, sem acionar derrota/reinício cooperativo da missão. O ciclo seguro de recuperação do protagonista ainda precisa ser investigado.

Trocar a equipe é uma parte da investigação dos filtros de colisão e tiro; não substitui esses contratos.

## Spawn aleatório

Usar catálogo de pontos medidos e validados na área, com posição dos pés e orientação. Não gerar XYZ arbitrário nem presumir que spawn de soldado serve para protagonista.

O host escolhe e publica ponto, jogador, epoch e geração de respawn. O cliente aplica a decisão uma única vez. Rejeitar eventos antigos, duplicados e pontos inexistentes. Aplicar a transformação no tick do motor, por caminho nativo verificado, atualizando câmera/controlador e descartando interpolação anterior.

Filtrar pontos por chão/colisão, espaço para a cápsula, recursos residentes e distância do adversário; evitar o mesmo ponto para os dois. Preferir pontos fora da linha de visão quando houver alternativa. Se nenhum ponto for seguro, aguardar e tentar novamente, sem escolher coordenadas inválidas. Registrar seed e decisões para reprodução; validar distribuição entre candidatos elegíveis, sem exigir uniformidade entre pontos excluídos por segurança.

## Critérios de validação em execução

| Etapa | Evidência exigida |
| --- | --- |
| Base coop | Testes existentes e duas instâncias conectadas na mesma rodada |
| Arena | Zero NPCs de campanha vivos após carga e ao atravessar todos os gatilhos da área; parceiro preservado; sem transição indevida |
| Participantes | Movimento independente, corpo remoto coerente e duas visões; atravessar limites não permite sair da arena |
| Host → convidado | Tiro real reduz vida uma vez e ambos observam o mesmo resultado |
| Convidado → host | Mesmo comportamento no sentido inverso; parede bloqueia tiro |
| Rejeições | Disparo inválido, repetido, fora de cadência e de rodada anterior não causa dano |
| Morte | Um jogador morre sem encerrar a campanha; reaparece com vida e controle coerentes |
| Spawn | Repetir entradas/respawns com várias seeds; nenhum ponto ocupado, sem chão, fora do mapa ou não residente; peers concordam |
| Regressão | Coop continua com regras próprias; desconexão e nova rodada descartam estados anteriores |

Próxima implementação recomendada: modo PvP e instrumentação da arena sem NPCs. Depois provar dano nos dois sentidos, e só então integrar morte e spawn aleatório. Essa ordem permite atribuir crashes à mudança que os provocou.

## Validação da base nesta investigação

Em 27/10, `bash tools/dev_check.sh cpp` passou nos sete testes: protocolo, sessão com UDP local, mundo, apresentação, missão, replicação e combate. A execução restrita inicialmente falhou ao criar socket; a repetição com acesso local liberado passou. Nenhuma sessão gráfica nova foi executada.
