# BLACK 0.6 — APIs, identidade sem cadastro e integrações

Status: proposta técnica em 22/11/2026. Não há API administrativa, projeto Supabase ou migração de banco implantados por este trabalho. O notificador Discord existente foi recuperado para esta branch com seus testes; continua sendo um adaptador de logs, não um barramento de eventos.

## Objetivo

Permitir integração remota autenticada, configuração por painel, registro de jogadores sem email/senha e notificações. Segurança é condição de entrada: implementar identidade, autorização, limites e testes de recusa antes de publicar operações de escrita.

O plano complementa [Refinamento 0.6](REFINAMENTO-0.6.md) e não substitui as correções P0 de cache, dano e isolamento dos modos. Supabase pode atender persistência e autenticação; não entra no tick de física/rede do jogo.

## Evidência da referência nfsu2.xyz

Foi consultado o repositório público `th0mk/nfsu2-web`, árvore `9e0230212776f6c9a4d0db30c1963e9730138553`. Ele foi arquivado; o README informa que o site continua com desenvolvimento privado. Portanto a análise não prova como a versão atual do site funciona.

O código público separa segredo, credencial e identificação:

- `web/src/app/vault.ts`: cria frase aleatória, deriva chave de criptografia e token; a frase permite recuperar saves em outro navegador.
- `web/server-rs/src/app/vault.rs`: recebe token Bearer e usa seu SHA-256 como referência de armazenamento. Não usa hash público sozinho como autenticação.
- `web/server-rs/src/app/names.rs` e `crates/claims/src/lib.rs`: reserva de nome vinculada ao dono do token, com limites e validação; nome visível não é identidade.
- `web/server-rs/src/app/control.rs`: controle operacional por socket local, não console público na rede.

Reaproveitar princípios de identidade estável, apelido independente e recuperação explícita. Não copiar criptografia, parâmetros ou autenticação artesanal apenas para reproduzir a experiência.

## O que já existe no BLACK

| Componente | Capacidade | Limitação |
| --- | --- | --- |
| `/black` e `/coop`, `server/web_bridge.py` | WS→UDP TDM e relé por código, Origin/subprotocolo/limites. | Não autenticam um jogador persistente nem um administrador. Origin não é credencial. |
| Console/TOML, `mp_server.cpp` | Configuração validada, status e comandos locais via FIFO. | Não expor texto livre/FIFO/shell por HTTP. Não há confirmação remota transacional geral. |
| `src/net/tdm` experimental | mTLS, principal por SHA-256 de chave pública verificada, participantes e política deny-by-default. | Caminho distinto, TLS desabilitado por padrão; browser publicado não herda essa autenticação. |
| `deploy/discord-notify`, recuperado de `33d6b20` | Sanitização, agregação TDM 60 s, co-op com código, limites, fila e retries. | Lê logs Docker, deduplica por nome e mantém estado em memória. Não é fonte de identidade/estatísticas. |

O bridge cria um socket UDP por browser, mas o nativo vê o IP do gateway. Rate limits/bans por `AddressOnly` em `network.cpp` podem agrupar jogadores web. Isso é inferência do código, ainda sem reprodução de produção. O vínculo entre identidade autenticada e conexão do jogo deve vir por um canal de serviço confiável, nunca de um campo arbitrário no datagrama.

## Identidade sem formulário de cadastro

Proposta inicial: **Supabase Auth com login anônimo gerenciado**, sem pedir email, senha ou conta social ao jogador. Existe um usuário técnico no backend; a experiência é entrar e escolher apelido. O ID autenticado interno referencia o perfil. Um identificador público opaco/derivado por hash pode ser exibido sem funcionar como senha.

Três conceitos distintos:

1. Identidade pública: identificador estável, apelido e representação do jogador.
2. Autenticação: sessão emitida e validada pelo provedor; posse de uma credencial secreta, nunca apenas nome/hash/IP.
3. Autorização: quais recursos/servidores essa sessão pode ler ou alterar.

Supabase diferencia usuário anônimo autenticado de requisição com chave pública `anon`. Usuários anônimos também assumem o papel SQL `authenticated`; por isso uma policy genérica para esse papel NÃO significa administrador.

Na primeira fase a identidade é recuperável pela sessão persistida do navegador. Limpar dados, sair definitivamente ou perder o dispositivo pode perdê-la. **Não prometer recuperação entre aparelhos só com o hash.** Recuperação por frase/chave ou pareamento entre dispositivos será um fluxo separado com revogação, rotação, teste de roubo/replay e decisão de produto. Exportar save não exporta automaticamente a identidade autenticada. Sessão/recovery nunca entram em URL, convite ou log.

Não usar fingerprint de hardware, hash de nickname ou IP como prova de identidade. Novo perfil anônimo é barato de criar: banimento por ID isolado não resolve evasão; acrescentar limites e detecção de abuso sem inventar identidade de hardware.

