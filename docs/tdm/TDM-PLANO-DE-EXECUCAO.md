# TDM — plano de execução e passagem de contexto

Atualizado em 29/10/2026. **Trabalho em `codex/tdm`: organização inicial concluída; fase 0 em andamento, com fundações isoladas e integrações nativas experimentais.** Fase atual: contratos implementados e provas T0.2A–T0.2I; oito clientes de protocolo TLS concorrentes foram validados, e a sessão TDM com servidor independente e oito clientes jogáveis continua pendente. Os incrementos e seus limites estão no [índice ativo](README.md). Este documento orienta os próximos agentes; nenhuma fase de runtime é declarada entregue por constar aqui.

## Leitura e precedência

1. Este plano: sequência, escopo e regras de passagem.
2. [Pendências consolidadas](TDM-PENDENCIAS.md): requisitos confirmados e backlog completo.
3. Registros de entrega DM03/DM04/DM06/DM08 e M1: evidência do que já funciona e seus limites.
4. Macros antigos DM01–DM09: referência técnica histórica; reescrever contratos afetados antes de usá-los como instrução de implementação.

Decisões recentes do usuário prevalecem: TDM substitui duelo livre; remover drops substitui pickups; mapa 1 é exclusivo; deploy foi adiado. Não usar o limite antigo de 2 jogadores nem 20 frags como regras atuais. Os 10 minutos foram agora confirmados junto a 50 eliminações e máximo de 8 jogadores.

## Contrato confirmado

- Mapa 1/Veblensk, com Black Ops no início e Seventh Wave no fim, modelos nativos de cada facção e respawn na base do próprio time. Identificação/carregamento dos recursos ainda exigem investigação.
- Banco como encontro esperado das rotas, a comprovar; sem objetivo de captura definido.
- Máximo de **8 jogadores, 4 por equipe (4×4)**. Padrões **10 minutos ou 50 eliminações por equipe**, primeiro limite encerra; tempo/pontuação editáveis no Admin, com vigência somente na próxima partida. Reset no F8 inicia nova partida aplicando valores pendentes; não altera regras da partida atual em andamento. Kill +1 para a equipe, suicídio/ambiente sem ponto, fogo amigo desligado, empate encerra empatado. Respawn 3 s e proteção 2 s. Entrada durante a partida permitida com equilíbrio obrigatório. Após saída, aguardar >2 minutos sem reposição: se o time menor estiver perdendo, recebe o mais forte do outro no próximo respawn desse jogador; se estiver ganhando ou empatado, não recebe. Mais forte = mais eliminações, com menos mortes como desempate. Mínimo para começar: **1×1**, com entrada posterior até 4×4. Se uma equipe ficar vazia, manter sala aberta em espera com circulação livre; quando mínimo1×1 voltar, iniciar contagem de reset para nova partida, sem retomar placar/tempo anteriores. Contagem de reset: **5 segundos**.
- Menu gratuito de armas ao nascer, remoção de drops e limpeza da campanha. Granadas, coronhada, Remington, SPAS12 e M240 obrigatórias na primeira versão de teste.
- F10 → Multiplayer, descoberta automática LAN pela porta 1508, IP direto, favoritos persistentes, ping e jogadores/capacidade.
- Refinar/refatorar **F8 como menu Admin**. Não há requisito de menu de diagnóstico separado; registro de chat permanece no servidor.
- Clientes de teste independentes pela rede local, iniciados pelo launcher e pelo Admin, com logs próprios.
- Chat inferior esquerdo: global/Y e equipe/U, com registro no servidor e distribuição por canal autorizada.
- Servidor independente de jogador: investigar viabilidade de CLI ou instância Windows. Clientes entram na sala sem depender de um jogador host. Arquivo de configuração do servidor atribui acesso F8/Admin; identidade/autenticação exigem contrato técnico.
- Primeiro organizar a casa e expandir o plano; deploy/provedor só depois do modo completo para a primeira versão de teste. A investigação arquitetural do servidor independente já faz parte da fase0.

## Entregas Server e Client

