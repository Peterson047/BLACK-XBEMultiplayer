# Relatório de Engenharia Reversa (Ghidra): Requisitos Críticos para Co-op 100% Funcional

Data: 25/10/2026  
Status das Evidências: **Confirmado diretamente na desmontagem e descompilação do PE do jogo (15.001 funções exportadas)**  
Ferramentas usadas: Ghidra 12.2 Headless (`out/ghidra/decomp/all.c`, `tools/ghidra/fn.py`, `objdump -M intel`).

---

## 1. Sumário Executivo

Este documento reúne descobertas cruciais de engenharia reversa no binário do *BLACK* voltadas diretamente a destravar o modelo de **Co-op Host-Autoritativo (Guest Cliente)** e eliminar os bloqueios arquiteturais que restavam.

### Principais Descobertas:
1. **Causa Raiz Exata do Crash Recente no Guest (`0x100000058` / `SIGSEGV`):** Descoberto o mecanismo exato do crash após `what=shown` (`sub_001E4530`). A rotina nativa `sub_001CE1F0` insere o item no grafo de colisão (`world+0x4968`) e na lista do mundo (`world+0x5CB4`), mas **não aloca corpo de física no step de 110 corpos** (`sub_000E0AA0`). O pipeline de colisão do motor (`sub_0007DAB0` -> `sub_0007C920` -> `sub_0007C390`) itera os pares de colisão ativos e dereferencia `[ecx+0x58]`, onde `ecx` é lido de uma entrada nula em `edi+0x48`, gerando o crash imediato na thread do guest.
2. **Percepção e Mira da IA em 2 Jogadores:** Mapeamento completo do sistema de alvos da IA (`ai_manager = [0x002D1988]`), do slot de alvo do esquadrão (`+0x22C40 + time*4`) e do motivo pelo qual o puppet (parceiro) crashava ou era ignorado pela IA. Definida a estrutura exata do **Stub Controller** necessária para que a IA enxergue e atire no parceiro sem crash.
3. **Máquina de Estados de Modo de Jogo e Falha Compartilhada (`MissionFailed`):** Identificada a vtable do modo de jogo de gameplay (`[0x002D45F0] + 0x20F78`), os gatilhos de vitória/fim de missão (`+0x18`) e os métodos para forçar ambos os clientes no estado nativo `MissionFailed` (`sub_0020C630` em `0x002952F4`).
4. **Trigger Volumes e Gatilhos Espaciais:** Descoberto como os volumes de gatilho de fase (`sub_001B7FF0`) filtram o jogador (usam explicitamente `world + 0x30`). Mapeada a estratégia para que o parceiro remoto também ative gatilhos no host.
5. **Combate, Dano no Jogador e Granadas:** Identificadas as rotinas de dano do protagonista (`sub_001DFA90`, `sub_001DFC30`, `sub_0013EC0`/`sub_0013F10`) e a fábrica de arremesso e projéteis de granadas (`sub_001DEC70`).

---

## 2. Investigação do Crash do Guest: `what=shown` e Colisão Nativa

### O Sintoma
Na sessão nativa mais recente (`out/coop-sessions/20261025-190606/guest.out`):
```
[691.624] coop: repl what=shown side=guest netid=556 item=83319300 linked=1
[691.641] Caught signal 11 at host address 0x100000058
[691.641] Native RIP 0x5be967dab532 (image + 0x5ba532 -> __imp__sub_0007C390 + 0x92)
[691.641] Call stack: sub_0007C920 -> sub_0007DAB0 -> sub_000E0BE8 -> sub_000E0AA0 -> sub_001F1080 (World Update)
```

### O Mecanismo Revelado no Ghidra
1. **`sub_001E4530` (Show Item):**
   - Assinatura: `void __fastcall sub_001E4530(int item)` com `ret 4`.
   - Se o bit 4 de `item+0x152` estiver desligado:
     - Chama `sub_001CE1F0(world = [0x002D45D4])` passando `EAX = item`.
     - Marca `item+0x13B = 1` (no mundo) e liga o bit 4 de `item+0x152`.
2. **`sub_001CE1F0` (Link Object into World):**
   - Concatena `item` na lista simplesmente encadeada de objetos do mundo em `world+0x5CB4` (offset `item+0xB0`).
   - Insere `item` na lista duplamente encadeada em `world+0x4968` usando o nó em `item+0x34`.
   - **Crucial:** Essa função **NÃO** aloca um corpo de física em `sub_000E0820` (o alocador de corpos de física para os 110 slots em `[0x002D45F4]`).
