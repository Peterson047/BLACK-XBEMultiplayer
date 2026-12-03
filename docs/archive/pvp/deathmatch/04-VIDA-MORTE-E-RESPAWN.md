# DM04 — Vida, morte e respawn

> **Referência histórica do duelo.** Para o trabalho TDM, consultar a [revisão DM01–DM09](../../tdm-fases/REVISAO-DM01-DM09.md) e o [plano ativo](../../../tdm/TDM-PLANO-DE-EXECUCAO.md). Regras e checkboxes abaixo registram o escopo antigo e não aprovam entregas TDM.

Status: planejado. Nenhuma tarefa abaixo está concluída por constar neste plano.

## Objetivo macro

Transformar a eliminação em um ciclo claro, estável e sem interação indevida com a campanha.

## Base atual

Clip death de 0,733 s, pose final retida, input bloqueado, respawn de 2,2–3,2 s e proteção de 2 s já funcionam.

## Dependências

DM02.2 para estados/IDs e DM03.2 para pose comum. Integra com DM05 e DM08.

## Objetivos micro

### DM04.1 — Formalizar estados de vida

- [ ] Definir Vivo → Morto → Aguardando ponto → Protegido → Vivo, com generation, timers e permissões. Diferenciar eliminação, suicídio/limites e fim de partida.

Entrega/aceite: Tabela de transições e eventos; uma vida só gera uma morte e uma recompensa.

### DM04.2 — Refinar clip e postura

- [ ] Validar queda em todos os yaws, agachado, em desnível e perto de parede. Ajustar raiz e apoio para reduzir flutuação/enterramento; evitar flash de pose em pé e arma/efeitos ativos no morto.

Entrega/aceite: Capturas laterais e frontais sem saltos de pose no conjunto de cenários suportados.

### DM04.3 — Refinar experiência da vítima

- [ ] Definir câmera de morte simples, indicação de autor/arma e contador de respawn. Evitar shake/recoil/input residual. Decidir entre respawn automático e confirmação; proposta V1 automática.

Entrega/aceite: Jogador entende quem o eliminou e quando retorna, sem poder mover/atirar durante morte.

### DM04.4 — Precisar temporização e proteção

- [ ] Separar prazo exato de respawn de retries de seleção de ponto. Comunicar espera por ponto seguro; indicar proteção visivelmente e expiração pelo host. Preservar regra de não causar dano protegido até decisão DM01.

Entrega/aceite: Sem contagem enganosa nem combate liberado antes de aplicar spawn; proteção igual para ambos.

### DM04.5 — Limpar e restaurar por vida

- [ ] Resetar câmera, input, animação, arma/munição, flash, recoil, cache de ossos e proteção sem vazar entre vidas. Definir máximo e tempo de cadáveres; proposta inicial um corpo por oponente, removido ao renascer.

Entrega/aceite: Vinte ciclos de morte/respawn por participante sem corpo duplicado, travamento ou estado residual.

## Critério de conclusão do macro

Eliminação, apresentação da morte e retorno ao combate são previsíveis, com estados e tempos iguais nos dois lados.

## Validação

Mortes simultâneas, tiro após morte, pacote atrasado, morte na borda/escada, proteção no limite temporal e repetição de vinte ciclos; regressão da campanha/coop.

## Riscos e limites

Ragdoll, killcam com replay e múltiplos cadáveres persistentes são expansões, não requisitos para fechar o deathmatch V1.
