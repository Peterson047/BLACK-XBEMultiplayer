# DM02 — Sessão e ciclo da partida

> **Referência histórica do duelo.** Para o trabalho TDM, consultar a [revisão DM01–DM09](../../tdm-fases/REVISAO-DM01-DM09.md) e o [plano ativo](../../../tdm/TDM-PLANO-DE-EXECUCAO.md). Regras e checkboxes abaixo registram o escopo antigo e não aprovam entregas TDM.

Status: em execução. Núcleo e ciclo básico integrados; ver [M1-ENTREGA.md](M1-ENTREGA.md). Revanche por F6 validada; fluxo de saída/menu e homologação de desconexão continuam pendentes.

## Objetivo macro

Entregar uma partida que começa, termina e reinicia sem reiniciar o processo nem herdar estado antigo.

## Base atual

A sala negocia PvP e exige dois peers. O restante é um combate contínuo com epoch de carga e gerações de vida.

## Dependências

DM01.1–DM01.3 e DM01.5 para contrato final; investigação de capacidade pode começar antes.

## Objetivos micro

### DM02.1 — Provar capacidade e lifecycle

- [ ] Inventariar IDs, máscaras, armazenamento de players e atores remotos para o lifecycle de dois participantes aprovado. Hoje há array de dois players, 1−id e um Body remoto: validar criação, reset e teardown. Registrar os pontos que impedem expansão sem implementar N jogadores nesta etapa.

Entrega/aceite: Relatório de lifecycle para dois, limites conhecidos e backlog separado de expansão.

### DM02.2 — Criar estado explícito de partida

- [x] Separar match_id/estado da partida de epoch de carga e generation da vida. Host decide transições e divulga configuração, fase e relógio. Usar tempo monotônico no host; cliente exibe tempo derivado, sem decidir fim.

Entrega/aceite: Contrato de estado e transições replicadas, incluindo reset sem recarregar mapa.

### DM02.3 — Implementar início sincronizado

- [ ] Prontidão dos participantes, recursos de arena/corpos disponíveis e confirmação da configuração antes da contagem. Bloquear tiro e pontuação fora da partida; reposicionar/resetar todos no início válido.

Entrega/aceite: Ambos veem a mesma partida iniciar; nenhum frag durante carga/contagem.

### DM02.4 — Implementar encerramento único

- [x] Resolver limite de frags/tempo conforme DM01, congelar resultado e publicar um encerramento idempotente. Ordenar tiros e transição na thread do host; definir desempate temporal sem depender da chegada no render.

Entrega/aceite: Resultado e motivo de fim coincidem em todos os peers, inclusive evento duplicado/atrasado.

### DM02.5 — Implementar revanche e saída

- [ ] Resetar placar, timers, proteção, cadáveres, inventário/pickups e filas por partida. Mensagens antigas não podem afetar nova partida. Saída do convidado interrompe; saída do host encerra sessão com retorno claro ao menu, sem migração.

Entrega/aceite: Três partidas consecutivas no mesmo processo e saída em cada fase sem estado residual.

## Critério de conclusão do macro

Uma dupla consegue carregar, jogar até uma condição de término, ver o resultado e iniciar uma revanche pelo fluxo do jogo.

## Validação

Testar transições válidas/inválidas, eventos antigos, kill no fim do relógio, duplo encerramento e desconexão em todas as fases; executar três revanches reais.

## Riscos e limites

Mais jogadores não é um simples ajuste de constante. Entrada no meio da partida, reconexão e migração de host ficam fora da V1, salvo revisão explícita de escopo.