Administradores têm identidade separada e autenticação forte com MFA. Jogador não recebe papel por metadata editável, parâmetro de request ou por conhecer código de sala.

## Arquitetura e limites de confiança

```text
Browser do jogador ── sessão autenticada ── API de jogadores
                                               │
Painel administrativo ── MFA + papel/escopo ── API administrativa
                                               │
                                   Supabase Auth / Postgres
                                               │
                         agente de controle restrito por servidor
                                               │
                             servidor TDM / relé de campanha
                                               │
                        eventos autoritativos → outbox → Discord
```

- Separar os planos de jogo, controle e notificação. Falha do banco/Discord não deve bloquear o tick nem encerrar automaticamente uma partida em curso.
- Falha de autenticação não libera administração. A política para novas conexões quando o provedor está indisponível precisa ser explícita; não fazer downgrade silencioso para uma identidade afirmada pelo cliente.
- O navegador não fala diretamente com credenciais de serviço. Chaves secretas/service role e URL do webhook nunca entram em WASM, HTML, preferências, snapshots ou respostas de API.
- Usar sessões com expiração/rotação/revogação. Validar assinatura, emissor, audience, validade e escopo; não apenas decodificar JWT. Credenciais de servidor são próprias, limitadas por servidor e rotacionáveis.
- Conexão WS deve ser vinculada ao principal validado e a uma instância/conexão/vida. Projetar handshake autenticado sem tokens em query string/logs. Reuso do slot não transfere identidade.
- Se o painel usar cookies: Secure/HttpOnly/SameSite e defesa CSRF. Se usar Bearer: armazenamento/superfície XSS explicitamente revisados. CSP e origem restrita complementam a autenticação, não a substituem.
- Não confiar em cabeçalhos de IP vindos do cliente. Aceitar encaminhamento somente do proxy conhecido.

## Contratos de API propostos

Rotas são propostas, ainda não implementadas. Versionar em `/api/v1`; schema fechado, tamanhos e enums limitados, erros consistentes, request ID e rate limits por principal/origem e globais.

| Escopo | Operações iniciais | Proibições |
| --- | --- | --- |
| Público | Estado agregado de servidor: versão, modo, mapa, vagas, disponibilidade. | IPs, logs brutos, segredos, lista indiscriminada de salas privadas. |
| Jogador | `GET /me`, `PATCH /me/profile`, preferências próprias, obtenção de ingresso de sessão e sala autorizada. | Escrever kills, score, papel, ban, configuração ou estatísticas autoritativas. |
| Admin | `GET /admin/servers/:id/config`; `PATCH` com revisão esperada; operações tipadas de moderação e estado das ações. | Console arbitrário, comandos shell, caminho livre, Docker socket, execução remota ou FIFO público. |
| Serviço | Publicar eventos de instância autorizada; aplicar/confirmar comando de controle restrito. | Chave global do banco como credencial do servidor ou afirmação de jogador não vinculada à conexão. |

Configuração: validar → conferir revisão/permissão → aplicar atomicamente → confirmar revisão aplicada → auditar. Distinguir configuração desejada de efetiva e mostrar se vale agora, próxima partida ou restart. Prevenir sobrescrita concorrente com revisão esperada/If-Match; request ID torna retries idempotentes. Não aceitar um comando só porque foi posto na fila.

JWT válido não basta: cada operação precisa verificar permissão para o servidor, sala e jogador específicos. Kick/ban usa referência de participante e instância, não apenas slot reutilizável.

## Persistência no Supabase

Modelo inicial a preparar em migrações versionadas, depois de fechar o fluxo de identidade:

| Entidade | Conteúdo | Escrita |
| --- | --- | --- |
| Perfis | ID autenticado, ID público, apelido e datas mínimas. | Jogador altera só campos permitidos do próprio perfil; identidade/roles são imutáveis pela rota de perfil. |
| Preferências | Configurações pessoais versionadas por modo. | Proprietário; não alteram regra competitiva. |
| Instâncias/participações | Servidor, execução, conexão e vínculo do principal. | Serviços autorizados. Presença não é “está online” confiado ao browser. |
| Partidas/resultados | Eventos/resultados confirmados pelo servidor. | Apenas autoridade do jogo, com deduplicação e sequência. |
| Configuração/revisões | Desejada, efetiva, versão e autor da mudança. | Administração autorizada + ack do serviço. |
| Auditoria/outbox | Ações administrativas e eventos para consumidores. | Backend/serviço; não editável pelo jogador. Retenção, limites e poda definidos. |

RLS e grants mínimos em toda tabela exposta, negação por padrão e testes de leitura/escrita de outro jogador. Tabelas de serviço/admin em schema privado ou sem grants diretos ao cliente. Papel `authenticated` não autoriza alterar roles, identidade, resultados ou regras. Nenhuma regra de autorização baseada em `user_metadata` editável. Chave service role contorna RLS; usar só no backend não elimina a necessidade de autorização por endpoint.

