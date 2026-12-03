# Plano de investigação e migração

**Estado: proposto.** Este plano organiza provas de viabilidade e implementação
posterior. Nenhuma etapa abaixo está marcada como concluída pela criação da
documentação. Consulte o [índice](README.md) para os contratos complementares.

### Checkpoint técnico atual (21/10/2026)

Duas linhas de trabalho foram fundidas no branch. As seis descritas aqui são o
estado do código; o que elas provam está escrito, e o que elas não provam
também.

**1. A intenção de input do convidado (convidado → host).** O convidado captura
o `Pad` combinado e o delta do mouse já consumido, e envia um `PlayerInput`
(epoch, sessão, sequência, tick, eixos, botões) a cada ~33 ms. O host enfileira
a amostra, e no tick do mundo (`World::BeforeActorTick`, chamado pelo hook de
`sub_001F08D0` antes do tick nativo do ator, uma vez por frame) drena a fila,
registra um `RemotePlayerRecord` e responde `InputAccepted(session_id, epoch,
accepted_input_seq, host_frame)`. O que a mensagem prova: a intenção foi
drenada e registrada no tick do host. O que ela não prova: que um ator do
motor se moveu, que houve colisão, que a IA percebeu alguma coisa. O registro
é lógico: `world+0x30` e o controlador local não são tocados, e o comando de
entrada não está ligado a nenhum ator do motor — mas ele tem um consumidor
agora: a pose que o host possui (item 2). Os testes standalone de protocolo e
de sessão cobrem a codificação, as rejeições e o ciclo envio → drenagem → ACK,
e passam; a captura de duas instâncias `/tmp/black-coop-capture4` (da linha de
input, antes da fusão) já tinha confirmado os ACKs das sequências 1, 31, 61,
121 e 181 com o frame do host.

**2. A pose do parceiro, que o host possui.** A autoridade mudou de lado: o
convidado não diz onde está, diz o que quer fazer — os eixos do pad, o delta
do mouse, os botões — e o host diz onde isso virou. O delta do mouse é
aplicado uma vez, quando a intenção chega: o yaw cresce para a esquerda e o
pitch para baixo, como o mouse do próprio motor faz, o pitch é limitado a
±70° e o yaw é embrulhado em ±180° (esses dois limites são do motor, e estão
achados no recompilado). O stick é um estado e é aplicado a cada frame,
enquanto o convidado o segura: o vetor é normalizado, para que a diagonal não
ganhe velocidade, e a magnitude é limitada a um, para que um stick no fim
tenha a mesma velocidade em qualquer direção. O parceiro nasce nos pés do
jogador do próprio host, e a referência de direção do mundo é a frente e o
yaw desse jogador. A pose sai numa mensagem dedicada e versionada
(`PlayerPose`, `MsgType::CoopPose = 17`): sessão, epoch, número da pose,
frame do host, **de quem é a pose**, posição dos pés, yaw, pitch, velocidade e
flags. A pose é um estado e não um evento: a mais nova ganha, uma perdida é
substituída pela seguinte, e o convidado recusa uma pose de outra rodada, de
outra sala ou que não é mais nova que a que ele tem, contando-a como velha. O
host publica a pose do convidado quando ela muda e pelo menos a cada 15
frames (meio segundo, a 30 FPS).

O host publica as **duas** poses: a do convidado (`player=1`, a integração
acima) e a de si mesmo (`player=0`), lida do jogador do motor — os pés em
`player+0xA0`, o yaw em `player+0x508`, o pitch em `player+0x50C` — com a
velocidade **medida** da posição, porque a velocidade do motor está em
`actor+0x2D8` e o jogador local não é um ator do manager. A pose do host sai
a cada frame da missão; a do convidado, quando muda e pelo menos a cada 15
frames. O corpo do parceiro segue a pose que é do parceiro: no host, a que o
próprio host possui; no convidado, a que o host publicou. Não há volta ao
relato do cliente: no convidado, o corpo espera a pose e, sem ela, não mostra
ninguém.

O parceiro é um **participante cinemático**: ele não é um ator do motor, não
colide, o gerenciador de atores não sabe dele e o script do level não o vê.
Limites honestos: a velocidade de um stick cheio é **provisória** (o código a
marca de PROVISIONAL) — 6,24 unidades/s, que é a caminhada que a sonda de
animação mediu (0,208 unidades por frame a 30 FPS), porque o código que
transforma o pad na velocidade do protagonista não foi encontrado na imagem
recompilada; os graus que um count do mouse vale (0,05°) são uma constante da
**recompilação**, não do motor, que no Xbox não tinha mouse; o zoom de mira do
parceiro é desconhecido do host, então a pose usa a escala um; e a polaridade
de um pad físico não está confirmada pelo código de polling, então o host
segue o caminho do teclado.

