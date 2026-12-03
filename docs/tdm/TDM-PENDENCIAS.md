# Team Deathmatch — pendências consolidadas

Decisões de produto consolidadas em 29/10/2026. Este documento prevalece sobre propostas antigas de duelo sem equipes, pickups e expansão de mapas. É planejamento: não declara implementação de equipes, novos modelos, spawns de facção ou servidor dedicado.

## Direção confirmada

- Modo: Team Deathmatch, com duas facções: **Black Ops** e **Seventh Wave** (grafia normalizada da anotação “sevent wave”).
- Primeiro escopo exclusivo do **mapa 1 (Veblensk)**. O perímetro jogável precisa ser homologado; não limitar automaticamente à rua do protótipo.
- Usar **modelos nativos de Black Ops e Seventh Wave**, separados por facção para reconhecer aliados/adversários. Identificar os recursos concretos no jogo e validar carregamento, animações, equipamento e hitboxes; não inventar IDs/caminhos nem presumir disponibilidade no mapa 1.
- Black Ops nasce no início do mapa; Seventh Wave nasce no fim. Ao morrer, o jogador retorna à área de spawn da própria facção.
- O banco é o ponto de encontro esperado pelas rotas, não um objetivo de captura ou uma condição de vitória. Isso é hipótese de fluxo a validar em playtest.
- Máximo de **8 jogadores**, com limite de **4 por equipe (4×4)**. **Entrada durante a partida permitida, com sistema obrigatório de equilíbrio entre equipes**. A partida pode iniciar com **1×1** (um jogador em cada equipe); demais jogadores podem entrar até completar 4×4. Na entrada, jogador escolhe a facção se a escolha preservar o equilíbrio; caso contrário, servidor direciona ao time menor. Aplicar limite de 4 por equipe e diferença máxima de 1 jogador após a entrada quando as equipes já estão equilibradas ou diferem por 1; se houver desequilíbrio maior por saídas, novas entradas devem reduzi-lo. Após uma saída, aguardar **mais de 2 minutos** sem reposição. Somente se o time com menos jogadores estiver **perdendo**, transferir o **jogador mais forte do outro time**, no próximo respawn desse jogador. Se o time menor estiver ganhando ou o placar estiver empatado, não transferir. Mais forte = mais eliminações na partida; em empate de eliminações, menos mortes.
- Padrões: **10 minutos ou 50 eliminações por equipe**, encerrando pelo primeiro limite. Tempo e pontuação máxima são editáveis nas opções do Admin do servidor, com valores validados e configuração replicada aos clientes. Alterações valem **somente na próxima partida**, salvo se o Admin acionar **Reset da partida** no F8 para iniciar nova partida com os valores pendentes. Separar configurações ativas das pendentes; não alterar o limite em vigor silenciosamente.
- Kill vale **+1 para a equipe**; suicídio/morte por ambiente não concede ponto. **Fogo amigo desligado**. Ao esgotar o tempo, vence o time com mais pontos; igualdade encerra empatada, sem prorrogação.
- **Respawn após 3 segundos, com 2 segundos de proteção**. Preservar a regra existente de não receber nem causar dano durante a proteção. Precedência de eliminações simultâneas ao término ainda precisa de contrato.
- Escolha gratuita de armas ao nascer, sem economia. Remover drops do mapa; o antigo marco de disputa de pickups deixa de ser requisito.

## Versões Server e Client — direção confirmada

- Entregar **versão Server** e **versão Client** com responsabilidades distintas. Formato de build/empacotamento (alvos separados ou componentes compartilhados) deve ser investigado, sem confundir decisão de produto com escolha técnica já feita.
- **Client é a versão padrão** para jogadores: utiliza os arquivos do jogo presentes na pasta local, e o projeto carrega o modo multiplayer sobre esses recursos. Validar arquivos necessários e informar ausência/incompatibilidade antes de conectar; não presumir download automático do jogo ou dos assets pelo servidor.
- Fluxo normal: abrir Client → carregar interface multiplayer → procurar servidor LAN1508/favoritos/IP → selecionar → conectar → sincronizar → escolher equipe sob equilíbrio → entrar na partida ou espera.
- **Server mantém sala e simulação independentes de jogador**, com configuração própria, regras, administradores, descoberta/consultas e logs. Não cria avatar nem ocupa vaga dos8 clientes.
- Investigar arquivos do jogo necessários ao Server; não assumir que ele dispensa mapa, colisão ou outros assets. CLI ou instância Windows continuam como caminhos de viabilidade técnica, sem decidir hospedagem agora.

