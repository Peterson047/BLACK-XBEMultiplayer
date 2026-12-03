# Etapa 3: a IA do host enxerga e fere o guest, e os gatilhos valem para os dois

Desenho de 2026-10-25, pesquisa só de leitura. Endereços conferidos em `generated/game/x86_recomp.*.cpp`; palavras de vtable e bytes dos gadgets lidos de `out/ghidra/black.exe` (offset do arquivo = VA − 0x10000). O que não pôde ser confirmado está marcado **NÃO VERIFICADO**. Linhas de arquivo são da árvore da etapa 2c; se moveram, procure pelo nome.

Resumo:
- **IA:** o boneco do guest no host ("pawn") ganha um controlador permanente, anulado durante o tick nativo; quatro hooks pequenos fazem os soldados oferecerem, manterem, sentirem e mirarem no pawn.
- **Dano:** tiro, explosão e dano genérico no pawn viram o evento confiável novo `PartnerHurt = 24`; o guest aplica pelos métodos da vtable do próprio protagonista.
- **Dano duplicado:** explosões casadas por origem e tempo no guest; uma explosão que o guest já sentiu localmente não é aplicada de novo.
- **Gatilhos:** no host, cada gatilho é testado contra o jogador mais próximo, com uma chamada nativa por frame.

## 0. Conferência das notas do Gemini

- O crash não é em `sub_001A7930`, é na pontuação: `sub_001A7930` chama `sub_00193CF0` em 0x1A7A2A, que faz `mov eax,[ecx+0x324]` (0x193F46) e `cmp [eax+0x90],1` (0x193F4C) sem testar nulo. Só chega lá quando a tabela de pontuação do soldado tem peso não nulo em `[esi+0x1C]` (tabelas 0x289410/0x289444/0x289478, escolhidas pelo estado `+0xCA8`). O `+0x324` do pawn é 0 (`coop_body.cpp` ~1433 e ~2630 depois do Animate).
- Bytes dos gadgets confirmados: 0x1BD2F0 `c3`; 0x1D5B66 `c2 1c 00`; 0x1CC923 `c2 10 00`; 0x1BDC3D `c2 0c 00`; 0x1B7720 `c2 04 00`.
- `ctrl+0x90 = 2` **rejeitado**: toda checagem do controlador do alvo é `==1` (0x193F4C, 0x1A7B52, 0x185F47, 0x1AD569, 0x1DF93A), e a animação do corpo precisa de `+0x90 = 0`. Mantém 0.
- `+0x554 = -1`: não verificado e desnecessário (todo dano no pawn é interceptado antes do nativo). `+0x88 = 0`: irrelevante (o update global só percorre a tabela de 16 em `ai+0x2B00`).
- Slot de IA: o pawn já recebe um de `sub_001880C0`. `sub_001899F0` (proxy espacial) não é chamado para o pawn; não parece necessário (NÃO VERIFICADO).
- Time: o pawn copia o `+0x39C` do protagonista no Create. Correto.
- `sub_001A7930` é idempotente: confirmado (0x1A7A33–37).
- A tabela de vtable do protagonista em `re-weapons-combat.md` está deslocada 0x18. A real é **0x28CFE0** (escrita em 0x14490): `+0x20 sub_001ED990` tiro, `+0x24 sub_001ED700`, `+0x28 sub_001CD310` enfileira dano em área, `+0x2C sub_001ED2B0` dano genérico/área, `+0x44 sub_001F08D0` tick, `+0x48 sub_001ED5D0` corpo a corpo. Soldado 0x28C1E8: `+0x20 sub_001E74B0`, `+0x24 sub_001DFC30`, `+0x28 sub_001CD310`, `+0x2C sub_001DF830`, `+0x44 sub_001F08D0`, `+0x48 sub_001DFA90`. `+0x384` é o estado do ator; o flag "sem dano" é `+0x8F2`.
- O desenho de gatilho do Gemini (testar uma vez por jogador) não funciona; ver D.

## A. Percepção e mira do pawn

**Como o soldado escolhe o alvo.** A decisão `sub_001E5EF0` roda `sub_001954E0(EBX = ctrl+0x700)` em 0x1E5E5F e o tick do sensor `sub_001AEF40(push ctrl+0x160)` em 0x1E5E6B (stdcall, `ret 4`). O sensor: (1) oferece o ator de atenção `ctrl+0x704` por `sub_001A7BD0(push 1, push actor; ECX = sensor)`; (2) chama o alvo do time `sub_001AB6B0` (EDI = sensor, `ret`); (3) o alvo do companheiro `sub_001AB600` (EBX = sensor); (4) pontua os 3 registros com `sub_0019F6E0`, o melhor vai para `sensor+0x120` (= `ctrl+0x280`); (5) num alvo novo: `sub_0019F640`, `sub_00195920(0x0E)`, `sub_001AE850` (compartilha com o esquadrão).

