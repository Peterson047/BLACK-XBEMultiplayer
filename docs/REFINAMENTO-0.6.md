# BLACK 0.6 — refinamento dos modos e da experiência no navegador

Status: mapa técnico e proposta de produto, em 22/11/2026. Os itens abaixo são planejados, não funcionalidades entregues. Branch `codex/v0.6`, criada a partir da 0.5.3 (`bf09d85`); a compensação de lag da 0.5.4 não foi incorporada.

Execução operacional e retomada por agentes: [docs/v0.6](v0.6/README.md). O quadro dessa pasta é a fonte de status; os incrementos abaixo são a visão conceitual.

## Objetivo

Melhorar TDM e campanha co-op para jogar entre amigos, com identidade visual própria, parceiros bem apresentados, entrada simples e menos falhas. Compartilhar serviços e apresentação sem compartilhar automaticamente regras, autoridade, inventário ou estado de sessão.

O pedido atual de redesenhar a interface substitui a preferência anterior pelo visual original do F10. A experiência será voltada ao navegador. Reusar o motor e os adaptadores não obriga expor menus técnicos ao jogador.

Clarificação do usuário: o redesenho é do **menu Recomp/F10 dentro do BLACK**, visível também em tela cheia. A página externa apenas inicia/carrega o jogo. Não conectar automaticamente a uma partida. O primeiro protótipo de página de entrada foi substituído por uma proposta de menu interno sobre a cena.

Conquista, Zombies, progressão permanente, loja de skins e 40 jogadores ficam fora desta primeira entrega. Call of Duty, CS e CrossFire orientam legibilidade, resposta das armas, ritmo e convivência; não são uma lista de sistemas a copiar.

Escopo acrescentado pelo usuário: [APIs, identidade sem cadastro, painel e webhooks](API-IDENTIDADE-SEGURANCA-0.6.md), com segurança como pré-requisito. Registro técnico anônimo é diferente de exigir conta/email ao jogador. Essa camada é separada do tick do jogo e não adia os bugs P0.

## Pendências herdadas

- Relato AK/pistola: depois de minutos, respawn ou troca rápida, a AK para de causar dano enquanto a pistola funciona. Investigar arma concedida/equipada, vida/epoch, sequência e cadência antes de alterar hitboxes ou tolerâncias. A 0.5.4 não demonstra corrigir essa causa.
- Cache: `web/remote-disc.mjs` usa URL/ETag/tamanho como identidade; falha na gravação desativa também a leitura de blocos existentes.
- O outro worktree `BLACK-Coop-seamless` contém alterações sem commit em cache, página, empacotamento e um teste novo. Preservar e revisar por alteração; não foram copiadas nesta etapa.
- A migração herdada do cache exige revisão: outras pastas `black-disc-*` podem pertencer a outra ISO/candidata em uso; falha ao mover blocos não pode terminar em exclusão da origem. ETag + tamanho não são identidade universal de conteúdo entre servidores.
- README e arquitetura ainda privilegiam etapas anteriores/desktop. Atualizar a descrição do produto depois do inventário, preservando a documentação técnica de build que ainda for necessária.

## Matriz de reaproveitamento

| Elemento | Evidência atual | Reaproveitamento | Fronteira necessária |
| --- | --- | --- | --- |
| Arma do parceiro | TDM: `mp_puppet.cpp::Body::BindRemoteGun`; co-op: `coop_npcs.cpp::MakeBody` recebe arma fixa. | Resolução de modelo e anexo visual comuns. | Inventário/pickups de campanha e arsenal competitivo continuam separados. |
| Equipamento em rede | TDM tem IDs de catálogo; `coop.cpp::State` não inclui arma equipada, embora os disparos tenham tipo. | Replicar equipamento persistente no co-op, mesmo sem disparar. | Atualizar compatibilidade do protocolo co-op (atualmente 18); não enviar ponteiros nem usar só o último tiro. |
| Recursos de armas | `mp_weapon.cpp` usa bancos privados, evitando corrupção da primeira pessoa. | Serviço de catálogo/modelos com ciclo de vida explícito. | Não publicar bancos remotos no catálogo global; habilitação atual é de PvP/dedicado. |
| Locomoção/pose | TDM tem retarget/blend direcional; co-op dirige ator nativo da campanha. | Compartilhar dados neutros de velocidade/direção/postura e comparar transições. | Preservar corpos e animações corretas do co-op; não trocar todo o sistema pelo puppet TDM. |
| Tiro/recarga/troca | Ambos têm integração própria de eventos e FX. | Convenções de apresentação, equipamento e alinhamento ao cano. | Animação não autoriza dano nem altera munição; evento repetido não repete efeito. |
| Morte/retorno | TDM: câmera/respawn; co-op: down/espectador/revive/checkpoint. | Hierarquia visual, identidade e limpeza de estado. | Não levar respawn competitivo à campanha. Ragdoll TDM ainda requer pesquisa. |
| Aliados/HUD | Co-op tem nome/distância/DOWN; TDM tem times, placar e killfeed. | Tipografia, escala, posição e prioridade de mensagens. | Não revelar inimigos atrás de paredes; definir visibilidade por modo. |
| Áudio | TDM tem vozes/locutor/efeitos/passos; co-op mantém diálogos e tiros remotos. | Volumes, prioridades e eventual adaptação de passos. | Evitar áudio duplicado; locutor TDM não invade diálogos da campanha. |
| Comunicação/sala | TDM tem chat geral/time; co-op tem código/roster/apelidos. | Apelido comum, convenções de convite e status; avaliar chat de sala. | Escopos e transportes distintos; chat global não é requisito para amigos. |
| Preferências/input | Página web, F10/ImGui, toque, saves e configurações existentes. | Navegação acessível e preferências comuns. | Um dono de input por vez; abrir menu não envia tiro/pulo ao jogo. |