O que isso prova: o host integra a intenção e publica a pose, e o corpo do
parceiro segue essa pose nos dois lados. O que não prova: nenhum ator real do
motor se move — o corpo do parceiro é apresentação, e o parceiro continua
sendo cinemático.

**Medido, numa execução de duas instâncias:** o host publicou
`pose player=0 frame=300 pos=-4.228,-0.333,52.602` e o corpo do convidado
estava em `body what=alive ... pose=net pos=-4.228,-0.333,52.602` — o mesmo
lugar, até o dígito. O portão compara as duas linhas: a pose publicada do
host mais próxima em frame (a tolerância é de 30 frames, porque os dois logs
têm contadores próprios), e reprova a rodada se a distância passar de 3
unidades. Os números batem porque o host estava parado e o corpo do convidado
é o jogador do host; o que fica medido é que o corpo do convidado segue a pose
que o host publicou, e não um relato do cliente.

**3. O tiro do convidado é resolvido pelo host.** O convidado não aplica mais o
dano do próprio tiro: o hook de `0x001E74B0` no convidado intercepta o
impacto, monta um `HitIntent` e devolve. No host, `World::ProcessGuestHits`
valida a intenção na thread do motor, resolve o catálogo nativo de armas
(`0x002D12D0`), confere a geometria com o raycast nativo e calcula o dano com
o falloff nativo antes de chamar a rotina de impacto `0x001E74B0`, de modo que
armadura, zona de impacto e morte rodam no host. O resultado é replicado como
evento de dano e o convidado o reproduz. Onze motivos de rejeição distintos
são registrados (`invalid_damage`, `invalid_geometry`, `no_live_target`,
`origin_not_at_guest`, `target_out_of_range`, `direction_mismatch`,
`blocked_by_world`, `host_trace_missed`, `invalid_weapon`,
`missing_weapon_definition`, `invalid_weapon_data`). O caminho existe e tem
teste de protocolo; **não** há captura de duas instâncias em que o convidado
acerta um inimigo do host e a morte atravesse.

**4. A saída da missão é uma barreira de dois.** A rotina nativa de conclusão
(`0x001BA430`) é interceptada e retida: o objetivo fica pendente, o registro não
muda e o modo de jogo não é chamado. Cada jogador publica o seu
`MissionProgress` (o host como evento confiável, o convidado como comando), e o
host só publica `MissionEnded` quando o pedido de saída próprio e o pedido de
saída do parceiro chegaram. Só depois cada processo reproduz a sua própria
chamada nativa retida, na thread do motor, e é essa chamada que torna
`Ended()` verdadeiro e encerra a rodada. A tabela de objetivos não cruza: cada
jogador avança a sua. `FE_*` e `HUD_*` são notificações locais e não são
publicadas nem reproduzidas. Isso está implementado e testado na parte pura,
mas **não** foi exercitado em uma partida real: nenhuma captura mostra os dois
jogadores chegando à saída e a missão terminando.

**5. O corpo do parceiro existe nos dois lados.** O mesmo `Body::Create()` roda
no host e no convidado: o ator sai do pool do manager, entra na lista de vivos
e a identidade fica 0/0, então o script do level nunca pega o handle dele e o
matcher de objetivos nunca o casa. O corpo segue a pose que o host
confirmou: no host, a pose que o host possui para o convidado; no convidado,
a pose que o host publicou para o host. Não há volta ao `PlayerStateData` do
cliente. A fonte está no log do corpo, a cada segundo: `pose=host` ou
`pose=net`. O hook de `0x001CDDE0` exclui o collider visual do corpo dos
raycasts, para que um raio não entre na travessia do esqueleto de um ator que
é só apresentação. O que a captura mostra: os dois lados criam o corpo (o
mesmo ator, o mesmo anim set e a mesma unidade, `mode=host` e `mode=client`),
o clip do corpo troca dezenas de vezes e o portão de log passa (`epoch=1
snapshots=512 events=54 unpaired=0 divergent=0`). Limite honesto: o corpo é
apresentação. Ele não tem corpo de física (as flags de física do ator ficam
desligadas e a de "não sólido" fica ligada), não colide, a identidade 0/0 o
esconde do script do level, e o controlador da IA não guarda ponteiro para
ele (a sonda mediu zero, nos dois lados). Ele segue a pose, e não é um jogador
no mundo do host: nenhum ator de verdade obedece a ela.

