[Voltar ao índice](README.md)

# Jogadores, IA, combate e representação do parceiro

Este documento descreve uma proposta de mod para uma única campanha autoritativa no host. Não registra uma funcionalidade já implementada. A leitura de referência foi feita na cópia principal do projeto, em 20 de outubro de 2026; os símbolos abaixo devem ser reconferidos na revisão usada pela implementação.

## 1. Evidência existente e limite da proposta

**Confirmado na leitura do código:**

- Em `src/game/multiplayer.cpp`, `Player()` lê o mundo com `R32(layout::kWorld)` e retorna `world + kWorldPlayer`. `src/game/layout.h` define `kWorldPlayer = 0x30`. Portanto, nesse acesso o protagonista começa em uma região embutida em `world+0x30`; não se trata de carregar um ponteiro em `[world+0x30]`.
- O código de multiplayer lê olho em `player+0x100`, direção em `+0xF0` e a referência da arma em `+0x29C`. `Update()` publica `PlayerStateData`, incluindo posição, orientação e flags, aproximadamente a 30 Hz. Isso é publicação de estado local, não demonstração de um segundo controlador autoritativo no host.
- `UpdateEnemyPuppet()` escolhe um ator vivo já inicializado pelo motor e sobrescreve sua transformação. O caminho é evitado quando o adaptador de coop está habilitado. Reutilizar um inimigo da missão como parceiro retiraria ou alteraria conteúdo da campanha.
- `Draw3DPlayerModel()` desenha atualmente efeitos de disparo via ImGui; o nome da função não comprova que ela crie um novo modelo animado de parceiro.
- `src/game/coop_world.cpp` intercepta `sub_001DF830` para publicar dano nativo do host e bloquear o dano independente do convidado, permitindo a reaplicação autorizada. O hook de `0x001E74B0` (o handler de impacto do ator) fecha o outro lado: no convidado, quando o atirador é o jogador local, ele **não** aplica o dano — monta um `HitIntent` e devolve, e o host resolve o tiro. `World::FindLiveActor()` ignora o par de identidade nativo `{0, 0}`, reservado nesse caminho ao jogador local. Ainda falta identidade explícita de participantes que não dependa desse par.
- O hook de `sub_001F08D0` chama `World::BeforeActorTick()` **antes** do tick original e `World::AfterActorTick()` depois. A ordem existe para evitar que a simulação nativa sobrescreva a pose recebida; a chamada da frente é onde o host drena a intenção de input do convidado, uma vez por frame, e é onde a mesma intenção vira a pose que o host possui.

**Proposta:** manter uma tabela de participantes no host e integrar um segundo corpo lógico aos serviços originais necessários. O convidado envia comandos, recebe o resultado e renderiza sua câmera local. Criar um segundo personagem, substituir consultas ao protagonista e validar movimentos são trabalho novo.

**Investigação pendente:** descobrir as funções completas de construção e destruição de um participante, os leitores do protagonista global e os serviços de colisão, percepção e dano que podem ser reutilizados. Não há nesta proposta uma API nativa de `CreateSecondPlayer()` ou uma lista de callbacks descoberta e pronta.

### Controlador do protagonista: associação confirmada, duplicação não

Na captura runtime de duas instâncias (`/tmp/black-coop-capture3/host/logs/black_004.log` e `/tmp/black-coop-capture3/guest/logs/black_003.log`), o hook de `MouseLook` registrou `controller=world+0x520`, `player=world+0x30` e `matches=1` em cada processo. No exemplo da captura: `world=0x816AF180`, `controller=0x816AF6A0` e `player=embedded=0x816AF1B0`. Os endereços iguais entre esses processos não são identidade compartilhada; a evidência é a relação interna a cada instância.

O código x86 recompilado corrobora o layout: `sub_00014490` inicializa o subobjeto em `world+0x520` com a tabela virtual que contém `sub_001EC450`; esse método lê `[this+0x8C]` e chama `sub_001BD3F0`, que usa o bloco apontado e atualiza os ângulos em `+0x18/+0x1C`. Assim, o controlador observado pertence à estrutura única do mundo e aponta para o protagonista embutido. Isso confirma o vínculo em execução, mas não revela uma API para duplicar, reatribuir ou dar ciclo de vida independente ao controlador.