3. **`sub_000E0AA0` (Step de Física):**
   - Roda no guest porque o guest precisa que o protagonista caia no chão e colida com o cenário.
   - O step de física chama `sub_0007DAB0()`.
   - `sub_0007DAB0` chama `sub_0007C830` (limpa e prepara tabelas de broadphase) e logo depois `sub_0007C920(manager = [0x002D45F4])`.
4. **`sub_0007C920` e `sub_0007C390` (O Ponto Exato do Crash):**
   - `sub_0007C920` itera sobre as máscaras de bits de colisão e chama `sub_0007C390` para cada par potencial.
   - Desmontagem de `sub_0007C390` (endereço `0x0007C390`, offset `0x92`):
     ```asm
     7c3b2: mov eax, [edi+0x3c]      ; tabela de volumes
     7c3b5: mov edx, [ecx+0x58]      ; <--- CRASH AQUI! ECX = 0
     7c3b8: mov ebx, esi
     7c3ba: shl ebx, 5
     7c3bd: add eax, ebx
     7c3bf: push eax
     7c3c0: push 0
     7c3c2: lea eax, [esp+0x38]
     7c3c6: push eax
     7c3c7: call [edx+4]             ; chamada virtual de teste de volume
     ```
   - O registrador `ECX` veio de `[ebp+0x8]`, que em `sub_0007C920` foi lido de `[edi+0x48 + uVar6*4]`.
   - Como o item foi inserido no mundo pelo `kShowItem` sem que o pipeline completo de inicialização de colisão física associasse um proxy de volume válido com vtable preenchida, o slot na tabela broadphase ficou nulo ou inconsistente.

### Solução Recomendada para o Co-op
Em vez de invocar `CallGuest(ctx, kShowItem, {0})` cegamente na thread do guest durante o recebimento do snapshot:
- Opção A (Segura): No guest, para itens que precisam ser mostrados (pickup gerado por script no host), atualizar a pose/visibilidade alterando as flags locais diretamente (`item+0x13B = 1`, `item+0x152 |= 4`), ou garantir que `sub_001CE1F0` seja seguido da inicialização correta se colisão for exigida.
- Opção B: Adicionar o item em `g_tick_once` ou agendar sua ativação no frame do motor com proteção contra proxies vazios de colisão, ou ignorar colisão de itens estáticos no guest já que a autoridade de pegada (pickup) pertence ao host.

---

## 3. IA: Percepção, Mira e o Segundo Jogador (Pawn/Puppet)

### 3.1 A Estrutura de Alvo de Esquadrão (`Team Target`)
- `ai_manager = [0x002D1988]`.
- Array de esquadrões/times: `ai_manager + 0x22C40 + time*4`.
  - `time = 1`: Inimigos (campanha).
  - `time = 0`: Aliados / Jogador.
- Dentro da estrutura do time (`time_rec`):
  - `time_rec + 0x18`: Timestamp do próximo tick de avaliação de alvo.
  - `time_rec + 0x1C`: Alvo principal confirmado.
  - `time_rec + 0x2C`: **Alvo atual de ataque do time** (slot global de IA).
  - `time_rec + 0x40`: Alvo de cobertura / suppressão.
- `sub_001AB6B0`: A função de tick de cada soldado lê `[[0x2D1988] + 0x22C40 + my_team*4] + 0x2C`. Se for válido (`!= -1`), o soldado injeta esse alvo em seu próprio sensor chamando `sub_001A7930`.

### 3.2 O Sensor Individual (`controller + 0x160`)
- `sub_001A7BD0(sensor, target_actor, flag)`:
  - Testa o modo do sensor em `controller + 0x28C` (ou `sensor + 0x12C`):
    - Modo 1: **Exclusivo para ator tipo 2** (`target+0xC4 == 2`, protagonista). Soldados comuns em combate agressivo operam frequentemente no modo 1!
    - Modo 2: Ignora atores tipo 2.
    - Outros modos: Aceita soldados (`tipo 1`).
  - Varre a tabela de 32 slots de IA em `ai_manager + 0xFB4` (`stride 12`) para encontrar o índice do ator.
  - Chama `sub_001A7930(sensor, slot_index, flag)` para alocar um dos 3 slots de memória imediata do sensor (`sensor + 0x00`, `+0x60`, `+0xC0`).

