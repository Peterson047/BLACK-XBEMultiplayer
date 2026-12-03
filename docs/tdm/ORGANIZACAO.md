# Organização inicial do repositório — fase 0

Realizada em 29/10/2026 na branch `codex/tdm`, sobre `c4be97f`. Escopo autorizado: ler o plano TDM e começar pela limpeza/organização. Nenhum arquivo do checkout principal foi alterado.

## Estrutura e fronteiras

| Caminho | Papel |
| --- | --- |
| `docs/multiplayer/teamdeathmatch/` | Plano ativo, backlog, revisão DM01–DM09 e inventário TDM |
| `docs/multiplayer/deathmatch/` | Planos históricos do duelo e evidências da base executável |
| `docs/COOP*.md`, `docs/re-*.md`, `docs/coop-host-autoritativo/` | Descobertas históricas preservadas; migração física ampla fica para auditoria de referências |
| `src/game/`, `src/net/` | Código ativo, incluindo prefixos coop_* reutilizados; sem renomeação em massa |
| `src/common/`, `src/audio/`, `src/sound/`, `src/d3d/`, `sdk/` | Infraestrutura do port; sem remoção nesta etapa |
| `tools/`, `tests/` | Entradas documentadas por modo e finalidade nos respectivos README |
| `assets/`, `generated/`, `out/` | Recursos locais e produtos gerados ignorados pelo Git |
| `docs/archive/validation/` | Evidência histórica preservada, sem confundir com validação atual |

## Alterações concluídas

- Plano e pendências TDM transferidos de `deathmatch/` para `teamdeathmatch/`, com encaminhamentos nos três caminhos anteriores.
- Índices principal, documental e multiplayer direcionam ao trabalho ativo e distinguem a base já implementada.
- Revisão de escopo cobre todos os IDs DM01–DM09. Os nove documentos históricos e seu índice apontam para ela; pickups/duelo e explosivos opcionais não são instruções atuais.
- Binário ELF de teste gerado removido; fonte mantido e caminho ignorado para não voltar ao versionamento.
- Relatório E2E antigo arquivado integralmente e caminho de saída ignorado. A invocação histórica ainda pode gerar novo relatório sem sobrescrever a evidência arquivada.
- Nenhuma mudança de runtime, protocolo, build ou launcher. Nenhum requisito novo foi adiado.

## Próximas tarefas

1. Completar T0.1/T0.4: auditoria por peer e referências de código/ferramentas para definir extrações incrementais.
2. T0.2: investigar bootstrap e provar sala sem jogador; especificar Server/Client e recursos exigidos.
3. T0.3: propor identidade autenticada, configuração e autorização Admin.
4. Detalhar os contratos técnicos ainda abertos na revisão DM01–DM09 e então verificar o gate completo da fase 0.

Não mover/remover módulos de campanha ou arquivos coop_* por nome. A limpeza de comportamento da campanha no TDM pertence à fase 2 e requer validação nativa.

## Verificação desta etapa

- Links locais nos 11 documentos de entrada/ativos verificados: sem destinos ausentes.
- `git diff --check`: aprovado.
- Relatório arquivado comparado byte a byte com `HEAD:tests/e2e_report.json`: idêntico.
- Backlog TDM comparado byte a byte com o original do checkout principal: idêntico.
- Regras de ignore dos dois produtos gerados verificadas com `git check-ignore --no-index`.
- Nenhuma alteração em `src/`, `sdk/`, scripts shell ou `CMakeLists.txt`. Não foram executados build, gameplay ou testes co-op, pois esta etapa altera organização/documentação e remove um binário gerado.
- Sem commit/push nesta etapa. Auditoria completa de links históricos e migração de documentação legada permanecem fora desta limpeza inicial.