## Multiplayer, administração e chat — direção confirmada

- F10 → **Multiplayer** substitui a aba Co-op e abre o navegador de servidores/salas, inspirado no fluxo do CS 1.6.
- Jogador pode adicionar endereço IP/porta, consultar dados do servidor e quantidade de jogadores online, ver ping e conectar.
- Favoritos ficam salvos localmente entre execuções, inclusive quando o servidor estiver offline. Abrir o menu novamente recupera os endereços e atualiza seu estado.
- Descoberta automática confirmada: ao abrir Multiplayer, procurar servidores do jogo na **rede LAN pela porta 1508** e atualizar a lista com as respostas válidas. Preservar consulta por IP direto e favoritos. Diretório público de internet não faz parte desta decisão.
- **F8 é o menu Admin**: refatorar e refinar integralmente esse menu para TDM, com permissões reais do servidor. Não criar um menu de diagnóstico separado como requisito desta conversa. Logs de chat no servidor são um requisito independente.
- Chat no canto inferior esquerdo, com **Y para global e U para equipe**, e registro das mensagens aceitas no servidor. Mensagens de equipe são distribuídas somente aos integrantes autorizados da facção.

## Regras ainda abertas

- Máximo de 8, limite de 4 por equipe e entrada durante a partida com equilíbrio confirmados; mínimo 1×1 e escolha condicionada ao equilíbrio confirmados; definir regras restantes após saídas. O protótipo ainda suporta dois participantes; capacidade alvo não é capacidade entregue.
- Definir faixas válidas de tempo/pontuação no Admin. Vigência confirmada: próxima partida; Reset pelo Admin inicia nova partida aplicando os valores pendentes. Padrões: 10 minutos/50 eliminações, primeiro limite encerra.
- Definir assistências e eventual penalidade adicional; kill +1, suicídio/ambiente sem ponto e fogo amigo desligado já confirmados.
- Se uma equipe ficar vazia, manter a sala aberta em espera por adversário, permitindo circular pelo mapa. Quando houver novamente ao menos 1 jogador por equipe, iniciar contagem regressiva de reset e começar nova partida (placar/tempo/vidas restaurados), sem retomar o resultado parcial. Se uma equipe esvaziar na contagem, voltar à espera. Contagem de reset confirmada em **5 segundos**. Empate por tempo encerra empatado; precedência de eventos simultâneos ao fim exige contrato técnico.
- Escolha na entrada confirmada: livre quando preserva equilíbrio, senão direcionar ao menor time; limite 4 por facção. **Troca voluntária durante a partida permitida pela tecla M**, que abre a seleção de equipe; respeitar equilíbrio e limite4 por facção. Aplicar a troca **somente no próximo respawn**, na base da equipe de destino, revalidando equilíbrio e vaga nesse instante. Até lá, manter equipe atual. Reequilíbrio após saída confirmado: >2 minutos sem reposição, time menor perdendo recebe o jogador com mais eliminações do outro time; menos mortes desempata. Transferir no próximo respawn do selecionado. Time menor ganhando ou placar empatado: manter equipes. Cancelar pendência se houver equilíbrio ou o time menor deixar de perder antes da execução. Empate completo de eliminações/mortes pode usar critério técnico estável documentado, sem alterar a prioridade aprovada.
- Definir pontos exatos nas bases, ocupação simultânea e prevenção de spawn camping. Respawn 3 s/proteção 2 s confirmados; comportamento do temporizador quando não houver ponto seguro ainda deve ser contratado.
- Arsenal/munição ao reaparecer e alcance máximo efetivo: dano por distância deve diminuir sem cair a zero dentro do alcance definido.
- Identificar recursos concretos dos modelos nativos aprovados e definir identificação de aliados/adversários no HUD, marcador e kill feed. A escolha por modelos nativos já está confirmada.

- Definir transporte/formato da descoberta LAN na porta 1508, interfaces/sub-redes alcançadas e política de atualização. A descoberta LAN está confirmada; diretório de internet só entra mediante decisão futura.
- Dados públicos do servidor e identidade dos jogadores; uso de senha e política de servidor cheio. Entrada em andamento já permitida, sujeita a vaga e balanceamento.
- F8/Admin unificados; acesso atribuído por **arquivo de configuração do servidor**. Investigar identidade autenticável e formato da lista de administradores; não conceder por apelido, IP ou declaração do cliente sem prova de identidade.
- Chat global/Y e equipe/U confirmados; definir histórico visível, retenção/rotação dos logs e comandos de moderação.

