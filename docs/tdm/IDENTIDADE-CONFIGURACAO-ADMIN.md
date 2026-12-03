# T0.3 — identidade, configuração e autorização Admin

29/10/2026. Contrato técnico proposto para implementação incremental; não é autenticação implementada nem aceite de produto. Base auditada: transporte UDP legado, sessão de um convidado e F8 concedido ao host. Requisitos confirmados: oito clientes, servidor sem avatar/vaga, Client padrão, administradores definidos na configuração do servidor.

## Identidades e autoria

| Identificador | Escopo e proprietário | Regra |
| --- | --- | --- |
| ServerIdentity | Identidade persistente da instalação servidora, vinculada à credencial do servidor | Não é PlayerId nem ocupa bit/vaga. Mudança de identidade precisa ser distinguida de reinício |
| ServerRunId | Nova instância do processo servidor | Mensagens de execução anterior são inválidas |
| PrincipalId | Identidade autenticada do cliente, derivada da credencial verificada | Nome exibido, endereço e ID escolhido pelo cliente não concedem direitos |
| ConnectionId | Nova conexão aceita pelo servidor | Nunca reaproveitar dentro da mesma execução; renovar após queda/reentrada |
| PlayerSlot | Vaga 0–7 alocada pela autoridade após admissão | Todos os oito slots são clientes; servidor fica fora. Slot não prova identidade |
| ParticipantRef | ServerRunId + ConnectionId + PlayerSlot | Referência completa para autoria e destinatário; slot reaproveitado não herda estado |
| MatchId / LifeId | Partida e vida emitidas pelo servidor | Reset de partida não muda identidade; respawn não muda conexão; eventos antigos são recusados |
| TeamId | Sem equipe / Black Ops / Seventh Wave | Autoridade define; equipe declarada em payload não muda dano/chat/permissão |

O transporte entrega ao handler um contexto de conexão verificado junto ao comando. O handler nunca infere remetente de `event_id`, nome, equipe declarada ou papel Host/Client. Tipos e larguras wire serão congelados com a versão do protocolo; não serializar structs C++ brutas como contrato novo. Sequências de conexão e contadores não podem dar wrap silencioso: encerrar/reemitir o escopo antes do limite.

## Admissão e ciclo de conexão

1. Descoberta/consulta pública informa versão, modo, mapa, capacidade e disponibilidade; não aloca vaga nem autentica servidor ou jogador.
2. Canal de controle verifica identidade do servidor e negocia versão/capacidades. Build incompatível recebe erro antes de criar participante.
3. Servidor autentica a credencial do cliente e aplica política de acesso à sala. Nome é apenas apresentação validada/limitada.
4. Autoridade aloca ConnectionId e vaga atomicamente; estabelece associação ao transporte de gameplay e confirma ParticipantRef. Pending handshakes têm orçamento separado e não viram jogadores online.
5. Envia baseline consistente de partida/regras/participantes/mundo e aguarda confirmação da revisão. Só então libera seleção/atribuição de equipe, spawn e ações, respeitando o estado da partida.
6. Saída/timeout limpa somente aquela conexão, seus comandos, retransmissões e direitos; equipe/espera seguem as regras TDM. Reentrada começa uma nova conexão e baseline; recuperação transparente ainda não foi prometida.

Proposta V1: uma conexão jogável simultânea por PrincipalId no servidor. Recusar a segunda sem expulsar a primeira; clientes de teste precisam de credenciais distintas. Trata-se de escolha técnica proposta, a revisar se o produto exigir múltiplas sessões por identidade.

## Estado por conexão e limites

Input, deduplicação de comandos, recibos, ACKs, RTT/retransmissão e confirmação de baseline pertencem à conexão. Evento destinado a A/B só perde a pendência de A quando A confirma. Saída de B pode retirar B da lista de destinatários, mas não confirma A. Entrada nova não recebe uma fila histórica sem baseline.

Filas têm limites por conexão e globais; cliente lento recebe recuperação ou desconexão diagnosticada, sem bloquear os outros. Comandos de uma conexão são processados com cota por tick para evitar starvation. Limites exatos devem ser medidos no spike, não tratados como desempenho garantido.