### Primeiro caso: arma correta no co-op

O relato “só tem SPAS-12” é uma observação do jogador, não uma identificação técnica confirmada. O código confirma arma fixa e ausência de equipamento no snapshot. O caminho de tiros já trata vários tipos; isso não prova uma limitação de arsenal da campanha.

1. Definir equipamento neutro: ID conhecido, estado sem arma e contexto da vida/carga do participante.
2. Capturar e replicar a arma atual; validar IDs e negociação de protocolo.
3. Extrair resolução de modelo/banco do TDM, mantendo o ator e a transformação de mão nativos do co-op.
4. Atualizar em repouso, troca e pickup; limpar em unload/desconexão; revalidar após revive/checkpoint/fase. Modelo indisponível não conserva arma antiga errada e deve permitir nova tentativa depois do carregamento.
5. Verificar separadamente modelo, animação, áudio e efeito: ver uma AK não comprova tiro/dano sincronizado.

Aceitação: host e convidado observam pistola/AK/shotgun e demais armas disponíveis; troca sem atirar e troca rápida; pickup/descarte; recursos atrasados; revive/checkpoint/fase; duas sessões sucessivas. Primeira pessoa mantém texturas e NPCs mantêm recursos/animações.

## Interface própria do mod

Fluxo: **escolher modo → entrar/criar → preparar jogo → jogar → resultado/continuar**.

| Tela | TDM | Campanha co-op |
| --- | --- | --- |
| Início | Escolha de modo e apelido compartilhado. | Mesmo apelido, acesso direto à sala. |
| Entrada | Servidor, mapa, vagas, estado/compatibilidade e Entrar. Endereço manual em Avançado. | Criar ou entrar por código; código copiável, participantes, host e sincronização. |
| Preparação | Arsenal, time e contagem reais da partida. | Missão/dificuldade do host e estado de carregamento quando disponível. Não inventar botão Pronto sem contrato. |
| Em jogo | Placar/tempo compactos, killfeed limitado, arma/munição, proteção e confirmação de acerto. | Objetivo, aliados/down, revive real e espera por parceiro/checkpoint. |
| Menu | Continuar, áudio/vídeo/controles, sair da partida. | Continuar, sala/convite, configurações, saves e sair da sala. |
| Encerramento | Resultado e próximo mapa/voto, respeitando ciclo do servidor. | Missão/checkpoint/equipe com ações já suportadas pelo jogo. |

Direção visual: identidade BLACK, superfícies escuras/latão, contraste, poucas mensagens simultâneas e uma ação principal por contexto. O menu aparece sobre a cena, com sessão, TDM, campanha co-op, vídeo, áudio, controles e jogador. A proposta navegável no chat usa dados ilustrativos; não representa servidores ou jogadores de produção. Lista consolidada: [Elementos da 0.6](ELEMENTOS-0.6.md).

### Integração, acessibilidade e input

- Redesenhar o menu interno usando a camada ImGui já compilada no runtime (`src/common/menu.cpp`, painéis TDM/co-op e integração `src/web/native_ui.cpp`), preservando a entrada F10. O HTML da proposta é somente uma forma de avaliar o desenho, não a arquitetura final nem um novo launcher.
- Separar visual de comandos e renderização de thread do jogo: menu recebe snapshots de sessão e solicita ações validadas ao runtime. A ponte do navegador continua atendendo captura de mouse, teclado virtual, tela cheia e preferências.
- Comandos co-op precisam chegar à thread correta; a UI não acessa estado mutável de gameplay sem o contrato/sincronização existente. Painel administrativo remoto é uma superfície separada, autenticada, e não uma aba administrativa aberta a todos os jogadores.
- Migrar uma superfície por vez e retirar o caminho antigo quando houver equivalência. Evitar menus simultâneos com estados diferentes.
- HUD com orçamento explícito; não serializar esqueletos nem telemetria de combate a cada frame só para menus.
- Esc/F10/botão de toque acessam o fluxo do mod. Campo de texto/chat/modal consome input; fechar não gera tiro ou pulo. Perda de foco libera teclas presas.
- Menu online não promete pausar servidor/parceiros. Tela cheia, áudio e captura respeitam gestos do navegador.
- Português/inglês nos textos do mod, foco visível, escala, toque e redução de movimento. Mostrar apenas opções suportadas; diagnóstico fica recolhido.
- Etapas reais de carregamento: preparar, ler disco, conectar, carregar mapa/sincronizar. Sem porcentagem inventada da ISO transmitida sob demanda.

