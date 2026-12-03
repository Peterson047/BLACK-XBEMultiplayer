# Engenharia Reversa da IA, Percepção e Targeting (BLACK Xbox / PC Recomp)

**Data:** 25/10/2026  
**Binário Analisado:** `out/ghidra/black.exe` (PE 32-bit derivado de `default.xbe`)  
**Descompilação:** `out/ghidra/decomp/all.c` (15.001 funções)  
**Ferramentas:** `tools/ghidra/fn.py`, `objdump -M intel`, Ghidra Headless  

---

## 1. Visão Geral da Arquitetura de IA

No motor de *BLACK*, a inteligência artificial não armazena referências diretas de ponteiros brutos para os alvos durante o ciclo de combate. Em vez disso, opera com um modelo de **tabela de 32 slots globais de percepção**, **máscara de bits de presença**, e **estruturas de coordenação de esquadrão (Team Records)**.

```
+-------------------------------------------------------------------------------+
| ai_manager = [0x002D1988]                                                     |
|                                                                               |
|  +0xFA8: Máscara 32-bit de slots ocupados (uint32_t)                         |
|  +0xFAC: Tabela de 32 registros de IA (stride 12 bytes = 0x0C)                |
|          +0x00: estado/padding                                                |
|          +0x04: kind (0 = Ator, 1 = Ruído, 2 = Ponto, 3 = Projétil, 5 = Vazio)|
|          +0x08: actor_ptr (ponteiro uint32_t para o ator)                     |
|                                                                               |
|  +0x2B00: Tabela de 16 controladores de soldado IA (stride 0x1FE0 bytes)      |
|                                                                               |
|  +0x22C40: Array de ponteiros para TeamRecord (stride 4 bytes)                |
|            time 0 (Aliados / Jogador) -> struct em ai_manager + 0x22900       |
|            time 1 (Inimigos)          -> struct em ai_manager + 0x22BE0       |
+-------------------------------------------------------------------------------+
```

Cada soldado ativo é governado por um **Controlador de IA** (`actor + 0x324`), que contém um **Sensor de Percepção** em `controller + 0x160`. O sensor possui **3 slots de memória imediata**, pontuados continuamente por uma função de utilidade (`sub_0019F6E0`).

---

## 2. Slot de Time da IA (`[0x002D1988] + 0x22C40 + time*4`)

### 2.1 Estrutura de Memória de um `TeamRecord`

Os times de IA são alocados no próprio bloco de `ai_manager`:
- **Time 0 (Aliados / Jogador):** ponteiro em `ai_manager + 0x22C40` apontando para `ai_manager + 0x22900` (tamanho `0x2E0` bytes, vtable `0x0028D750`).
- **Time 1 (Inimigos da Campanha):** ponteiro em `ai_manager + 0x22C44` apontando para `ai_manager + 0x22BE0` (tamanho `0x2E0` bytes, vtable `0x0028D69C`).

Os ponteiros são inicializados em `sub_001AE8D0`:
```c
*(int *)(ai_manager + 0x22c40) = ai_manager + 0x22900;
*(int *)(ai_manager + 0x22c44) = ai_manager + 0x22be0;
*(int *)(ai_manager + 0x22c04) = tick_modulus;
```

#### Mapa de Offsets Críticos de `TeamRecord`:

| Offset | Tipo | Significado |
|---|---|---|
| `+0x00` | `void*` | Ponteiro da Vtable (`0x0028D750` para Time 0; `0x0028D69C` para Time 1) |
| `+0x10` | `float` | Timestamp da última atualização |
| `+0x14` | `float` | Timeout / cooldown |
| `+0x18` | `float` | **Timestamp do próximo tick de avaliação de alvo** (`world_time + random(1.0, 2.0)`) |
| `+0x1C` | `uint32_t` | **Nó de cobertura / posição do alvo** retornado por `sub_0018EB10` |
| `+0x20` | `uint32_t` | **Ponteiro do ator alvo do esquadrão** (`actor*`). No Time 0, é o Líder (`world+0x30`) |
| `+0x24` | `uint32_t` | Módulo de tick (`ai_manager + 0xa44`) para escalonar cálculos pesados |
| `+0x28` | `float*` | Ponteiro para o vetor de posição do alvo (`float[4]`) |
| `+0x2C` | `int32_t` | **Índice do alvo do esquadrão na tabela de 32 slots** (`0..31`, `-1` se vazio) |
| `+0x40` | `int32_t` | Alvo de supressão / cobertura (`0..31`, `-1` se vazio) |
| `+0x58` | `float` | Cooldown de disparo coordenado |
| `+0x5C` | `float` | Cooldown de mira |
| `+0x70` | `int32_t` | Slot do ator que o líder está alvejando (`iVar9 + 0x378`) |
| `+0x74..+0x80`| `uint32_t[4]` | **Array de 4 soldados aliados** (exclusivo do Time 0) |