`sub_001BD800` copia `player+0x508/+0x50C` para os ângulos do controlador e limpa `+0xA0/+0xA4`, mas ainda não foi localizado seu chamador. O spawn em `sub_001DF340` grava `[controller+0x8C]=actor` no caminho de ator/NPC; esse padrão não comprova um construtor de jogador. Não alimentar o controlador do mundo com input remoto: isso competiria com o input do anfitrião e alteraria a câmera/personagem local.

**Consequência para a implementação:** o tick do host já consome `RemotePlayerRecord`, e essa é a entrada da pose que o host possui: o parceiro é cinemático, não é um ator do motor, não colide, o gerenciador de atores não sabe dele e o script do level não o vê. A calibração que faltava está feita e cada constante diz de onde vem (`src/game/coop_world_pure.h`): o limite do pitch (±70°) e o embrulho do yaw (±180°) são do motor; os graus de um count do mouse (0,05°) são da recompilação, e o zoom da mira do parceiro é desconhecido do host, então a pose usa a escala um; a velocidade do stick cheio (6,24 unidades/s) é **provisória**, porque o código que transforma o pad na velocidade do protagonista não foi encontrado na imagem recompilada. A polaridade de um pad físico continua sem confirmação, e o host segue o caminho do teclado. O corpo do parceiro já segue a pose — a que o host possui no host, a que o host publicou no convidado — e não há volta ao relato do cliente. O que ainda não existe é um ator real que obedeça à pose: a pose move o corpo de apresentação, não um jogador do motor, e `world+0x30` e o controlador local continuam intocados.

## 1.1 Evidência de input co-op no runtime (21/10/2026)

Os logs das duas instâncias confirmaram o percurso da intenção até o tick do host: captura de movimento/mira/botões no convidado, transmissão UDP, identidade atribuída pelo endpoint registrado, drenagem da fila e registro em `RemotePlayerRecord`. Na captura de jogo `/tmp/black-coop-capture4`, o convidado enviou e recebeu ACK das sequências 1, 31, 61, 121 e 181; cada confirmação traz o frame em que o host drenou a intenção. Essa captura é da linha de input, antes da fusão das duas linhas de trabalho; depois da fusão o mesmo caminho está coberto pelos testes standalone de protocolo e de sessão, que passam. O host considera o envio bem-sucedido quando `sendto()` aceita o datagrama; por UDP, isso não prova por si só que o peer recebeu.

O caminho no código fundido é este:

- o convidado captura o `Pad` já combinado e o delta do mouse já consumido, e monta um `PlayerInput` (epoch, sessão, sequência monotônica, tick do cliente, eixos, botões segurados e botões pressionados) a cada ~33 ms;
- o host recebe a amostra por UDP, confere a epoch e a sessão da sala e a monotonia da sequência, e a guarda numa fila de no máximo 64 amostras; se a fila enche, a mais antiga é jogada fora e os deltas de mira dela são somados com limite, enquanto as bordas de botão pressionado são repassadas para a frente;
- no tick do mundo (`World::BeforeActorTick`, uma vez por frame por CAS) o host drena a fila, escreve um `RemotePlayerRecord` (id do jogador, epoch, frame do host e a última intenção aceita) e responde `InputAccepted(session_id, epoch, accepted_input_seq, host_frame)`;
- a mesma intenção vira a pose que o host possui: o delta do mouse é aplicado uma vez, quando a intenção chega, e o stick é integrado a cada frame, enquanto o convidado o segura; a pose sai em `PlayerPose` (`MsgType::CoopPose = 17`), uma mensagem dedicada e versionada;
- o host publica as **duas** poses: a dele (`player=0`, lida do jogador do motor, com a velocidade medida da posição, a cada frame da missão) e a do convidado (`player=1`, a integração acima, quando muda e pelo menos a cada 15 frames); a mensagem diz de quem é a pose, e o corpo do parceiro segue a que é dele — no host, a local; no convidado, a publicada. Não há volta ao relato do cliente;
- sem amostra por 60 frames, o registro é limpo: `has_recent_input` mede atividade recente, não presença do participante.

Os eixos `move_x/move_y` são valores crus do controle. O caminho do teclado define direita e frente como positivos, mas o código de polling não confirma a polaridade de um controle físico, e é por isso que o host segue o caminho do teclado. `look_x/look_y` são deltas do mouse já sensibilidade/inversão aplicadas, codificados em ponto fixo. O motor multiplica esses deltas pelo zoom da mira ao virar ângulo, e o host não conhece o zoom do parceiro: a pose infere o ângulo do delta com a escala da recompilação (0,05° por count) e com a escala um no lugar do zoom, que é uma aproximação conhecida e não uma equivalência com o motor. O limite e a normalização do vetor existem: o stick é normalizado, para que a diagonal não ganhe velocidade extra, e a magnitude é limitada a um. Cada constante da calibração diz de onde vem, em `src/game/coop_world_pure.h`.

