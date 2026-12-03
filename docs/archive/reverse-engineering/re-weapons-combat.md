# Engenharia Reversa: Combate, Balística, Granadas, Inventário e Dano no BLACK

**Data:** 25 de Outubro de 2026  
**Autor:** AGENTE 3 — Especialista em Combate, Balística, Armas e Granadas  
**Projeto:** BLACK-Coop  
**Alvos Investigados:** Binário `out/ghidra/black.exe`, descompilação `out/ghidra/decomp/all.c`, helpers `tools/ghidra/fn.py`, `objdump -M intel`.

---

## 1. Visão Geral e Arquitetura de Combate

No motor do *BLACK*, o pipeline de combate opera em torno de quatro pilares interdependentes:
1. **O Ator Protagonista (`world + 0x30`):** Uma estrutura monolítica de 2.304 bytes (`0x900`), contendo em si as reservas de munição de todos os calibres (`+0x278`), slots de armas equipadas (`+0x298`), arma ativa (`+0x29C`), vida (`+0x2F0`), controlador embutido (`+0x800`) e flags de status/itens (`+0x8E1`, `+0x8F0`, `+0x8F2`).
2. **O Gerenciador de Projéteis e Granadas (`[0x002D1998]`):** Um subsistema de pools estáticas duplas:
   - **Pool 1 (`+0x0000 .. +0x2400`):** 32 slots de granadas de mão (`0x120` bytes cada), ativadas por `sub_001DD000` e flags em `+0x3700`.
   - **Pool 2 (`+0x2400 .. +0x3600`):** 16 slots de projéteis pesados (foguetes de RPG-7 e granadas sob o cano M203), ativadas por `sub_001E35F0` e flags em `+0x3720`.
3. **A Fila Global de Explosões e Dano Radial (`sub_0013FF80`):** Um buffer circular de até 64 eventos de detonação (`0x50` bytes cada) que despacha impulsos e dano radial balístico para as vtables de soldados (`0x0028C200`) e do jogador (`0x0028CFF8`).
4. **O Sistema de Escalonamento por Dificuldade (`sub_00013EC0` e `sub_00013F10`):** Regras matemáticas precisas baseadas no nível de dificuldade (`[0x002D45F0] + 0x2014C`), definindo vida máxima (`1200.0f` em Easy/Normal vs `750.0f` em Hard/Black Ops) e normalização de cura.

---

## 2. Ciclo de Arremesso e Física de Granadas

### 2.1 Ponto de Entrada do Arremesso: Animação e Decremento (`sub_001E8830`)
O arremesso de granadas do jogador não é disparado de forma instantânea pelo pressionamento do botão; ele é acionado pelo evento de animação do clipe de lançamento na rotina `sub_001E8830` (endereço virtual `0x001E8830`):

```c
// Descompilação de sub_001E8830 (linhas 540008-540022 de all.c):
if ((param_1 == 0x95228000) && (param_2 == 0x73063d2f)) {
    // 1. Decrementa contador de granadas no inventário do ator
    if (*(short *)(actor + 0x286) != 0) {
        *(short *)(actor + 0x286) = *(short *)(actor + 0x286) - 1;
    }
    // 2. Se for protagonista (actor + 0xC4 == 2), arremessa com física do jogador
    if (*(int *)(actor + 0xc4) == 2) {
        sub_001E32A0();  // Calcula pose da mão, vetor de lançamento e chama sub_001DD000
        sub_00150230();  // Atualiza telemetria de estatísticas de combate
    } else {
        sub_001E3000();  // Arremesso de soldado IA (mira balística preditiva)
    }
    // 3. Transiciona máquina de estados da arma para 0x0E (ThrowingGrenade)
    *(undefined4 *)(*(int *)(actor + 0x29c) + 0xd8) = 0xe;
    return;
}
```

- **Hash do Evento de Animação:** `param_1 = 0x95228000`, `param_2 = 0x73063d2f`.
- **Decremento:** `actor + 0x286` (reserva de munição do tipo 7).
- **Estado da Arma:** `weapon + 0xD8 = 0x0E`.