## Autenticação e transporte: proposta para o spike

Propor canal de controle TLS 1.3 com autenticação do servidor e credencial individual de cliente; autorização Admin por fingerprint SHA-256 da chave pública (SPKI) verificada. Canal público LAN de descoberta não é confiável. Confiar no servidor por CA previamente configurada ou pin de chave provisionado pelo operador; não aceitar automaticamente uma chave anunciada pela descoberta. O fluxo de instalação da confiança deve ser explícito no cliente.

OpenSSL é candidato a provedor, não dependência adicionada. A API permite configurar verificação de certificados; o spike deve conferir também o resultado de verificação e identidade esperada. A associação entre canal autenticado e tráfego UDP precisa ser provada antes de permitir ações: endpoint/slot público sozinho não basta. TLS exporter é uma opção de derivação de material de sessão, a avaliar com formato autenticado de datagramas e replay window; não implementar uma composição criptográfica ad hoc neste documento.

Fontes primárias para a proposta: [verificação TLS](https://docs.openssl.org/3.5/man3/SSL_CTX_set_verify/) e [exportador de material de sessão](https://docs.openssl.org/3.5/man3/SSL_export_keying_material/). A integração, empacotamento Windows/Linux, gestão de certificados e overhead ainda exigem ensaio. O crypto do SDK atende ao runtime Xbox (SHA-1/HMAC/RC4), não constitui implementação desse contrato.

Alternativa a avaliar no mesmo spike: biblioteca de transporte seguro já responsável por handshake, associação UDP e replay. Escolher por prova e custo de manutenção antes de congelar wire. Não liberar Admin remoto com transporte sem autenticação enquanto a escolha estiver aberta.

## Provisionamento, autorização e revogação

- Operador provisiona identidade do servidor e confiança dos clientes fora da descoberta pública. Chaves privadas ficam em diretório de dados local e não entram no repositório, anúncios ou logs.
- Cada cliente mantém sua credencial; a ferramenta local mostra/exporta apenas identificação pública. Operador adiciona essa identidade à lista de administradores na configuração do servidor. Primeiro cliente, loopback, nome e IP não ganham Admin.
- Certificado apenas válido não concede Admin: chave verificada precisa constar na lista. Cliente comum pode jogar sem direitos administrativos, conforme política de entrada definida.
- Proposta inicial: papel único Admin, com comandos tipados de editar regras pendentes, Reset e operações de jogadores. Cada execução verifica direito vigente no servidor; abrir F8 no cliente não autoriza nada.
- Reload validado de configuração revoga a permissão removida antes do próximo comando. Sessão administrativa não congela uma cópia eterna de direitos. Troca de chave do cliente exige novo provisionamento.
- Credencial inválida, ausente para Admin ou revogada resulta em recusa explícita. Não registrar segredo, certificado privado ou material de sessão.

## Configuração proposta

Arquivo do servidor separado do `black.toml` de preferências do cliente e do `config/game.toml` do recompilador. Local de trabalho proposto: diretório de dados da instância, passado explicitamente ao Server. `config_version=1`; chaves desconhecidas, tipos errados e valores inválidos devem gerar erro com campo/localização, sem coerção silenciosa.

| Grupo | Conteúdo | Vigência/validação |
| --- | --- | --- |
| server | nome, bind, porta padrão1508, modo TDM, mapa1, capacidade8/4 | Alteração de socket/identidade exige reinício; V1 não permite mapa/capacidade arbitrários |
| identity | credencial/chave do servidor e confiança de clientes | Validar pares e leitura antes de abrir acesso; nunca carregar chave de caminho indicado pela rede |
| access | política de sala e referência a segredo/verificador, se aprovado | Acesso com senha continua decisão de produto pendente; não ativar opção fictícia |
| admin | lista de fingerprints de chave pública autorizados | Lista vazia significa nenhum Admin remoto; formato inválido invalida reload, sem fallback permissivo |
| rules | duration_seconds=600, team_kill_limit=50 | Novas regras ficam pendentes; próxima partida ou Reset Admin as aplica atomicamente |
| logs | diretório, tamanho/quantidade de rotação, fila limitada | Registrar erro de escrita sem bloquear simulação; política de retenção ainda a detalhar |
| development | controlador local de clientes de teste explicitamente habilitado | Desligado por padrão; sem aceitar executável/comando arbitrário pela rede |

Faixas de tempo/pontos ainda precisam de proposta consolidada com UI e testes de duração; não reutilizar automaticamente os limites numéricos do duelo. Respawn/proteção, espera5s, mínimo1×1 e equilíbrio são o contrato de produto atual, não opções livres introduzidas nesta tarefa.

Configuração inicial inválida impede iniciar o serviço. Reload inválido mantém a última configuração válida, registra recusa e não altera parcialmente regras/permissões. Servidor fornece revisões de configuração ativa e pendente para F8 e snapshots. Persistência usa arquivo temporário + substituição atômica; falha deve ser informada, sem exibir “salvo” indevidamente.

## Comandos Admin e chat

Envelope Admin contém request_id, ConnectionId associado ao canal, alvo quando aplicável e revisão esperada. Remetente vem do canal, não do payload. O servidor verifica permissão, escopo, esquema e revisão antes de enfileirar mutação na thread proprietária. Resultado tipado inclui aceito/negado/inválido/revisão obsoleta e estado/revisão resultante. Request_id repetido devolve resultado anterior no mesmo escopo, sem repetir reset; limpar cache de forma limitada com semântica explícita de expiração.

Editar tempo/pontos altera apenas pendentes. Reset autorizado inicia nova partida imediatamente com pendentes, sem contagem; sem mínimo1×1 mantém espera. Comandos antigos não podem atingir uma partida nova inadvertidamente: mutações de partida incluem MatchId esperado.

Chat global/equipe usa a identidade e equipe vigentes no servidor no instante da aceitação. Após troca pendente M, mantém a equipe atual até aplicação no respawn. O servidor escolhe destinatários; somente mensagens aceitas entram no log. Controles/quebras devem ser escapados no registro e limites de tamanho/frequência aplicados por conexão.

## Tarefas pequenas e gates

| ID | Dependência | Arquivos previstos | Resultado observável e validação | Risco |
| --- | --- | --- | --- | --- |
| ID01 | Este contrato | módulo novo net/tdm de identidade e registro, sem substituir legado | oito referências distintas, reutilização de slot com conexão nova e recusa de identidade antiga | Alias entre jogador e servidor |
| ID02 | ID01 | esquema de handshake/codec novo e transporte | versão incompatível não aloca participante; canal/peer autenticado preserva autoria até handler | Spoof/replay |
| AUTH01 | Contrato de confiança | integração isolada de provedor + build | duas instâncias reais autenticam; chave inesperada/assinatura inválida/replay são recusados; dependências Windows/Linux registradas | Transporte seguro incompleto |
| CFG01 | Parser TOML existente e esquema validado | configuração Server e exemplo sem segredos | inicialização inválida falha; reload inválido preserva último estado; nenhuma liberação de Admin | Configuração permissiva por erro |
| AUTH02 | AUTH01/CFG01/ID02 | autorização e handlers Admin | cliente comum não executa comandos diretos; revogação afeta próxima execução; duplicata não repete Reset | Confundir UI com segurança |
| PEER01 | ID01/ID02 e prova Server | sessão TDM por conexão | ACK/input/comando de A não alteram cursores de B; saída/reentrada não aceita evento antigo | Corrupção de entrega |

AUTH01 e ID01 podem começar isoladamente antes de migrar gameplay. PEER01 não libera fase 1 sem prova do servidor e integração nativa. O estado de implementação isolada de ID01, ID02, AUTH01, CFG01 e política AUTH02 está nos [registros de entrega](../archive/tdm-fases/ID02-AUTH01-CFG01-ENTREGA.md). Transporte de produção, serviço e handlers Admin ainda pendentes.

## Questões abertas e status

Contrato de autoria/escopo e política de negação por padrão documentados. Continuam abertos: escolha e prova do transporte seguro, bootstrap/provisionamento de confiança no produto, senha de sala, faixas Admin, limites quantitativos e detalhe wire. T0.3 tem proposta revisável; não marcar autenticação/configuração como entregue. Gate completo da fase 0 permanece aberto.