Essa confirmação significa somente “input drenado e registrado no tick lógico do host”. Ela não confirma movimento, colisão, tiro, dano ou execução de objetivo por um segundo pawn. O `RemotePlayerRecord` é um registro lógico: não move o jogador e não altera ator algum do motor — mas ele deixou de ser um registro sem uso: a camada de mundo o consome e integra a intenção em uma pose que o host possui, e o corpo do parceiro segue essa pose. O teste das duas janelas também mostrou que as instâncias ainda podem divergir visualmente; o ACK não as transforma em um único mundo autoritativo.

**Próxima etapa recomendada:** fechar e manter o marco de ACK como “comando drenado e registrado no tick do host”, sem alegar movimento executado. A pose autoritativa e o estado de jogador host→convidado dedicado e versionado já existem: o host integra a intenção drenada em uma pose que ele possui e a publica em `PlayerPose` (`MsgType::CoopPose = 17`), sem reutilizar o fluxo genérico de `PlayerStateData`, que aceita posição do cliente. O host avança a pose uma vez por frame, com limites e sem tocar em `world+0x30`; a colisão fica explicitamente fora da prova até existir uma API nativa verificada. O `Body` continua sendo apenas apresentação, mas ele já não segue o `PlayerStateData`: ele segue a pose que o host possui (no host) ou a que o host publicou (no convidado), sem volta ao relato do cliente, e o log do corpo diz qual delas (`pose=host` ou `pose=net`). Nenhum dos dois caminhos prova um segundo jogador funcional no mundo autoritativo: o corpo não tem corpo de física, não colide, a identidade 0/0 o esconde do script do level, o controlador da IA não guarda ponteiro para ele, e nenhum ator de verdade obedece à pose. O comportamento atual ainda executa uma campanha nativa por processo e não implementa um único mundo autoritativo.

## 1.2 O que a fusão trouxe: o tiro do host, a saída e o corpo nos dois lados

O experimento opt-in de proxy visual no host (`BLACK_COOP_HOST_SPAWN_PROXY=1`) foi **removido**. O corpo real do parceiro no host o substitui, e o encerramento do proxy já tinha derrubado o processo (`SIGSEGV` no caminho nativo de release). Não existe mais código dele.

O que ficou no lugar, e o que cada parte prova:

**O tiro é do host.** O convidado não aplica mais o dano do próprio tiro. O hook de `0x001E74B0` no convidado intercepta o impacto quando o atirador é o jogador local e devolve sem mexer na vida do alvo; o que ele manda é um `HitIntent` (identidade do alvo, tipo, dano pedido, ponto de impacto, direção, origem, arma). No host, `World::ProcessGuestHits` roda na thread do motor e valida antes de agir: epoch e tipo do dano, geometria finita, um alvo vivo com a mesma identidade, geração e tipo, a origem perto do convidado (5 m), o alvo perto do ponto de impacto (4 m), a direção alinhada com a origem (cosseno ≥ 0,9), o raycast nativo (`0x001DAFF0`, máscara 3) sem geometria no caminho, o trace nativo com a máscara de jogador/NPC (7) acertando o mesmo ator, o índice da arma dentro do catálogo nativo (`0x002D12D0`), a definição da arma presente e coerente, e o alcance dentro do máximo da arma. Onze motivos de rejeição distintos são registrados. Depois o host calcula o dano com o falloff nativo (`base × (mínimo + (1 − mínimo) × (1 − alcance/máximo))`) e chama a rotina de impacto `0x001E74B0`, de modo que armadura, zona de impacto e morte rodam no host. O resultado é publicado como evento de dano e o convidado o reproduz pelo caminho nativo, com a vida antes e depois do acerto. **Limite:** o caminho está implementado e tem teste de protocolo, mas nenhuma captura de duas instâncias mostra o convidado acertando um inimigo do host e a morte atravessando.

**A saída da missão é uma barreira.** A rotina nativa `0x001BA430` é interceptada e retida enquanto a partida está em curso; cada jogador precisa pedir a sua própria saída, e o host só publica `MissionEnded` quando os dois pedidos chegaram. Cada processo então reproduz a sua própria chamada nativa retida. Ver [mundo e missão](MUNDO-E-MISSAO.md).