**6. A vida no convidado.** Os snapshots não escrevem mais a vida dos atores no
convidado. A vida pertence aos eventos de dano, que carregam o valor antes e
depois do acerto, e o replay escreve os dois em volta da chamada nativa. A
razão está registrada em [achados](../COOP-FINDINGS.md).

O próximo marco continua dentro de P1/P2 e não está cumprido: a pose existe,
é publicada e o corpo do parceiro a segue nos dois lados, mas nenhum ator real
do mundo do host obedece a ela. O que falta é um ator que seja participante
— com corpo de física e com identidade de script, para que ele passe pelo
mesmo caminho de percepção que o protagonista — e a pose é o contrato que esse
ator teria de cumprir. O proxy opt-in do host (`BLACK_COOP_HOST_SPAWN_PROXY`)
foi removido — o corpo real do parceiro no host o substitui e o encerramento
do proxy já tinha derrubado o processo; o código dele não existe mais.

### O pawn: o parceiro como jogador no mundo do host

O parceiro deixou de ser um fantasma no mundo do host. Ele tem um corpo de
física — a cápsula de dois floats no ator, que o motor escreve e o tick do
ator usa; o corpo de física de um ator do motor **não** é um objeto de
RenderWare e não precisa de modelo —, a colisão é resolvida pelo mod com o
raycast estático do motor, e ele tem vida. A vida é do mod: a saúde do ator
fica presa em cem, para que o motor nunca mate o corpo e a rotina da morte,
que mexeria nas flags da missão, nunca rode. Quando a vida acaba, a missão
diz que o co-op se perdeu (`Mission::Fail`), o convidado é avisado, e a
rodada acaba dos dois lados.

O parceiro tem também um lugar na tabela da IA e o time do protagonista, e
o mod o oferece como candidato com a rotina do próprio motor, porque a IA
**não** procura alvo no mundo: a lista de candidatos é feita à mão, em dois
lugares só.

**O que não está provado:** os soldados de Veblensk nunca têm alvo — nem o
protagonista, nem o parceiro — em noventa segundos. A oferta está lá e não
quebra nada, mas este level não exercita o combate da IA, e a velocidade do
parceiro continua **provisória** (o código do motor que transforma o stick
em velocidade não foi encontrado).

### Experimento seguinte: um level onde a IA luta

O próximo passo concreto não é mais o ator — ele existe, com a física, a
colisão e a vida — e sim **um level onde a IA da campanha luta**, para que a
oferta do parceiro como alvo possa ser medida. Em Veblensk os soldados não
têm alvo, então a cadeia "a IA enxerga o parceiro" não tem evidência nem
num sentido nem no outro. E junto:

1. recalibrar o que é provisório: a velocidade de um stick cheio (hoje
   6,24 unidades/s, número da caminhada medida), o zoom de mira (que o host
   não conhece, e por isso a pose usa a escala um) e a polaridade de um pad
   físico (que o código de polling não confirma, e por isso o host segue o
   caminho do teclado);
2. decidir **qual personagem o parceiro veste**: hoje ele usa um personagem
   do próprio jogo (o anim set e a unidade de um ator do level), e o level
   tem dois tipos — a família `SH_AR_*` e a família `TM_AR_*`. O desenho de
   um personagem não usa o modelo do ator, então um modelo novo não é
   necessário para nada, e o caminho caro (baixar um modelo compatível com
   RenderWare) fica fora: não há runtime de RenderWare no recomp, e o
   modelo é por ator, com o ponteiro do dono dentro dele;
3. ver o parceiro, o que o portão não responde: **nos runs do portão os
   personagens não são desenhados** (a flag do contexto de render é zero e o
   laço os pula), então a aparência do parceiro precisa de um run com o
   render ligado.

## 1. Princípios de execução

1. Manter o trabalho atual do outro agente preservado e identificar uma base
   reproduzível antes de implementar a alternativa.
2. Usar um modo experimental explícito para a nova autoridade; não misturar
   regras de Deathmatch e de duas campanhas com as regras novas implicitamente.
3. Não editar `generated/game` para implementar o mod: investigar o código
   traduzido, mas manter as mudanças em hooks e componentes do projeto.
4. Registrar para cada rotina nativa sua assinatura, registradores, efeitos
   colaterais, thread permitida, ordem no frame e limpeza correspondente.
5. Não transportar ponteiros, vtables, endereços de controladores ou memória
   bruta. Resolver identidades de rede para objetos locais por registro.
6. Medir resultados da simulação; logs com contadores iguais são evidência
   insuficiente de uma campanha funcional.

## 2. P0 — Delimitar o experimento e instrumentar