**Fontes de candidatos:**
- **Alvo do time** (`sub_001AB6B0`): exige `ctrl+0x1EF0 != 0`; volta cedo se o alvo atual ainda é visível (`sub_00193B90`, bit de `ctrl+0x72C`); senão `sub_001A7930(sensor, [[ai+0x22C40+time*4]+0x2C], 0)`. Para o time 1 o registro tem `+0x20` = protagonista do host (checado tipo 2 em 0x1955E8–0x19560A). Um slot só: o pawn nunca é oferecido. Quem escreve `+0x20/+0x2C`: NÃO VERIFICADO.
- **Filtro** `sub_001A7BD0` (ECX = sensor, `[esp+4]` ator, `[esp+8]` flag, `ret 8`): exige `ator+0x384 == 0`; modo (`sensor+0x12C` = `ctrl+0x28C`) 1 aceita só tipo 2, modo 2 rejeita tipo 2; depois varre `ai+0xFB4` e chama `sub_001A7930`. O pawn é tipo 1: soldados em modo 1 o rejeitam.
- **Visão**: `sub_001AD6E0` (ESI = registro em `ctrl+0x700`) chama `sub_001AD440(push rec)` (`ret 4`) só para time 1; percorre 4 ponteiros em `ai+0x22974..0x22980` (esquadrão do script, escritos por `sub_00184450`); em alcance ou com raio `sub_001D6DD0` (máscara 0x221) livre, liga `rec+0x2C` = `ctrl+0x72C` |= 1<<slot e guarda o mais próximo em `rec+4` = `ctrl+0x704`. O pawn nunca está nessa lista.

**Mais dois nulos** quando o pawn vira alvo: `sub_0019F640` lê `[[alvo+0x29C]]` (arma do pawn é 0); `sub_001DF830` lê `[[ator+0x324]+0x90]` em 0x1DF929.

**Mudanças, só no host, com `BodyIsPawn()` e `World::IsHost()`, atrás de `BLACK_COOP_PAWN_AI=1` até medir:**
1. **Controlador permanente:** usar o `Body::controller_` (0x1FE0, zerado; `+0x8C` = pawn, `+0x90` = 0, `+0x280` = -1). Vtable falsa em memória do jogo (`mem::AllocSystem(64)`): todas as entradas 0x1BD2F0 (`ret`), exceto `+0x10` → 0x1CC923 (`ret 0x10`, notificação de 4 argumentos usada em 0x1DFA34, 0x1ED5A6, 0x1EDAE4). `+0x08` (detach) é chamado sem argumentos (0x1DA1C3, 0x1E68EB, 0x1DF10B, 0x1B6D00). Também usados: `+0x00`, `+0x1C` (0x206BD3); número de argumentos NÃO VERIFICADO. Escrever `pawn+0x324 = controller_` depois do Create; no fim do `Body::Animate` restaurar `controller_` em vez de 0 no host; zerar `+0x324` no `OnLevelTeardown` antes de soltar.
2. **Tick nativo fora:** no `X86_FUNC(sub_001F08D0)` já existente (`coop_world.cpp`), no host e com `ecx == pawn`: salvar `+0x324`, escrever 0, chamar o original, restaurar. Com `+0x324` nulo o tick volta em 0x1F09A8 → 0x1F0DCB (pula `sub_001F0860`, a animação e a entrega de dano pendente em 0x1F0DC6). Também acrescentar `a != Body::Get().Actor()` no laço de alvos do hit-intent que trata "tem controlador" como "é soldado".
3. **Oferecer o pawn: hook `sub_001AB6B0`.** Depois do original, com EDI = sensor e `soldado = [[sensor+0x130]+0x8C]`: se `[ctrl+0x1EF0] != 0`, time do soldado ≠ time do pawn, `pawn+0x384 == 0`, slot válido (`R32(ai+0xFB0+s*12)==0 && R32(ai+0xFB4+s*12)==pawn`) e a máscara `sensor+0x124` não tem o bit s: `CallGuest(ctx, 0x001A7930, {sensor, s, 0})` e restaurar o contexto. Não alternar o `+0x20/+0x2C` do time 1 (0x1955E8 exige tipo 2).
4. **Filtro de modo: hook `sub_001A7BD0`.** Se `[esp+4] == pawn`: se `+0x384 != 0` ou modo 2, retorna -1; senão `sub_001A7930(sensor = ecx, slot_do_pawn, [esp+8])`, `eax` = resultado, `esp += 12`.
5. **Flag "é jogador": pós-hook `sub_001A7930`** (stdcall: `[esp+4]` sensor, `[esp+8]` slot, `[esp+0xC]` flag; `ret 0xC`). Ler os argumentos antes; se slot do pawn e `(int)eax >= 0`, `G<u8>(sensor + eax*0x60 + 7) = 1` (o nativo só liga para tipo 2, 0x1A7B12→0x1A7B1F; `sub_00186670` trata `rec+5 || rec+7 || atenção` como "engajado").
6. **Leitura da arma: hook `sub_0019F640`.** Se o alvo é o pawn, apontar `pawn+0x29C` para um falso de 16 bytes com byte 0 = 0xFF só durante o original, depois restaurar 0.
7. **Visão: hook `sub_001AD440`** (`[esp+4]` = rec, `ret 4`). Escrever o pawn numa entrada livre de `ai+0x22974..0x22980` durante a chamada e limpar depois; se as quatro estiverem cheias, pular e contar. **Medir antes:** `sub_001AD6E0` roda em Veblensk? `world+0x30` é uma das quatro? Quem liga o bit de visão do protagonista: NÃO VERIFICADO.