**O corpo do parceiro existe nos dois lados.** O mesmo `Body::Create()` roda no host e no convidado: o ator vem do pool do manager, entra na lista de vivos e a identidade fica 0/0, então o script do level nunca pega o handle dele e o matcher de objetivos nunca o casa. O corpo é apresentação: ele segue a pose do parceiro, anima pelo registro de estado (`actor+0x32C`) e é posicionado pelas chamadas do motor. Como ele é um ator de verdade na lista de vivos, o broadphase tem o collider dele, e os callbacks de raycast não honram `actor+0x3AF`: o hook de `0x001CDDE0` exclui **apenas** o collider do corpo (o dono está em `collider+0x34`) antes de o callback ler o modelo, e os atores de campanha mantêm o comportamento completo do motor. **Observado:** numa execução de duas instâncias, os dois lados criam o corpo — o mesmo ator, o mesmo anim set e a mesma unidade, com `mode=host` e `mode=client` — e o clip do corpo troca dezenas de vezes nos dois. **A vida é do mod:** a saúde do ator fica presa em cem, para que o motor
nunca mate o corpo e a rotina da morte — que mexeria nas flags da missão —
nunca rode. Quando a vida acaba, a missão diz que o co-op se perdeu
(`Mission::Fail`), o convidado é avisado, e a rodada acaba dos dois lados.

**Limite:** o corpo é apresentação, e agora segue a pose que o host confirmou — a que o host possui para o convidado, no host; a que o host publicou para o host, no convidado — em vez do `PlayerStateData` genérico; não há volta ao relato do cliente. No mundo do **host** ele deixou de ser fantasma: tem corpo de física (uma cápsula no ator, que não é um objeto de RenderWare e não precisa de modelo), a colisão é resolvida pelo mod com o raycast estático do motor, e ele tem um lugar na tabela da IA com o time do protagonista, para que os soldados o tratem como tratam o jogador. A identidade continua 0/0, o que mantém o script do level e o matcher dos objetivos longe dele. O que falta: os soldados de Veblensk **nunca têm alvo** — nem o protagonista, nem o parceiro — em noventa segundos, então a oferta do parceiro como alvo **não tem evidência** neste level; e a velocidade do parceiro continua provisória.

**Medido, numa execução de duas instâncias:** o host publicou `pose player=0 frame=300 pos=-4.228,-0.333,52.602` e o corpo do convidado estava em `body what=alive ... pose=net pos=-4.228,-0.333,52.602` — o mesmo lugar, até o dígito. O portão (`tests/coop/assert_coop_log.py`) compara as duas linhas: a pose publicada do host mais próxima em frame, com a tolerância de 30 frames, e uma distância maior que 3 unidades reprova a rodada. A regra tem os seus casos em `tests/coop/test_assert_coop_log.py`. Os números batem porque o host estava parado e o corpo do convidado é o jogador do host; o que fica medido é que o corpo do convidado segue a pose que o host publicou, e não um relato do cliente.

A sonda de spawn (`BLACK_COOP_TRACE_SPAWN`) continua sendo de leitura. A ordem de alocação foi ajustada: os blocos persistentes de animação/controller são obtidos antes de retirar um ator do pool e reutilizados em tentativas posteriores, evitando deixar um ator na lista viva quando essas alocações falham. A animação do motor e o retorno do ator no encerramento continuam dependentes da validação em runtime.

## 2. Identidade própria e adaptação do protagonista

A camada de mod deve associar `(start_epoch, player_id, spawn_generation)` a um participante. O registro proposto contém estado de movimento, vida, equipamento, estado de conexão e referências locais ao corpo lógico e à representação visual. Os nomes são conceitos de desenho, não tipos já encontrados no jogo.

Separar a identidade do endereço evita que um slot reciclado receba comando de uma vida anterior. Ponteiros do guest e do host são referências internas; nunca são identidades de rede.

Não substituir globalmente `world+0x30` pelo jogador que estiver sendo processado. Câmera, arma em primeira pessoa, HUD, percepção e gatilhos podem consultar essa região com expectativas diferentes. Trocar a base durante chamadas encadeadas pode misturar os dois personagens e falhar em reentrância.

A investigação deve classificar cada consulta conhecida:

