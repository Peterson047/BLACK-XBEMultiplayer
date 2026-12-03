# DM06 — Armas, munição e recursos do mapa

> **Referência histórica do duelo.** Para o trabalho TDM, consultar a [revisão DM01–DM09](../../tdm-fases/REVISAO-DM01-DM09.md) e o [plano ativo](../../../tdm/TDM-PLANO-DE-EXECUCAO.md). Regras e checkboxes abaixo registram o escopo antigo e não aprovam entregas TDM.

Status: em execução. Prioridade alterada pelo usuário: menu de escolha de armas ao nascer no deathmatch, sem dinheiro e sem rounds.

## Objetivo macro

Criar escolhas de combate e recuperação de recursos com estado consistente para todos.

## Base atual

Pistola inicial e arma nativa; respawn repõe o carregador observado. Ainda não existe inventário PvP completo nem pickups homologados.

## Dependências

Modelo atualizado: mesma lista e condições de escolha para os dois jogadores, com seleção individual ao nascer; sem dinheiro/preços/compra/rounds. Pickups continuam planejados para depois. DM01.4 ainda fecha o arsenal. DM03.3 fornece autoridade das armas; DM02 fornece reset da partida; DM05 fornece locais seguros.

## Objetivos micro

### DM06.1 — Provar acesso ao inventário nativo

- [ ] Mapear equipar, trocar, recarregar, reserva, descarte e concessão de armas, incluindo efeitos locais/remotos. Investigar suporte às armas escolhidas e ausência de gatilhos da campanha.

Entrega/aceite: Spike com duas armas concedidas e replicadas, sem duplicação nem dependência de NPC.

### DM06.2 — Definir arsenal e equipamento inicial

- [ ] Selecionar conjunto pequeno com papéis distintos e dados versionados. Menu inspirado no CS abre ao nascer, com escolha individual gratuita a partir da mesma lista para ambos. Confirmar a escolha pelo host e aplicar a arma jogável no spawn; preservar a apresentação remota.

Entrega/aceite: Lista e menu de equipamento, limites de munição e regras de escolha por vida.

### DM06.3 — Implementar inventário do host

- [ ] Host aplica concessão, consumo, troca e recarga com sequência/versão; cliente prevê apresentação e reconcilia. Reset por vida/partida e bloqueio enquanto morto/fora de partida.

Entrega/aceite: Munição e arma final coincidem; comandos repetidos não concedem recurso duas vezes.

### DM06.4 — Implementar pickups de armas e munição

- [ ] Entidades com ID, posição, disponível/consumido e prazo de reaparecimento. Host valida proximidade/capacidade e decide disputa pela ordem de resolução. Replicar coleta e retorno, com reset de revanche.

Entrega/aceite: Dois jogadores disputando o mesmo item recebem uma única concessão; cooldown visível e consistente.

### DM06.5 — Refinar apresentação e balanceamento

- [ ] Modelos de arma nas mãos, som, animação, ícone e feedback de coleta/munição. Medir oferta do mapa e dependência de um ponto dominante.

Entrega/aceite: Partida pode ser concluída sem esgotamento irreversível de recursos nem item obrigatório injustamente inacessível.

### DM06.6 — Decidir explosivos separadamente

- [ ] Investigar explosão, raio, oclusão, autoria, auto-dano e rede antes de habilitar. Até aprovação e prova, remover/neutralizar seu uso no modo em vez de exibir recurso sem dano PvP.

Entrega/aceite: Arsenal habilitado corresponde ao comportamento de dano; explosivos têm plano de expansão ou gate completo próprio.

## Critério de conclusão do macro

Cada arma habilitada tem munição, troca, recarga, dano e apresentação coerentes, com aquisição definida pelo modelo aprovado.

## Validação

Troca durante recarga, morte na coleta, coleta simultânea, munição cheia, duplicação/reordenação de comandos, revanche e armas visíveis remotamente.

## Riscos e limites

Pickups de armas e munição são requisito confirmado pelo usuário. Vida/armadura coletável, drop ao morrer e explosivos não entram automaticamente no escopo.


## Prioridade atual: seleção ao nascer

Decisão explícita do usuário: deathmatch com escolha ao nascer, sem dinheiro. Isso substitui a restrição anterior de kit único obrigatório. Não introduzir rounds, preços, economia ou recompensas de compra.

Primeiro comprovar concessão/equipamento de pelo menos duas armas nativas nos dois papéis. Depois ligar uma lista pequena e validada ao fluxo de spawn, com confirmação do host e bloqueio de combate enquanto a escolha está sendo aplicada. A interface deve mostrar falha/espera real, sem declarar arma equipada apenas por mudar o ícone ou o modelo remoto. Demais detalhes de ergonomia podem ser resolvidos por incrementos; pickups e autoridade completa de munição seguem em seus objetivos próprios.

Entrega inicial e evidências: [menu de armas ao nascer](DM06-MENU-DE-ARMAS.md). Pistola e AK com equipamento nativo, confirmação de host e seleção por vida; DM06.1/DM06.2 continuam parciais, pois descarte/reset completo de kit e arsenal ampliado ainda não foram homologados.