### 2.2 Cálculo de Velocidade e Matriz de Lançamento (`sub_001E32A0`)
Em `sub_001E32A0`:
1. Lê a matriz de transformação do osso da mão direita do modelo de primeira pessoa:
   `matrix = *(int*)(actor + 0x328) + 0x4C + 0x40`.
2. Calcula o vetor de lançamento inicial `velocity` combinando o vetor frontal da câmera com a velocidade horizontal e um arco vertical (`Y += 1.0f`).
3. Chama a função de spawn `sub_001DD000`:
   ```asm
   mov edi, DWORD PTR ds:0x2d1998  ; Gerenciador de granadas
   push 0x0                        ; cooked = 0
   push 0x3                        ; tipo = 3 (Granada do jogador)
   lea eax, [esp+0x18]             ; vetor de velocidade inicial
   push eax
   lea ecx, [esp+0x3c]             ; matriz de posição e orientação
   push ecx
   call 0x1dd000
   ```

### 2.3 Pool de Granadas (`sub_001DD000`)
O gerenciador em `[0x002D1998]` mantém um pool fixo de **32 slots de granadas**:
- **Tamanho de cada slot:** `0x120` bytes (288 bytes).
- **Início do pool:** `manager + 0x0000` até `manager + 0x2400`.
- **Tabela de Alocação:** Array de 32 bytes em `manager + 0x3700` (`0` = livre, `1` = em voo).
- **Tabela de Tipos:** Array de 32 dwords em `manager + 0x3600` (`3` = jogador, `1` = IA mirando no jogador, `0` = IA default).
- **Tempo de Fusível Padrão (Fuse):** Armazenado em `manager + 0x3730` (carregado via hash `0x6d470000 / 0x5446137a`). O valor padrão no binário equivale a **3,5 segundos**.

**Layout Interno do Slot de Granada (`slot = manager + i * 0x120`):**
| Deslocamento | Tipo | Significado |
|---|---|---|
| `+0x00` | `void*` | Vtable do objeto Granada (`0x0028ECA0`) |
| `+0x34` | `void*` | Nó de ligação no grafo de colisão do mundo |
| `+0x70`..`+0xAC` | `float[16]` | Matriz de transformação 4x4 (posição e orientação no espaço) |
| `+0xA0`..`+0xAC` | `float[4]` | Posição atual no mundo `(X, Y, Z, W)` |
| `+0xDC` (`slot[0x37]`) | `float` | **Tempo restante do fusível (Fuse)** (decrementado a cada frame) |
| `+0xF0`..`+0xFC` | `float[4]` | **Vetor de velocidade linear** `(Vx, Vy, Vz, Vw)` |
| `+0x100`..`+0x10C` | `float[4]` | **Vetor de rotação / spin angular** |
| `+0x110` | `int32_t` | Contador de quiques (`bounce_count`, inicializado em 0) |
| `+0x114` | `uint8_t` | Flag de física ativa |
| `+0x115` | `uint8_t` | Flag de entidade ativa (1 = em voo) |
| `+0x118` | `uint8_t` | Pino puxado / cozida (`cooked`) |

Ao instanciar, `sub_001DD000` toca o som de lançamento via `sub_00169960(0x58beb358, 0xb83991cc, slot, 1, 8)` se `param_4 != 0`.

### 2.4 Detonação e Cálculo de Raio de Explosão (`sub_001E3680`, `sub_001E0970`, `sub_0013FF80`)
Quando o fusível chega a zero ou há impacto crítico:
1. `sub_001E3680(slot)` é chamada:
   - Libera o slot no pool: `*(manager + 0x3700 + slot_idx) = 0`.
   - Interrompe canais de áudio de voo em `[0x002D1990] + 0x67990`.
   - Desvincula o objeto do grafo broadphase do motor via `sub_001BEB40()`.
   - Invoca a fábrica de explosão `sub_001E0970`:
     ```c
     sub_001E0970(world, 
                  pos = slot + 0xA0, 
                  dir = &DAT_002af560, 
                  radius_power = 0x43b60000, // 364.0f em IEEE 754
                  key1 = 0x5e980000, 
                  key2 = 0x6855dd90, 
                  0, 1, slot[0x118]);
     ```
