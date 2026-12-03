# Projeto Deathmatch V1

> **Referência histórica do duelo.** Para o trabalho TDM, consultar a [revisão DM01–DM09](../../tdm-fases/REVISAO-DM01-DM09.md) e o [plano ativo](../../../tdm/TDM-PLANO-DE-EXECUCAO.md). Regras e checkboxes abaixo registram o escopo antigo e não aprovam entregas TDM.

Plano de evolução do protótipo PvP de 27/10/2026, com entregas incrementais documentadas neste diretório. Os objetivos abaixo incluem trabalho futuro; os documentos de entrega registram o que foi implementado e testado.

Estado atual em 28/10/2026:

- [Áudio remoto PvP](DM08-AUDIO-PVP-INVESTIGACAO.md): disparos posicionais das 11 armas integrados e validados no mixer em seis partidas; lados/alcance aprovados em playtest. Banco gerado da ISO, scripts e limites documentados.

- [Refatoração estrutural PvP](REFATORACAO-ESTRUTURAL.md): compatibilidade, equipamento, input do pulo, concorrência do HUD e kill feed.

- [M1](M1-ENTREGA.md): ciclo básico de partida, pontuação, resultado e revanche integrado.
- [DM03 — pulo e crouch-jump CS:GO](DM03-MECANICA-DE-PULO-CSGO.md): mecânica de pulo, salto agachado aéreo (*duck-jump*) e dispersão balística de tiro no ar.
- [DM06](DM06-MENU-DE-ARMAS.md): arsenal gratuito em inglês, 11 armas por categorias, B/5s/cancelamento ao andar. Inventário e munição autoritativos/pickups continuam pendentes.
- [DM08 — HUD e Target ID CS2](DM08-HUD-E-SPOTTING-CS2.md): remoção do balão de vida persistente, Target ID sob a mira com dwell time de 250ms e supressão ao atirar; toggle de admin F8.
- [DM08 — Kill Feed](DM08-KILLFEED-PVP.md): feed de eliminações no canto superior direito com arma, destaque em ouro de frags locais e selo de headshot [HS].
- [DM03 — modelos remotos](DM03-ARMAS-REMOTAS.md): correção da disponibilidade e do vínculo dos modelos das 11 armas; calibração de pegada, postura e volumes por arma continua aberta.
- [DM04 — câmera de morte](DM04-CAMERA-DE-MORTE.md): queda em primeira pessoa para o jogador eliminado e restauração no respawn.
- [DM03 — rig](DM03-CALIBRACAO-NATIVA.md): tronco nativo, cabeça, marcha e postura de tiro preservados. M2 e os marcos seguintes ainda têm critérios de aceite pendentes.

## Produto a entregar

Um deathmatch para duas pessoas na arena de Veblensk: criar/entrar na sala, iniciar uma partida com regras visíveis, escolher gratuitamente o equipamento ao nascer a partir da mesma lista de armas, disputar armas e munição no mapa, morrer e reaparecer com segurança, acompanhar placar/tempo, encerrar por condição de vitória e jogar revanche sem reiniciar o processo.

A primeira versão deve ter combate coerente para host e convidado, apresentação própria de PvP, tratamento de desconexão e instruções reproduzíveis. O host determina regras, dano, pontos, inventário, pickups e término. Movimento precisa atingir o contrato de validação e o perfil de rede homologado; não se promete arquitetura competitiva antes da investigação correspondente.

## Decisões e propostas

| Item | Definição | Situação |
| --- | --- | --- |
| Participantes | Dois jogadores primeiro; expansão posterior | Confirmado pelo usuário |
| Formato | Todos contra todos, sem equipes; na V1 equivale a um duelo | Direção do projeto |
| Armas | Escolha gratuita ao nascer pela mesma lista para ambos; pickups depois | Confirmado pelo usuário, substitui kit obrigatório |
| Arena | Primeira arena em Veblensk, com perímetro e spawns revisados | Proposta baseada no protótipo |
| Encerramento | 20 frags ou 10 minutos, o que ocorrer primeiro | Proposta a validar |
| Empate por tempo | Resultado empatado, sem prorrogação na V1 | Proposta a validar |
| Pontuação | Kill +1 frag; death +1 morte; suicídio/limites −1 frag | Proposta a validar |
| Abandono | Interromper partida sem vencedor; mostrar motivo | Proposta a validar |
| Início/revanche | Prontidão dos dois, contagem de 3 s; resultado por 10 s, host solicita nova partida | Proposta a validar |
| Vida/respawn/proteção | Base100HP; preservar referência atual e ajustar após playtest | Valor inicial, não balanceamento final |
| Protegido | Sem receber nem causar dano; indicação visível | Base atual a revisar no contrato |
| Explosivos | Fora do arsenal habilitado até investigação e gate próprios | Proposta de escopo V1 |
| Rede | LAN como base; perfil suportado definido por medição | Limite atual, homologação pendente |