Decisão de produto confirmada: versões **Server** e **Client**, com Client como execução padrão para jogadores. O Client usa os arquivos do jogo na pasta local e carrega o multiplayer; seu fluxo é localizar servidor e conectar, usando LAN1508, favoritos ou IP direto. Não iniciar uma sala host implicitamente no Client.

Server executa sala/autoridade independentemente de jogador, mantém configuração/Admin/logs e não ocupa vaga dos8 clientes. Investigar assets necessários ao Server e mecanismo CLI/Windows. Não prometer servidor sem recursos do jogo, headless, empacotamento específico nem hospedagem antes da prova técnica.

A arquitetura pode compartilhar bibliotecas/código; os agentes devem definir alvos de build e pacotes que tornem explícitas as duas funções, evitando duplicar lógica de protocolo/gameplay. Validar compatibilidade Client/Server no handshake.

## Perguntas ao usuário

Decisões principais respondidas nesta conversa; manter esta tabela como registro. Questões residuais de produto estão abaixo, separadas das investigações técnicas.

| ID | Decisão | Estado |
| --- | --- | --- |
| Q1 | Capacidade total/por equipe, entrada em andamento, seleção e balanceamento de times | Máximo 8, 4 por equipe e entrada em andamento com equilíbrio confirmados; Após saída: >2min sem reposição; time menor perdendo recebe o mais forte do outro no respawn dele; ganhando/empatado não recebe. Mais eliminações, depois menos mortes, define força. Mínimo 1×1 confirmado; escolha de facção na entrada se preservar equilíbrio, senão atribuir ao time menor; troca voluntária permitida via M, respeitando equilíbrio/capacidade; aplicada somente no próximo respawn com revalidação |
| Q2 | Tempo/pontos, combinação dos limites, valor de kill, suicídio/ambiente, fogo amigo, empate e tempos de respawn/proteção | Confirmado: 10 min/50 eliminações, primeiro limite; Admin edita tempo/pontos; kill +1, suicídio/ambiente sem ponto, fogo amigo off, empate sem prorrogação, respawn 3 s/proteção 2 s. Equipe vazia: sala aberta/circulação livre; recompor1×1 inicia contagem de reset para nova partida. Contagem de reset confirmada em5s; edições valem na próxima partida ou em nova partida via Reset Admin; término simultâneo exige contrato técnico |
| Q3 | Granadas, coronhada e novas armas obrigatórias no primeiro teste ou posteriores | Confirmado: granadas, coronhada, Remington, SPAS12 e M240 obrigatórias na primeira versão de teste |
| Q4 | Modelos nativos das facções e modo de seleção | Confirmado: modelos nativos Black Ops/Seventh Wave, separados por facção; identificar e validar recursos no jogo |
| Q5 | Chat global/equipe e teclas; papel de F8 em relação ao Admin | Confirmado: global/Y, equipe/U, F8 é Admin; logs de chat no servidor, sem menu de diagnóstico separado |
| Q6 | SDK público dentro ou fora do primeiro teste | Confirmado: V2; documentação e principalmente ferramentas baseadas nas descobertas do projeto para facilitar mods multiplayer |

Q1–Q6 têm suas decisões principais registradas. Não bloquear organização/inventário pelas questões residuais, nem preencher escolhas de produto com regras antigas.

### Decisões residuais de produto

- Equipe vazia já resolvida: sala aberta, circulação livre e nova partida após recompor1×1 e contagem de reset de **5 segundos**.
- Vigência e reset Admin resolvidos: edições valem na próxima partida; Reset F8 aplica os valores pendentes imediatamente, **sem contagem**. Sem mínimo1×1, manter espera. Contagem5s permanece para recompor1×1 após espera por adversário.
- Troca voluntária resolvida: **M**, aplicada **no próximo respawn**, com revalidação de equilíbrio/capacidade e spawn na base do destino. Até aplicar, manter equipe atual.
- Administração definida por arquivo de configuração do servidor. Identidade/autenticação e acesso a sala com senha ainda precisam de proposta técnica/produto; não presumir concessão de Admin ao primeiro cliente ou por nome/IP.