Perseguir e mirar não precisam de mais nada: `sub_001882A0` dá `ator+0xA0` para alvos tipo 0; o pawn tem animação e ossos; os raios dos soldados acertam o pawn pelo D2 (`sub_001CDDE0`).

## B. Dano no guest

- **Tiro do soldado no pawn:** o despachante `sub_001D89E0` (EAX = tiro, ESI = acerto) calcula o dano da definição da arma (0x1D8A71–AA4: `+0x14` alcance, `+0x18` base, `+0x1C` mínimo), rejeita mesmo time (0x1D8A46–69) e em 0x1D8B31 chama `vtable+0x20(acerto, dir, dano, parte = acerto+0x2C, id da arma, atirador = arma+0xF0, flags)` com ECX = vítima, `ret 0x1C`. Para o pawn é `sub_001E74B0`, já interceptado em `coop_world.cpp`. O fator 0,04 (`[0x289B14]`) vale só para objetos.
- **Dano em área é adiado:** `sub_001CDA10` → `sub_001CD7A0` (tipos 1/2/3/4/7) → `vtable+0x28` = `sub_001CD310` (`ret 0x1C`) → `sub_001C8260` preenche o registro em `ator+0x1E0` (origem `+0x1E0`, dano `+0x1F0`, `+0x1F4`, `+0x1F8`, `+0x1FC`, atraso `+0x200`, pendente `+0x201`). O tick do ator entrega em 0x1F0DBF/0x1F0DC6 → `sub_001CE790` (0x1CE7F4–0x1CE80F): `vtable+0x2C(ator+0xA0, &normalize(ator−origem), [r+0x10], r, [r+0x14], [r+0x18], [r+0x1C])`. Isso explica: o carro matou o guest (a replicação quebrou o carro no guest, a explosão local enfileirou dano no protagonista e o tick entregou em `sub_001ED2B0`); o pawn do host nunca sofreu explosões (o tick dele volta antes de 0x1F0DC6); granadas e RPGs dos soldados do host nunca chegam ao guest (o arremesso `sub_001E3000` roda no tick do soldado, cortado no guest).
- **`sub_001ED2B0`** (thiscall ECX = protagonista; pos, dir, dano, evento, raio, tipo, flag; `ret 0x1C`): pula se `+0x8F2`; indicador de dano no HUD (`sub_0013A120`, origem x/z); limpa `ctrl+0x45`; direção contra o yaw `ctrl+0x10` e marcador direcional `[0x2D12B8]+0x200` entradas 9..12 por 2 s; vida `+0x2F0 −= dano × 0,8` (`[0x295DB8]`); em ≤ 0 zera e chama `ctrl vtable+0x10(5, pos, dano, 0)`, a morte nativa (o mesmo caminho do `KillLocalProtagonist`).
- **`sub_001ED990`** (tiro no protagonista, mesmos argumentos de `sub_001E74B0`, `ret 0x1C`): sem dano se o atirador não tem `+0x324` com `+0x4D != 0` (0x1ED9E9–0x1ED9FC); `sub_001A8AE0` para os aliados reagirem; HUD pela posição do atirador; tremor `sub_001F6C40(2, dano × 0,004)`; vida −= dano sem 0,8; em ≤ 0, `ctrl vtable+0x10(5, …)`; falas `sub_00195920` 0x22/0x23.
- **`sub_001DF830` no protagonista não é seguro** (rotina de soldado: `+0x268`, `[ctrl]+0x90`/`+0xCA8`, morte por `sub_002057D0` corpo de soldado e `sub_001FF640` estatística). Usar `+0x20` e `+0x2C` do protagonista.