| Consulta original | Adaptação proposta |
|---|---|
| Câmera e arma em primeira pessoa | Usar o participante local daquela instância |
| Origem de tiro ou interação | Receber o participante autor do comando |
| Alvo de inimigo | Avaliar os participantes elegíveis no host |
| Gatilho espacial | Avaliar um ou ambos conforme a regra explícita |
| Checkpoint ou fim da fase | Avaliar a regra de grupo |
| HUD | Exibir o local e o estado confirmado do parceiro |

O inventário de leitores precisa ser confirmado no recomp e em execução. Uma busca pelo literal `0x30` isolado não distingue o protagonista de outros campos.

## 3. Corpo lógico e corpo visual

**Corpo lógico no host:** posição dos pés, cápsula ou volume equivalente, postura, vida, equipe, origem de mira, equipamento e ligação com o participante. Ele deve existir para colisão, percepção, raycast e interações. Registrar um participante apenas na tabela de rede não o insere automaticamente nesses sistemas do motor.

**Corpo visual em cada máquina:** sprite ou modelo, interpolado a partir do estado confirmado, com animação e efeitos. O desenho não decide vida, dano ou objetivos. A posição do olho transmitida hoje não deve ser tratada como posição dos pés sem conversão de postura explícita; os valores aproximados usados no Deathmatch não são um contrato físico validado para coop.

Um proxy lógico próprio pode ser mais simples que duplicar todo o protagonista. Mas, se a IA ou o raycast só reconhecem classes nativas, será necessário um adaptador nos pontos de consulta ou um ator nativo corretamente construído. Uma cápsula externa sem integração não será atingida pelo motor por mera proximidade visual.

### Sprite billboard como primeira representação

É uma opção válida para provar a mecânica com menor dependência da animação nativa: um quad texturizado ligado à posição do parceiro, com estados parado, andando, agachado, disparando e incapacitado. Variantes direcionais podem mostrar melhor a orientação.

**O código atual não siguió esse caminho.** O corpo do parceiro é um ator nativo, do pool do manager e dentro da lista de vivos, animado pelo motor: o caminho do sprite fica como alternativa para um corpo que não precise de física nem de animação nativa.

O sprite deve passar pelo teste de profundidade e ser ocultado pela geometria. Projetá-lo sobre o HUD via `WorldToScreen()` sem oclusão produz um aliado visível através de paredes. Também é preciso considerar recorte contra o chão, transparência, escala em perspectiva e alinhamento com o volume de colisão. Um billboard plano oferece informação limitada sobre direção, postura e cobertura; isso é uma escolha visual, não uma solução de física.

### Modelo nativo em etapa posterior

Reaproveitar um modelo existente exige entender animação, recursos, controlador e descarte. `.agents/teamwork/coop/BODY.md` registra a pergunta ainda aberta entre animação dirigida pelo plano de IA e seleção direta de clips. `UpdateEnemyPuppet()` conserva componentes originais; não é prova de que copiar campos de pose produza animação correta de um participante novo.

## 4. Movimento autoritativo em duas etapas

**Primeiro experimento:** o convidado envia eixos de movimento, mira e botões, com sequência de comando; o host move um corpo cinemático e devolve sua pose confirmada. **O envio, a integração e o corpo de apresentação existem:** o convidado manda os eixos, o host drena a intenção no tick e responde com a sequência aceita e o frame, a mesma intenção é integrada em uma pose que o host possui e publica em uma mensagem dedicada e versionada (`PlayerPose`, `MsgType::CoopPose = 17`), e o corpo do parceiro segue essa pose nos dois lados. **A metade do ator não existe:** o parceiro é cinemático — não é um ator do motor, não colide, o gerenciador de atores não o conhece e o script do level não o vê — e o corpo que existe é só apresentação: sem corpo de física, com a identidade 0/0 e fora dos raycasts. Começar com uma área pequena e colisão validada permite testar presença e combate sem duplicar o controlador inteiro de primeira pessoa. O movimento do protótipo pode ter latência perceptível e não equivaler ao comportamento original.

Esse estágio só é autoritativo se o host calcula ou valida o deslocamento e as colisões. Receber uma posição arbitrária do convidado e copiá-la não torna o movimento autoritativo. Se usado como degrau temporário, esse modo precisa ser identificado como tal.

**Etapa posterior:** movimento local previsto no convidado, ACK do último comando processado pelo host, correção para o estado confirmado e reaplicação dos comandos pendentes. Isso exige um controlador reexecutável suficientemente compatível nos dois lados. Os controladores originais, seus efeitos colaterais e seu tratamento de tempo precisam ser estudados antes de prometer replay determinístico.

