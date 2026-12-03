# DM01 — Produto e regras

> **Referência histórica do duelo.** Para o trabalho TDM, consultar a [revisão DM01–DM09](../../tdm-fases/REVISAO-DM01-DM09.md) e o [plano ativo](../../../tdm/TDM-PLANO-DE-EXECUCAO.md). Regras e checkboxes abaixo registram o escopo antigo e não aprovam entregas TDM.

Status: planejado. Nenhuma tarefa abaixo está concluída por constar neste plano.

## Objetivo macro

Fechar um contrato de partida que permita implementar e testar os demais sistemas sem regras implícitas.

## Base atual

O protótipo tem HP, K/D e respawn, mas ainda não tem tempo, limite de frags, vencedor ou reinício de partida.

## Dependências

Nenhuma. Bloqueia escolhas finais de capacidade, arsenal e critérios de vitória.

## Objetivos micro

### DM01.1 — Definir participantes e formato

- [ ] Registrar a decisão confirmada pelo usuário: dois jogadores na V1, todos contra todos, sem equipes; expansão posterior. Definir explicitamente mínimo de dois para começar.

Entrega/aceite: Decisão registrada com capacidade alvo e mínimo para começar.

### DM01.2 — Definir vitória e pontuação

- [ ] Proposta provisória: 10 minutos ou 20 frags, o que ocorrer primeiro; eliminação +1 frag, morte +1 death; suicídio/saída da arena −1 frag, sem atribuição a outro jogador. Empate por tempo termina empatado na V1. Sem assistências no duelo.

Entrega/aceite: Tabela de regras inclui kill, morte, suicídio, desconexão, empate e frag no instante do fim.

### DM01.3 — Definir ciclo de partida

- [ ] Sala → preparação/carga → aquecimento opcional → contagem regressiva → partida → resultado → revanche ou sala. Dano só vale na partida. Proposta: contagem de 3 s e resultado por 10 s; host solicita revanche, demais confirmam prontidão.

Entrega/aceite: Diagrama e tabela de ações permitidas por fase, incluindo quem pode reiniciar.

### DM01.4 — Fechar arsenal e escopo do mapa

- [ ] Registrar a decisão atualizada pelo usuário: escolha individual de armas ao nascer, sem dinheiro, a partir da mesma lista para ambos; pickups de armas/munição depois. Definir arsenal; primeiro consolidar balas e depois avaliar explosivos. Uma arena revisada de Veblensk na V1.

Entrega/aceite: Regras do arsenal e lista de funcionalidades obrigatórias/opcionais aprovadas.

### DM01.5 — Congelar contrato V1

- [ ] Registrar configurações e valores iniciais versionados, distinguindo regra de produto e ajuste de balanceamento. Definir interrupção quando jogadores ficam abaixo do mínimo: partida encerrada sem vencedor por abandono na V1.

Entrega/aceite: Documento único de regras aceito; demais planos referenciam os mesmos valores.

## Critério de conclusão do macro

Uma partida pode ser descrita do início ao fim, inclusive exceções, sem depender de decisões do programador durante a execução.

## Validação

Cenários de mesa: limite de frags, tempo esgotado, empate, abandono, morte no fim e revanche. Comparar resultados esperados com a tabela de regras.

## Riscos e limites

Valores são propostas, não comportamento já implementado. Capacidade de dois e modelo com pickups confirmados; kit, arsenal e regras numéricas continuam propostas.
