# M0 — Investigação inicial e primeiro incremento

Data: 27/10/2026. Planos versionados em `b65954a`. Estado: M0 em execução, não concluído. As constatações abaixo vêm da leitura do código; não equivalem a novos testes nativos de inventário, pose ou revanche.

## Lifecycle de dois jogadores — DM02.1

`coop_pvp.cpp` mantém `std::array<Player,2>` e usa `1-id` para o oponente. `Body` apresenta um único parceiro remoto. Isso corresponde ao escopo de dois confirmado pelo usuário, sem exigir generalização agora.

O reset PvP atual ocorre quando `GetStartEpoch()` muda: limpa players, magazines, feedback e prontidão. `CoopSession` usa esse epoch para a rodada/carga da missão. Reutilizar apenas esse campo para revanche na mesma carga não oferece um reset independente. Alterar o epoch indiscriminadamente também alcança snapshots, eventos e rotinas de missão compartilhadas com coop.

Decisão técnica inicial: o deathmatch precisa de `match_id` próprio dentro da carga, mantendo a geração de vida para cada respawn. Intenções de tiro e eventos de score devem carregar/validar a identidade da partida na integração futura. O núcleo já modela isso; o protocolo existente ainda não foi alterado.

`Body::OnLevelTeardown` invalida o cache de ossos e limpa ator/clip/slot quando o manager corresponde. O reset de revanche deverá existir sem executar esse teardown de nível e sem reutilizar a pose de morte como postura base. Necessário testar três revanches reais quando a integração existir.

## Rig de acerto — DM03.1

Há dois caminhos diferentes: `Body::HitBones` transforma a pose remota animada; `Body::LocalHitBones` reconstrói um proxy com locomoção, rifle_hold, pitch e agachamento. O segundo usa altura dos olhos para inferir agachamento e aplica deslocamento/IK próprio. Isso identifica uma fonte concreta de assimetria, mas ainda não quantifica o erro.

Próxima medição: de pé/agachado, parado/andando, mirando/recarregando, com papéis trocados; registrar pés, olho, yaw/pitch, extremos das cápsulas e impacto. Definir tolerância com essas medidas, antes de substituir o rig. As capturas anteriores comprovam dano funcional e morte, não equivalência exata das poses.

## Inventário — DM06.1

`Teleport` encontra arma em `player+0x29C`, entrada em `weapon+0xE8`, inventário em `weapon+0xF4` e carregador em `inventory+0x18`. A reposição atual usa o maior carregador observado por entrada; não conhece necessariamente a capacidade nominal, reserva, concessão ou troca de arma.

As rotinas do corpo em `coop_body.cpp` tratam anexos e arma visual do parceiro. Conceder uma arma visual ao corpo não comprova aquisição de arma jogável pelo protagonista. Não reutilizar esse caminho como pickup sem investigação adicional.

Próximo spike nativo: mapear aquisição/equipar/troca/recarga no protagonista, conceder duas armas reais nos dois papéis, conferir munição/reserva e remover concessão duplicada. DM06.1 permanece aberto; nenhum pickup novo está implementado.

## Primeiro incremento executado

`src/game/coop_pvp_match.h` fornece um núcleo independente do motor, ainda sem ligação com a arena:

- Configuração validada: defaults de20frags,10min e contagem3s, alteráveis no código chamador.
- Estados Idle/Countdown/Playing/Finished e término por frags, tempo ou abandono.
- Frags assinados para penalidade de suicídio e contador separado de deaths.
- Resultado congelado; empate por tempo tem vencedor−1, distinguido do abandono pelo motivo.
- Identidade crescente de partida e deduplicação de morte por geração da vítima.
- Prioridade do relógio: tiro processado no instante exato do prazo não altera resultado.
- Reset de scores/gerações ao iniciar outra partida, validação de limites e proteção contra overflow do relógio.

Isso adianta o núcleo de DM02.2 e parte das regras DM01. Não conclui sessão, rede, UI, revanche jogável ou contrato de produto. Valores numéricos são os defaults iniciais das propostas, não valores de balanceamento homologados.

## Matriz inicial de aceite — DM09.1

| Requisito | Verificação neste incremento | Gate nativo ainda necessário |
| --- | --- | --- |
| Sem score na contagem | Teste do núcleo | Input/tiro bloqueado nos dois jogos |
| Frag termina uma vez | Teste de score e resultado congelado | Mesmo resultado no host e convidado |
| Tempo e empate | Testes no limite exato e empate | Relógio/HUD sincronizado |
| Penalidade de suicídio | Teste de frag negativo e death | Limites da arena integrados à regra |
| Evento repetido/vida antiga | Teste de geração e partida | Retransmissão/reordenação de rede |
| Revanche limpa score | Reinício do núcleo com ID crescente | Três partidas sem recarregar processo |
| Abandono sem vencedor | Teste do núcleo | Timeout/saída real em todas as fases |
| Consistência do rig | Investigação de código apenas | Matriz bilateral de pose e tolerância |
| Equipamento/pickups | Investigação de código apenas | Spike com duas armas e disputa de coleta |

## Próxima integração

Definir transporte/versionamento do estado da partida e comando de revanche; conectar o núcleo à thread do host, bloquear resolução fora da fase Playing e publicar relógio/resultado. Preservar geração entre revanches ou incluir match_id em toda intenção/evento antes de habilitar reset. A configuração precisa ser confirmada pelo convidado. O placar atual usa kills sem sinal; o frag assinado do núcleo exigirá um campo/contrato próprio, sem reinterpretar o contador existente silenciosamente. O núcleo deduplica mortes já vistas; a integração continua responsável por validar a geração de vida atual antes de encaminhar uma eliminação. Não expor o novo ciclo como funcional enquanto esses contratos e o gate nativo não estiverem completos.

## Verificação deste incremento

`bash tools/dev_check.sh cpp` passou nos oito testes, incluindo o núcleo de partida, com sockets locais habilitados para a suíte de sessão. A primeira tentativa em sandbox falhou ao criar socket (`fd >= 0`); a repetição com acesso UDP concluiu `DEV CHECK OK`. Log local: `/tmp/black-dm-match-cpp-network.log`. Nenhuma nova validação dentro do jogo foi realizada, pois o núcleo ainda não é chamado pelo motor.
