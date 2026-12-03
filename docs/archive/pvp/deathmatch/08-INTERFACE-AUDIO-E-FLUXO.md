# DM08 — Interface, áudio e experiência de partida

> **Referência histórica do duelo.** Para o trabalho TDM, consultar a [revisão DM01–DM09](../../tdm-fases/REVISAO-DM01-DM09.md) e o [plano ativo](../../../tdm/TDM-PLANO-DE-EXECUCAO.md). Regras e checkboxes abaixo registram o escopo antigo e não aprovam entregas TDM.

Status: planejado. Nenhuma tarefa abaixo está concluída por constar neste plano.

## Objetivo macro

Permitir iniciar, entender, jogar e repetir uma partida sem comandos de diagnóstico ou leitura de logs.

## Base atual

HUD provisório mostra HP/KD, inimigo e hit confirmado; lançadores de shell iniciam a sessão. Não há fluxo completo de deathmatch no jogo.

## Dependências

DM01/DM02 para regras e fases; DM04 para morte/proteção; DM06 para arsenal. Wireframes podem começar antes.

## Objetivos micro

### DM08.1 — Desenhar fluxo de telas

- [ ] Criar/entrar na sala, endereço/porta, modo, regras, pronto, contagem, partida, resultado e revanche/saída. Tratar falha de conexão, build incompatível e carga sem recurso.

Entrega/aceite: Fluxo navegável definido para host e convidado, com recuperação de cada erro.

### DM08.2 — Revisar HUD de combate

- [ ] Vida, munição, arma, relógio, líder/placar, proteção e limite da arena. Decidir remover HP inimigo e etiqueta permanente do protótipo da apresentação final; proposta: revelar apenas informação prevista nas regras.

Entrega/aceite: HUD legível nas resoluções alvo e sem informação que contradiga as regras de visibilidade.

### DM08.3 — Adicionar placar e kill feed

- [ ] Placar por frag/death com desempate de ordenação explícito, nome, ping quando disponível e indicador local. Kill feed com autor, vítima, arma/headshot e suicídio, limitado em tamanho/tempo.

Entrega/aceite: Eventos confirmados aparecem uma vez; placar final idêntico ao host.

### DM08.4 — Refinar som e feedback

- [ ] Diferenciar tiro local/remoto, hit confirmado, eliminação, coleta, contagem, proteção e fim. Preservar espacialização e não tocar efeitos de eventos obsoletos. Opções de volume respeitadas.

Entrega/aceite: Feedback funciona sem depender exclusivamente de cor e sem som duplicado por retransmissão.

### DM08.5 — Entregar configuração e acessibilidade básica

- [ ] Regras do host com faixas válidas, mensagens claras, teclado/mouse e controle, escala/contraste de HUD e identificação sem depender só de cores. Escolher idioma base conforme projeto.

Entrega/aceite: Partida completa operável no input alvo; texto de erro indica como recuperar.

### DM08.6 — Limpar apresentação de campanha

- [ ] Ocultar objetivos e mensagens incompatíveis, impedir telas de derrota e limitar overlays técnicos a diagnóstico. Manter comportamento normal quando sessão for coop.

Entrega/aceite: Jogador percebe um deathmatch consistente do menu ao resultado, sem instruções residuais da campanha.

## Critério de conclusão do macro

Duas pessoas completam o fluxo do jogo sem terminal após abrir o executável; logs ficam como ferramenta de suporte.

## Validação

Playtest guiado sem explicar comandos, resoluções/input alvo, nomes longos, erros de rede, resultado e três revanches; regressão visual do coop.

## Riscos e limites

Ranking persistente, contas, progressão, cosméticos e matchmaking não são necessários para consolidar a primeira versão.