### Detalhes para investigação e proposta técnica

Recursos dos modelos, coordenadas/pontos de spawn, formato/transporte da descoberta LAN1508, persistência de favoritos, armazenamento/rotação de logs, limites de consultas e precedência de eventos no fim. Os agentes devem investigar e propor contratos, sem pedir ao usuário nomes de arquivos, estruturas de dados ou parâmetros internos desnecessários.

## Fase 0 — Organizar a casa e fechar o plano

Objetivo imediato autorizado: preparar uma base compreensível para os próximos agentes.

- [ ] Planejar alvos/pacotes Server e Client, entrada padrão Client, configuração separada e validação de recursos do jogo na pasta local; documentar recursos exigidos em cada versão e compatibilidade entre elas.
- [ ] Investigar/provar servidor sem jogador, via CLI ou instância Windows: autoridade, sala vazia, carga/simulação e dependências de render/input/áudio. Documentar abordagem viável sem confundir isso com deploy/provedor; não assumir headless a partir de Xvfb/harness.
- [ ] Definir configuração do servidor e contrato de identidade/autenticação para lista de administradores F8. Não confiar em nome exibido ou ID arbitrário enviado pelo cliente.
- [x] Inventariar módulos atuais: rede/sessão, estado da partida, jogador/pose, equipe, armas/dano, mapa/spawn, UI/Admin/F8/F10, áudio e launchers.
- [x] Mapear pressupostos de dois participantes e um peer remoto em transporte, protocolo, arrays, máscaras, identidade, UI e gameplay. Não limitar o inventário a coop_session.
- [x] Distinguir código ativo, nomes históricos coop_* e planos antigos; não renomear arquivos em massa nem remover infraestrutura reutilizada pelo PvP.
- [x] Documentar fronteiras pretendidas e refatoração incremental que preserva o duelo atual como referência executável.
- [x] Revisar DM01–DM09 para TDM, mantendo IDs rastreáveis e marcando tarefas de pickups/duelo superadas. O aviso de precedência atual é transitório, não conclusão dessa revisão.
- [x] Incorporar respostas Q1–Q6 e definir quais itens são bloqueantes da primeira versão; não decidir unilateralmente que uma novidade pode ficar para depois.
- [x] Criar tarefas pequenas com dependência, arquivos previstos, resultado observável, validação e risco; separar investigação de implementação.

Evidências dos itens documentais marcados: [auditoria multicliente](AUDITORIA-MULTICLIENTE.md), [revisão DM01–DM09](../archive/tdm-fases/REVISAO-DM01-DM09.md), [contrato/tarefas de identidade e configuração](IDENTIDADE-CONFIGURACAO-ADMIN.md) e inventário inicial. Checkboxes de documentação não aprovam runtime. Prova de servidor independente, pacotes/recursos finais e autenticação integrada continuam abertos.

Gate: plano sem contradições de produto, mapa dos módulos e lista de tarefas ordenada. Esta fase não exige refatorar todo o código antes de produzir uma fatia jogável.

## Fase 1 — Refatoração mínima e múltiplos clientes reais

Depende de Q1 e inventário da fase 0.

- Extrair responsabilidades onde necessário para generalizar identidade, transporte por peer, snapshots, eventos/acks, equipamento e ciclo de vida por jogador.
- Versionar protocolo incompatível; recusar builds antigas explicitamente.
- Após prova da fase0, separar instância servidora dos jogadores; não reservar vaga nem avatar para servidor. Sala persiste sem clientes.
- Configurar porta padrão1508 e launcher com servidor + quantidade parametrizada de clientes por loopback/LAN, processos/logs isolados; preservar fluxo antigo como referência durante migração.
- Preservar uso manual das duas janelas; automação de input apenas em perfis de teste explícitos.

Gate: capacidade alvo conectada à mesma sessão por sockets reais; identidades distintas, visibilidade mútua e saída de um cliente sem corromper os demais. Somente abrir processos não aprova a fase.

## Fase 2 — Fatia jogável TDM no mapa 1

Depende de Q1/Q2/Q4 e fase 1.