**Trabalho:** escolher uma área curta e recursos da missão 1; registrar hashes
dos assets efetivos, build, protocolo e configuração. Identificar os pontos de
tick e as threads que executam o código do jogo. Separar relógio da simulação,
apresentação e temporização da rede.

**Investigar:** como suspender consequências de gameplay durante a carga e
retomar sem perder inicialização, eventos necessários ou limpeza de objetos.
O tick atual ligado à UI e o reconhecimento de tabela de objetivos carregada
não provam uma barreira real de simulação.

**Saída verificável:** host e cliente carregam os mesmos recursos e permanecem
sem avanço de gameplay até o início confirmado. O host usa ticks autoritativos
e consegue relatar o tick de cada ação.

## 3. P1 — Segundo participante lógico no host

**Trabalho:** criar um registro de dois jogadores e uma entidade experimental
com posição, volume de colisão, equipe e vida. O protagonista local continua
vinculado a câmera/HUD próprios; o convidado não precisa duplicar esse conjunto
para a primeira prova.

**Investigar:** quais referências globais pressupõem apenas o protagonista;
qual cadeia insere/remove a entidade nos gerenciadores; como a IA seleciona
alvos e como o dano distingue um aliado de inimigos de missão.

**Saída verificável:** uma entidade adicional existe no host sem sequestrar um
inimigo da campanha. Ela pode ser movida por comandos de um harness. Um inimigo
consegue percebê-la, selecioná-la e causar dano nela. Criar e remover a entidade
repetidamente não deixa slots, controladores ou referências residuais.

**Decisão de viabilidade:** se essa integração não for demonstrada, registrar
o bloqueio e a próxima hipótese. Um sprite visível não encerra esta etapa.

## 4. P2 — Controle remoto e combate mínimo

**Trabalho:** convidado envia comandos associados a jogador, sequência e tick.
O ACK atual fecha apenas a etapa de recebimento no tick. A pose lógica do host
e a mensagem de estado host→convidado dedicada já existem (checkpoint, item
2); o que falta é a entidade que a pose move, e a calibração dos eixos em
runtime. Começar sem predição; a apresentação local pode antecipar câmera e
efeitos cosméticos desde que não confirme posição, dano ou consumo
compartilhado por conta própria.

**Combate:** o caminho de intenção de tiro até a rotina nativa já existe: o
convidado pergunta, o host resolve o catálogo de armas, valida a geometria,
calcula o dano com o falloff nativo e chama a rotina de impacto `0x001E74B0`.
Falta o que a etapa pede e o código ainda não faz: identificação de arma por
ID estável, verificação de cadência e de munição, e a política de autoridade
para o tiro do próprio anfitrião, que hoje resolve no motor local.

**Saída verificável:** o convidado acerta e mata um inimigo que existe no host;
o inimigo também pode ferir o convidado. Cada comando de tiro identificado é resolvido no máximo uma vez; suas
consequências identificadas são aplicadas sem duplicação, mesmo quando pacotes
são duplicados. Um tiro pode causar múltiplos impactos, dano e morte. Testar um alvo
atrás de parede e um tiro que acerta cenário sem acertar ator.

## 5. P3 — Réplica do mundo e apresentação

**Trabalho:** host controla criação, atualização e remoção de entidades por
IDs de rede. Cliente cria representações pelo caminho completo necessário,
sem depender de seu jogador atravessar o mesmo gatilho de spawn.

**Visual:** o parceiro já é desenhado por um ator nativo, com a animação do
motor, e é o que o código faz hoje nos dois lados. A identidade do corpo fica
0/0 para que a representação visual não conte como inimigo nem produza dano
ou objetivos próprios, e o collider do corpo sai dos raycasts pelo hook de
`0x001CDDE0`. Um sprite de profundidade correta continua sendo uma opção
para quem não precise de física nem de animação nativa, mas não é o caminho
escolhido.

**Rede:** implementar baseline, eventos confiáveis e snapshots ordenados com
o corte de eventos já incorporados. Recuperação reconstrói estado explícito,
não copia a arena do host. Consulte [rede](REDE-E-VALIDACAO.md).

**Saída verificável:** com o convidado parado, o host ativa um encontro e ele
aparece no cliente; morte/remoção também cruzam. Um baseline recompõe o estado
após perda sem duplicar dano ou reabrir um objeto já destruído.

## 6. P4 — Uma interação e uma destruição compartilhadas

**Trabalho:** selecionar uma porta ou mecanismo e um objeto destruível que
altere colisão/visibilidade. Mapear identidade, condição, transição, efeitos
colaterais e descarregamento desses objetos.

