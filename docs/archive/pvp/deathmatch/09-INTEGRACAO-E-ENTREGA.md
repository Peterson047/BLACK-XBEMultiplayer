# DM09 — Integração, homologação e produto consolidado

> **Referência histórica do duelo.** Para o trabalho TDM, consultar a [revisão DM01–DM09](../../tdm-fases/REVISAO-DM01-DM09.md) e o [plano ativo](../../../tdm/TDM-PLANO-DE-EXECUCAO.md). Regras e checkboxes abaixo registram o escopo antigo e não aprovam entregas TDM.

Status: planejado. Nenhuma tarefa abaixo está concluída por constar neste plano.

## Objetivo macro

Reunir os sistemas em uma versão reproduzível e homologada, com escopo e limites conhecidos.

## Base atual

Build e scripts funcionais; gates atuais verificam combate bilateral, mas ainda não ciclo de partida, arsenal e produto completo.

## Dependências

Participa desde o primeiro marco; gate final depende das entregas obrigatórias DM01–DM08.

## Objetivos micro

### DM09.1 — Definir matriz e rastreabilidade

- [ ] Relacionar regra a tarefa, teste e evidência; separar teste unitário, integração nativa e playtest. Registrar hardware, build, configuração, seed e perfil de rede de cada captura.

Entrega/aceite: Cada requisito obrigatório tem forma de validação e responsável pela execução, sem exigir testes que apenas espelham código.

### DM09.2 — Evoluir ferramentas existentes

- [ ] Expandir pvp_check para fases, término único, pontuação, eventos antigos, spawn e inventário conforme entregues. Acrescentar captura reproduzível de métricas e modo de falha com código de saída confiável. Preservar lançadores manuais.

Entrega/aceite: Gate falha quando falta evidência e explica o requisito; scripts documentados em PVP-SCRIPTS.

### DM09.3 — Integrar por marcos jogáveis

- [ ] Após cada marco, compilar e jogar o ciclo disponível em duas instâncias e, quando necessário, dois computadores. Rodar regressão coop em mudanças compartilhadas. Não adiar integração para o último plano.

Entrega/aceite: Evidência de cada marco e ausência de regressão impeditiva.

### DM09.4 — Executar homologação de release

- [ ] Proposta mínima: três partidas consecutivas por sessão, troca de papéis, uma sessão de 60 min, mortes/respawns repetidos, cada arma/pickup, timeout e fechamento em cada fase; executar perfil de rede aprovado e capacidade alvo.

Entrega/aceite: Todos os casos obrigatórios aprovados; nenhuma falha bloqueante/crítica aberta. Tolerâncias de pose/rede/performance definidas e atendidas.

### DM09.5 — Empacotar e registrar release

- [ ] Build identificável por commit, instruções de assets/configuração, scripts de iniciar/coletar logs, changelog, limitações e procedimento de diagnóstico. Não distribuir assets proprietários junto ao código.

Entrega/aceite: Outro ambiente com assets válidos consegue reproduzir build e partida pelas instruções.

### DM09.6 — Aceitar produto e separar expansão

- [ ] Revisar checklist consolidado com usuário, registrar aceite e backlog posterior. Não marcar item planejado como entregue nem usar validação automática como substituto do playtest.

Entrega/aceite: Release marcada após aceite manual e evidências; refinamentos futuros priorizados separadamente.

## Critério de conclusão do macro

Deathmatch V1 reproduzível, aceito e documentado, sem tarefas obrigatórias ocultas ou promessas fora dos perfis homologados.

## Validação

Executar checklist do README, matriz de DM09.1 e gates dos demais planos. Arquivar evidências locais com metadados e sumarizar resultados versionados.

## Riscos e limites

Não estimar prazo fechado antes dos spikes de rig, inventário e capacidade. Performance deve comparar baseline e orçamento definido no ambiente alvo.