- Tecla **M** abre seleção de equipe e permite troca voluntária durante partida, sujeita à validação do servidor e ao equilíbrio/capacidade. Aplicação **no próximo respawn**, com revalidação de vaga/equilíbrio; até lá a equipe atual determina dano, pontuação e chat. Pedido inválido na execução deve gerar resposta clara.
- Escolha de facção na entrada condicionada ao equilíbrio, com direcionamento ao time menor quando necessário e limite 4 por equipe. Entradas concorrentes devem revalidar a atribuição no servidor.
- Equipes, atribuição e modelos; verificar recursos de cada facção, animações, equipamento e rig.
- Entrada em andamento com equilíbrio obrigatório e sincronização do estado antes do spawn; entradas simultâneas não excedem vagas nem reiniciam a partida.
- Após saída, aguardar mais de 120 s sem reposição. Se o time menor estiver perdendo, selecionar o mais forte do time maior e transferir no próximo respawn desse jogador. Se o time menor estiver ganhando ou o placar estiver empatado, não transferir. Revalidar condições/placar/capacidade na execução, cancelar se equilibrar ou deixar de perder e limpar timer/pendência ao terminar a partida. Nunca transferir jogador vivo imediatamente. Métrica aprovada: mais eliminações na partida, depois menos mortes. Para empate completo, documentar critério técnico estável. Ordem de entrada como critério de força foi rejeitada.
- Auditar área início → banco → fim, carregamento/colisões, bases e rotas.
- Implementar spawn/respawn por facção, proteção e ocupação simultânea.
- Adaptar autoridade de dano, placar, kill feed, vitória/tempo, resultado e revanche.
- Se uma equipe ficar vazia, entrar em espera por adversário com sala aberta e movimento livre; não avançar relógio/pontuação competitivos. Ao recompor1×1, contagem de reset de **5 segundos** e nova partida com estado limpo, cancelando contagem se perder o mínimo. Essa exceção não reinicia partidas ativas que continuam com ambas as equipes presentes. Invalidar eventos da partida anterior e limpar pendências de transferência no reset.
- Remover drops e gatilhos/apresentação de campanha incompatíveis.

Gate: partida completa entre equipes, jogadores nas bases corretas, pontos/resultado consistentes e revanche sem estados da partida anterior. Medir fluxo no banco e vantagem de cada base.

## Fase 3 — Combate e arsenal homologados

- Corrigir cabeça/impactos, colisões e simetria host/cliente para todos os modelos habilitados.
- Autoridade de arma, cadência, munição/recarga; dano por distância com mínimo dentro do alcance definido.
- Recoil, reação de precisão ao dano, movimento/pulo e apresentação das armas.
- **Obrigatório para o primeiro teste:** granadas com arremesso/explosão/dano PvP, morte por coronhada e Remington/SPAS12/M240. Validar equipamento, sons, modelos, animação, autoria e replicação; granadas exigem raio/oclusão/auto-dano e integração à política de fogo amigo. Não adiar para expansão sem nova decisão do usuário.
- Passos, recarga, alcance audível e revisão auditiva do arsenal; preservar contagem/identidade dos eventos sonoros.

Gate: matriz bilateral por arma/modelo/região/distância, bloqueio de ações inválidas e playtest. Números de logs não substituem aprovação visual/auditiva.

## Fase 4 — Fluxo Multiplayer, Admin e chat

Contratos e desenho podem começar antes; integração depende dos estados estáveis das fases 1/2 e Q5.

