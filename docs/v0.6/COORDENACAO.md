# Coordenação de agentes da 0.6

## Responsabilidades

**Coordenador único:** preserva a intenção do usuário, atualiza quadro/decisões, divide tarefas, reserva arquivos, aprova contratos técnicos, revisa resultados, integra serialmente e libera a candidata somente após os gates. Evita duas soluções concorrentes para o mesmo problema. Não implementa silenciosamente em arquivos reservados a um especialista.

**Especialistas:** combate/rede; web/cache; arquitetura/runtime; co-op/equipamento; animação/FX; áudio; TDM/mapas; UI/runtime; localização/input; backend/dados; integrações; build/release; QA. Segurança revisa identidade/permissões, segredos e superfícies públicas de forma independente do autor.

Cada especialista recebe um ID concreto, objetivo, dependências, arquivos permitidos, itens fora do escopo e critérios de aceitação. Papel não dá autorização para editar toda sua pasta ou mudar produto/protocolo sozinho. O agente pode descobrir problemas fora do escopo e reportá-los; o coordenador redistribui.

## Fronteiras com alto risco de conflito

| Área compartilhada | Regra de posse |
| --- | --- |
| `mp_match.cpp/.h`, `mp_match_state.h`, protocolo e sessão | Uma tarefa escritora por vez. HIT, REG, times, UI e backend não podem editar simultaneamente; demais propõem contrato/diff ao coordenador. |
| `mp_puppet*`, `mp_weapon*`, `seamless/coop*` | Reservar por arquivo, incluindo headers; acordo WPN/ANI/ISO antes de alteração em recurso/mão/corpo. |
| `src/common/menu.cpp`, `native_ui.cpp`, `translations*` | UI, input e localização combinam contrato; implementação serial por arquivo. |
| `web/game-worker.mjs`, `multiplayer.mjs`, `browser_multiplayer.cpp` | Respeitar ordem/lifecycle e exportações; um escritor de ponte por vez. |
| `web/build-boot.py`, CMake, release/compose/nginx | Coordenador/build integra; não copiar flags ou baixar dependências concorrentes no mesmo output. |
| API/schema/migrações e configuração | Contrato/versionamento antes do código; revisão de segurança independente; migrações nunca renumeradas por dois agentes. |
| Quadro, AGENTS e estado de sessão | Coordenador edita; especialistas entregam relatórios. |

## Fluxo operacional

1. **Preservar:** inventário de alterações herdadas, não rastreadas, HEAD e origem. Não commitar todo o worktree às cegas. Se houver checkpoint/commit autorizado no contexto, revisar conteúdo e separar código herdado de tarefa nova.
2. **Contratar:** definir autoridade, formato/schema, compatibilidade, dono da thread, teardown e falhas para qualquer serviço compartilhado. Acordo fica no handoff da tarefa, com consumidores afetados.
3. **Reservar/delegar:** registro no quadro antes de editar. Preferir worktrees próprios a partir de um checkpoint compartilhado e revisado. Branches `codex/v06-<id>-<tema>`. Trabalho não commitado não aparece automaticamente em novo worktree.
4. **Executar:** cada tarefa usa output próprio, por exemplo `out/v06/<ID>/`; não tocar build de produção ou de outro agente. Logs podem ficar em `out/`, mas o resumo versionado deve registrar hashes/caminhos e retenção. Não enviar dados comerciais/segredos em evidências.
5. **Revisar:** especialista entrega diff, critérios e resultados reais; revisão independente para código crítico. Ausência de review não é aprovação implícita.
6. **Integrar serialmente:** coordenador verifica dependências e compatibilidade, resolve conflitos por intenção, não apenas por compilação. Roda testes do consumidor quando contrato compartilhado mudar.
7. **Aceitar:** atualização de status e evidência; manual pendente não vira concluído. Executar matriz integrada na candidata, não só em branches individuais.
8. **Handoff:** antes de parar, salvar o que mudou, próximo comando, falhas, outputs e reservas. Outro agente assume após conferir estado real.

Em ferramentas com filesystem compartilhado, worktree distinto ainda pode compartilhar cache/serviços/portas: reservar também portas, diretórios de saída e instâncias Docker. Nenhum especialista troca branch ou faz stash/reset/clean no worktree de outro. Não fazer merge/cherry-pick de trabalho não revisado só para “ter a última versão”.

## Paralelismo recomendado

Primeira rodada: coordenador + combate (HIT-01) + web/cache (WEB-01) + revisão de contratos/segurança (ISO-01 ou SEC-01). A pesquisa de UI pode seguir depois ou ocupar um slot livre. Ajustar ao limite real de agentes da ferramenta; não presumir capacidade ilimitada.

Após contratos: UI-01 pode ocorrer em paralelo a investigação de mapas ou backend isolado. HIT/REG/MAP modificam o mesmo núcleo e precisam de turnos de escrita. WPN/ANI dividem resolução de modelos e corpo, exigindo serialização da integração. QA trabalha em read-only sobre um artefato congelado.

## Retomada com coordenador inativo

- A documentação permite retomada por outra sessão; não cria um processo autônomo em segundo plano.
- Verificar se o coordenador anterior realmente encerrou ou ainda tem execução ativa. Não tomar posse só por falta de mensagem recente.
- Novo coordenador registra nome/sessão, data/fuso, HEAD, tarefas herdadas e reservas retomadas. Verifica diffs antes de redistribuir.
- Um especialista sem coordenação ativa pode investigar/reportar em leitura; não redefine escopo nem edita áreas disputadas até resolver a posse.
- Toda decisão do usuário durante a execução é encaminhada ao coordenador e registrada antes de afetar outros agentes. Ordens contraditórias são explicitadas com a decisão mais recente e seu impacto.

## Modelo de despacho

```text
Papel: <especialista>. Tarefa: <ID>.
Leia AGENTS.md e docs/v0.6/README.md.
Base/checkpoint: <hash>; worktree/output/portas: <valores>.
Pode editar: <lista exata>. Não editar: <áreas compartilhadas reservadas>.
Objetivo/fora de escopo: <itens>.
Contrato vigente/dependências: <referências>.
Aceitação e testes: <casos de VALIDACAO.md + comandos pertinentes>.
Informe descoberta de contrato antes de mudar seus consumidores.
Entregue diff, evidência e handoff; sem deploy/push/segredos.
```
