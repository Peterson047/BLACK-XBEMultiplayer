# A arma e os efeitos do parceiro

Atualizado em 2026-10-23. O ponto de partida foi o commit `5937cca`: a
arma visual vinha de um soldado, e o som se repetia numa cadência fixa.

## Implementado

- `PlayerStateData.weapon_id` e `PacketShoot.weapon_id` transportam agora o
  **índice do catálogo + 1**, com zero reservado para arma desconhecida.
  `coop_weapon.h` resolve a chave de duas palavras na entrada local; nenhum
  ponteiro de arma cruza a rede. O `HitIntent` conserva seu índice original,
  sem o deslocamento de 1.
- O corpo consulta a arma do estado remoto e chama `sub_001C5CD0` quando o
  índice muda. A ausência de modelo de IA preserva o anexo anterior; na
  montagem inicial, há fallback para o modelo de um soldado.
- A entrada de som acompanha a arma equipada mesmo quando seu modelo de IA
  não existe. Cada tiro confirmado produz um pulso; saiu a repetição fixa
  de 0,11 s, que podia duplicar tiros lentos. No convidado, o pulso vem do
  evento confiável `Shot`; no host, do pacote `Shoot` do convidado.
- Clarão: carrega o recurso que a ativação nativa coloca em `actor+0x35C` e
  limita `sub_001C5490` a um pulso de 0,04 s. Um registro persistente somente
  de desenho fornece a matriz da mão; não altera os campos de física em
  `actor+0x110/+0x118` e não entra nas listas de atores do mundo.
- Traçante: origem/direção do pacote são usadas quando finitas, normalizadas
  e próximas do parceiro; sem geometria recente, usa a pose replicada. Um
  raio nativo `sub_001DAFF0`, máscara 6 e corpo ignorado, limita o destino.
  `sub_00168E20` submete o traçante usando sua seleção probabilística nativa.
- Impacto: a normal e o material do raio alimentam `sub_0015FB40` e a fila de
  partículas `sub_0015F2E0`. Não chama o disparo, a rotina de dano nem a de
  ricochete. O dano continua pertencendo ao host.
- A criação de um corpo novo limpa modelo, nó, osso e estado de efeitos da
  rodada anterior, evitando reutilizar anexos de um ator já destruído.

## Validação desta sessão

- Build release integrado e checagem de sintaxe de `coop_body.cpp`,
  `multiplayer.cpp` e `network.cpp` aprovados; `git diff --check` limpo.
- Execução visual de aproximadamente 48 s com duas instâncias e tiros
  reais: `/tmp/coop-shot-run-5rIv9z`. Ambos renderizaram a pistola; o host
  trocou o fallback para catálogo 1, chave `182C0000/544614B7`, modelo
  `83FA5A00`. Houve chamadas de som e efeitos, com impactos em material 15
  e frações de raio entre 0,13 e 0,14, sem crash observado.
- Depois do ajuste da matriz do clarão, fixture de duas instâncias:
  `/tmp/coop-shot-run-4mqAuN`, cerca de 36 s, sem gatilho local. O estado
  enviado alternou IDs 1 e 2 a cada 6 s com
  `BLACK_COOP_TEST_WEAPON_IDS=1,2`. Os logs mostram **trocas repetidas nos
  dois sentidos**, entre modelos `83FA5A00` e `83FA8980`, e chaves
  `182C0000/544614B7` e `BC278000/5446151E`.
- A fixture testa apresentação e transporte reais; não muda o inventário nem
  comprova uma coleta de AK no chão. Sem essa variável, o ID sempre vem da
  arma realmente equipada.
- Capturas da fixture: `/tmp/black-weapon-isolated/frame-*.png` e `root.png`.
  Houve submissões de partículas e fumaça visível. **Ainda não foi possível
  atribuir visualmente um clarão nítido na boca da arma remota**; efeitos da
  campanha ao fundo tornam as imagens ambíguas. Não considerar o clarão
  visualmente aprovado apenas porque seu caminho nativo executou.