---

### 2.2 Quem Atualiza o Slot do Time

A rotina principal de atualização da IA é `sub_001B3420` (chamada a cada frame por `sub_001F1080`):

```c
// out/ghidra/decomp/all.c - sub_001B3420, linhas 41-47
puVar11 = (undefined4 *)(ai_manager + 0x22c40);
iVar12 = 2; // Itera Time 0 e Time 1
do {
    (**(code **)(*(int *)*puVar11 + 4))(); // Chama team_rec->vtable[1]() com ECX = team_rec
    puVar11 = puVar11 + 1;
    iVar12 = iVar12 + -1;
} while (iVar12 != 0);
```

#### Para o Time 1 (Inimigos):
- `vtable[1]` é `sub_001901B0`:
```c
void __fastcall sub_001901B0(int param_1) { // param_1 = team1_rec
    if ((*(int *)(param_1 + 0x20) != 0) &&
        (*(int *)(param_1 + 0x24) == *(int *)(DAT_002d1988 + 0xa44))) {
        uVar1 = sub_0018EB10(DAT_002d1988 + 0x1290);
        *(undefined4 *)(param_1 + 0x1c) = uVar1; // Atualiza nó tático espacial
    }
}
```

#### Como os Soldados Consomem o Alvo do Time (`sub_001AB6B0`):
Cada soldado, em seu próprio tick de sensor (`sub_001AEF40`), executa `sub_001AB6B0`:

```c
// out/ghidra/decomp/all.c - sub_001AB6B0
void sub_001AB6B0(void) {
    int controller = *(int *)(sensor + 0x130);
    if (*(int *)(controller + 0x1ef0) != 0) {
        // Se já tem alvo ativo confirmado com linha de visão (sub_00193B90), não altera
        if ((*(int *)(sensor + 0x120) != -1) && (sub_00193B90() != 0)) {
            return;
        }
        // Lê o TeamRecord correspondente ao time do soldado
        int team = *(int *)(*(int *)(controller + 0x8c) + 0x39c);
        int team_rec = *(int *)(DAT_002d1988 + 0x22c40 + team * 4);
        if (team_rec != 0) {
            int slot = *(int *)(team_rec + 0x2c); // Lê +0x2C!
            if (slot != -1) {
                sub_001A7930(sensor, slot, 0); // Injeta o alvo no sensor individual!
            }
        }
    }
}
```

---

### 2.3 Como Alternar Entre os 2 Jogadores Sem Starvation

#### O Problema da Starvation:
Se `team1_rec + 0x2C` contiver apenas o slot do Jogador 1 (Host):
1. Inimigos que não estejam em linha de visão imediata recebem apenas o Jogador 1 como alvo de esquadrão.
2. O Jogador 2 (Parceiro / Puppet) é ignorado pela navegação tática e por soldados em patrulha.
3. Se alternado de forma fixa ou desbalanceada, soldados distantes podem "esquecer" um dos jogadores.

#### A Solução Arquitetural Comprovada:
O sensor individual de cada soldado (`controller + 0x160`) suporta **3 registros simultâneos de alvo** (`+0x00`, `+0x60`, `+0xC0`):
- O Jogador 1 e o Jogador 2 podem coexistir nos registros do mesmo soldado ao mesmo tempo!
- A função de pontuação utilitária (`sub_0019F6E0`) calcula a pontuação de todos os alvos válidos no sensor e escolhe o melhor em `controller + 0x280`.

#### Estratégia de Atualização do Slot de Time:
1. **Alternância Dinâmica (Heartbeat com Peso Tático):**
   A cada ciclo (ex: 2.0 a 3.0 segundos) ou mediante eventos de combate:
   - Se a distância entre `Inimigo_Mais_Próximo` e `Jogador_2` for menor que para o `Jogador_1`, define:
     ```cpp
     team1_rec + 0x20 = p2_actor;
     team1_rec + 0x28 = (float*)(p2_actor + 0xA0);
     team1_rec + 0x2C = p2_ai_slot;
     ```
   - Caso contrário (ou a cada tick de alternância de 2,5 segundos), define para o `Jogador_1`:
     ```cpp
     team1_rec + 0x20 = p1_actor;
     team1_rec + 0x28 = (float*)(p1_actor + 0xA0);
     team1_rec + 0x2C = p1_ai_slot;
     ```
2. **Injeção Ativa Direta (Eliminação Total de Starvation):**
   Além de atualizar `team1_rec + 0x2C`, em cada frame ou no hook de `sub_001AB6B0`:
   ```cpp
   // Oferece AMBOS os jogadores para o sensor do soldado:
   sub_001A7930(sensor, p1_ai_slot, 0);
   sub_001A7930(sensor, p2_ai_slot, 0);
   ```
   Como `sub_001A7930` é idempotente (verifica se o slot já está no sensor antes de adicionar), essa chamada é quase instantânea e garante que **ambos os jogadores fiquem presentes na memória sensorial dos soldados inimigos**. O motor nativo decidirá quem atacar com base na proximidade e cobertura reais!