2. O despachante de dano `sub_0013FF80` enfileira a explosão na fila circular de 64 entradas em `world + 0xD0 + count * 0x50`.
3. O step de combate itera os atores próximos e calcula atenuação radial quadrática:
   $$\text{Dano Recebido} = \text{Dano Base} \times \left(1.0 - \frac{\text{dist}^2}{\text{raio}^2}\right)$$
   O dano é enviado para o método de dano da vtable de cada ator (slot `+0x14` com `damage_type = 2` ou `3`, indicando splash/explosão).

### 2.5 Descarte e Reciclagem de Corpos (`sub_001DA1A0` e `sub_001C4A90`)
O motor do *BLACK* impõe limites rígidos para manter a performance e estabilidade física no PS2/Xbox:
- O pool de soldados ativos suporta até **20 soldados** simultâneos (`0x14`).
- Se novos soldados forem solicitados pelo roteiro da fase ou se novas granadas gerarem ragdolls excedendo o limite:
  ```c
  // Em sub_001DF440 (linhas 529871-529876 de all.c):
  if (*(int *)(soldier_mgr + 0x79b4) == *(int *)(soldier_mgr + 0x79b8)) {
      int oldest_corpse = sub_001C4A90(); // Seleciona o cadáver mais antigo
      sub_001DA1A0(soldier_mgr, oldest_corpse); // Descarte forçado
  }
  ```
- **Sequência de Descarte em `sub_001DA1A0`:**
  1. `sub_001ABCC0(DAT_002D1988)`: Desregistra o ator da tabela de sensores e visão da IA.
  2. `controller = actor + 0x324`: Chama `controller->Release()` (slot 2 da vtable) e limpa o ponteiro.
  3. `physics_body = actor + 0xB4`: Se possuir ragdoll (`actor + 0x348 != 0`), chama `sub_000DB5B0` para remover juntas/constraints do solver de física; remove o corpo rígido via `sub_000DBBE0(physics_body)` liberando o slot nos 110 corpos do motor (`0x002D45F4`).
  4. `sub_001BEB40()`: Desvincula dos nós espaciais octree/broadphase.
  5. `sub_001B6770()`: Destrói nós visuais anexados (armas presas ao modelo, facas, capacetes).
  6. `(**(actor->vtable + 0x0C))()`: Executa o destrutor virtual do ator, liberando sua memória de volta ao pool de spawns.

---

## 3. Dano ao Protagonista e Escalonamento por Dificuldade

### 3.1 A Vtable de Dano do Jogador (`0x0028CFF8`)
Diferente dos soldados comuns (que compartilham a vtable `0x0028C200`), o protagonista possui sua própria vtable especializada localizada em `0x0028CFF8`:

| Offset na Vtable | Função Nativa | Finalidade |
|---|---|---|
| `+0x00` | `sub_001B76F0` | Init / Reset |
| `+0x04` | `sub_001B76E0` | Destroy |
| `+0x08` | `sub_001ED990` | Dano Crítico / Stun |
| `+0x0C` | `sub_001ED700` | **Dano de Física / Colisão / Explosão de Projéteis** |
| `+0x10` | `sub_001CD310` | Verificação de Estado |
| `+0x14` | `sub_001ED2B0` | **Dano Balístico de Tiros (Projéteis Leves)** |
| `+0x28` | `sub_00013DC0` | Consulta de Alinhamento |
| `+0x2C` | `sub_001F08D0` | Tick de Interação |
| `+0x30` | `sub_001ED5D0` | **Dano Corpo a Corpo (Melee / Coronhada) -> chama `sub_001DFA90`** |

### 3.2 Dano Balístico no Protagonista (`sub_001ED2B0`)
Quando uma bala atinge o protagonista:
1. `param_1` é o ponteiro do ator protagonista (`world + 0x30`).
2. Verifica se o dano está desativado temporariamente:
   `if (*(char *)(actor + 0x8F2) != 0) return;`
