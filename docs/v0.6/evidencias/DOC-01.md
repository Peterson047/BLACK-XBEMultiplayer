# DOC-01 — documentação para retomada

- Executor/coordenador: `/root`; revisor independente: `/root/review_handoff`.
- Data: 22/11/2026, America/Sao_Paulo.
- Base: branch `codex/v0.6`, HEAD `bf09d85` com alterações locais herdadas preservadas. Nenhuma candidata de runtime gerada nesta tarefa.
- Escopo: AGENTS.md, índice operacional, quadro, contratos de coordenação, testes/manual/deploy, protótipo portátil e atualização dos índices/estado. Nenhuma mudança de gameplay nesta tarefa documental.
- Resultado: fases F0–F6; tarefas com IDs, papéis, dependências e estado; reservas por arquivo/output/porta; modelo de despacho/handoff; matriz M01–M17 e aceite da candidata antes do deploy.
- Revisão independente conferiu scripts e encontrou bloqueadores: idioma ainda sem ligação WASM, empacotador v0.5/HEAD sujo, runbook histórico, package com remoção do destino e bridge test legado. Todos incorporados. Corrigida divergência sobre quem edita reservas: só o coordenador escreve o quadro.
- Verificações executadas: checagem de links Markdown locais, existência dos scripts citados, IDs únicos do quadro, igualdade SHA-256 do protótipo portátil com a referência da conversa e `git diff --check`. Aprovadas. Nenhum teste de gameplay/build/deploy executado nesta rodada.
- Manual de produto M01–M17: NAO_EXECUTADO para a candidata 0.6; aprovação documental não constitui aceite da release.
- Revisão final também incorporada: registro explícito de coordenador/transferência, arsenal TDM completo, perfis descartáveis para cache e configuração reproduzível da sessão prolongada.
- Próximo passo: coordenador assume BASE-01 e inventaria/checkpointa a base conforme autorização de sessão; delega BASE-02/LNG-00 e pesquisas HIT-01/WEB-01/ISO-01 com reservas exclusivas.
- Reserva DOC-01: liberada ao término. Agentes não continuam ativos automaticamente após a entrega.