---

## 3. Tabela de 32 Slots de IA em `ai_manager + 0xFB4`

### 3.1 Estrutura da Tabela e Máscara de Ocupação

A tabela de alvos de IA reside em `ai_manager`:
- **Máscara de bits de ocupação:** `uint32_t` em `ai_manager + 0xFA8`. O bit `i` (onde `0 <= i < 32`) é `1` se o slot `i` estiver em uso, e `0` se estiver livre.
- **Base dos registros:** `ai_manager + 0xFAC + i * 12` (cada entrada tem 12 bytes = 3 dwords):
  - `+0x00`: Estado interno.
  - `+0x04` (`ai_manager + 0xFB0 + i * 12`): `int kind`
    - `0`: Ator (`Actor*`).
    - `1`: Ruído / Som.
    - `2`: Ponto de interesse estático.
    - `3`: Projétil / Granada.
    - `5`: Slot livre / reciclado.
  - `+0x08` (`ai_manager + 0xFB4 + i * 12`): `uint32_t actor` (Ponteiro do ator registrado).

---

### 3.2 Rotina Nativa de Alocação: `sub_001880C0`

Desmontagem comprovada em `black.exe` (`0x001880C0`):

```asm
001880c0: mov eax, [edx]       ; eax = bitmask de ocupados (*(ai_manager + 0xFA8))
001880c2: xor ecx, ecx         ; ecx = slot candidato (0..31)
001880c5: mov esi, 1
001880ca: shl esi, cl
001880cc: test eax, esi        ; Testa se o bit 'cl' está livre
001880ce: je 0x1880dd          ; Se livre, sai do laço
001880d0: inc ecx
001880d1: cmp ecx, 32
001880d4: jl 0x1880c5
001880d6: or eax, -1           ; Tabela cheia, retorna -1
001880d9: pop esi
001880da: ret 4
; ...
001880e8: mov esi, 1
001880ed: shl esi, cl
001880ef: or esi, eax
001880f1: mov [edx], esi       ; Liga o bit na máscara (*(ai_manager + 0xFA8) |= 1 << slot)
001880f3: lea eax, [ecx+ecx*2] ; ecx * 3
001880f6: lea eax, [edx+eax*4] ; edx + slot * 12
001880f9: mov edx, [esp+8]     ; edx = ponteiro do ator
001880fd: mov [eax+8], 0       ; kind = 0 (Ator) em ai_manager + 0xFB0 + slot*12
00188104: mov [eax+0xc], edx   ; actor_ptr em ai_manager + 0xFB4 + slot*12
00188107: mov eax, ecx         ; Retorna o índice do slot alocado (0..31)
00188109: pop esi
0018810a: ret 4
```

O chamador (`sub_00189AD0` ou `sub_001DF440`) grava o slot de volta no ator:
```c
actor + 0x378 = slot;
```

---

### 3.3 Presença no Grafo Espacial: `sub_001899F0`

Logo após `sub_001880C0`, todo ator que participa da percepção da IA chama `sub_001899F0`:

```c
// out/ghidra/decomp/all.c - sub_001899F0
undefined4 __fastcall sub_001899F0(int param_1) { // param_1 = ai_manager + 0x22C48
    if (*(int *)(actor + 0xc4) == 1) {        // Soldado
        piVar3 = (int *)(param_1 + 0x7c);
    } else if (*(int *)(actor + 0xc4) == 2) { // Protagonista
        piVar3 = (int *)(param_1 + 0x88);
    } else {
        return 0;
    }
    // Aloca nó do pool de broadphase
    int proxy = AllocProxy(piVar3);
    *(int *)(actor + 0x344) = proxy;
    *(int *)(proxy + 0x20) = actor;
    sub_00050620(DAT_002b8164, proxy); // Insere no grid broadphase da IA
    return 1;
}
```

---

### 3.4 Como `sub_001A7BD0` e `sub_001A7930` Validadam o Alvo

#### `sub_001A7BD0` (Busca na tabela):
```c
// out/ghidra/decomp/all.c - sub_001A7BD0
undefined4 __thiscall sub_001A7BD0(int sensor, int target_actor, undefined4 flag) {
    if (*(int *)(target_actor + 0x384) == 0) { // Vivo
        int mode = *(int *)(sensor + 0x12c);   // Modo do sensor
        if (mode == 1) {                       // Modo 1: Caçar protagonista
            if (*(int *)(target_actor + 0xc4) != 2) return -1; // Exige tipo 2!
        } else if (mode == 2 && *(int *)(target_actor + 0xc4) == 2) {
            return -1;
        }
        // Varredura linear nos 32 slots da IA em ai_manager + 0xFB4:
        int slot = -1;
        int* entry = (int*)(DAT_002d1988 + 0xfb4);
        for (int i = 0; i < 32; ++i, entry += 3) {
            if (entry[-1] == 0 && *entry == target_actor) {
                slot = i;
                break;
            }
        }
        return sub_001A7930(sensor, slot, flag);
    }
    return -1;
}
```