Os valores propostos permitem decompor o trabalho, mas devem ser fechados em DM01 antes de implementar regras definitivas. Não há estimativa de calendário: primeiro executar as investigações de rig, inventário e ciclo de partida. A quantidade de tarefas não equivale a esforço uniforme.

## Segmentação por objetivos macro

| Macro | Resultado verificável | Objetivos micro | Dependências principais |
| --- | --- | --- | --- |
| [DM01 Produto e regras](01-PRODUTO-E-REGRAS.md) | Contrato V1 sem regras implícitas | DM01.1–DM01.5 | Decisões de produto |
| [DM02 Sessão e partida](02-SESSAO-E-PARTIDA.md) | Início, fim e revanche sincronizados | DM02.1–DM02.5 | DM01 |
| [DM03 Combate e autoridade](03-COMBATE-E-AUTORIDADE.md) | Pose, tiro, arma e movimento consistentes | DM03.1–DM03.6 | DM01, identidade de partida DM02 |
| [DM04 Vida, morte e respawn](04-VIDA-MORTE-E-RESPAWN.md) | Ciclo de vida claro e restaurado | DM04.1–DM04.5 | DM02, rig DM03 |
| [DM05 Arena e spawns](05-ARENA-E-SPAWNS.md) | Pontos seguros e arena homologada | DM05.1–DM05.6 | DM01, DM03, DM04 |
| [DM06 Armas e pickups](06-ARMAS-MUNICAO-E-PICKUPS.md) | Arsenal, munição e coleta no host | DM06.1–DM06.6 | DM01, DM02, DM03, perfil DM05 |
| [DM07 Rede e robustez](07-REDE-E-ROBUSTEZ.md) | Consistência sob rede e desconexão | DM07.1–DM07.5 | Contratos DM02/DM03/DM06 |
| [DM08 Interface e áudio](08-INTERFACE-AUDIO-E-FLUXO.md) | Fluxo completo compreensível no jogo | DM08.1–DM08.6 | Estados e regras dos demais macros |
| [DM09 Integração e entrega](09-INTEGRACAO-E-ENTREGA.md) | Release reproduzível e aceita | DM09.1–DM09.6 | Gates de todos os macros |

Cada micro tem ID estável, ação, entrega e critério de aceite. Cada macro descreve base atual, dependências, validação e riscos. A execução deve atualizar a tarefa com commit e evidência, não apenas trocar o checkbox. Um macro pode fornecer um contrato antes de estar totalmente concluído; isso permite integração incremental sem esperar todas as suas melhorias.

## Marcos jogáveis e ordem de execução

### M0 — Contrato e riscos técnicos resolvidos

Fechar DM01, inventariar lifecycle de dois participantes (DM02.1), medir rig (DM03.1), provar inventário (DM06.1) e montar matriz de aceite (DM09.1). Entrega: regras acordadas, resultados dos spikes e backlog ajustado. Preservar o protótipo executável como referência.

Gate: nenhuma dependência crítica sem resposta sobre corpo, concessão de armas ou reset de partida. Se uma investigação invalidar a abordagem, revisar o plano antes de construir sistemas dependentes.

### M1 — Deathmatch do início ao resultado

Implementar estado/identidade da partida, prontidão, contagem, relógio, pontuação, término único e revanche (DM02), com HUD mínimo de fase/tempo/resultado de DM08. Usar a arma inicial existente; pickups ainda não são necessários para este marco intermediário.

Gate: três partidas consecutivas encerram corretamente por tempo/frags e não aceitam tiros antigos na revanche. A UI mínima permite testar sem mudar código entre partidas.

### M2 — Combate e ciclo de vida consistentes

Unificar rig, validar arma/munição inicial e movimento básico (DM03.1–DM03.4), refinar morte/respawn/proteção (DM04), homologar o perfil inicial de arena/spawn (DM05) e integrar diagnóstico de DM07/DM09.

Gate: trocar host/convidado não muda sistematicamente o alinhamento dos acertos; vinte ciclos de morte por participante, pontos seguros e nenhuma interação de derrota da campanha. Congelar tolerâncias medidas antes de afirmar consistência.

### M3 — Disputa de recursos no mapa

Implementar arsenal limitado, inventário do host, pickups de arma/munição, recarga, reposição e disputa simultânea (DM06), com feedback mínimo DM08. Reutilizar o perfil DM05 para posições dos itens.

Gate: uma partida completa com todos os recursos habilitados, coleta sem duplicação, reposição no tempo correto e reset de revanche. Regras de cadência/munição validadas pelo host, sem item anunciado que não funcione.

### M4 — Experiência completa e rede homologada

Concluir telas/HUD/placar/kill feed/áudio/input de DM08 e o contrato de robustez de DM07. Medir perfis de rede e decidir política de compensação em DM03.5, depois do alinhamento do rig. Revisar balanceamento com DM03.6 e DM06.5.

Gate: duas pessoas entram, jogam, entendem a morte/proteção, veem o vencedor e repetem pelo jogo; falhas de conexão têm saída clara. Perfil de rede e limites documentados, sem declarar suporte não medido.

