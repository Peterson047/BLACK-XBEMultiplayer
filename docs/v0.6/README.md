# BLACK 0.6 — execução e retomada

Atualizado em 22/11/2026. Este índice e o quadro de tarefas são a referência operacional; os documentos anteriores explicam decisões e arquitetura. Instruções novas do usuário prevalecem. O coordenador resolve contradições e registra a decisão, sem permitir que cada agente redefina o produto.

## Comece aqui

1. Leia este arquivo, [tarefas](TAREFAS.md), [coordenação](COORDENACAO.md) e [validação](VALIDACAO.md).
2. Confira branch, HEAD, status/diff e mudanças sem commit, inclusive arquivos não rastreados. Não confunda código local com release publicada.
3. Descubra se há coordenador ativo; obtenha uma tarefa e reserva de arquivos. Sem coordenador ativo, um único agente assume o papel e registra sua identidade antes de delegar.
4. Reproduza as verificações pertinentes à tarefa. Registre impedimentos de ambiente sem marcar a tarefa como concluída.
5. Entregue escopo, evidência e handoff; o coordenador revisa/integra e atualiza o quadro.

## Estado real herdado

- Branch desta sessão: `codex/v0.6`, base `release/v0.5.3`, commit `bf09d85`. Mudanças da 0.6 ainda sem commit no momento desta documentação. Não há candidata 0.6 identificada por hash nem deploy feito por esta sessão.
- Não importar `bc87a2d`/0.5.4 inteiro: a candidata de compensação de lag foi rejeitada. Não foi demonstrado que ela corrige o relato AK/pistola.
- Código local: regeneração opcional TDM (`mp_health_regen.h`, `mp_match.cpp`, `mp_server.cpp`, TOML/console), idioma inglês/português com ponte navegador→worker→UI e notificador Discord recuperado de `33d6b20`.
- Regeneração: off por padrão; após 5 s sem dano, 10 HP/s até 100; autoridade do host, exclusiva de TDM, comando `healthregen on/off`; sem cura de mortos/spawn pendente e sem acumular pausas longas. Precisa de aceitação de configuração, replicação e partida.
- Idioma: inglês base/fallback, navegador por ordem de preferência, escolha manual salva prioritária. Catálogo inicial, não tradução completa. Campanha/falas e chat não são traduzidos por essa opção.
- Evidência histórica desta sessão: oito testes Discord aprovados; gate PvP com nove executáveis aprovado após regen; teste de idioma C++ e Node aprovados separadamente após inclusão da décima entrada; teste web de input aprovado. **O gate completo de dez executáveis ainda precisa ser registrado como conjunto.** Syntax-check das unidades de match/servidor passou usando dependências de outro worktree, sem build/link completo da candidata. Não reutilizar isso como homologação.
- Bloqueador identificado pela revisão: build web atual não compila a nova implementação de idioma e tem stub próprio de `Ui`; LNG-00 deve resolver a ligação antes de considerar o recurso pronto.
- Menu/HUD: [protótipo portátil](prototypes/menu-f10.html), sem integração de runtime. Abrir em navegador para explorar. Texto português reflete o desenho anterior; idioma final é inglês/detecção. Botões de simulação não pertencem ao HUD final. Não precisa da conversa original para ler a proposta.
- Auditorias concluídas: [TDM](../tdm/AUDITORIA-0.6-TDM.md), [APIs/segurança](../API-IDENTIDADE-SEGURANCA-0.6.md).
- Outro worktree conhecido: `/home/peterson/Documentos/GitHub/BLACK-Coop-seamless` tinha alterações sem commit em `web/remote-disc.mjs`, `web/index.html`, `deploy/release/build-bundle.py`, `tests/test_web_disc_cache.mjs`. Verifique novamente; não copiar tudo, reverter ou apagar. Migração de cache precisa preservar origem após falha de move e outras cópias em uso.
- Permanecem abertos: dano AK/pistola, cache/loop de entrada, isolamento dos modos, arma fixa do parceiro co-op, acabamento, equipes e contorno Cemetery. Supabase/API/painel não implementados nem provisionados.

## Fases e portas de saída

| Fase | Entregas | Condição para avançar |
| --- | --- | --- |
| F0 — preservar e reproduzir | Inventário, base de build/teste, quadro/reservas e contratos mínimos. | Trabalho herdado preservado; ambiente e falhas baseline registrados. |
| F1 — estabilidade P0 | Diagnóstico/correção de dano, cache/entrada e ciclo isolado dos modos. | Cenários originais reproduzidos antes/depois, regressões de ambos os modos e testes de contrato. |
| F2 — gameplay existente | Regen homologada, arma co-op, animações/FX/áudio, equipes/spawns. | Matriz de vida/equipamento/recursos passa em dois clientes reais. |
| F3 — menu e linguagem visual | F10 e HUD integrados, arsenal/placar/resultados, input/idioma/acessibilidade. | Mesma identidade em gameplay; sem menus concorrentes nem fuga de input; interface real em inglês/PT. |
| F4 — serviços seguros | Identidade, APIs, persistência, painel/admin, eventos/webhooks. | Segurança revisada e testes de recusa, RLS, vínculo de conexão e falhas de serviços aprovados antes de exposição. |
| F5 — integração e candidata | Limpeza comprovada, build limpo web/nativo, pacote, matriz manual e rollback. | Candidata imutável identificada; automação + manual completos; sem pendência crítica. |
| F6 — deploy controlado | Staging isolado, smoke, decisão de promoção e monitoramento. | Mesmo artefato homologado; validação manual anterior à exposição; rollback disponível. |

Fases são dependências, não obrigação de serializar toda pesquisa: investigação/UI visual podem ocorrer em paralelo; código em arquivos compartilhados segue reservas. F4 pode preparar contratos enquanto F1 acontece, mas não deve desviar a equipe dos P0 nem introduzir banco/Discord no tick. Adiar uma tarefa exige decisão registrada, nunca remoção silenciosa do escopo aprovado.

## Decisões de produto preservadas

Menu interno F10, inclusive fullscreen; página externa só carrega, sem entrada automática. Estilo comum a menu/HUD/arsenal/placar/killfeed/revive/resultados. Manter animações aprovadas e corpos nativos da campanha. Reusar catálogos/modelos sem publicar bancos remotos globalmente. Cadastro invisível ao jogador não significa autenticar por hash público. Administração é uma superfície separada e restrita.

Conquista, Zombies, 40 jogadores, loja/progressão competitiva e killcam completa não estão na primeira entrega. Ragdoll TDM é experimental. Novas solicitações do usuário precisam atualizar contratos/dependências/aceitação.

## Leituras de apoio

- [Refinamento](../REFINAMENTO-0.6.md) e [elementos](../ELEMENTOS-0.6.md).
- [Arquitetura](../ARQUITETURA-MULTIPLAYER.md): contém contexto histórico; não substitui este estado.
- [Testes](../../tests/README.md), [web](../../web/README.md), [servidor](../../server/README.md), [release](../../deploy/release/README.md).