Coletar o mínimo, separar perfil público de dados operacionais e não exportar IPs/tokens em rankings/notificações. Definir retenção e exclusão sem apagar evidência administrativa indevidamente. Hash persistente é pseudônimo, não promessa de anonimato absoluto.

## Webhooks e Discord dentro do projeto

Importação local realizada: `deploy/discord-notify/*` e `tests/test_discord_notify.py`, exatamente de `33d6b20`. O segredo real não foi acessado/importado. Testes de formatação/agregação executados sem rede; o serviço não foi instalado/reiniciado nesta tarefa.

Conservar a janela TDM de 60 s, sanitização, menções desativadas, limite por hora e tratamento de 429. O comportamento legado publica códigos co-op; no sistema novo, sala privada precisa de política de divulgação explícita. Não presumir que todo código pode sair em um webhook genérico.

Evolução: `player.joined`, `player.left`, `room.created`, `match.finished`, `config.applied` como eventos estruturados da autoridade, com event ID/instância/revisão e dados mínimos. Outbox persistente e consumidor Discord separado, com timeout, backoff e fila limitada. At-least-once exige idempotência; envio não significa confirmação do jogo.

Webhooks genéricos devem assinar o corpo bruto com chave por destino e timestamp/event ID; quem recebe valida assinatura, janela temporal e replay. Não confundir esse contrato com o webhook de entrada do Discord, cujo endpoint é uma credencial secreta do provedor.

Cadastro de destino só por admin: HTTPS, destinos permitidos, redirecionamentos controlados, bloqueio de rede interna/link-local/metadata e revisão de resolução DNS para evitar SSRF. Nunca permitir que o jogador escolha URL arbitrária para o servidor buscar. Redigir/redactar segredos em logs/erros; retenção e tentativas limitadas.

O processo legado precisa ler Docker logs com privilégios do host. Não transferir esses privilégios ao painel. O consumidor futuro recebe apenas eventos autenticados necessários; sem socket Docker ou acesso geral a arquivos.

## Etapas e critérios de liberação

1. **Contrato/ameaças:** principal/sessão, escopos, dados públicos/privados, recuperação e limites documentados; revisar a associação gateway→nativo.
2. **Notificador no repositório:** importado e teste local aprovado; nenhuma mudança de produção.
3. **Supabase local/staging:** migrações, policies/grants, testes de recusa e credenciais separadas. Nenhuma tabela pública por acidente.
4. **Identidade e leitura:** perfil próprio, status agregado e vínculo de sessão; ID público não serve como credencial.
5. **Painel restrito:** autenticação/MFA, escopo por servidor, configuração com revisão/ack/auditoria; sem console livre.
6. **Eventos/webhooks:** outbox, autorização de fonte, entrega idempotente e migração gradual do parser de logs.

Gate antes de publicar: token ausente/inválido/expirado; jogador A lendo/escrevendo B; autoelevação de papel; admin de outro servidor; replay; slot reutilizado; token revogado; conflito de revisão; spam/abuso de anônimos; webhook inacessível/429; SSRF; indisponibilidade do banco; segredos em bundle/log; criação/exclusão de dados; reconexão e isolamento TDM/co-op.

Não basta esconder o botão de admin, restringir CORS ou habilitar RLS sem testar grants e endpoints. Homologar o fluxo completo, inclusive negações.

## Fontes primárias

- [NFSU2 público: derivação e token](https://github.com/th0mk/nfsu2-web/blob/9e0230212776f6c9a4d0db30c1963e9730138553/web/src/app/vault.ts).
- [NFSU2 público: nomes](https://github.com/th0mk/nfsu2-web/blob/9e0230212776f6c9a4d0db30c1963e9730138553/web/server-rs/src/app/names.rs).
- [Supabase: anonymous sign-ins](https://supabase.com/docs/guides/auth/auth-anonymous).
- [Supabase: RLS](https://supabase.com/docs/guides/database/postgres/row-level-security).
- [Supabase: proteger a API](https://supabase.com/docs/guides/api/securing-your-api).
- [Supabase: MFA](https://supabase.com/docs/guides/auth/auth-mfa).
- [Supabase: JWT](https://supabase.com/docs/guides/auth/jwts).
- [Discord: webhook resource](https://docs.discord.com/developers/resources/webhook).

Fontes locais adicionais: `server/web_bridge.py`, `src/game/mp/server/mp_server.cpp`, `src/net/network.cpp`, `src/net/tdm/tls_transport.cpp`, `participants.h`, `admin_policy.h`, `social.h`, `server_config.h` e o notificador em `33d6b20`. Auditoria independente: agente `tdm_opportunities`, somente leitura.