## Arsenal obrigatório da primeira versão de teste

Granadas (arremesso e explosão/dano PvP), morte por coronhada e as armas Remington, SPAS12 e M240 são **obrigatórios na primeira versão de teste**, conforme confirmação do usuário. Não adiar esses itens para expansão nem declarar o marco completo sem seus critérios de aceite.

## Base existente, com limites

Conforme registros de entrega e anotações do usuário: hitboxes mapeadas, áudio, menu de armas, spawn personalizado, câmera de morte, IA removida, marcador de inimigo e acertos compartilhados em carros/postes. Isso não fecha a homologação desses sistemas para equipes.

- Ciclo de partida, relógio, pontuação individual, resultado e revanche já têm incremento entregue; precisam ser adaptados para placar e vitória por equipe.
- Kill feed já possui selo `[HS]`; som/indicador adicional de headshot permanece pendente.
- Áudio remoto das 11 armas atuais integrado e observado no mixer. Revisão auditiva de timbre/volume continua pendente; silêncio observado deve ser tratado como falha reproduzível.
- Alcance dos disparos já recebeu fator 2; novo ajuste depende de playtest.
- Refatoração estrutural parcial entregue; não equivale a código inteiramente refatorado.
- Existe `sdk/` como infraestrutura atual. O **SDK de mods multiplayer fica para a V2**: documentação e, principalmente, ferramentas baseadas nas descobertas e conhecimentos documentados do projeto para facilitar o desenvolvimento de mods. Não confundir essa entrega futura com a infraestrutura `sdk/` já usada pelo jogo.

## Backlog consolidado

### TDM, facções e mapa

- [ ] Implementar identidade de equipe e atribuição confirmada pela autoridade da partida.
- [ ] Abrir seleção de equipe com **M**, permitindo pedido de troca durante a partida; servidor valida equilíbrio, capacidade e estado, com mensagem clara se recusar. Guardar pedido pendente e aplicar **no próximo respawn**, revalidando equilíbrio/vaga; se não for mais válido, recusar com mensagem clara. Até aplicar, manter equipe atual para dano, pontuação e chat de equipe. Não permitir que troca contorne morte, dano ou equipamento.
- [ ] Permitir entrada em partida em andamento com equilíbrio obrigatório; reservar vaga/equipe atomicamente no servidor, enviar estado atual e só liberar spawn/ações após sincronização. Não reiniciar relógio ou pontuação quando alguém entra.
- [ ] Reavaliar equilíbrio em entradas, saídas e pedidos de troca. Após saída, iniciar prazo de desequilíbrio; **não transferir até transcorrerem mais de 120 segundos sem reposição**. Se persistir e o time menor estiver perdendo, selecionar o jogador com mais eliminações do time maior, usando menos mortes como desempate e transferi-lo no próximo respawn dele. Não transferir para time menor que estiver ganhando nem quando o placar estiver empatado. Revalidar placar, necessidade, jogador selecionado e vagas antes de aplicar. Cancelar pendência ao restabelecer equilíbrio; resetar no fim/reinício da partida. Ordenar por eliminações decrescentes e mortes crescentes; documentar critério técnico estável para empate completo. Não usar ordem de entrada como critério de força. Validar entradas simultâneas e ocupação máxima de 8, 4 por equipe, sem contagem divergente.
- [ ] Selecionar/carregar modelos distintos de Black Ops e Seventh Wave; validar animação, equipamento e hitboxes nos dois papéis.
- [ ] Adaptar regras de dano, identificação de inimigos, HUD, kill feed e placar às facções e à política de fogo amigo.
- [ ] Implementar pontuação/vitória de equipe, configuração de tempo/limite e empate.
- [ ] Implementar estado de espera quando uma equipe estiver vazia: sala aberta, movimento livre e partida sem pontuação/relógio competitivo. Ao recompor mínimo 1×1, iniciar contagem de reset de **5 segundos** para nova partida; limpar placar, relógio e estado por vida ao iniciar. Cancelar contagem se mínimo deixar de existir. Validar entrada no time já ocupado sem liberar início indevido. Não tratar essa volta como entrada comum que preserva relógio/placar de uma partida ainda ativa.
- [ ] Auditar o mapa 1 entre início, banco e fim: rotas, cobertura, colisão, limites e recursos carregados.
- [ ] Criar grupos de spawn exclusivos por facção nas respectivas bases; retornar à base após morte.
- [ ] Validar piso, folga, saídas, ocupação, respawn simultâneo, exposição e proteção sem mover o respawn para fora da base da facção.
- [ ] Medir tempo de encontro no banco, vantagem entre lados e risco de domínio da base adversária.
- [ ] Remover drops/coletas da campanha e cancelar a implementação planejada de pickups para este escopo.

