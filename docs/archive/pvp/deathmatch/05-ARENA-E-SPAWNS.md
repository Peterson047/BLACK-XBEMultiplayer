# DM05 — Arena, limites e pontos de spawn

> **Referência histórica do duelo.** Para o trabalho TDM, consultar a [revisão DM01–DM09](../../tdm-fases/REVISAO-DM01-DM09.md) e o [plano ativo](../../../tdm/TDM-PLANO-DE-EXECUCAO.md). Regras e checkboxes abaixo registram o escopo antigo e não aprovam entregas TDM.

Status: planejado. Nenhuma tarefa abaixo está concluída por constar neste plano.

## Objetivo macro

Entregar uma arena navegável e spawns que reduzam mortes inevitáveis sem colocar jogadores em posições inválidas.

## Base atual

Oito candidatos fixos na rua, consultas de piso/folga e distância mínima de 5 m; sem avaliação de visibilidade ou suporte completo.

## Dependências

DM01.1/DM01.4 definem população/mapa; DM04 define respawn; DM03 fornece volumes de colisão.

## Objetivos micro

### DM05.1 — Auditar arena jogável

- [ ] Percorrer rua, escadas, coberturas e bordas; marcar lugares presos, quedas, atalhos e linhas de tiro. Definir perímetro de produto e telemetria por zona em lugar de depender só de AABB bruta.

Entrega/aceite: Mapa/registro de zonas com passagem validada e limites comunicáveis.

### DM05.2 — Criar perfil versionado de arena

- [ ] Separar candidatos, limites, recurso de corpo e configuração do código de combate. Validar dados ao carregar e recusar perfil incompatível com mapa/recursos.

Entrega/aceite: Perfil reproduzível de Veblensk com IDs estáveis e validação de erro.

### DM05.3 — Validar suporte e volume

- [ ] Testar normal/inclinação, vários apoios de piso, volume completo do jogador e acesso ao entorno. Preservar máscara3 de geometria; investigar consulta adequada em vez de presumir que raios laterais equivalem a sweep.

Entrega/aceite: Nenhum ponto aceito sobre apoio insuficiente, dentro de parede, sem altura ou sem rota de saída no perfil homologado.

### DM05.4 — Pontuar segurança e variedade

- [ ] Separar rejeições obrigatórias de preferências: distância de todos os inimigos, linha de visão, morte recente, repetição do mesmo ponto e ocupação. Sortear entre melhores candidatos com pesos explícitos e seed rastreável.

Entrega/aceite: Log explica candidatos recusados, pesos e escolha; fallback nunca viola colisão/suporte.

### DM05.5 — Tratar falta de ponto e limites

- [ ] Reservar spawn enquanto aguarda confirmação, evitar sobreposição simultânea e definir espera máxima com diagnóstico. Se todos os pontos inválidos, interromper de forma clara após prazo configurado, sem teleporte inseguro. Revisar penalidade de limites com DM01.

Entrega/aceite: Respawn simultâneo seguro e mensagem de espera/erro; nenhum loop silencioso infinito.

### DM05.6 — Homologar rotas e distribuição

- [ ] Executar percurso manual e amostra automatizada de sorteios, com/sem inimigo visível e ocupação. Medir repetição, exposição imediata e tempo para reencontro. Ajustar arena para a capacidade alvo.

Entrega/aceite: Relatório por ponto e playtest de partida completa sem spawn preso ou dominância recorrente evitável.

## Critério de conclusão do macro

Arena e perfil de spawn aprovados para a população alvo, com falha controlada e evidência por ponto.

## Validação

Matriz de cada ponto, spawn duplo, inimigo acampando, pontos obstruídos, nenhum elegível, borda e várias seeds; medir distribuição condicionada aos elegíveis, sem exigir uniformidade de um sorteio ponderado.

## Riscos e limites

Adicionar mapas antes de estabilizar o perfil da primeira arena multiplica investigação de recursos e colisão. Quatro/oito jogadores exigem reavaliar tamanho e densidade.