- Client padrão carrega multiplayer usando arquivos locais do jogo; reportar recursos ausentes/incompatíveis de forma clara antes da conexão.
- F10 Multiplayer: descoberta LAN 1508, consultas assíncronas, informações/ping, favoritos persistentes, detalhes e conexão/lobby.
- Admin/F8 conforme lista de administradores no arquivo de configuração do servidor, com identidade autenticada, comandos autorizados no servidor e configurações validadas. Nenhum cliente ganha Admin automaticamente por entrar primeiro. Separar regras ativas e pendentes: tempo/pontos editados valem na próxima partida. Comando Reset inicia nova partida com os valores pendentes, limpa estado antigo e respeita mínimo1×1; sem mínimo, mantém espera. Reset manual é **imediato, sem contagem**; não reutilizar automaticamente os5s do fluxo de reposição de adversário.
- Controlador local para adicionar/remover clientes de teste pelo Admin; somente processos gerenciados e vagas reais.
- Chat inferior esquerdo, input sem ações de combate, entrega confirmada e logs limitados/rotacionados no servidor.
- TAB por equipe, mensagens de falha/servidor cheio/incompatibilidade, introdução e telas finais.

Gate: jogador encontra servidor LAN, salva favorito, reinicia e reconecta; Admin adiciona clientes que aparecem na sessão; chat entregue consta no log; menu não congela em timeout e jogador sem permissão não executa comandos Admin.

## Fase 5 — Primeira versão de teste completa

- Revisar todos os requisitos incluídos no marco após Q1–Q6; nenhum item obrigatório silenciosamente adiado.
- Homologar desconexão/abandono, eventos atrasados/duplicados, latência/jitter/perda e limites medidos.
- Sessões prolongadas com capacidade alvo, mortes/respawns e revanches; medir filas, CPU/memória e limpar processos.
- Preparar entregas Server/Client identificáveis, instruções para arquivos locais exigidos e fluxo de localizar/conectar; definir com o usuário a matriz Windows/Linux de clientes de teste.
- Registrar limitações e aceite manual do fluxo e combate.

Gate: checklist de teste aceito, evidências ligadas ao commit/build e nenhum bloqueante aberto no escopo acordado. Compilar ou passar testes isolados não equivale a modo 100% pronto.

## Depois da versão de teste

Escolher deploy/hospedagem, provedor/custos e eventual diretório internet. A viabilidade de servidor independente (CLI ou instância Windows) já deve ser investigada na fase0; isso não antecipa a escolha de hospedagem. Não gastar a fase inicial escolhendo aluguel Windows versus Linux. O **SDK fica para a V2**: documentação e principalmente ferramentas para criar mods do modo multiplayer, derivadas das descobertas e conhecimentos documentados do projeto. Preservar essas descobertas durante a V1; não implementar o SDK como pré-requisito do primeiro teste.

## Regras para os próximos agentes

- Ler estado do Git e preservar alterações de outras frentes, especialmente .gitignore e arquivos MkDocs não rastreados.
- Escopo PvP/TDM; não executar suítes de gameplay/missão coop. Prefixos coop_* existentes não significam que uma ferramenta é proibida: verificar o modo que ela realmente executa.
- Na investigação já documentada, a sessão atual tem apenas um peer remoto; não declarar capacidade N por aumentar uma constante ou abrir N processos.
- Quantidade de processos de teste deve crescer de forma controlada após a fase 1, com orçamento de recursos medido e limpeza restrita aos processos próprios.
- Não declarar servidor independente/CLI/headless validado com base em harness ou Xvfb. Investigar agora o ciclo de servidor sem jogador; deploy/provedor continuam adiados.
- Não confundir planejado, implementado, validado automaticamente e aprovado manualmente.
- Ao concluir cada tarefa, registrar arquivos/commit, cenário, resultado, evidência, limitações e próxima dependência; manter contexto curto e decisões rastreáveis.

## Modelo de tarefa

- ID e objetivo:
- Dependências e decisões necessárias:
- Investigação/arquivos afetados:
- Mudança prevista:
- Critério de aceite observável:
- Validação necessária:
- Evidência e limitações:
- Status: planejada / em investigação / implementada / validada / aceita.

## Progresso da organização — 29/10/2026

Ver [organização realizada](ORGANIZACAO.md) e [revisão DM01–DM09](../archive/tdm-fases/REVISAO-DM01-DM09.md). A revisão de escopo substitui as regras conflitantes dos macros históricos; contratos técnicos ainda abertos estão identificados. O gate da fase 0 permanece aberto, incluindo prova de servidor sem jogador, alvos Server/Client, autenticação e inventário completo.