### Combate e arsenal

- [ ] Corrigir volume da cabeça observado entre pescoço e clavícula; homologar rig nas poses e modelos de ambas as facções.
- [ ] Ajustar ponto de impacto e correspondência entre tiro, corpo exibido e região confirmada.
- [ ] Ajustar recoil e perda de precisão ao receber dano.
- [ ] Balancear dano por arma/região/distância, com dano mínimo dentro do alcance definido.
- [ ] Adicionar Remington, SPAS12 e M240, com equipamento, modelos, animação, som e dano válidos.
- [ ] Implementar morte por coronhada com alcance, cadência, autoria e confirmação pela autoridade.
- [ ] Implementar arremesso de granada e investigar trajetória, colisão, explosão, oclusão, auto-dano/fogo amigo e replicação.
- [ ] Validar equipamento, munição, recarga e cadência específica de cada arma no host.
- [ ] Refinar pegada/postura das armas remotas.
- [ ] Validar movimento, colisão em modelos, escadas/cobertura e limites; medir duck-jump e dispersão real no ar.

### Navegador de servidores, lobby e administração

- [ ] Substituir Co-op por Multiplayer no F10 e integrar navegador → detalhes → conexão → lobby/partida.
- [ ] Criar lista com nome, endereço, mapa, modo, jogadores atuais/capacidade, ping e estado de disponibilidade/compatibilidade; detalhes devem distinguir informação consultada de informação antiga em cache.
- [ ] Adicionar/remover favoritos por IP/porta e persistir localmente com versão de formato e tratamento de arquivo inválido; manter favoritos offline.
- [ ] Consultar automaticamente os favoritos ao abrir o navegador; oferecer atualizar, ordenar/filtrar e conectar por seleção ou endereço direto.
- [ ] Implementar descoberta automática LAN de servidores do jogo na porta **1508**, ao abrir Multiplayer e ao atualizar. Definir transporte e interfaces de descoberta; validar assinatura/versão da resposta, deduplicar servidores e expirar resultados antigos. Uma aplicação qualquer usando a porta 1508 não deve ser aceita como servidor do jogo.
- [ ] Preservar consulta direta e favoritos como fontes complementares; favorito offline continua salvo. Servidor sem resposta na descoberta pode ser consultado diretamente pelo endereço.
- [ ] Adotar **1508** como porta padrão do fluxo de teste/servidor e alinhar launchers, configuração e documentação na implementação, em substituição aos defaults históricos divergentes. O transporte exato ainda precisa de definição; não assumir TCP ou UDP apenas pelo número da porta.
- [ ] Projetar consultas de informação independentes da entrada em partida, com protocolo versionado, respostas limitadas, correlação de pedido/resposta e limites de frequência.
- [ ] Fazer consultas assíncronas, com concorrência limitada, cancelamento, timeout e estados consultando/online/offline; não congelar interface nem classificar ausência de resposta como zero jogadores.
- [ ] Medir ping por ida e volta das consultas; invalidar amostras antigas e confirmar capacidade/compatibilidade novamente na conexão.
- [ ] Definir acesso por senha, servidor cheio, versão incompatível, conexão interrompida e entrada durante partida, com mensagens e recuperação claras.
- [ ] Refinar integralmente Admin: regras, equipes, jogadores, partida e configurações persistentes, conforme papéis definidos. Mostrar regras ativas e valores pendentes para a próxima partida.
- [ ] Adicionar comando autoritativo **Reset da partida** no F8: inicia nova partida aplicando as configurações pendentes, limpa placar/tempo/vidas/eventos antigos e respeita mínimo1×1 (sem mínimo, permanece em espera). Não aceitar reset ou alteração de regras de cliente sem permissão. **Reset manual imediato, sem contagem regressiva**; contagem5s permanece exclusiva do fluxo confirmado de recompor1×1 após espera. Sem mínimo1×1, reset mantém espera por adversário.
- [ ] Refatorar **F8 como o próprio menu Admin**, separando apresentação, estado e comandos; inventariar funções existentes e adaptar para TDM. Não introduzir menu de diagnóstico separado no escopo.
- [ ] Autenticar e autorizar comandos administrativos no servidor; cliente sem permissão não altera regras por enviar comandos diretamente. Não expor segredos em consultas públicas ou logs.
- [ ] Validar menu com servidor online/offline, reinício do cliente, favoritos repetidos/inválidos, timeout, respostas atrasadas, servidor cheio e perda de conexão.