**Host:**
- **Tiro:** no ramo do pawn de `sub_001E74B0`, evento 24 com `damage_type` 1, `value` = dano, `pos` = acerto (`[esp+4]`), `dir` = `[esp+8]`, `hit_state` = parte | id da arma << 8, `flags` = `[esp+28]`, `native_a`/`native_b`/`generation` = `+8`/`+0xC`/`+0x374` do atirador, `object_type` = tipo do atirador, `activation.transform[0..2]` = `+0xA0` do atirador, `extra` = frame do host. Confiável, como o PickupGranted. `Body::ApplyDamage` continua como contador.
- **Genérico:** no ramo host de `sub_001DF830`, se `ecx == pawn`: captura, envia tipo 3, `esp += 32`, retorna. Nunca roda o nativo no pawn; `PublishDamage` não emite ActorDamaged para o pawn.
- **Área:** no hook do item A2, depois do tick contido, repetir o que `sub_001CE790` faz no registro do pawn (0x1CE799–0x1CE812): se `+0x201`, decrementa `+0x200` enquanto não zero; em 0, envia tipo 2 (origem `+0x1E0`, dano `+0x1F0`, raio `+0x1F4`, evento `+0x1F8`, flags `+0x1FC`) e limpa `+0x201`.
- **Corpo a corpo** (opcional): `sub_001DFA90` para o pawn como tipo 4; argumentos NÃO VERIFICADOS.
- Número e encanamento: `EventType::PartnerHurt = 24` em `src/net/coop_protocol.h`; `COOP_EVENT_PARTNER_HURT = 24` em `tests/e2e/common.py`. No guest, ramo ao lado do de Pickup em `ApplyEvent`, enfileira; aplica na thread do motor no topo do hook `sub_001F1080` do guest, usando `Scratch()`/`kScratchEvent`/`kScratchHit` como o `KillLocalProtagonist`.

**Guest (ECX = `world+0x30`; pula se `+0x384 != 0`):**
- **Tiro:** procura o atirador com `FindLiveActor(chaves)` e confere a geração. Achou e `[[s+0x324]+0x4D] != 0`: `CallGuest(R32(R32(p)+0x20), {acerto16, dir16, Bits(dano), parte, id, atirador, flags})`. Senão: `+0x2C` com `dano / 0,8` e origem = posição do atirador (seta do HUD aponta para ele). Os controladores dos soldados do guest manterem `+0x4D`: NÃO VERIFICADO; logar o caminho usado.
- **Área ou genérico:** `+0x2C` com `(p+0xA0, normalize(p+0xA0 − origem), dano, evento{origem, dano@+0x10, raio@+0x14, tipo@+0x18, flag@+0x1C}, raio, tipo, flag)`.

**Sem dano em área duplicado** (padrão "dedupe"; `BLACK_COOP_RADIAL=host|local|dedupe`): envolver `sub_001ED2B0` no guest. Chamada que não é nossa e não é `g_silent_damage` é entrega local: guarda `{origem = [[esp+0x10]], t}` num anel curto. Descarta o evento de área do host cuja origem esteja a ≤ 2,0 u e ≤ 1,5 s de uma entrega local; no sentido contrário, pula (`esp += 32`) a entrega local que casa com uma do host já aplicada. Resultado: uma explosão, um dano; o local vence quando chega antes; o host cobre granadas e RPGs que não existem no guest.

## C. Validação

```
HOST_ENV="BLACK_COOP_PROBE_TARGET=1 BLACK_COOP_AI_PROBE=1 BLACK_COOP_PROBE_SIGNALS=1" \
GUEST_ENV="BLACK_COOP_WARP=-70,0.3,25 BLACK_COOP_LOOK_AT=enemy BLACK_COOP_TEST_TRIGGER=1" \
tools/coop_run.sh 150 <porta>
```