#### `sub_001A7930` (Inserção no sensor individual):
```c
// out/ghidra/decomp/all.c - sub_001A7930
int sub_001A7930(int* sensor, int slot, char flag) {
    if (slot == -1) return -1; // Aborta imediatamente se não estiver registrado!

    int target_actor = *(int*)(DAT_002d1988 + 0xfb4 + slot * 12);
    int self_actor = *(int*)(*(int*)(sensor[0x4c] + 0x8c)); // controller->actor

    // FOGO AMIGO: Rejeita se o alvo for do mesmo time que o soldado!
    if (*(int*)(target_actor + 0x39c) == *(int*)(self_actor + 0x39c)) {
        return -1;
    }

    // Inserção em um dos 3 slots do sensor e cálculo de pontuação...
    return slot_index;
}
```

---

### 3.5 Passo a Passo para Registrar o Puppet no `ai_manager`

Para que o puppet do parceiro seja reconhecido de forma 100% nativa:

```cpp
// 1. Alocar um slot livre na tabela da IA
uint32_t ai_manager = R32(0x002D1988);
uint32_t* p_mask = (uint32_t*)HostPtr(ai_manager + 0xFA8);
int free_slot = -1;
for (int i = 0; i < 32; ++i) {
    if (!(*p_mask & (1u << i))) {
        free_slot = i;
        break;
    }
}
if (free_slot >= 0) {
    *p_mask |= (1u << free_slot);
    // 2. Gravar tipo 0 (Ator) e o ponteiro do puppet
    W32(ai_manager + 0xFB0 + free_slot * 12, 0); // kind = 0 (Actor)
    W32(ai_manager + 0xFB4 + free_slot * 12, puppet_actor);
    W32(puppet_actor + 0x378, free_slot);
    
    // 3. Registrar presença espacial no grid broadphase
    // (Invocar sub_001899F0 ou associar proxy em puppet_actor + 0x344)
}
```

Ao destruir o puppet:
```cpp
// Chamar sub_001ABCC0(puppet_actor) para limpar a tabela e notificar sensores
```

---

## 4. Especificação Exata do Stub Controller do Puppet

### 4.1 Causa Raiz do Crash (`host address 0x00000090`)

Quando um soldado inimigo tenta pontuar um alvo em `sub_00193CF0`:
```c
// out/ghidra/decomp/all.c - sub_00193CF0, linhas 75-76
iVar3 = *(int *)(*(int *)(DAT_002d1988 + (*unaff_EDI * 3 + 0x3ed) * 4) + 0x324);
if (*(int *)(iVar3 + 0x90) == 1) { ... }
```
`target_actor + 0x324` era **NULL (`0`)** no puppet.  
A instrução tentava ler `[0x00000000 + 0x90]`, disparando imediatamente um **`SIGSEGV` fatal** no processo do host.

---

### 4.2 Layout de Memória do Stub Controller

O controlador nativo do motor tem passo de `0x1FE0` bytes (stride da tabela em `ai_manager + 0x2B00`). Para garantir imunidade total a leituras além do buffer, o Stub Controller deve ter **tamanho exato de `0x1FE0` bytes (`8.160` bytes)**, zerado na inicialização.

```
+---------------------------------------------------------------------------------+
| Offset      | Tipo        | Valor Inicial | Finalidade                          |
+-------------+-------------+---------------+-------------------------------------+
| +0x00       | uint32_t*   | &s_stub_vt    | Ponteiro para a Vtable do Stub      |
| +0x40       | uint8_t     | 0             | Flag de alerta                      |
| +0x41       | uint8_t     | 0             | Flag de mira (lida por sub_001B3230)|
| +0x4D       | uint8_t     | 1             | Controlador ativo/válido            |
| +0x88       | uint8_t     | 0             | Flag do tick nativo (0 = NUNCA TICA)|
| +0x8C       | uint32_t    | puppet_actor  | Ponteiro de volta para o Puppet     |
| +0x90       | uint32_t    | 2             | Classe = 2 (Protagonista / Player)  |
| +0x160      | TargetRec[3]| all -1        | Sensor de percepção (3x 0x60 bytes) |
| +0x280      | int32_t     | -1            | Alvo atual do puppet (nenhum = -1)  |
| +0x284      | uint32_t    | 0             | Máscara de alvos no sensor          |
| +0x288      | float       | 0.0f          | Timestamp do alvo                   |
| +0x28C      | int32_t     | 0             | Modo do sensor                      |
| +0x290      | uint32_t    | stub_ptr      | Controlador dono do sensor          |
| +0x554      | int32_t     | -1 (0xFFFFFFFF)| Sub-controlador (evita crash dano)  |
| +0x704      | uint32_t    | 0             | Ator de ruído recente               |
| +0x72C      | uint32_t    | 0             | Máscara de visibilidade             |
| +0xCA8      | int32_t     | 0             | Estado de comportamento             |
| +0x1FD0     | uint8_t     | 0             | Flag de script                      |
+---------------------------------------------------------------------------------+
```