- O som foi submetido com a chave da arma e sem crash; não houve confirmação
  auditiva nesta sessão. O retorno de `sub_00169960` é void e o log agora
  registra `submitted=1`, sem tratá-lo como confirmação de reprodução.

Logs e imagens selecionadas preservados em
`out/coop-validation/20261023-fixes/weapon-effects/`.

## Limites e próximos testes manuais

1. Coletar uma AK e alternar armas normalmente, conferindo o modelo no outro
   jogador. A fixture acima já valida a troca repetida pelo mesmo transporte.
2. Confirmar o clarão remoto na mão, e ouvir as armas dos dois lados. O
   traçante preserva a probabilidade nativa; não aparece obrigatoriamente em
   todos os tiros. O impacto cosmético usa a cópia local do mundo.
3. O corpo conserva os clipes `SH_AR_*`; pistolas ainda usam pose de fuzil.
   Modelos de IA ausentes mantêm a arma visual anterior.
4. O pacote `Shoot` do convidado é UDP e pode perder um pulso cosmético;
   vários tiros recebidos antes de um frame podem compartilhar a última
   geometria. Isso não muda a validação de dano.

Preservar o debug local `dbg_stand` e `BLACK_COOP_DBG_B4` em `coop_body.cpp`.

## Estado em 2026-10-23 (sessão de polimento da gameplay)

- **Andar por direção — feito.** O corpo deixa de forçar a caminhada reta
  (`controlador+0x20 = 0`) e escreve em `controlador+0x70` a direção em que o
  parceiro se move. Com isso o motor (`sub_0017FDF0` → `sub_0017FC50`)
  escolhe `S_MOV` para a frente e `S_092`..`S_095` de lado e de costas, as
  mesmas variantes dos soldados. A direção vem do deslocamento do parceiro
  entre frames, suavizada, e é reduzida a um quarto (frente, direita, trás,
  esquerda) com 15° de folga para trocar, para não alternar clipes na
  fronteira com o ruído da rede.
- **Ritmo do passo — feito.** Os clipes de andar foram feitos para o passo
  dos soldados (~1,7 u/s). O jogador corre a 4–5,5 u/s, então, enquanto
  anda, o tempo da animação do corpo avança em `velocidade / 1,7` (limitado
  entre 0,6× e 3×).
- **Corpo sumindo (tempo NaN do clipe) — corrigido.** A velocidade NaN vira
  0, e o tempo NaN do clipe volta a 0 antes e depois do tick
  (`body what=clip_time_nan` no log).
- **Clarão preto — NÃO resolvido.** O que se sabe:
  - a luz copiada em `+0x2C8` não é uma cor, são identificadores de luzes
    da cena, então a cópia está certa e não explica o preto;
  - `sub_001C5490` desenha as malhas do recurso (`[ator+0x35C]+0x1C`, os
    quadros do próprio recurso) e não lê a matriz `flash_actor_+0x110`
    que o código preenche;
  - suspeitas: o quadro do recurso é compartilhado com os soldados (a
    posição seria a do último soldado que atirou), ou o material do clarão
    depende de um estado da arma (`arma+0x108`, a intensidade) que o corpo
    não tem.
  
  Próximo passo: decompilar a cadeia nativa do clarão de um soldado (quem
  liga `arma+0x108` e o que escreve os quadros do recurso antes de
  `sub_001C5490`) e repetir isso no corpo.

## Estado no fim da sessão (2026-10-23, noite)

Testado pelo usuário com duas janelas (`/tmp/coop-window-Fyoquz`):