## Elementos sutis para amigos

Adição solicitada durante o protótipo: regeneração de vida opcional do TDM. `health_regeneration = false` por padrão no servidor; `healthregen on/off` aplica ao vivo, `reload` aplica o TOML. Cura autoritativa após 5 s sem dano, 10 HP/s até 100; dano de qualquer arma/coronhada/granada interrompe a espera, incluindo granada própria. Não cura mortos, spawn pendente, loadout não confirmado, preparação ou campanha co-op. Pausas longas não acumulam cura instantânea. Implementação local com testes de lógica; ainda sem homologação de partida ou novo HUD integrado. Detalhes de operação em [Servidor](../server/README.md).

| Prioridade proposta | Elemento | Limite |
| --- | --- | --- |
| P1 | Código/convite acessível e host identificado. | Reusar relé; futuro link preenche sala, sem capturar mouse ou entrar automaticamente. |
| P1 | Aliado caído e progresso de revive. | Co-op; distinguir checkpoint de revive ativo e usar estado real do motor. |
| P1 | Proteção de nascimento e fim da proteção legíveis. | TDM; manter autoridade e cancelamento ao atacar. |
| P1 | Entrada/saída de amigo e resultado claros. | Sessão, deduplicação, mensagens curtas e redução de avisos. |
| P2 | Marcação contextual/“reagrupar”. | Aliados, expiração e limite de frequência; exige contrato de rede; sem detecção automática de inimigo. |
| P2 | Equipes equilibradas e revanche acessível. | Respeitar partida em curso, permissões, desequilíbrio e voto existente. |
| P2 | Resumo da sessão. | Dados já existentes; sem ranking permanente, conta ou economia. |

## Limpeza comprovada

Classificar cada candidato como ativo, compartilhado, histórico, gerado ou incerto. Verificar CMake, build web, release, testes e referências antes de remover.

- `legacy/campaign` e `src/net/coop_*` ainda atendem partes ativas do TDM. Não apagar pelo nome.
- `seamless` é o co-op atual: preservar licença e atribuição MIT do upstream.
- `docs/archive` é histórico/evidência; não é lixo. Corrigir índices antes de reduzir.
- Probes não pertencem ao fluxo do jogador, mas podem ser essenciais para bugs pendentes.
- Verificar quais artefatos são versionados. Não apagar saves, ISOs ou evidências locais do usuário.
- Limpeza em mudanças pequenas, separadas das alterações de comportamento, com justificativa por arquivo.

Nenhum arquivo de runtime foi removido nesta etapa de mapeamento.

## Entregas e aceitação

| Incremento | Entrega | Evidência necessária |
| --- | --- | --- |
| R0 — atual | Base 0.5.3, mapa e proposta de UI; auditoria TDM adicional. | Separar existente/proposto e preservar alterações externas. |
| R1 | Cache/entrada e reprodução da falha de dano. | Cache cheio ainda lê blocos; retry preserva saves; AK/pistola/respawn/troca sob atraso medido. |
| R2 | Ciclo de modo e serviços mínimos extraídos. | Entrar/sair limpa recursos, filas e input; modo inativo não modifica outro. |
| R3 | Arma correta no co-op e apresentação TDM. | Matriz de equipamento; repouso/corrida/strafe/agachado/pulo/recarga/morte sob FPS/jitter distintos. |
| R4 | Menu interno F10 redesenhado e integrado gradualmente. | Mouse/teclado/toque, tradução, texto, fullscreen, erro/retry, host saindo e incompatibilidade; sem caminhos sem saída. |
| R5 | Feedback por modo, limpeza e candidata. | TDM nos dois mapas/rotação/respawns; co-op revive/checkpoint/fase; TDM → co-op → TDM, usando reinício limpo se necessário. |

Testes de contratos não homologam aparência, áudio ou partidas. Registrar build/fonte/ambiente e resultados reais; relatórios da 0.5 não homologam a 0.6.

## Fontes locais

- [Auditoria independente do TDM](tdm/AUDITORIA-0.6-TDM.md): sistemas existentes, prioridades P0/P1/P2 e oportunidades inspiradas em shooters tradicionais.
- `src/game/seamless/coop.cpp`, `coop_npcs.cpp`, `coop_shots.cpp`, `coop_panel.cpp`, `coop_life.cpp`.
- `src/game/mp/player/mp_puppet.cpp`, `mp_puppet_anim.h`, `mp_puppet_presentation.h`.
- `src/game/mp/combat/mp_weapon.h/.cpp`, `src/game/mp/match/mp_match.cpp`, `src/game/mp/modes/mp_game_mode.h`.
- `src/common/menu.cpp`, `src/web/browser_multiplayer.cpp`, `web/multiplayer.mjs`, `web/coop-relay.mjs`, `web/index.html`, `web/remote-disc.mjs`.
- Sessão local Claude `6c5c14ce-6e50-44d1-a529-8069a46078a3`: AK/pistola, candidata rejeitada e cache posterior.