Câmera e mira podem responder localmente; posição física, dano e interação continuam sob decisão do host. Desconexão ou ausência prolongada de comandos deve parar o movimento do proxy, sem manter indefinidamente o último botão pressionado.

## 5. Fazer a IA perceber dois jogadores

A primeira prova útil é um inimigo alternar entre dois alvos válidos, enxergar o remoto, perder sua linha de visão atrás de cobertura e causar dano nele. O corpo visual não basta.

A investigação deve localizar aquisição, retenção e descarte de alvo, equipe, distância, linha de visão, memória e origem dos disparos da IA. O adaptador deve oferecer candidatos host e convidado sem obrigar cada inimigo a escolher sempre o mais próximo. Preservar o comportamento original de cobertura e reação é preferível até que a política de alvos possa ser alterada com evidência.

`.agents/teamwork/coop/LAYOUT.md` identifica a decisão em `sub_001E5EF0`, chamada de `sub_001E5F70`, e alerta que a rotina também participa da liberação via `sub_001DEC20` e `sub_001DA1A0`. Portanto, bloquear toda a função no cliente ou congelar controladores indiscriminadamente não é um atalho seguro: pode impedir reciclagem, deixar cadáveres registrados e congelar animação.

Na arquitetura nova, a IA autoritativa roda no host. No cliente, os trechos necessários para apresentação e ciclo de vida devem ser separados dos efeitos autoritativos gradualmente. Até mapear essa separação, manter um modo de compatibilidade e bloquear efeitos específicos é mais defensável que desligar o sistema inteiro.

## 6. Combate de ambos na mesma campanha

`NotifyLocalShot()` já captura origem e direção no momento do disparo nativo; `CheckLocalPlayerShooting()` publica o disparo. O comando que existe hoje é o `HitIntent`: identidade do alvo (par nativo e geração), tipo do dano, dano pedido, ponto de impacto, direção, origem e o índice da arma. O host valida a origem, a geometria e a arma antes de resolver o disparo; **o que ele ainda não valida é cadência e munição** — o convidado pode pedir mais tiros do que a arma permite, e o pedido é resolvido uma vez por comando, sem contagem de munição.

A referência lida de `player+0x29C` é enviada hoje em `weapon_id`; não deve ser reutilizada como identificador portátil sem um mapeamento. No caminho atual o host usa esse valor como índice do catálogo nativo (`0x002D12D0`) e rejeita índices fora da tabela, o que resolve a arma sem tabela versionada própria. Uma tabela versionada de tipos de arma continua sendo a forma correta de carregar isso entre processos.

Pontos nativos identificados em `LAYOUT.md` para investigação e adaptação, e os que a implementação já usa:

| Símbolo/endereço | Papel registrado | Limite |
|---|---|---|
| `sub_001DAFF0` | Raycast | Resultado estático em `out+0x24`, ator dinâmico em `out+0x30`; é o raycast que o host usa para validar o tiro do convidado |
| `sub_001D89E0` | Resolução de acerto/escala de dano | Não é uma API de tiro remoto pronta; o hook atual só marca a bala do jogador local |
| `0x001E74B0` | Impacto de bala no ator | É a rotina que o host chama para resolver o tiro do convidado: armadura, zona de impacto e morte rodam nela |
| `0x002D12D0` | Catálogo nativo de armas | O host resolve o índice da arma aqui e lê alcance, dano base e mínimo do falloff |
| `0x001CDDE0` | Callback de raycast | O hook exclui o collider do corpo do parceiro, e só ele |
| `sub_001CE790` | Despacho de dano | Monta estrutura e direção usadas pelo dano nativo |
| `sub_001DF830` | Dano do ator | Exige ator/controlador válidos e argumentos corretos |
| `sub_002057D0` | Parte da morte | Não chamar isoladamente para substituir a cadeia de dano |

O quarto argumento do dano nativo é uma estrutura de evento, conforme a correção final de `LAYOUT.md` e `ReplayDamage()`; não um vetor de impacto isolado. Não copiar receitas antigas desse documento sem ler suas correções posteriores.

O host deve produzir um resultado único por disparo e ordenar as consequências de dano, morte e destruição. O convidado pode mostrar recuo e clarão de imediato, mas a confirmação de acerto depende do host. **Correção de HP e replay de dano já têm contrato causal:** o snapshot não escreve mais a vida dos atores no convidado, e o evento de dano carrega a vida antes e depois do acerto, que o replay escreve em volta da chamada nativa. É isso que impede o mesmo tiro de ser descontado duas vezes ou de devolver a vida quando os datagramas se reordenam.