3. Calcula a direção do impacto angular `fpatan` em relação à câmera (`controller + 0x10`) e ativa o indicador direcional de dano vermelho na tela do jogador via `sub_0013A120(param_4)` e voz/som de gemido de dor em `sub_00211300()`.
4. **Cálculo da Perda de Vida:**
   ```c
   // Desmontagem e descompilação de sub_001ED2B0:
   if (*(int *)(actor + 0x384) == 0) { // 0x384 = 900 decimal: Godmode
       float current_hp = *(float *)(actor + 0x2F0);
       float damage = param_4 * *(float *)(0x00295DB8); // 0x00295DB8 = 0.8f (absorção nativa de 20%)
       float new_hp = current_hp - damage;
       
       if (new_hp <= 0.0f) {
           *(float *)(actor + 0x2F0) = 0.0f;
           // Dispara evento de Morte (5) no controlador do jogador
           int *controller = *(int **)(actor + 0x324);
           (**(code **)(*controller + 0x10))(5, param_2, param_4, 0);
           return;
       }
       *(float *)(actor + 0x2F0) = new_hp;
   }
   ```

### 3.3 Dano Melee no Protagonista (`sub_001ED5D0` e `sub_001DFA90`)
Quando um inimigo acerta uma coronhada no jogador:
- O método `sub_001ED5D0` registra o empurrão cinético em `controller + 0x120 .. +0x12C` e aciona o efeito de blur/shake de câmera em `sub_001F6C40(2, damage * 0.5f)`.
- Chama `sub_001DFA90(actor, param_2, dir, damage, attacker)`:
  - Testa se o jogador está com escudo frontal ou bloqueio em `actor + 0x268`.
  - Se desprotegido, subtrai o dano diretamente de `actor + 0x2F0`.
  - Se a vida chegar a zero, despacha evento `5` (Morte) para o slot `+0x10` da vtable do controlador.

### 3.4 Escalonamento por Dificuldade (`sub_00013EC0` e `sub_00013F10`)
O nível de dificuldade é armazenado como um inteiro em `[0x002D45F0] + 0x2014C`:
- `0`: Easy
- `1`: Normal
- `2`: Hard
- `3`: Black Ops

A desmontagem confirmada revela a implementação exata em assembly x86 com registradores SSE (`xmm0`):

#### Função de Normalização (`sub_00013EC0`):
Converte a vida bruta em `actor + 0x2F0` para uma fração `[0.0, 1.0]`:
```asm
00013ec0:
  mov    eax, ds:0x2d45f0
  mov    eax, DWORD PTR [eax+0x2014c] ; Dificuldade
  cmp    eax, 0x3
  ja     13ef9
  jmp    DWORD PTR [eax*4 + 0x13f00]  ; Jump table

; Case 0 e Case 1 (Easy / Normal):
0x13ed7:
  movss  xmm0, DWORD PTR [ecx+0x2f0]  ; HP atual
  mulss  xmm0, DWORD PTR ds:0x295e48  ; 0.00083333335f (1.0 / 1200.0)
  ret

; Case 2 e Case 3 (Hard / Black Ops):
0x13ee8:
  movss  xmm0, DWORD PTR [ecx+0x2f0]  ; HP atual
  mulss  xmm0, DWORD PTR ds:0x295e44  ; 0.0013333333f  (1.0 / 750.0)
  ret

0x13ef9:
  xorps  xmm0, xmm0
  ret
```

#### Função de Aplicação de Cura (`sub_00013F10`):
Multiplica uma fração `ratio` (`esp + 4`) pela Vida Máxima e grava em `actor + 0x2F0`:
```asm
00013f10:
  mov    eax, ds:0x2d45f0
  mov    eax, DWORD PTR [eax+0x2014c] ; Dificuldade
  cmp    eax, 0x3
  ja     13f56
  jmp    DWORD PTR [eax*4 + 0x13f5c]

; Case 0 e Case 1 (Easy / Normal):
0x13f27:
  movss  xmm0, DWORD PTR [esp+0x4]    ; Ratio [0.0 .. 1.0]
  mulss  xmm0, DWORD PTR ds:0x288898  ; 1200.0f
  movss  DWORD PTR [ecx+0x2f0], xmm0  ; actor + 0x2F0 = ratio * 1200.0f
  ret    4

; Case 2 e Case 3 (Hard / Black Ops):
0x13f40:
  movss  xmm0, DWORD PTR [esp+0x4]    ; Ratio [0.0 .. 1.0]
  mulss  xmm0, DWORD PTR ds:0x2888a0  ; 750.0f
  movss  DWORD PTR [ecx+0x2f0], xmm0  ; actor + 0x2F0 = ratio * 750.0f
  ret    4
```