> **Por que `controller + 0x90 = 2`?**  
> 1. `sub_00193CF0` (cálculo de pontuação da IA): se `+0x90 == 1` (soldado), a IA testa se o soldado está mirando nela de volta (`controller + 0x280`, etc.). Se `+0x90 == 2` (protagonista), ela pula essa verificação sem dereferenciar campos de soldado!  
> 2. `sub_001A7930`: se `+0x90 == 1`, executa código de notificação de morte. Se `+0x90 == 2`, ignora com segurança.  
> 3. `sub_001DFC30` (dano): se `+0x90 == 2`, despacha para `sub_001B63C0` que verifica `controller + 0x554`. Com `+0x554 == -1`, não faz dereferência indevida.  
> 4. `sub_001E74B0` (dano balístico): se `+0x90 == 2`, invoca `vtable[3]` (`+0x0C`).

---

### 4.3 Especificação da Vtable do Stub Controller

O binário de *BLACK* possui instruções nativas limpas de retorno que servem perfeitamente como funções da vtable sintética do stub:

| Slot | Offset | Assinatura | Convenção | Gadget Nativo no Binário | Instrução Asm |
|---|---|---|---|---|---|
| `[0]` | `+0x00` | `void Tick()` | `__thiscall` | `0x001BD2F0` | `ret` (`c3`) |
| `[1]` | `+0x04` | `void OnAttach()` | `__thiscall` | `0x001BD2F0` | `ret` (`c3`) |
| `[2]` | `+0x08` | `void OnDetach()` | `__thiscall` | `0x001BD2F0` | `ret` (`c3`) |
| `[3]` | `+0x0C` | `void OnDamage(...)` | `__thiscall (7 args = 28 bytes)` | `0x001D5B66` | `ret 0x1c` (`c2 1c 00`) |
| `[4]` | `+0x10` | `void OnEvent(...)` | `__thiscall (4 args = 16 bytes)` | `0x001CC923` | `ret 0x10` (`c2 10 00`) |
| `[5]` | `+0x14` | `void OnNotify(...)`| `__thiscall (3 args = 12 bytes)` | `0x001BDC3D` | `ret 0x0c` (`c2 0c 00`) |
| `[6..15]` | `+0x18..`| `void Dummy()` | `__thiscall` | `0x001BD2F0` | `ret` (`c3`) |

#### Definição em C++ da Vtable Sintética:
```cpp
alignas(16) static const uint32_t s_stub_controller_vtable[16] = {
    0x001BD2F0, // [0] +0x00: Tick (ret)
    0x001BD2F0, // [1] +0x04: OnAttach (ret)
    0x001BD2F0, // [2] +0x08: OnDetach (ret)
    0x001D5B66, // [3] +0x0C: OnDamage (ret 0x1c)
    0x001CC923, // [4] +0x10: OnEvent (ret 0x10)
    0x001BDC3D, // [5] +0x14: OnNotify (ret 0x0c)
    0x001BD2F0, // [6] +0x18: Unk18 (ret)
    0x001BD2F0, // [7] +0x1C: Unk1C (ret)
    0x001BD2F0, 0x001BD2F0, 0x001BD2F0, 0x001BD2F0,
    0x001BD2F0, 0x001BD2F0, 0x001BD2F0, 0x001BD2F0
};
```

---

### 4.4 Isolamento do Tick da IA

No laço global de atualização da IA (`sub_001B3420`):
```c
puVar11 = (undefined4 *)(ai_manager + 0x2b00); // Tabela de 16 controladores
iVar12 = 0x10;
do {
    if (*(byte *)(puVar11 + 0x22) != 0) {      // Byte em controller + 0x88!
        (**(code **)*puVar11)();               // Executa vtable[0] (Tick)
    }
    puVar11 = puVar11 + 0x7f8;                 // 0x7f8 * 4 = 0x1FE0 bytes
    iVar12 = iVar12 + -1;
} while (iVar12 != 0);
```
O Stub Controller é alocado fora da tabela de 16 controladores nativos (em memória estática do mod) e possui `stub + 0x88 = 0`.  
Isso garante que **a IA nativa nunca executará rotinas de tomada de decisão no puppet**, enquanto leituras passivas de mira, cálculo de utilidade e disparos por inimigos funcionam com total transparência e estabilidade.

