# Elementos da 0.6 — proposta de escopo

Lista solicitada em 22/11/2026. O protótipo do menu interno é uma proposta visual interativa, com cena e sessões ilustrativas; não é captura do jogo nem funcionalidade integrada. O planejamento completo está em [Refinamento 0.6](REFINAMENTO-0.6.md).

O estilo cobre **também a gameplay**: tipografia, cores semânticas, espaçamento, formas, foco, transições e prioridade de mensagens comuns ao menu, HUD, arsenal, placar, killfeed, revive e resultado. TDM e co-op mantêm regras/conteúdo próprios; o centro da tela é reservado à mira e à interação imediata. Distinguir times/alertas por texto e forma, não apenas cor. Nenhuma tela nova deve voltar à aparência técnica genérica do Recomp.

Idioma aprovado: inglês como base dos textos do mod e fallback. Detectar os idiomas do navegador na ordem de preferência; oferecer português brasileiro e inglês inicialmente. Escolha manual salva tem prioridade. A ponte página → worker → menu interno foi adicionada com catálogo inicial; completar a cobertura dos textos durante a implementação das telas. Não alterar idioma dos assets/falas da campanha nem traduzir nomes de jogadores ou mensagens de chat. O protótipo anterior em português registra o desenho, não o idioma padrão final.

## Refinar o que já existe

| Elemento | Mudança | Modos |
| --- | --- | --- |
| Menu Recomp/F10 | Identidade BLACK, hierarquia e navegação próprias; continuar/sair, sessão e configurações no mesmo lugar. Página externa só carrega o jogo. | Ambos/solo |
| Servidores e salas | TDM com servidor/mapa/vagas/compatibilidade; co-op com host, código, participantes e sincronização. Não conectar automaticamente. | Separados por modo |
| Arsenal TDM | Organizar as 11 armas reais, melhorar seleção/confirmada/equipada, disponibilidade e mensagens. Abrir o menu não reabre a janela de equipamento. | TDM |
| HUD/placar/killfeed | Escala, posições estáveis, prioridade de avisos, tradução, acerto confirmado e resultado/próximo mapa. | Componentes comuns, conteúdo por modo |
| Animações TDM | Transições idle/andar/correr/strafe/agachar/pular/pousar, torso/mira, recarga/troca/morte; arma firme na mão. Preservar animações já aprovadas. | TDM |
| Efeitos e som | Cano correto, sem FX duplicado; posição dos sons, volumes/prioridade para combate e diálogos. | Ambos |
| Morte e retorno | TDM: atacante/arma/respawn/proteção; co-op: down/revive/espectador/checkpoint. Não misturar os ciclos. | Separados por modo |
| Equipes e spawns | Balancear por ocupação, ajustar pontos com observação real e levantar o contorno do Cemetery. | TDM |
| Configurações/input | Vídeo/áudio/controles com opções suportadas no browser, teclas remapeadas, foco/toque, captura do mouse e redução de movimento. | Ambos |
| Carregamento/reconexão | Etapas verdadeiras, erro/retry, preservação de saves/cache e limpeza de sessão. | Ambos |
| Estrutura do projeto | Extrair serviços compartilhados e retirar código/arquivos comprovadamente sem uso. Não remover prefixos históricos ou evidências por aparência. | Infraestrutura |

## Acrescentar ou adaptar

| Elemento | Entrega proposta | Dependência |
| --- | --- | --- |
| Regeneração de vida opcional | Código local adicionado: `health_regeneration` no TOML e `healthregen on/off` no console; padrão desligado. Após 5 s sem dano, recupera 10 HP/s até 100, somente no TDM e sob autoridade do servidor. | Testes de lógica aprovados; playtest com dois clientes pendente. Novo menu/HUD ainda não integrado. |
| Arma correta do parceiro no co-op | Replicar arma equipada mesmo sem disparo e atualizar modelo na mão; reaproveitar catálogo/bancos privados do TDM, preservando ator/animação nativos. | Protocolo/equipamento e ciclo dos recursos |
| Feedback de cooperação | Progresso real de revive, estados de espera e destaque discreto do aliado caído; nome/objetivo legíveis. | Dados autoritativos/snapshots |
| Convite acessível | Código e participantes no menu; avaliar link para a mesma sala/servidor sem entrada automática. | Privacidade, validação e vínculo de sessão |
| Sinais rápidos entre amigos | Reagrupar/apoio, escopo de aliados e limite de frequência. Segunda prioridade, após estabilidade. | Contrato de rede e expiração |
| Perfil sem cadastro visível | Apelido comum, identificador persistente e sessão autenticada; hash público não é senha. | Supabase/Auth, RLS e revisão de recuperação |
| APIs/painel remoto | Configuração tipada, permissões por servidor, MFA de admin, revisão/ack e auditoria. Não fica exposto no menu de qualquer jogador. | Gate de segurança |
| Eventos/webhooks | Integração Discord já recuperada para a branch; evoluir de logs para eventos autenticados/outbox. | Sem segredo no cliente; controle de divulgação de sala |

## Bugs antes de ampliar conteúdo

1. Falha de dano AK/pistola após minutos, respawn ou troca: reproduzir e correlacionar rejeições; hipótese de pose/equipamento defasado ainda não é causa confirmada.
2. Cache cheio/identidade da ISO e loop ao entrar: continuar lendo cache existente quando a escrita falha; migração sem apagar dados utilizáveis.
3. Interferência entre modos: câmera, input, movimento, arma, áudio, hooks e limpeza de recursos.
4. Regressões de texturas, FX/animações, fases/rotação e repetidos respawns: manter na matriz de aceitação.

Conquista, Zombies, 40 jogadores, loja/progressão competitiva e killcam completa não estão prometidos para a primeira entrega. Ragdoll TDM é experimental; não é uma função pronta a simplesmente habilitar.

## Comportamento do protótipo interno

- Começa com F10 aberto sobre uma cena esquemática de TDM. Isso não representa autenticação ou conexão real.
- Continuar fecha o menu e revela a disposição do HUD; F10/botão reabre.
- Sessão, TDM, co-op, vídeo, áudio, controles e jogador são navegáveis.
- Criar a sala de exemplo durante uma sessão TDM exige confirmar a troca da sessão na prévia. O ciclo de saída/entrada real continua sendo trabalho de implementação.
- Ajustes, nomes, código e números são locais/ilustrativos. Não alteram preferências do jogo, servidor ou Supabase.
- O exemplo mostra regeneração ligada para apresentar a regra. No servidor, o padrão real é desligado e o jogador não tem um interruptor pessoal para ativá-la. Os botões de alternância da prévia não fazem parte do HUD final.
- Sem painel administrativo disfarçado como opção comum do jogador; sem prometer que abrir F10 pausa uma partida online.