### Jogadores de teste locais com conexão real

Requisito adicionado em 29/10/2026: ampliar o script que hoje abre duas janelas e permitir adicionar jogadores de teste pelo Admin. Cada jogador de teste é um cliente independente conectado ao mesmo servidor pela rede local/loopback, com identidade própria; não é NPC nem ator simulado inserido diretamente no mundo.

Base investigada: `tools/coop_window.sh` inicia host e um convidado em `127.0.0.1`; `src/net/coop_session.cpp` e `coop_session.h` ainda pressupõem um único peer remoto e duas poses de jogador. Ampliar somente o launcher não entrega múltiplos participantes funcionais.

- [ ] Generalizar transporte/sessão, identidade de jogadores, snapshots, confirmações de eventos e lógica de partida para a capacidade TDM definida; remover pressupostos de host + convidado único nos sistemas afetados.
- [ ] Adaptar o script de duas janelas para quantidade configurável de clientes de teste adicionais, respeitando vagas e capacidade. Preservar o modo atual de duas instâncias como opção de uso manual.
- [ ] Conectar cada cliente adicional via socket real a `127.0.0.1:porta` ou endereço LAN configurado, passando pelo mesmo handshake, protocolo, atribuição de equipe e replicação dos jogadores humanos.
- [ ] Isolar nome/identidade, arquivos de configuração, logs e recursos de cada processo, evitando colisão entre instâncias locais e mantendo rastreabilidade no servidor.
- [ ] Adicionar no Admin ação para criar jogadores de teste, com quantidade, vagas disponíveis, equipe conforme regras e estado conectando/conectado/falhou. Registrar a solicitação e o resultado real da conexão.
- [ ] Executar criação de processos em um controlador local de testes no computador que executa os clientes. Se Admin estiver conectado a servidor remoto, não presumir que um comando remoto pode iniciar executáveis no computador do jogador; definir explicitamente o controlador e suas permissões.
- [ ] Restringir a criação a ambiente de desenvolvimento/teste e operador autorizado, com limites de processos e sem aceitar caminhos/comandos arbitrários da rede.
- [ ] Permitir remover clientes de teste e encerrar apenas os processos criados pelo controlador/script, preservando jogos abertos pelo usuário. Tratar falha de conexão, saída parcial e encerramento do launcher.
- [ ] Definir perfis de teste: parado, movimento e disparo automatizados opcionais. Não aplicar input automático às duas janelas de jogo manual por padrão.
- [ ] Validar pelo servidor que cada cliente está realmente conectado, ocupa uma vaga, aparece no placar/contagem do navegador e recebe os estados dos demais.
- [ ] Testar múltiplas entradas/saídas, equipes, combate/respawn por cliente, servidor cheio, timeout e limpeza dos processos; medir CPU/memória antes de definir quantidade padrão.

### Chat e logs do servidor

- [ ] Exibir chat no canto inferior esquerdo, com histórico limitado, legibilidade e expiração de mensagens; campo de digitação deve capturar input sem disparar ações de combate.
- [ ] Implementar canais global (**Y**) e equipe (**U**); o servidor decide destinatários usando a equipe autenticada e impede vazamento ao time adversário.
- [ ] Enviar mensagens pelo servidor com identificação do remetente, limites de tamanho/frequência, validação de texto e descarte de duplicatas; não confiar em nome/equipe declarados no payload do cliente.
- [ ] Registrar mensagens aceitas no servidor com horário, sessão/partida, identidade do remetente e canal; replicar a mensagem confirmada aos destinatários autorizados.
- [ ] Definir formato, local, retenção e rotação de logs; escapar quebras/controles para impedir entradas forjadas e preservar privacidade do chat de equipe na distribuição.
- [ ] Limitar filas e histórico; tratar falha de gravação sem travar a partida e com diagnóstico explícito para o operador.
- [ ] Validar mensagens simultâneas, caracteres acentuados, textos longos, spam, reconexão/vida nova, duplicatas e correspondência entre chat entregue e registro no servidor.