- **O traçante do tiro do parceiro funciona.**
- **O som do disparo do parceiro ainda não toca.** Ouve-se só o ricochete.
  O que foi tentado, sempre com `sub_00169960(a, b, corpo, 1, canal)` e
  ESI = `[0x2D1990]+0x65690`:
  1. `[entrada+0x10]+0x10/+0x14`, canal 5 (o disparo do próprio jogador,
     `sub_001DBD50`): mudo.
  2. `[entrada+0x10]+0x08/+0x0C`, canal 0 (o som do traçante de qualquer
     tiro, `sub_001DB860`): ricochete.
  3. `[entrada+0x10]+0x10/+0x14`, canal 0 (o estado atual): com a pistola
     do jogador, a chave sai `0x52740000/0x9730D013`, a mesma do
     ricochete. Continua sem disparo.

  Próximo passo: achar onde o disparo de um **soldado** toca o som (não é
  no `sub_001DBD50`, que só toca o som para o jogador; procurar no
  `sub_001EEFD0`, o tiro da arma, ou no tick da arma do soldado) e repetir
  essa chamada. Outra hipótese: os sons de disparo são 2D, tocados para o
  jogador, e o dos soldados vem de outro banco.
- **O clarão do parceiro aparece no chão, entre os pés.** A posição
  enviada (`body what=muzzle_draw pos=`) está certa, na altura da arma
  (1,28 acima dos pés). Mas `sub_001C5490` não posiciona as malhas nem por
  `flash_actor_+0x110` nem por `+0x70` (as duas foram preenchidas com a
  matriz da boca da arma). O lugar vem dos quadros do próprio recurso
  (`[ator+0x35C]+0x1C`) ou de quem chama. Próximo passo: rastrear, num
  soldado, o que escreve esses quadros antes do desenho do clarão.
- **A pose da pistola:** o corpo usa sempre o conjunto de animações de fuzil
  (`SH_AR_*`). Trocar para o da pistola é outro trabalho.
- **O andar:** a caminhada reta acelera com a velocidade (de 0,7× a 2×,
  suavizado). O usuário achou levemente pior; ficou para depois. As
  variantes por direção estão desligadas (`BLACK_COOP_BODY_STRAFE=1`
  liga) porque não avançam com o tick do corpo.

## Clarão e gás do parceiro — resolvido (2026-10-27)

Testado pelo usuário com duas janelas: o clarão e o gás do tiro do parceiro
saem da ponta da arma.

- **Causa.** `sub_00169960`, chamada por `Body::PlayGunSound`, não toca só
  o som: a chave da arma (`[[entrada]+0x10]+0x10/+0x14`) nomeia o evento
  completo do disparo. A definição processada por `sub_001628C7` tem o som,
  o clarão (`sub_0015E5D0`), a luz (`sub_00159A30`, raio 10) e o gás. No
  modo 1, o evento copia a matriz do ator (`+0x70` linhas, `+0xA0` lugar),
  que para o corpo são os pés: daí o brilho e o gás no chão, no mesmo
  instante do tiro.
- **Correção.** Durante a chamada, `ator+0x70..+0xAF` recebe a matriz da
  boca da arma (`Body::MuzzleMatrix`: as linhas viradas para a mira, a
  direção do tiro quando chega com ele, e o lugar `flash_actor_+0x140`, a
  mão mais o deslocamento do cano) e volta ao normal logo depois; o evento
  copia a matriz na hora. A chamada saiu de `Update` para o bloco de efeitos
  de `Frame`, depois de `PlaceGun`, para usar a boca do quadro atual.
- **Removido.** A estrela em ImGui (`DrawPartnerFlash`) e o raio de
  visibilidade que só servia a ela.
- **Descartado no caminho** (medido com sondas, já retiradas): a rotina da
  mão (`sub_001C6060`) e a boca (`sub_001CCFA0`) nunca são chamadas para o
  corpo; a tabela de 14 slots em `[0x2D1990]+0x506D0` é de cápsulas
  (`sub_00162FE0`), não de gás; o traçante e o impacto do `PlayShotEffects`
  já saíam da mão; a malha `sub_001C5490` (só com `BLACK_COOP_FLASH_MESH=1`)
  não é o clarão visto. Interceptar `sub_0016A140`, `sub_00165AD0` ou
  `sub_0016A0F0` derruba o host no primeiro impacto.