### M5 — Produto consolidado

Executar DM09.4–DM09.6: homologação, soak, regressão coop, build identificável, documentação e aceite manual. Consolidar resultados e separar backlog de expansão.

Gate: checklist final abaixo aprovado, evidências vinculadas ao commit da release e nenhuma falha bloqueante/crítica aberta. Não fechar release apenas porque compila ou porque um teste automatizado passou.

## Dependências entre contratos

```mermaid
flowchart TD
    A[DM01 Regras V1] --> B[DM02 Estado da partida]
    A --> C[DM03 Combate e rig]
    B --> D[DM04 Vida e respawn]
    C --> D
    D --> E[DM05 Arena e spawns]
    B --> F[DM06 Inventário e pickups]
    C --> F
    E --> F
    B --> G[DM07 Contrato de rede]
    F --> G
    B --> H[DM08 Interface e áudio]
    D --> H
    F --> H
    G --> I[DM09 Homologação final]
    H --> I
    E --> I
```

O diagrama representa dependências das entregas finais. Instrumentação e integração de DM09 começam no M0; medição de rede, wireframes e auditoria da arena podem ocorrer antes dos gates finais. A rede fornece infraestrutura existente aos demais sistemas; seu macro fecha a homologação depois dos contratos de gameplay.

## Critérios de produto consolidado

- [ ] Regras/configuração idênticas e visíveis nos dois participantes; builds incompatíveis recusadas.
- [ ] Sala, contagem, partida, fim, resultado e revanche funcionam sem reiniciar o processo.
- [ ] Vitória, empate, suicídio/limites, abandono e pontuação têm resultado único no host e convidado.
- [ ] Acertos equivalentes por pose/região nos dois papéis, dentro das tolerâncias acordadas.
- [ ] Arma, cadência, munição, recarga, vida, pickups e score validados pelo host.
- [ ] Morte/proteção/respawn claros; sem derrota da campanha nem estado residual entre vidas.
- [ ] Cada spawn tem suporte, folga e saída; escolha considera exposição/ocupação e falha de forma controlada.
- [ ] Equipamento inicial igual; armas e munição coletáveis com concessão única e reposição consistente.
- [ ] HUD, placar, kill feed, áudio e telas permitem jogar sem diagnóstico técnico.
- [ ] Rede converge no perfil homologado; desconexão encerra com mensagem acionável.
- [ ] Três revanches, sessão de 60 min, repetição de vidas e regressão coop aprovadas no ambiente alvo.
- [ ] Build, scripts, assets exigidos, configuração, resultados e limitações documentados; aceite manual registrado.

## Fora da V1 e futuras expansões

Mais de dois jogadores, times, outros mapas, servidor dedicado, matchmaking, entrada durante partida, reconexão, migração de host, ranking persistente, progressão, ragdoll e killcam histórica. Explosivos só entram se sua investigação virar um escopo aprovado. Nenhum desses itens deve bloquear a V1 por ser uma possibilidade futura, nem ser anunciado como entregue.

## Refinamento atual do combate

[Calibração nativa do rig](DM03-CALIBRACAO-NATIVA.md): base local aproximada do tronco nativo aprovado, com medições em pé/agachado/movimento, combate e revanches. Cabeça validada visualmente pelo usuário. Passada sincronizada na revisão0x85; diferença mediana das pernas em movimento caiu para4–5cm no perfil nativo. Fluidez visual e demais critérios ainda precisam de aceite antes de concluir DM03.1/DM03.2.

## Primeiro ciclo entregue

[M1 — Entrega e evidências](M1-ENTREGA.md): contagem, relógio, frags, resultado e revanche por F6 já integrados. Quatro partidas completas por tempo, término por frag, confirmação real nas duas janelas e regressão coop validados. Rig, inventário/pickups e fluxo completo de menus continuam pendentes.

## Execução iniciada

Planos commitados em `b65954a`. [Investigação M0 e primeiro incremento](M0-INVESTIGACAO.md): lifecycle, diferenças de rig, limites do inventário atual e núcleo de regras testável. Esse registro descreve o primeiro incremento independente; a integração posterior está em M1-ENTREGA.md.

## Acompanhamento

Execução autorizada pelo usuário após solicitar commit dos planos. M0 em andamento e núcleo de regras iniciado; nenhum macro completo. Capacidade e modelo de armas confirmados. Próximas ações: integração do ciclo de partida e spikes nativos de rig/inventário, mantendo as propostas numéricas como defaults configuráveis.

Ao executar um micro, registrar: status, decisão técnica, arquivos/commit, cenário validado, evidência e pendências. Se o aceite não passar, o micro continua aberto. Um desvio de escopo deve atualizar este índice e os macros afetados.

[Menu de armas ao nascer](DM06-MENU-DE-ARMAS.md): prioridade atual de DM06, sem dinheiro/rounds; primeira lista com pistola e AK e equipamento nativo confirmado pelo host.