**Tabela de Constantes de Vida por Dificuldade:**
| Dificuldade | ID | Endereço Constante | Vida Máxima | Multiplicador de Razão | Endereço Multiplicador |
|---|---|---|---|---|---|
| **Easy** | 0 | `0x00288898` | **1200.0 HP** | `0.00083333335` | `0x00295E48` |
| **Normal** | 1 | `0x00288898` | **1200.0 HP** | `0.00083333335` | `0x00295E48` |
| **Hard** | 2 | `0x002888A0` | **750.0 HP** | `0.0013333333` | `0x00295E44` |
| **Black Ops** | 3 | `0x002888A0` | **750.0 HP** | `0.0013333333` | `0x00295E44` |

---

## 4. Mapa Exato do Inventário do Jogador (Offsets de Leitura e Escrita)

A estrutura do Protagonista (`actor`) fica em `world + 0x30` (`DAT_002D45D4 + 0x30` para o Jogador 1; `world + 0x30 + player_id * 0x900` para instâncias adicionais).

A função nativa `sub_001C8D20` (serializadora de inventário e save state) confirma categoricamente todos os offsets:

```
                  ESTRUTURA DO PROTAGONISTA (actor, tamanho 0x900)
+-------------------------------------------------------------------------------+
| +0x000: Vtable (0x0028CFF8)                                                   |
| +0x030..+0x050: Coordenadas e Quatérnion no Mundo                             |
| +0x0B4: Ponteiro de Corpo de Física (Physics Body)                            |
| +0x0C4: Tipo de Ator (2 = Protagonista Humano, 1 = Soldado IA)                |
| +0x278: Array de Reservas de Munição (10 tipos x uint16_t)                    |
|         [0] +0x278: Pistola 9mm            [5] +0x282: M203 / Sob o cano      |
|         [1] +0x27A: Escopeta 12 gauge      [6] +0x284: Sniper Rifle           |
|         [2] +0x27C: Submetralhadora (SMG)  [7] +0x286: GRANADAS (0..9)        |
|         [3] +0x27E: Fuzil de Assalto       [8] +0x288: Metralhadora Pesada    |
|         [4] +0x280: Foguetes de RPG        [9] +0x28A: Revólver Magnum        |
| +0x298: Array de Armas Equipadas (uint32_t weapons[2])                        |
|         [0] *(+0x298) + 0x00: Ponteiro da Arma Primária                       |
|         [1] *(+0x298) + 0x04: Ponteiro da Arma Secundária                     |
| +0x29C: Ponteiro da Arma Ativa (Active Weapon)                                |
| +0x2BB: Índice do Slot de Arma Ativo (uint8_t, 0 = Primária, 1 = Secundária)  |
| +0x2F0: Vida Atual do Jogador (float, 0.0f até 1200.0f ou 750.0f)             |
| +0x324: Ponteiro do Controlador de Jogador (aponta para actor + 0x800)        |
| +0x384: Flag de Modo Deus / Invulnerabilidade (int32_t, != 0 ignora dano)     |
| +0x800: Início do Controlador Embutido do Jogador                             |
| +0x8E1: CONTADOR DE HEALTH PACKS (uint8_t, 0 até 3)                           |
| +0x8E4: Estado da Máquina de Combate (int32_t)                                |
| +0x8F0: Flag de Impacto / Stagger Recente (uint8_t)                           |
| +0x8F2: Flag de Desativação de Dano / Imunidade Temporária (uint8_t)          |
+-------------------------------------------------------------------------------+
```

### 4.1 Tabela de Offsets Exatos para Memória e Rede:

| Componente | Offset Relativo ao `actor` | Offset no `world` (P1) | Tipo de Dado | Faixa de Valores | Descrição / Operação |
|---|---|---|---|---|---|
| **Vida Atual** | `actor + 0x2F0` | `world + 0x320` | `float` | `0.0` a `1200.0` (ou `750.0`) | Ler/Escrever para sincronizar dano e kits médicos |
| **Godmode** | `actor + 0x384` | `world + 0x3B4` | `int32_t` | `0` (vulnerável) ou `1` | Ler/Escrever para checagens |
| **Granadas de Mão** | `actor + 0x286` | `world + 0x2B6` | `uint16_t` | `0` a `9` | **Contador de Granadas** (decrementado no arremesso) |
| **Health Packs** | `actor + 0x8E1` | `world + 0x911` | `uint8_t` | `0` a `3` | **Contador de Kits Médicos** (incrementado ao pegar, decrementado ao usar) |
| **Slot de Arma Ativo** | `actor + 0x2BB` | `world + 0x2EB` | `uint8_t` | `0` (primária) ou `1` (secundária) | Alternado ao trocar de arma |
| **Ponteiro Arma Ativa** | `actor + 0x29C` | `world + 0x2CC` | `uint32_t*` | Endereço de memória | Objeto da arma atualmente na mão |
| **Ponteiro Slots Equipados** | `actor + 0x298` | `world + 0x2C8` | `uint32_t*` | Endereço do par | Array com `[0] = primária`, `[1] = secundária` |
| **Munição no Pente (Clip)** | `[weapon + 0xF4] + 0x18` | Indireto | `int16_t` | `0` a Capacidade do Pente | **Munição na câmara/carregador da arma** |
| **Catálogo da Arma** | `weapon + 0xE8` | Indireto | `uint32_t*` | Endereço catálogo | Usado por `WeaponWireId()` em `coop_weapon.h` |
| **Modo de Disparo / Silenc.**| `weapon + 0x108` | Indireto | `uint8_t` | `0` (semi/off), `1` (auto/on) | Estado de rajada ou silenciador |
| **Reserva Pistola (9mm)** | `actor + 0x278` | `world + 0x2A8` | `uint16_t` | `0` a `100` | Limite da tabela `0x00288D04` |
| **Reserva Escopeta (12g)** | `actor + 0x27A` | `world + 0x2AA` | `uint16_t` | `0` a `50` | Limite da tabela `0x00288D04` |
| **Reserva SMG** | `actor + 0x27C` | `world + 0x2AC` | `uint16_t` | `0` a `600` | Limite da tabela `0x00288D04` |
| **Reserva Fuzil (Assault)** | `actor + 0x27E` | `world + 0x2AE` | `uint16_t` | `0` a `500` | Limite da tabela `0x00288D04` |
| **Reserva Foguetes RPG** | `actor + 0x280` | `world + 0x2B0` | `uint16_t` | `0` a `60` | Limite da tabela `0x00288D04` |
| **Reserva M203 (Lança-gran)**| `actor + 0x282` | `world + 0x2B2` | `uint16_t` | `0` a `60` | Limite da tabela `0x00288D04` |
| **Reserva Sniper** | `actor + 0x284` | `world + 0x2B4` | `uint16_t` | `0` a `12` | Limite da tabela `0x00288D04` |
| **Reserva Metralh. Pesada**| `actor + 0x288` | `world + 0x2B8` | `uint16_t` | `0` a `600` | Limite da tabela `0x00288D04` |
| **Reserva Magnum** | `actor + 0x28A` | `world + 0x2BA` | `uint16_t` | `0` a `120` | Limite da tabela `0x00288D04` |

> [!IMPORTANT]
> **Esclarecimento Histórico:** Documentos preliminares supunham que `controller + 0x8E1` continha a contagem de granadas. Nossa análise descompilada comprovou conclusivamente que **`0x8E1` armazena a contagem de Health Packs (Kits Médicos, máximo 3)**, vinculada às strings nativas `"HealthPacks"` (`0x0028F274`) e `"ReloadHealth"` (`0x0028F280`). O verdadeiro contador de granadas fica em **`actor + 0x286`** (ou `world + 0x2B6`).

---

## 5. Projéteis Pesados: RPG (`bg1_rpg`) e Lança-Granadas Sob o Cano (M203)