### Interface e áudio

- [ ] Ajustar Lobby para facções, prontidão, regras, resultado e revanche.
- [ ] Integrar o fluxo de Lobby e Admin aos objetivos detalhados do navegador e validar faixas de configuração.
- [ ] Substituir objetivos no TAB por placar de equipes e jogadores.
- [ ] Remover notificações de missão e apresentação residual da campanha.
- [ ] Retirar/adaptar introdução para apresentar TDM e mapa 1.
- [ ] Aumentar/revisar som dos passos e integrar sua apresentação remota.
- [ ] Revisar sons por arma, incluindo as novas; homologar timbre e volumes das 11 atuais.
- [ ] Revisar distância audível dos disparos sobre o aumento já entregue.
- [ ] Validar selo de headshot existente e planejar som/indicador adicional.
- [ ] Refinar áudio de recarga e preservar identidade/contagem dos disparos remotos em fila, evitando coalescência e eventos obsoletos.

### Arquitetura e robustez da versão de teste

Deploy/provedor/aluguel continuam adiados. Nova definição arquitetural: **investigar servidor independente de jogador**, por CLI ou instância Windows; jogadores abrem seus clientes e entram no servidor. A investigação de viabilidade volta ao escopo inicial para orientar sessão/Admin e a primeira versão, sem escolher hospedagem nem presumir suporte headless já entregue.

- [ ] Investigar servidor independente de player: ciclo de vida da sala sem cliente local, autoridade de partida, carga do mapa, simulação, temporização e dependências gráficas/áudio/input. Comparar modo CLI com instância Windows; registrar prova mínima, limitações e abordagem antes de implementar. Um servidor sem jogador não precisa necessariamente ser sem janela; CLI/headless exige prova própria.
- [ ] Separar identidade do servidor dos participantes: máximo8 jogadores clientes, sem ocupar vaga com player fictício de servidor. Cliente entrar/sair não deve encerrar a sala.
- [ ] Criar configuração do servidor com administradores autorizados ao F8; definir mecanismo de autenticação e identificação antes da concessão. Validar comandos no servidor e tratar configuração inválida sem liberar permissões.
- [ ] Preparar build/distribuição jogável Windows para teste, com gate e ambiente alvo a confirmar; decisão de hospedagem fica para depois.
- [ ] Definir escopo da refatoração restante do TDM; preservar documentação das descobertas como insumo do futuro SDK V2, sem implementar ferramentas de SDK como requisito da V1.
- [ ] Revisar capacidade e protocolo para equipes e quantidade de jogadores escolhida; manter recusa de builds incompatíveis.
- [ ] Tratar eventos antigos/duplicados, identidade de partida/vida/equipe e recuperação de estado.
- [ ] Homologar latência, jitter e perda; decidir política de compensação de tiro.
- [ ] Tratar desconexão/abandono, timeout e saída clara para sala/resultado.
- [ ] Medir CPU, memória, filas e taxa de mensagens no ambiente alvo; limitar entradas inválidas/excessivas.
- [ ] Homologar partidas prolongadas, mortes/respawns, revanches e pacote reproduzível com aceite manual.

## Execução e passagem para os próximos agentes

O plano operacional está em [TDM-PLANO-DE-EXECUCAO.md](TDM-PLANO-DE-EXECUCAO.md). Começar organizando a estrutura e expandindo os contratos do TDM. Este backlog reúne requisitos; o plano define ordem, dependências e evidências. Respostas pendentes do usuário não devem ser substituídas silenciosamente por propostas antigas.

## Adiado para depois da primeira versão de teste

- Escolha de deploy, provedor, aluguel e hospedagem Windows/Linux.
- Deploy de produção e decisão final de plataforma. A investigação de servidor independente (CLI ou Windows) entra agora no plano técnico; Linux/headless não é garantia nem escolha confirmada.
- Diretório público de servidores na internet; descoberta confirmada é LAN na porta 1508.

Distribuição Windows para jogadores continua no backlog; não confundir empacotamento do cliente com deploy do servidor. **SDK V2:** documentação e ferramentas de desenvolvimento de mods multiplayer, aproveitando o que foi descoberto/documentado no projeto. Não bloqueia a V1 e não se limita a publicar documentação. Granadas, coronhada e Remington/SPAS12/M240 continuam obrigatórias na primeira versão de teste.