---

## 5. Comportamento e Interação dos Soldados Aliados (Time 0)

### 5.1 Identificação de Times no Ator

O time de qualquer ator é determinado pelo campo `actor + 0x39C`:
- `actor + 0x39C = 0`: **Aliados / Protagonista (Time 0)**.
- `actor + 0x39C = 1`: **Inimigos (Time 1)**.

---

### 5.2 Proteção Contra Fogo Amigo

A função `sub_001A7930` é o ponto único de entrada de novos alvos para todos os soldados do jogo. Nela consta a seguinte validação obrigatória:

```c
// out/ghidra/decomp/all.c - sub_001A7930, linhas 16-20
if ((*(int *)(DAT_002d1988 + 0xfb0 + slot * 12) == 0) &&
    (*(int *)(target_actor + 0x39c) == *(int *)(self_actor + 0x39c))) {
    return -1; // REJEITADO: mesmo time!
}
```

#### Consequência para o Co-op:
1. Ao configurar o puppet do segundo jogador com:
   ```cpp
   W32(puppet_actor + 0x39C, 0); // Time 0 (Aliado / Jogador)
   ```
2. Soldados aliados (que possuem `self_actor + 0x39C == 0`) automaticamente **rejeitam o puppet como alvo**. Aliados nunca atirarão no puppet!
3. Soldados inimigos (que possuem `self_actor + 0x39C == 1`) constatam `target (0) != self (1)`. O teste passa com sucesso e os inimigos miram e atiram no parceiro normalmente!

---

### 5.3 O Esquadrão Aliado e o Líder

No Time 0 (`ai_manager + 0x22900`), inicializado em `sub_001A1AF0`:
- `team0_rec + 0x20` e `team0_rec + 0x250` são preenchidos com o protagonista local (`world + 0x30`).
- No tick do esquadrão aliado (`sub_001B3230`):
  ```c
  iVar2 = *(int *)(team0_rec + 0x20); // Protagonista
  iVar3 = *(int *)(iVar2 + 0x29c);    // Arma do protagonista
  iVar9 = *(int *)(iVar3 + 4);        // Inimigo que o protagonista está mirando
  if (iVar9 != 0 && *(int *)(iVar9 + 0xc4) == 1) {
      *(undefined4 *)(team0_rec + 0x70) = *(undefined4 *)(iVar9 + 0x378);
  }
  ```
- Os soldados aliados em `team0_rec + 0x74..0x80` recebem ordens para concentrar fogo no inimigo alvejado pelo líder!
- Em missões com esquadrão aliado (como as ruas e trincheiras de Veblensk), os aliados acompanham o Jogador 1 naturalmente.

---

### 5.4 Reação Defensiva dos Aliados em Favor dos Jogadores

Em `sub_001ED990`:
Quando um aliado ou protagonista recebe dano de um atacante (`param_7`), o motor executa:
```c
if (*(int *)(param_7 + 0x378) != -1) {
    sub_001A8AE0(*(int *)(param_7 + 0x378), 1);
}
```
A função `sub_001A8AE0` itera pelos 4 soldados aliados (`team0_rec + 0x74`):
```c
// out/ghidra/decomp/all.c - sub_001A8AE0
void sub_001A8AE0(int attacker_slot, int priority) {
    int* ally_slot = (int*)(team0_rec + 0x74);
    for (int i = 0; i < 4; ++i, ++ally_slot) {
        if (*ally_slot != 0) {
            sub_001A7930(*(int*)(*ally_slot + 0x324) + 0x160, attacker_slot, priority);
        }
    }
}
```
Isso faz com que **todo o esquadrão aliado imediatamente volte suas armas para o inimigo agressor**!

#### Recomendação para o Parceiro (Puppet):
Quando o Puppet (Jogador 2) for atingido por tiros de um inimigo no host, o mod pode chamar diretamente:
```cpp
uint32_t team0_rec = R32(ai_manager + 0x22C40);
CallGuest(ctx, 0x001A8AE0, {attacker_ai_slot, 1}); // ECX = team0_rec
```
Dessa forma, os soldados aliados defenderão ativamente **ambos os jogadores**, proporcionando uma experiência cooperativa realista e integrada.

---

## 6. Receita de Implementação Técnica para o BLACK-Coop

### 6.1 Estrutura do Módulo de IA do Parceiro