### 5.1 A Pool de Projéteis Pesados (`sub_001E35F0` e `sub_001E34C0`)
Ao contrário de tiros normais (que são hitscan via `sub_001DAFF0`), armas de projéteis pesados como o RPG-7 (`FP_RPG`, string `0x0028FFBC`) e os módulos lança-granadas sob o cano M203 geram entidades físicas autônomas:

- **Localização da Pool:** `[0x002D1998] + 0x2400`.
- **Capacidade:** 16 projéteis simultâneos (`0x10`).
- **Flags de Ativação:** Array de 16 bytes em `manager + 0x3720`.
- **Rotina de Disparo Nativa:** `sub_001E35F0(manager, matrix, velocity, sound_keys)`.
  - Configura orientação da boca da arma (`matrix`).
  - Aplica impulso inicial balístico via `sub_001DDA70`.
  - Toca o som característico de disparo do foguete via `sub_00169960`.
- **Rotina de Impacto e Detonação:** `sub_001E34C0(slot, flag_fx, param_3)`.
  - Libera o slot em `manager + 0x3720 + slot_idx = 0`.
  - Remove dos nós espaciais via `sub_001BEB40()`.
  - Dispara a explosão pesada via `sub_001E0970` com poder de impacto **`0x43DD0000` (`442.0f`)**, que é significativamente mais destrutivo e possui raio maior que a granada de mão (`364.0f`).

---

## 6. Arquitetura de Replicação Co-op: Disparos Remotos do Guest para o Host Autoritativo

No modelo de Co-op estabelecido para o *BLACK-Coop*, a regra fundamental de autoridade dita que **o Host é a autoridade absoluta sobre mundo, física de corpos, contagem de IA e dano**. 

### 6.1 O Problema da Execução Local no Guest
Se o Guest disparasse uma granada de mão ou RPG instanciando o objeto em seu próprio motor local (`sub_001DD000` ou `sub_001E35F0`):
1. A granada existiria apenas no grafo de colisão do Guest.
2. A detonação calcularia dano radial contra os puppets locais do Guest (que são apenas bonecos replicados sem autoridade de saúde).
3. No Host, os inimigos reais não sofreriam nenhum dano, causando dessincronização severa de combate.

### 6.2 O Pipeline Proposto de Disparo Remoto (Intent / RPC):

```mermaid
sequenceDiagram
    autonumber
    actor Guest as Convidado (Guest)
    actor Host as Servidor (Host)
    participant HW as Mundo do Host (Authoritative)
    participant GW as Mundo do Guest (Cosmetic)

    Guest->>Guest: Pressiona Ação (Granada ou Tiro de RPG)
    Guest->>Guest: Decrementa munição no HUD local (feedback instantâneo)
    Guest->>Guest: Toca animação de disparo no boneco local
    Guest->>Host: Envia PacketFireProjectile (tipo, origem, direção, velocidade)
    
    Host->>Host: Valida munição do parceiro e cadência
    Host->>HW: Spawna Projétil Autoritativo no Host via sub_001DD000 / sub_001E35F0
    HW->>HW: Física nativa calcula trajetória, quiques e detonação
    HW->>HW: Detonação radial (sub_001E34C0 / sub_0013FF80) aplica dano nos inimigos do Host
    
    Host->>Guest: Transmite Snapshot de Estado dos Inimigos (Vida, Morte, Ragdolls)
    GW->>Guest: Inimigos reagem, caem ou morrem sincronizadamente
```

### 6.3 Estrutura do Pacote de Rede Proposto:

```cpp
// Pacote enviado via canal confiável UDP quando o Guest arremessa granada ou dispara RPG
enum ProjectileType : uint8_t {
    PROJECTILE_HAND_GRENADE = 0,
    PROJECTILE_RPG_ROCKET   = 1,
    PROJECTILE_M203_GRENADE = 2
};

struct PacketFireProjectile {
    uint8_t projectile_type;
    uint8_t weapon_wire_id;     // ID da arma no catálogo (coop_weapon.h)
    float origin_x, origin_y, origin_z;
    float dir_x, dir_y, dir_z;
    float velocity_x, velocity_y, velocity_z;
};
```