A linha `ai_target` do `BLACK_COOP_AI_PROBE` lê `ctrl+0x1EF0+0x10`, que o COOP-RE §1 diz estar errado; julgar a mira por `probe what=target … target=pawn`.

- **Host:** `target=pawn` com `rN=<slot>:pawn`; `body_ray … hit=1`; `body what=hit` > 0; a linha nova `partner_hurt side=host kind=bullet …`; resumo sem crash; contadores novos (oferecidos, aceitos, arma falsa, visão inserida, visão cheia, chamadas de `sub_001AD440`).
- **Guest:** `hurt side=guest kind=bullet native=ed990|ed2b0 before=1200 after=…`; por fim a morte nativa e MissionFailed nos dois lados (D10).
- Extras: os dois jogadores em `-70,0.3,25` (alvos se dividem entre pawn e protagonista); 180 s com `TEST_TRIGGER=1` nos dois lados sem falha em `sub_00193CF0` ou `sub_0019F640`; área com `BLACK_COOP_TEST_BREAK_OBJECT=…` num carro ou barril perto do guest: exatamente uma queda de vida (`result=dedup` na outra cópia); gate `tests/coop/assert_coop_log.py` e `grep -E 'seq=|publish'` vazio nas linhas novas do guest (usar `n=`/`id=`).
- Testes unitários: empacotamento do evento e o anel de dedupe num header puro, ao lado de `tests/test_coop_replication.cpp`.
- **Ordem:** A1+A2 (sem mudança de comportamento) → A3–A6 → medir e então A7 → B tiro → B genérico e área → D.

## D. Gatilhos para os dois jogadores

- **Por que só o host avança:** o cliente corta o script (`sub_001E7FF0`, `sub_001B8D50`), então `HoldGuestSignal`/TriggerIntent nunca dispara; só o jogador do host move o grafo do script.
- **Como os testes funcionam (verificado):** `sub_001E7FF0` (ESI = `[0x2D45D0]`, `ret 8`, chamado em 0x1F12A6) chama `vtable+0x48(pos, ativador = world+0x30)` para objetos com `+0x11C` e `+0x120 != 3`; AL = 1 limpa `+0x11C`. `sub_001B8D50` (ESI = contêiner, `[esp+4]` = `&world+0xD0`, `ret 4`) chama `vtable+0x4C` para os `+0x120 == 3`. Gatilho de área 0x28EF88: `+0x48 sub_001C9370`, `+0x4C sub_001C94C0`, disparo `+0x04 sub_001BF670`. Os dois passam por `sub_001C9270`, um **segmento varrido de `world+0x1C0` (posição anterior do protagonista, `+0x190`) até `pos`**, com `world+0x310` e a caixa em `+0x130`, guardando dentro/histerese em `+0x11D`; modo 4 também escreve a zona em `world+0x5CA8/5CAC`. `sub_001C1310` é o `+0x4C` de outra classe (vtable 0x28EE24): usa `pos` como float[3], lê `world+0x310`, estado próprio `+0x194` (histerese radial) e `+0x195/+0x196` (disparo único).
- **Por que testar duas vezes falha:** duas posições por frame alternam `+0x194`/`+0x11D` a cada passada, e o teste do segundo jogador nunca roda; a posição atual do pawn com a posição anterior do protagonista varre um segmento pelo mapa e dispara gatilhos no meio.
- **Desenho, no host:** hooks em `sub_001C9370`, `sub_001C94C0` e `sub_001C1310`. Por chamada, um participante, fixo por gatilho: mantém o atual enquanto o flag nativo de dentro estiver ligado; senão, quem estiver mais perto do `+0xA0` do gatilho. Se for o pawn: `[esp+4]` aponta para uma cópia de `pawn+0xA0` e troca `world+0x1C0` pela posição do pawn no frame anterior (o Body guarda); restaura depois da única chamada nativa. O ativador continua `world+0x30` (como `ApplyGuestTrigger`). Modo 4 (zona) usa sempre o protagonista do host. Isso resolve o soldado da RPG na torre e o fim da fase.
- **Parede do banco:** NÃO VERIFICADO. Medir antes com `BLACK_COOP_PROBE_SIGNALS=1 BLACK_COOP_PROBE_OBJECTS=1 BLACK_COOP_PROBE_IMPACT=1` no banco. Se for destrutível tipo 3/4, a reconciliação S5 com `REPL_REMOVE` deve tirar o colisor. Se for um mover ou alternador do script, o modo cliente descarta ScriptSignal; aí o guest precisa do pós-estado desse objeto (colisor incluído) no ObjectRec, ou da repetição de sinais cujos alvos sejam classes de geometria do mundo.