### 3.3 A Causa do Crash ao Mirar no Puppet e o "Stub Controller"
Quando a IA tentava mirar no puppet do parceiro, ocorria o crash:
`[actor + 0x324] + 0x90` dereferenciando `null`.

**Estrutura de `actor + 0x324` (Controlador de Ator):**
Para um soldado ou protagonista, `actor + 0x324` aponta para um objeto controlador de IA/Jogador:
- `controller + 0x00`: Vtable do controlador.
  - Slot `+0x10`: `void OnDamage(...)`
  - Slot `+0x14`: Notificações de evento.
- `controller + 0x8C`: Ponteiro de volta para o próprio `actor`.
- `controller + 0x90`: **Tipo/Classe do controlador** (`1` = Soldado IA, `2` = Protagonista Humano).
- `controller + 0x160`: Sensor de percepção (3 registros de alvo).
- `controller + 0x280`: Índice do alvo atual (`0..2`, ou `-1`).
- `controller + 0x704`: Ator que gerou ruído/atenção recente.
- `controller + 0x768`: Nível de alerta.
- `controller + 0x1FD0`: Flag de ativação de script.

**Requisito de Engenharia para o Puppet:**
Para que os soldados do host possam mirar no corpo do convidado sem crashar:
1. Alocar um bloco de memória permanente (tamanho mínimo `0x100` bytes) como `StubController`.
2. Preencher:
   - `stub[0x8C/4] = puppet_actor_ptr`
   - `stub[0x90/4] = 2` (identifica-se com a classe do protagonista para fins de alvo, ou `1`).
   - `actor+0xC4 = 2` durante consultas de visão ou patchear `sub_001A7BD0` para que aceite o puppet address além de `tipo == 2`.
3. Manter o tick nativo do controlador contido (nunca deixar o motor rodar a IA do stub).

---

## 4. Máquina de Estados de Modo de Jogo e Fim/Falha da Missão

### 4.1 Modos de Jogo em `[0x002D45F0]`
Inicializados em `sub_00020210`:
| Offset no Game | Vtable | Significado |
|---|---|---|
| `+0x20220` | `0x00295298` | Front-End / Menus |
| `+0x20F78` | `0x00295338` | **Gameplay (Modo de Campanha Ativo)** |
| `+0x20FA0` | `0x002952BC` | Modo de Combate / Arena |
| `+0x20FD8` | `0x00295388` | Pausa / Opções |
| `+0x2103C` | `0x002952F4` | **MissionFailed (Estado de Derrota)** |
| `+0x2104C` | `0x0029528C` | MissionSuccess / Transição de Nível |
| `+0x21070` | ponteiro | **Modo de Jogo Atual** |

### 4.2 Métodos da Vtable do Modo Gameplay (`0x00295338`)
- `+0x00` (`sub_0020CE00`): Enter / Setup.
- `+0x04` (`sub_0020EB60`): **Frame Tick do Gameplay**.
  - Testa flags em `gameplay+0xC`:
    - Bit 0 (`0x1`): Transiciona para `MissionFailed` (`+0x2103C`).
    - Bit 1 (`0x2`): Transiciona para `MissionSuccess` (`+0x2104C`).
    - Bit 2 (`0x4`): Transiciona para Sub-modo de Menu.
- `+0x14` (`sub_001F45D0`): `nop`.
- `+0x18` (`sub_001F45C0`): **Sinaliza Sucesso/Fim de Fase**. Executa `*(uint*)(gameplay + 0xC) |= 1`. Chamado por `sub_001BA430` quando o objetivo primário com flag bit 0 é cumprido!
- `+0x1C` (`sub_001F45B0`): **Sinaliza Falha**. Executa `*(uint*)(gameplay + 0xC) |= 2`.

### 4.3 Como Forçar `MissionFailed` Sincronizado nos Dois Lados
Para que a morte de qualquer um dos jogadores leve ambos ao menu nativo de falha (`sub_0020C630`):
1. O host decide a falha compartilhada.
2. Em vez de apenas registrar log, dispara-se o método nativo:
   ```cpp
   uint32_t game = R32(0x002D45F0);
   uint32_t current_mode = R32(game + 0x21070);
   // Chama vtable slot +0x1C (ou liga o bit correspondente em current_mode + 0xC)
   typedef void (__fastcall *ModeFailFn)(uint32_t mode);
   ModeFailFn fail_fn = (ModeFailFn)R32(R32(current_mode) + 0x1C);
   fail_fn(current_mode);
   ```