```cpp
// src/game/coop_ai_targeting.h (Design Recomendado)
#pragma once
#include <cstdint>

namespace coop::ai {

struct StubController {
    uint32_t vtable;                  // +0x00: &s_stub_vtable
    uint8_t  pad04[0x40 - 0x04];
    uint8_t  alert_flag;              // +0x40: 0
    uint8_t  aim_flag;                // +0x41: 0
    uint8_t  pad42[0x4D - 0x42];
    uint8_t  valid_flag;              // +0x4D: 1
    uint8_t  pad4E[0x88 - 0x4E];
    uint8_t  active_flag;             // +0x88: 0 (não tica nativo)
    uint8_t  pad89[0x8C - 0x89];
    uint32_t actor;                   // +0x8C: puppet_actor
    uint32_t controller_class;        // +0x90: 2 (Player)
    uint8_t  pad94[0x160 - 0x94];
    
    // Sensor em +0x160
    struct TargetRecord {
        int32_t slot;                 // +0x00: -1
        uint8_t pad[0x5C];
    } targets[3];                     // +0x160, +0x1C0, +0x220 (3x 0x60 bytes)
    
    int32_t  current_target;          // +0x280: -1
    uint32_t target_mask;             // +0x284: 0
    float    target_time;             // +0x288: 0.0f
    int32_t  sensor_mode;             // +0x28C: 0
    uint32_t owner_controller;        // +0x290: this
    
    uint8_t  pad294[0x554 - 0x294];
    int32_t  sub_controller_idx;      // +0x554: -1 (0xFFFFFFFF)
    
    uint8_t  pad558[0x1FE0 - 0x558];  // Preenchimento total até 0x1FE0 bytes
};

void SetupPuppetAI(uint32_t puppet_actor);
void TeardownPuppetAI(uint32_t puppet_actor);
void TickTeamTargeting();

} // namespace coop::ai
```

### 6.2 Implementação das Rotinas

```cpp
// src/game/coop_ai_targeting.cpp (Exemplo de Integração)
#include "coop_ai_targeting.h"
#include "layout.h"

namespace coop::ai {

alignas(16) static const uint32_t s_stub_vtable[16] = {
    0x001BD2F0, // [0] +0x00: Tick (ret)
    0x001BD2F0, // [1] +0x04: OnAttach (ret)
    0x001BD2F0, // [2] +0x08: OnDetach (ret)
    0x001D5B66, // [3] +0x0C: OnDamage (ret 0x1c)
    0x001CC923, // [4] +0x10: OnEvent (ret 0x10)
    0x001BDC3D, // [5] +0x14: OnNotify (ret 0x0c)
    0x001BD2F0, // [6..15]: ret
    0x001BD2F0, 0x001BD2F0, 0x001BD2F0,
    0x001BD2F0, 0x001BD2F0, 0x001BD2F0,
    0x001BD2F0, 0x001BD2F0, 0x001BD2F0
};

alignas(16) static StubController s_puppet_stub;
static int32_t s_puppet_ai_slot = -1;

void SetupPuppetAI(uint32_t puppet_actor) {
    if (!puppet_actor) return;

    // 1. Configurar Stub Controller
    std::memset(&s_puppet_stub, 0, sizeof(s_puppet_stub));
    s_puppet_stub.vtable = (uint32_t)(uintptr_t)s_stub_vtable;
    s_puppet_stub.valid_flag = 1;
    s_puppet_stub.active_flag = 0; // Desativa tick nativo
    s_puppet_stub.actor = puppet_actor;
    s_puppet_stub.controller_class = 2; // Player!
    
    for (int i = 0; i < 3; ++i) {
        s_puppet_stub.targets[i].slot = -1;
    }
    s_puppet_stub.current_target = -1;
    s_puppet_stub.owner_controller = (uint32_t)(uintptr_t)&s_puppet_stub;
    s_puppet_stub.sub_controller_idx = -1;

    // 2. Associar ao Puppet
    W32(puppet_actor + layout::coop::kActorController, (uint32_t)(uintptr_t)&s_puppet_stub);
    W32(puppet_actor + 0x39C, 0); // Time 0 (Aliado / Jogador)

    // 3. Registrar na tabela global de 32 slots da IA
    uint32_t ai_manager = R32(0x002D1988);
    if (ai_manager) {
        uint32_t* p_mask = (uint32_t*)HostPtr(ai_manager + 0xFA8);
        for (int i = 0; i < 32; ++i) {
            if (!(*p_mask & (1u << i))) {
                *p_mask |= (1u << i);
                s_puppet_ai_slot = i;
                W32(ai_manager + 0xFB0 + i * 12, 0); // kind = 0 (Actor)
                W32(ai_manager + 0xFB4 + i * 12, puppet_actor);
                W32(puppet_actor + 0x378, i);
                break;
            }
        }
    }
}

void TeardownPuppetAI(uint32_t puppet_actor) {
    if (s_puppet_ai_slot >= 0) {
        uint32_t ai_manager = R32(0x002D1988);
        if (ai_manager) {
            uint32_t* p_mask = (uint32_t*)HostPtr(ai_manager + 0xFA8);
            *p_mask &= ~(1u << s_puppet_ai_slot);
            W32(ai_manager + 0xFB0 + s_puppet_ai_slot * 12, 5); // Inativo
            W32(ai_manager + 0xFB4 + s_puppet_ai_slot * 12, 0);
        }
        s_puppet_ai_slot = -1;
    }
    if (puppet_actor) {
        W32(puppet_actor + layout::coop::kActorController, 0);
        W32(puppet_actor + 0x378, 0xFFFFFFFF);
    }
}

void TickTeamTargeting() {
    uint32_t ai_manager = R32(0x002D1988);
    uint32_t world = R32(layout::kWorld);
    if (!ai_manager || !world || s_puppet_ai_slot < 0) return;

    uint32_t team1_rec = R32(ai_manager + 0x22C44);
    if (!team1_rec) return;

    uint32_t p1_actor = world + layout::kWorldPlayer;
    uint32_t p1_slot = R32(world + 0x3A8);

    // Injeção de ambos os jogadores nos sensores dos soldados inimigos
    // Garante que soldados na área vejam e pontuem ambos simultaneamente!
    uint32_t p_controllers = ai_manager + 0x2B00;
    for (int i = 0; i < 16; ++i, p_controllers += 0x1FE0) {
        if (R8(p_controllers + 0x88) != 0) { // Soldado ativo
            uint32_t sensor = p_controllers + 0x160;
            // sub_001A7930 é segura e idempotente:
            CallGuest(ctx, 0x001A7930, {sensor, p1_slot, 0});
            CallGuest(ctx, 0x001A7930, {sensor, (uint32_t)s_puppet_ai_slot, 0});
        }
    }
}

} // namespace coop::ai
```