### 6.4 Tratamento no Host:
Quando o Host recebe o `PacketFireProjectile`:
1. Obtém o ponteiro do `puppet_actor` (o corpo visual do parceiro no Host).
2. Constrói a matriz da mão/boca da arma utilizando a posição replicada do parceiro.
3. Se for granada (`PROJECTILE_HAND_GRENADE`):
   Invoca diretamente na thread do motor:
   ```cpp
   sub_001DD000(&matrix, &velocity, 3 /* jogador */, 0 /* normal */);
   ```
4. Se for RPG ou M203:
   Invoca:
   ```cpp
   uint32_t grenade_mgr = R32(0x002D1998);
   sub_001E35F0(grenade_mgr, &matrix, &velocity, sound_key1, sound_key2);
   ```
5. O motor do Host assume a física e a detonação, garantindo destruição de cenários, mortes de inimigos e reação de IA 100% autoritativa e sincronizada para ambos os jogadores.

---

## 7. Sumário de Símbolos, Endereços e Assinaturas

| Símbolo / Função | Endereço | Convenção | Finalidade Crítica |
|---|---|---|---|
| `sub_001DEC70` | `0x001DEC70` | `__cdecl` | Setup inicial de armas, inventário e controlador do jogador |
| `sub_001D5180` | `0x001D5180` | `__cdecl` | Spawna modelo 3D / recurso de arma secundária |
| `sub_001E8830` | `0x001E8830` | `__cdecl` | Gatilho de eventos de animação (arremesso de granada em `0x95228000`) |
| `sub_001E32A0` | `0x001E32A0` | `__cdecl` | Calcula pose e vetor de arremesso da granada do jogador |
| `sub_001DD000` | `0x001DD000` | `__cdecl` | **Fábrica de Spawns da Pool 1 (32 granadas de mão)** |
| `sub_001E3680` | `0x001E3680` | `__cdecl` | **Detonação e descarte de granada de mão (raio 364.0f)** |
| `sub_001E35F0` | `0x001E35F0` | `__thiscall`| **Fábrica de Spawns da Pool 2 (16 foguetes RPG / M203)** |
| `sub_001E34C0` | `0x001E34C0` | `__cdecl` | **Detonação e descarte de projétil pesado (raio 442.0f)** |
| `sub_001E0970` | `0x001E0970` | `__cdecl` | Despachante mestre de efeitos, som e ondas de choque de explosão |
| `sub_0013FF80` | `0x0013FF80` | `__fastcall`| Enfileira explosão na fila de 64 eventos de dano radial |
| `sub_001DA1A0` | `0x001DA1A0` | `__cdecl` | **Descarte de corpos (limpa sensores de IA, física de ragdoll e nós)** |
| `sub_001C4A90` | `0x001C4A90` | `__cdecl` | Algoritmo que escolhe o cadáver mais antigo para reciclagem |
| `sub_001ED2B0` | `0x001ED2B0` | `__thiscall`| **Dano balístico no protagonista (vtable +0x14)** |
| `sub_001ED700` | `0x001ED700` | `__thiscall`| **Dano de física / splash no protagonista (vtable +0x0C)** |
| `sub_001ED5D0` | `0x001ED5D0` | `__thiscall`| **Dano melee no protagonista (vtable +0x30)** |
| `sub_001DFA90` | `0x001DFA90` | `__thiscall`| Subtração de vida de ataque melee com teste de proteção frontal |
| `sub_00013EC0` | `0x00013EC0` | `__cdecl` | Normalização de vida por dificuldade (xmm0 = HP * mult) |
| `sub_00013F10` | `0x00013F10` | `__cdecl` | Aplicação de cura por dificuldade (actor+0x2F0 = ratio * MaxHealth) |
| `sub_001C8D20` | `0x001C8D20` | `__cdecl` | Serializador de inventário, armas equipadas e reservas |
| `sub_001EA6B0` | `0x001EA6B0` | `__fastcall`| Coleta de kit médico (+1 em `actor+0x8E1`, máximo 3) |
| `sub_001EA730` | `0x001EA730` | `__cdecl` | Uso de kit médico (-1 em `actor+0x8E1` e cura via `sub_00013F10`) |