**Saída verificável:** qualquer jogador pode solicitar a interação; o host
confirma uma vez. Os dois atravessam a mesma passagem e seus tiros respeitam
a mesma colisão após a mudança. Repetir confirmação não concede item nem
executa explosão novamente.

## 7. P5 — Objetivo, morte e checkpoint

**Trabalho:** adaptar uma cadeia curta de gatilhos para considerar ambos os
participantes no host. Definir explicitamente quem pode iniciar encontros,
quando exigir proximidade e quais condições são compartilhadas.

A missão já tem uma decisão de projeto, e ela é a oposta de "replicar o
estado dos objetivos": **cada jogador mantém a sua própria tabela nativa de
objetivos** e o que cruza é um resumo pessoal (`MissionProgress`), com a
contagem, o estado de cada registro, as flags de categoria e o bit que diz que
a saída nativa foi pedida. A condição real de fim é a rotina nativa
`0x001BA430`, que o host retém até que os dois jogadores a tenham pedido
por conta própria. Não usar "todos os objetivos, inclusive opcionais,
concluídos" como substituto: o predicado `MissionFinished` só olha as
categorias primárias e não dirige transição nenhuma.

**Política inicial proposta:** morte de qualquer participante interrompe a
ação compartilhada e conduz ambos ao último checkpoint comum; sem checkpoint
compatível demonstrado, reiniciar a área experimental nos dois. Reviver e
reaparecimento independente ficam para depois. Não iniciar gravação de
progresso definitivo antes de definir propriedade e compatibilidade dos saves.

**Saída verificável:** cada um vê o seu próprio objetivo e o resumo do parceiro,
a transição nativa de fim só acontece quando os dois a pediram, e os dois
retornam ao mesmo estado após morte. O cliente não encerra sua campanha por uma
condição local divergente.

## 8. P6 — Trecho jogável de ponta a ponta

Roteiro mínimo, com inputs e observação das duas instâncias reais:

1. Entrar, carregar e iniciar sob a barreira de gameplay.
2. Convidado se move; host e IA reconhecem sua entidade.
3. Ambos atiram e confirmam mortes compartilhadas.
4. Convidado abre uma passagem e host a utiliza.
5. Host destrói uma cobertura e convidado atira pela abertura.
6. Um objetivo avança por sua identidade, não apenas pela contagem total.
7. Morte reinicia a sessão de gameplay no checkpoint/área acordado.
8. Ambos concluem o trecho e recebem a mesma transição autoritativa.

Executar também com perda, duplicação, atraso e reordenação de pacotes.
Repetir com FPS de apresentação diferentes e janela sem foco. Estes são
critérios futuros; esta documentação não afirma que tenham sido executados.

## 9. O que reaproveitar e o que revisar

| Parte atual | Uso possível | Revisão obrigatória |
|---|---|---|
| Transporte UDP | Base de comunicação | Confiabilidade de controle, autenticação do remetente de sessão e limites |
| Sessão co-op | Estados e participantes | Barreira real, retransmissão e reset completo entre rodadas |
| Hooks de dano | Instrumentação e chamada nativa | Dano de ambos os jogadores: a causalidade com o snapshot foi resolvida (a vida vem dos eventos de dano), e falta o dano que o próprio jogador recebe |
| Registro de atores | Mapeamento para entidades locais | IDs atribuídos pelo host e ciclo de vida sem heurística de proximidade |
| Escrita de pose | Apresentação de réplicas | Colisão, tick e animação sem consequências locais independentes |
| Barramento de eventos | Apresentação e integração identificadas | Não presumir que ele represente toda a lógica da missão |
| Testes atuais | Regressão dos contratos existentes | Acrescentar provas da entidade remota e do trecho real |

Referências: [adapter](../../../../src/game/coop_adapter.cpp),
[mundo](../../../../src/game/coop_world.cpp),
[missão](../../../../src/game/coop_mission.cpp),
[multiplayer](../../../../src/game/multiplayer.cpp),
[sessão](../../../../src/net/coop_session.cpp).

## 10. Condições para ampliar o escopo

Mais jogadores exigem orçamento medido para atores, controladores e recursos,
além de ACKs por destinatário. Separação ampla exige streaming para as áreas
necessárias a todos, sem descarregar objetos ainda referenciados. Predição
exige movimento reproduzível e reconciliação demonstrada. Reconexão exige
baseline completo e política de posse do participante ausente.

Nenhum desses itens deve ser tratado como consequência automática de o trecho
de dois jogadores funcionar. Primeiro demonstrar a campanha compartilhada;
depois medir cada ampliação e documentar seus novos limites.