### Dano recebido pelos jogadores

A replicação existente de atores de campanha não prova que o dano de dois jogadores já funcione. O protagonista usa um caminho particular e a busca de atores exclui `{0, 0}`. Mapear dano de bala, explosão, ambiente e queda no protagonista é uma investigação própria.

**O que a fusão mudou na vida dos atores:** o snapshot não escreve mais a vida no convidado. Quem escreve é o evento de dano, que carrega a vida antes e depois do acerto, e o replay escreve os dois valores em volta da chamada nativa. A vida do próprio jogador continua local em cada processo — o PvP está desligado por decisão, não por acidente, e está escrito em `MODE.md` — e o dano que um jogador recebe do outro ou da campanha continua sendo uma investigação aberta.

O host deve manter a vida dos dois participantes. Adaptar o dano nativo do jogador ou usar vida própria no proxy exige também ligar efeitos locais, HUD, incapacitação e regras de derrota. Morrer um participante não deve disparar automaticamente o game over single-player do grupo sem uma decisão de design. Política inicial proposta neste diretório: a morte de qualquer participante interrompe o gameplay e leva os dois ao checkpoint comum validado; sem checkpoint compatível demonstrado, reinicia-se a área experimental. Reviver é uma extensão posterior. Essa escolha ainda não descreve uma regra implementada.

## 7. Construção, capacidade e limpeza

O pool possui 32 blocos de ator de `0x3C0`, mas a lista viva tem capacidade 16 (`manager+0x79B4`), contagem em `+0x79B8` e ponteiro em `+0x79BC`. A tabela de controladores de IA possui 16 slots conforme `LAYOUT.md`. Slot livre no pool não prova espaço em todos os gerenciadores envolvidos.

`sub_001DA4F0` inicializa parte do ator; o caminho de spawn registrado em `sub_001DF440` também chama `sub_001880C0`, `sub_001899F0` e `sub_001D21F0`. Criar um ator chamando apenas a ativação já foi associado a controlador inválido. Não fabricar vtable ou ocupar um bloco livre manualmente.

**Sondagem disponível no recomp:** `BLACK_COOP_TRACE_SPAWN=1` ativa registros somente de leitura após `sub_001DF440` e antes/depois de `sub_001DA1A0`. Antes de consultar os campos do retorno em EAX, o hook exige que o valor esteja na lista viva do mesmo manager, tenha a vtable esperada e esteja em estado vivo; candidatos que falham nessa validação são registrados sem dereferenciar campos do ator. Para candidatos validados, o log inclui contagem/capacidade da lista e campos de identidade, tipo, vida, posição, arma, controller, animação e flags de física. As palavras de entrada EAX e da pilha são registradas como valores brutos, sem presumir a assinatura da função. A liberação registra presença na lista e contagem antes/depois, sem ler campos do ator. A variável é cacheada na primeira chamada e deve ser configurada antes de iniciar a captura. Use-a apenas durante uma captura curta: a formatação síncrona pode alterar o timing de spawns. A sondagem não cria pawn, não valida os campos como contrato estável e não mede sozinha alocação/liberação completa do controller ou corpo físico.

`BLACK_COOP_TRACE_PLAYER=1` registra aproximadamente uma vez por segundo a época e fase da sessão, o bloco embutido do jogador local em `world+0x30`, sua posição corporal (`+0xA0`), posição dos olhos (`+0x100`), direção (`+0xF0`) e arma (`+0x29C`). Esses offsets são os já usados pelo código de multiplayer para ler o bloco local do jogador. Os vetores passam por uma verificação de finitude e limites plausíveis. Olhos e direção são apenas um proxy da vista: não foi identificado um ponteiro/offset comprovado da câmera. Endereços de `world` e do bloco do jogador são locais a cada processo e não devem ser comparados como identidade entre máquinas. A variável também é cacheada na primeira chamada; ative-a antes de abrir o jogo.

`BLACK_COOP_TRACE_CONTROLLER=1` registra no hook de `MouseLook` o endereço do controlador (`ESI`), o endereço carregado de `[ESI+0x8C]`, `world+0x30` e se os dois endereços de jogador coincidem. O registro acontece na primeira amostra e quando um deles muda; o ponteiro de jogador nulo nunca conta como correspondência. Essa sondagem só compara endereços dentro do mesmo processo, não dereferencia o bloco do jogador, não muda yaw/pitch e fica desativada por padrão. Configure-a antes de iniciar o jogo; depois compare `player` e `embedded` no log. Uma correspondência confirma que o controlador observado aponta para o singleton usado pelos hooks locais naquele momento, mas não identifica por si só quem constrói ou associa o controlador.