## Arquivos críticos

- `src/game/coop_body.cpp` (Create, Animate, OnLevelTeardown, hooks novos de IA ao lado do hook `sub_001AD040`)
- `src/game/coop_world.cpp` (`sub_001F08D0`, `sub_001DF830`, `sub_001E74B0`, PublishDamage, ApplyEvent, `sub_001F1080`, KillLocalProtagonist, gatilhos, o laço de alvos)
- `src/net/coop_protocol.h` (EventType)
- `src/game/coop_client.cpp` (os cortes do cliente)
- `tests/e2e/common.py` (espelho dos números de evento)

## Implementação e medidas (2026-10-26)

Código em `src/game/coop_combat.{h,cpp}` (hooks A3–A9, B no guest, D), `coop_combat_pure.h` (evento, anel, escolha; `tests/test_coop_combat.cpp`), `coop_body.cpp` (A1, entrega da área do pawn, chicotes de teste) e `coop_world.cpp` (A2, ramos do pawn em `sub_001E74B0`/`sub_001DF830`, `ApplyEvent`, topo de `sub_001F1080`). Correções ao desenho, medidas:

- **A1:** o gadget `0x1CC923` não é entrada do despacho (chamada indireta para ele cai em `x86_trap`). A vtable falsa usa funções inteiras: `sub_001BD2F0` (`ret`) e `sub_001F2250` (`ret 0x10`).
- **A2:** o motor tica o pawn (3–5 mil ticks em 150 s); o tick roda com `+0x324` nulo.
- **A7:** o esquadrão de Veblensk é `aliado, aliado, 0, protagonista`; o pawn entra na entrada livre (nunca cheia nas medidas).
- **A8 (novo):** com A3–A7 os soldados escolhiam o pawn (`target=pawn`) e nunca atiravam (0 tiros em 3 corridas; 174 no protagonista no mesmo lugar). O que leva o soldado ao combate é a mensagem 9 (`sub_0019E920`), que no comportamento de movimento exige `ctrl+0xC88` recente, e quem o renova é `sub_00195A70`, que lê os pés do protagonista direto em `world+0xD0`. Hook: com o alvo atual = pawn a ≤ 15 u (o alcance de `sub_001AA7A0`), responde "perto".
- **A9 (novo):** os raios de visão `sub_001D6DD0` batiam no colisor do próprio pawn (o filtro de `sub_001CDDE0` deixa raio de soldado acertá-lo); dentro dessa rotina o pawn é transparente.
- **Resultado A:** 80 tiros no pawn em 150 s (§C), mas só ~1–2 acertos (o protagonista morre com ~116 tiros). O teste fino do ator (`sub_001CD0E0` → `sub_00071190` no modelo `+0xB8/+0xBC`) quase nunca acerta o pawn: NÃO VERIFICADO por quê.
- **B:** verificado por tiro natural da IA e pelo chicote `BLACK_COOP_TEST_PAWN_HURT=bullet|generic|radial[:dano[:frame]]`; tiro vai por `ed990` (os soldados do guest têm `+0x4D`), área/genérico por `ed2b0` (×0,8). Morte → `MissionFailed` nos dois → reinício, quatro rodadas seguidas.
- **Dedupe:** carro `66CA2E00,90CD810C` (`BLACK_COOP_TEST_BREAK_CHAIN_FRAME=900`, `BLACK_COOP_TEST_LIFE=20000` no guest): o host entrega 2037,3, o guest perde 1629,8 uma vez e a entrega local (1586,6) sai `result=dedup`. As duas chegam no mesmo milissegundo.
- **D:** `+0xA0` do gatilho não é a posição: `+0x70..+0xA0` leva o mundo para o gatilho. A escolha usa a distância à caixa no espaço do gatilho (mínimo `+0x140`, máximo `+0x130`, ponto erguido `world+0x310 × 0,5`). Teste: só o guest anda (`BLACK_COOP_WARP=-24.08,0.3,41` + `TEST_STICK=0,0.5`) e o host dispara `82F46CB0` (`5038CBE6`), que solta soldados replicados ao guest. `BLACK_COOP_WARP2` dá um segundo passo curto.
- **Parede do banco, E1, E2:** não medidos.