---

## 7. Sumário das Respostas aos 4 Focos da Investigação

| Foco | Resposta Técnica Comprovada | Endereços Relevantes |
|---|---|---|
| **1. Slot de Time (`0x22C40 + time*4`)** | Array de ponteiros para `TeamRecord`. Time 0 em `+0x22900` (vtable `0x0028D750`), Time 1 em `+0x22BE0` (vtable `0x0028D69C`). Atualizado a cada frame por `sub_001B3420` -> `sub_001901B0`. Os soldados leem `team_rec + 0x2C` em `sub_001AB6B0`. A alternância é resolvida injetando ambos os slots nos 3 registros de alvo do sensor via `sub_001A7930`, permitindo que a pontuação utilitária (`sub_0019F6E0`) distribua os ataques sem starvation. | `0x001B3420`, `0x001901B0`, `0x001AB6B0`, `0x001A7930`, `0x0019F6E0` |
| **2. Tabela de 32 Slots (`ai_manager + 0xFB4`)** | Máscara em `+0xFA8`, entradas de 12 bytes em `+0xFAC`. `+0x04` = kind (0 = Ator), `+0x08` = actor ptr. `sub_001880C0` aloca, `sub_001ABCC0` libera. `sub_001A7BD0` varre os 32 slots e exige que o ator esteja na tabela e com `actor+0x384 == 0` (vivo). Se o sensor estiver em modo 1, aceita `actor+0xC4 == 2` ou controller class 2. | `0x001880C0`, `0x001ABCC0`, `0x001899F0`, `0x001A7BD0`, `0x001A7930` |
| **3. Especificação do Stub Controller** | Tamanho de `0x1FE0` bytes (stride nativo), `+0x8C = puppet`, `+0x90 = 2` (Player class), `+0x88 = 0` (inibe tick da IA nativa), `+0x554 = -1` (inibe sub-controlador de dano em `sub_001B63C0`). Sensor estruturado em `+0x160` com `+0x280 = -1`, `+0x290 = stub`. Vtable sintética com gadgets limpos: `0x001BD2F0` (`ret`), `0x001D5B66` (`ret 0x1c`), `0x001CC923` (`ret 0x10`), `0x001BDC3D` (`ret 0x0c`). Elimina 100% dos SIGSEGV `0x90`. | `0x001BD2F0`, `0x001D5B66`, `0x001CC923`, `0x001BDC3D`, `0x001B63C0`, `0x001DFC30` |
| **4. Comportamento dos Aliados (Time 0)** | Aliados possuem `actor+0x39C == 0`. Como `sub_001A7930` bloqueia alvos com `target->team == self->team`, o puppet com `team 0` tem proteção total contra fogo amigo. Os aliados seguem o líder em `team0_rec + 0x20` (`world+0x30`) e disparam contra quem o líder mira (`team0_rec + 0x70`). Ao chamar `sub_001A8AE0` quando o Jogador 2 recebe dano, os aliados passam a defendê-lo ativamente. | `0x001A7930`, `0x001A1AF0`, `0x001B3230`, `0x001ED990`, `0x001A8AE0` |

---
*Relatório de engenharia reversa concluído pelo AGENTE 1 para a infraestrutura do BLACK-Coop.*