O primeiro produtor de intenção local agora lê movimento e botões do `Pad` combinado em `game_info::Pad` e o delta de mouse já consumido em `MouseLook`; não consulta as teclas por uma segunda via. O convidado envia esses campos a cada ~33 ms usando a sessão e epoch publicados pelo host. `look_x/look_y` carregam o delta de mouse com sensibilidade e inversão locais já aplicadas, em ponto fixo (64 unidades por contagem escalada). O controle analógico de olhar ainda não está amostrado. No host, `BeforeActorTick` atualiza um `RemotePlayerRecord` lógico com ID, epoch, frame do host e última intenção aceita; um CAS impede dois ticks de drenar o mailbox no mesmo frame, e a leitura do registro devolve uma cópia protegida por mutex. `has_recent_input` expira após 60 frames sem amostras: isso mede atividade recente, não presença/conexão do participante. Esse registro não move o jogador e não altera ator algum do motor, mas ele já tem um consumidor: a camada de mundo o integra em uma pose que o host possui e publica, e o corpo do parceiro segue essa pose.

`BLACK_COOP_TRACE_INPUT=1` registra aproximadamente uma amostra por segundo no convidado (`input_send`) e no tick do host (`input_stage`), com sequência, eixos, botões e época. Compare a mesma sequência nos dois logs para validar captura, transporte e drenagem. O traçado é cacheado na primeira chamada; configure a variável antes de iniciar cada processo. Essa validação confirma apenas a passagem da intenção, não o controle do pawn.

Antes de escolher um ator nativo para o parceiro, medir pico de atores, controladores, corpos e recursos nas fases pretendidas. Reservar capacidade ou expandir limites exige auditar loops, alocação, limites fixos e reciclagem; alterar somente a capacidade publicada corrompe estruturas.

A conexão, morte, troca de mapa e desconexão precisam remover o corpo do parceiro dos sistemas em que ele foi registrado e liberar recursos na ordem correta. A identidade do participante não deve satisfazer acidentalmente predicados de inimigos ou objetivos de contagem. Excluí-lo do conteúdo de campanha não significa excluí-lo dos gatilhos de jogador: são categorias distintas.

## 8. Critérios para avançar

1. Um corpo adicional é criado e removido repetidamente sem consumir inimigos nem vazar slots.
2. Comandos externos movem esse corpo com colisão e postura coerentes.
3. Um inimigo percebe e atinge o corpo remoto; cobertura interrompe a linha de visão.
4. Um tiro remoto resolve uma única vez contra um inimigo e um objeto do host.
5. O parceiro aparece com profundidade correta; desaparecer visualmente não remove sua entidade lógica.
6. Troca de mapa, desconexão e morte deixam contagens e referências válidas.
7. Só depois: conectar predição, modelos animados, reviver e regras mais amplas de missão.

Estes itens são critérios de aceite propostos. A documentação não afirma que esses experimentos foram executados.

## Referências do repositório

- `src/game/layout.h`: `layout::kWorldPlayer` e `layout::coop`.
- `src/game/multiplayer.cpp`: `Player`, `UpdateEnemyPuppet`, `NotifyLocalShot`, `CheckLocalPlayerShooting`, `Update`, `Draw3DPlayerModel`.
- `src/game/hooks.cpp`: captura do disparo e exemplos de preservação/chamada do código original.
- `src/game/coop_world.cpp`: `FindLiveActor`, `ReplayDamage`, `ApplyActivation`, hooks `sub_001DF830`, `sub_001F08D0` e `sub_001DA4F0`.
- `src/game/coop_world_pure.h`: a calibração da pose do parceiro e a origem de cada constante.
- `.agents/teamwork/coop/LAYOUT.md`: gerenciadores, dano, ativação, correções de orientação e alertas sobre ciclo de vida da IA.
- `.agents/teamwork/coop/BODY.md`: diagnóstico do corpo remoto e investigação da animação.

Fontes navegáveis: [layout](../../../../src/game/layout.h), [multiplayer](../../../../src/game/multiplayer.cpp), [hooks](../../../../src/game/hooks.cpp), [mundo](../../../../src/game/coop_world.cpp) e [achados históricos](../COOP-FINDINGS.md).