3. O laço principal em `sub_0020EB60` executará a transição para `+0x2103C`, invocando `sub_0020C630` que abre a tela gráfica do front-end com `RestartMission` / `Quit`.

---

## 5. Triggers de Missão e Detecção Espacial

### 5.1 Como o Motor Avalia Gatilhos de Posição
- Rotina principal: `sub_001B7FF0(param_1, count, param_3)`.
- É invocada a partir de callbacks do sistema de spatial queries (`sub_001BA090`).
- **Ponto crítico:** Nos testes de ativação e de saída de volumes, o motor passa hardcoded:
  ```
  push (DAT_002d45d4 + 0x30)    ; Ponteiro do Protagonista local!
  call sub_001B7FF0
  ```
  *(Exemplos: `0x001BA18D`, `0x001BA1DD`, `0x001E4678`, `0x001EBCFD`)*.

### 5.2 Consequência para o Co-op
- Se o convidado for o primeiro a entrar numa sala ou área de gatilho (ex: porta que abre por aproximação), o script no host **não dispara** porque o protagonista do host ainda está longe e o puppet do convidado não está sendo testado em `sub_001B7FF0`.
- **Hook Recomendado:** Fazer interceptação em `sub_001B7FF0` ou nas chamadas de teste de volume em `sub_001BA090`. Quando o host testar os gatilhos contra `world+0x30`, repetir o teste contra a posição atual do puppet do parceiro! Isso garante que qualquer um dos dois jogadores ative as portas e scripts da missão.

---

## 6. Sistema de Vida, Armas e Granadas

### 6.1 Dano e Morte do Protagonista
- O protagonista não usa a mesma simplificação dos soldados em `sub_001DF830`.
- Dano balístico e de impacto passa por `sub_001DFA90`:
  - `param_1`: Ponteiro do ator (`world+0x30`).
  - Vida do protagonista fica no offset padrão `actor + 0x2F0` (float).
  - Cálculo de dano por dificuldade:
    `sub_00013EC0` lê a dificuldade em `[0x002D45F0] + 0x2014C` (0 = Easy, 1 = Normal, 2 = Hard, 3 = Black Ops) e escala o dano com constantes globais (`0x00295E48`, `0x00295E44`).
  - Cura: `sub_00013F10(actor, ratio)` calcula `actor+0x2F0 = ratio * MaxHealth`.

### 6.2 Projétil de Granada
- A função que comanda o arremesso de granadas do protagonista é `sub_001DEC70`:
  - Lê a contagem de granadas em `controller + 0x8E1`.
  - Decrementa e atualiza o HUD via `sub_00101260(s_HealthPacks_..., 0, 1)`.
  - Spawna o projétil da granada em `sub_001D5180` usando o pool em `[0x002D12D8]`.
  - A explosão final despacha dano radial passando por `sub_001DF830` com `damage_type = 2` ou `3` (explosão/splash). Como o co-op já captura `sub_001DF830`, explosões de granada no host já geram eventos de dano para replicação!

---

## 7. Recomendações e Plano de Ação Imediato

| Item | Ação Técnica | Arquivo / Hook |
|---|---|---|
| **1. Correção do Crash `what=shown`** | Não chamar `sub_001E4530` com argumento cru sem vtable de colisão inicializada; alternativamente, ativar apenas as flags visuais no guest (`+0x13B=1`, `+0x152\|=4`) sem tocar na broadphase do motor. | `src/game/coop_replication.cpp` (`ApplyPickups`) |
| **2. IA Atacando o Parceiro** | Instanciar um `StubController` (`0x100` bytes, `+0x8C=puppet`, `+0x90=2`) no corpo do parceiro. Permitir que `sub_001A7BD0` aceite o puppet. | `src/game/coop_body.cpp` |
| **3. Triggers Acionados por Qualquer Jogador** | Hookar chamadas a `sub_001B7FF0` para duplicar a avaliação de volume de gatilho com as coordenadas do parceiro. | `src/game/coop_mission.cpp` |
| **4. Fim de Fase e Falha Compartilhada** | Ligar o bit `0x1` ou `0x2` em `[0x002D45F0] + 0x21070 + 0xC` ao detectar morte de qualquer jogador ou gatilho de saída. | `src/game/coop_mission_logic.cpp` |

---
*Relatório gerado automaticamente via análise Ghidra do binário de BLACK para a equipe do BLACK-Coop.*
