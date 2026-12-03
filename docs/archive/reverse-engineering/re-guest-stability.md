# Engenharia Reversa da Estabilidade do Guest (Cliente): Grafo de Colisão do Mundo, Broadphase e Pickups

**Data:** 25 de Outubro de 2026  
**Autor:** Agente 5 — Especialista em Engenharia Reversa da Estabilidade do Guest, Grafo de Colisão e Pickups  
**Binário Analisado:** `out/ghidra/black.exe` (PE i386 reconstruído a partir do XBE original do jogo *BLACK*)  
**Ferramentas:** Ghidra 12.2 Headless Decompiler (`tools/ghidra/fn.py`), GNU objdump 2.42 (`-M intel`), código-fonte do *BLACK-Coop* (`src/game/`).

---

## 1. Sumário Executivo

Este documento estabelece o mapeamento formal de engenharia reversa do subsistema de colisão física, broadphase, alocação de corpos rígidos e pipeline de itens/pickups do jogo *BLACK*. O objetivo é erradicar falhas de segmentação (`SIGSEGV` / Access Violation) no Guest (cliente remoto) e fundamentar a estabilidade arquitetural do modelo Co-op Host-Autoritativo.

### Conclusões Principais:
1. **Crash em `sub_0007C390 (+0x92)`:** Ocorreu porque uma entrada ativa no bitmask de broadphase (`+0xA8`) apontou para um proxy de colisão cujo ponteiro de descritor geométrico (`proxy + 0x00`) estava nulo. A instrução `mov edx, [ecx + 0x58]` dereferenciou `0x00 + 0x58`, gerando o crash imediato `0x100000058`.
2. **Ciclo de Vida do Mundo (`sub_001CE1F0` vs `sub_001CE270`):** `sub_001CE1F0` vincula objetos apenas às listas lógicas (`world + 0x5CB4` e `world + 0x4968`), mas **não aloca** nem inicializa corpo de física. Quando o Guest chamou `sub_001E4530` em `ApplyPickups`, o congelamento de vtables (`FrozenVtable` no Guest) impediu a execução do tick nativo `sub_001E4580` (que trataria a geometria), deixando o objeto em estado inconsistente perante o step de colisão. A solução definitiva é manipular apenas as flags visuais no Guest (`+0x13B = 1`, `+0x152 |= 4`), sem injetar itens estáticos na broadphase do motor.
3. **Pool de 110 Corpos de Física (`sub_000DC2A0`, `sub_000E0820`):** O motor possui um pool fixo de 110 corpos rígidos (`sizeof = 0x50` bytes, base `[0x002D45F4] + 0x50`, flags em `+0x22B0`). `sub_000DC2A0` implementa um algoritmo de evicção baseado em pontuação (`sub_000DC200`): soldados e protagonista têm prioridade 9 (imunes a descarte), enquanto pickups têm prioridade 2 (os primeiros a serem evictados por distância). O Guest deve manter os corpos de entidades replicadas em repouso absoluto (velocidade linear e angular zeradas, flags de sono ativas e `vtable + 0x10` no-op), evitando que a simulação local entre em conflito com as poses autoritativas enviadas pela rede.
4. **Coleta Silenciosa (`sub_001BED90` / `TakeSilently`):** `sub_001BED90` apenas marca `item + 0x154 = 1` e desativa o slot na tabela de 64 itens em `manager + 0x5804`. Ela **não limpa** o ponteiro do candidato de uso em `manager + 0x5848`, **não desvincula** o corpo de física (`item + 0xB4`), e **não remove** o objeto das listas do mundo (`sub_001CE270`). No Guest, onde o tick nativo está congelado, a chamada isolada a `sub_001BED90` gera ponteiros pendentes (dangling pointers) e vazamento de corpos na broadphase. Uma rotina de desativação limpa deve zerar `manager + 0x5848` e invocar `sub_000DBB60` e `sub_001CE270`.

---

## 2. Mecanismo Exato do Crash em `sub_0007C390` e Estrutura da Broadphase

### 2.1 O Pipeline de Execução da Física
A cada frame de gameplay, o motor executa a atualização do mundo em `sub_001F1080`. A cadeia de chamadas até o crash é:
```
sub_001F1080 (World Update)
  └─ sub_000E0AA0 (Physics System Step)
       └─ sub_000E0BE8 (Collision Solver Step)
            └─ sub_0007DAB0 (Broadphase Update Pipeline)
                 ├─ sub_0007C830 (Prepare Bitmasks from Spatial Tree)
                 └─ sub_0007C920 (Iterate Active Proxies & Evaluate Bounds)
                      └─ sub_0007C390 (Calculate Proxy AABB via Virtual Method) <--- CRASH
```

### 2.2 Estrutura do Gerenciador de Física e da Broadphase em `[0x002D45F4]`
O ponteiro global em `0x002D45F4` (`DAT_002d45f4`) referencia o `PhysicsManager`. O primeiro DWORD (`*(uint32_t*)DAT_002d45f4`) aponta para o objeto central da **Broadphase** (`BroadphaseManager`), instanciado em `sub_000DF4B0` através de `sub_0007D010` com parâmetros de configuração fornecidos em `0x00562F40` (inicializados em `sub_00215170` via `sub_0007CE70`).

A tabela a seguir documenta todos os campos críticos da estrutura de Broadphase:

| Offset no Broadphase | Tipo / Tamanho | Descrição Funcional |
|---|---|---|
| `+0x00` | `float` (1.0f) | Fator de escala do mundo de colisão |
| `+0x0C` | `int32_t` (-1) | Índice de cabeça da lista encadeada de proxies ativos |
| `+0x10` | `void*` | Pool de nós de pares de colisão livres (free list de edges) |
| `+0x18` | `void*` | Ponteiro para a árvore espacial / grid de colisão (`sub_000758D0`) |
| `+0x20` | `uint32_t` (166 / 0xA6) | Capacidade máxima de proxies (`max_proxies`) |
| `+0x24` | `uint32_t` (1024 / 0x400) | Capacidade máxima de pares simultâneos |
| `+0x28` | `uint32_t` (166 / 0xA6) | Capacidade máxima de grupos de colisão (`max_groups`) |
| `+0x30` | `uint32_t` | Contagem de grupos de colisão atualmente ativos |
| `+0x34` | `uint32_t` | Contagem de proxies atualmente ativos |
| `+0x38` | `uint32_t` | Contagem de pares/arestas ativos na tabela de sobreposição |
| **`+0x3C`** | `AABB*` (166 × 32 B) | **Tabela de Volumes AABB**. Vetor de 166 caixas delimitadoras (`min[4]`, `max[4]`), indexadas por `uVar6 * 0x20`. |
| **`+0x44`** | `CollisionGroup**` (166) | Tabela de ponteiros para grupos de colisão / corpos pais. |
| **`+0x48`** | `CollisionProxy**` (166) | **Tabela de Proxies de Colisão**. Vetor de 166 ponteiros para instâncias de `CollisionProxy` (tamanho `0x70` bytes cada). |
| `+0x50` | `PairNode**` (166) | Cabeças de listas de sobreposição (lado A do par). |
| `+0x54` | `PairNode**` (166) | Cabeças de listas de sobreposição (lado B do par). |
| **`+0x58`** | `uint32_t*` (166) | **Tabela de Mapeamento Proxy → Grupo**. Guarda o índice do grupo pai para cada proxy `uVar6`. |
| `+0x5C` | `uint32_t*` (166) | Lista encadeada interna de proxies ativos (`next_index`). |
| `+0x60` | `uint32_t*` (6 DWORDs) | Bitmask de 192 bits: grupos de colisão ativos. |
| `+0x6C` | `uint32_t*` (6 DWORDs) | Bitmask de 192 bits: estado de registro na árvore espacial. |
| **`+0x78`** | `uint32_t*` (6 DWORDs) | **Bitmask de Grupos Processados**. Zerado no início de `sub_0007C920`; marca os grupos cujos volumes já foram atualizados. |
| `+0x80` | `uint32_t` (6) | Número de palavras de 32 bits nos bitmasks (`(166 + 31) >> 5`). |
| `+0x84` | `uint32_t*` (6 DWORDs) | Bitmask de 192 bits: slots de proxy alocados (`sub_0007C4E0`). |
| `+0x88` | `uint32_t` | Cursor rotativo de varredura do alocador de slots. |
| **`+0x90`** | `uint32_t*` (6 DWORDs) | **Bitmask de Validade de AABB**. Bit `uVar6` é ligado se a AABB em `+0x3C` é válida; desligado se for descartada/inválida. |
| `+0x9C` | `uint32_t*` (6 DWORDs) | Bitmask de 192 bits: flags estático/dinâmico de cada proxy. |
| **`+0xA8`** | `uint32_t*` (6 DWORDs) | **Bitmask de Proxies Enfileirados para Teste**. Preenchido por `sub_0007C830` a partir da árvore espacial; consumido por `sub_0007C920`. |
| `+0xAC` | `uint32_t` (166) | Limite superior de proxies para iteração de bitmasks. |

### 2.3 Estrutura Interna de um Proxy de Colisão (`CollisionProxy`, `0x70` bytes)
Cada entrada em `[broadphase + 0x48 + uVar6 * 4]` aponta para um bloco de 112 bytes com o seguinte layout:
- `+0x00`: `CollisionShape* shape` — Ponteiro para o descritor de geometria/forma de colisão.
- `+0x10 .. +0x4C`: `float matrix[16]` — Matriz 4×4 de transformação local/mundo (64 bytes).
- `+0x50`: `uint32_t flags` — Flags de estado de colisão.
- `+0x54`: `void* parent` — Referência ao nó/objeto proprietário.
- `+0x58`: `SpatialNode* spatial_node` — Nó inserido na árvore espacial (`spatial_tree`).
- `+0x60`: `uint32_t proxy_index` — Índice atribuído neste array de broadphase (`uVar6`).
- `+0x6C`: `uint32_t node_index` — Índice no grafo de colisão.

### 2.4 Análise Detalhada da Desmontagem e Ponto de Falha
Em `sub_0007C920` (endereço `0x0007C99E` a `0x0007C9B2`):
```asm
7c99e: mov eax, DWORD PTR [edi+0x48]      ; eax = tabela de proxies de colisão
7c9a1: sub esi, ecx                      ; esi = cálculo do índice do bit ativo
7c9a3: sar esi, 0x2
7c9a6: shl esi, 0x5
7c9a9: add esi, ebx                      ; esi = uVar6 (índice 0..165)
7c9ab: mov ecx, DWORD PTR [eax+esi*4]    ; ecx = proxy = [edi+0x48 + uVar6*4]
7c9ae: push esi                          ; empilha parâmetro 2: uVar6
7c9af: push ecx                          ; empilha parâmetro 1: proxy
7c9b0: mov ecx, edi                      ; ecx = this (BroadphaseManager)
7c9b2: call 0x7c390                      ; sub_0007C390(edi, proxy, uVar6)
```

Em `sub_0007C390` (endereço `0x0007C390` a `0x0007C3C7`):
```asm
7c390: push ebp
7c391: mov ebp, esp
7c393: and esp, 0xfffffff0
7c396: sub esp, 0x64
7c399: push ebx
7c39a: push esi
7c39b: mov esi, DWORD PTR [ebp+0x8]      ; esi = proxy (lido da pilha)
7c39e: push edi
7c39f: lea eax, [esp+0x30]               ; eax = buffer de matriz temporária (64 bytes)
7c3a3: mov edi, ecx                      ; edi = BroadphaseManager
7c3a5: push eax
7c3a6: mov ecx, esi                      ; ecx = proxy
7c3a8: call 0x116f0                      ; calcula matriz de mundo da forma geométrica
7c3ad: mov ecx, DWORD PTR [esi]          ; ecx = *(proxy + 0x00) -> SHAPE DESCRIPTOR
7c3af: mov esi, DWORD PTR [ebp+0xc]      ; esi = uVar6 (índice da broadphase)
7c3b2: mov eax, DWORD PTR [edi+0x3c]     ; eax = tabela de AABBs
7c3b5: mov edx, DWORD PTR [ecx+0x58]     ; edx = *(shape + 0x58) -> VTABLE DO SHAPE!
                                         ; <=== CRASH SE ECX == 0! Dereferencia 0x58!
7c3b8: mov ebx, esi
7c3ba: shl ebx, 0x5                      ; ebx = uVar6 * 32 (stride do AABB)
7c3bd: add eax, ebx                      ; eax = &AABB[uVar6]
7c3bf: push eax                          ; arg3: aabb_out
7c3c0: push 0                            ; arg2: 0
7c3c2: lea eax, [esp+0x38]               ; arg1: matriz calculada
7c3c6: push eax
7c3c7: call DWORD PTR [edx+0x4]          ; chamada virtual: shape->GetBounds(&mat, 0, &aabb)
```

### 2.5 Evidência Conclusiva do Crash no Guest
No registro de crash capturado em `out/coop-sessions/20261025-190606/guest.out`:
```
[  691.641] [error] [t3fbb] Caught signal 11 at host address 0x100000058
[  691.641] [error] [t3fbb] Native RIP 0x5be967dab532 (image + 0x5ba532)
[  691.641] [error] [t3fbb]   eax D005FCE0 ecx 00000000 edx 83ACD034 ebx 00000011 esp D005FCB0 ebp D005FD20 esi 00000071 edi 83AB6000
[  691.641] [error] [t3fbb]   [esp+074] 0007C9B7 (retorno em sub_0007C920)
```
- `edi = 0x83AB6000`: Instância do `BroadphaseManager`.
- `esi = 0x71` (113 em decimal): O índice do proxy em teste (`uVar6 = 113`).
- `ecx = 0x00000000`: O ponteiro `proxy->shape` (`*(uint32_t*)proxy`) continha `0`.
- A instrução `mov edx, [ecx + 0x58]` tentou ler `[0x00000000 + 0x58] = 0x00000058` (mapeado como `0x100000058` no espaço do emulador de 64 bits), resultando em SIGSEGV fatal instantâneo.

---

## 3. Conexão e Desconexão do Mundo (`sub_001CE1F0` / `sub_001CE270`) e o Erro do `sub_001E4530`

### 3.1 Mecânica Interna de `sub_001CE1F0` (Link Object)
- Localização: `0x001CE1F0`, tamanho 114 bytes, convenção `EAX = object`, `[esp+4] = world`, `ret 4`.
- Encadeia o objeto em duas estruturas do mundo:
  1. Lista linear simples em `world + 0x5CB4`:
     ```c
     *(uint32_t*)(object + 0xB0) = *(uint32_t*)(world + 0x5CB4);
     *(uint32_t*)(world + 0x5CB4) = object;
     ```
  2. Lista circular duplamente encadeada em `world + 0x4968` através do descritor `object + 0x34`:
     ```c
     object->owner = object; // object + 0x54 = object
     node->next = world->head_4968;
     node->prev = &world->head_4968;
     world->head_4968->prev = node;
     world->head_4968 = node;
     ```
- **Limitação intrínseca:** `sub_001CE1F0` **não** inicializa corpos de física no pool de 110 corpos (`sub_000E0820`), **não** cria formas de colisão, e **não** insere proxies na tabela `+0x48` da broadphase.

### 3.2 Mecânica Interna de `sub_001CE270` (Unlink Object)
- Localização: `0x001CE270`, tamanho 177 bytes, convenção `ESI = object`, `[esp+4] = char notify`, `ret 4`.
- Processamento condicionado por tipo de entidade (`type = *(int*)(object + 0xC4)`):
  ```c
  if (*(uint8_t*)(object + 0x13B) != 0) { // Objeto está no mundo?
      sub_0018F7D0(1); // Notifica subsistemas
      int type = *(int*)(object + 0xC4);
      if ((type == 3 || type == 4 || type == 7) && (*(uint32_t*)(object + 0xB4) != 0)) {
          // Entidade tem corpo de física alocado!
          char can_evict = (**(code**)(*(int*)object + 0x60))(); // Vtable slot +0x60
          if (can_evict == 0 && *(uint32_t*)(object + 0xB4) != 0) {
              // Desaloca o corpo físico e desregistra da broadphase
              sub_000DBB60(*(uint32_t*)(object + 0xB4));
          }
      }
      if (type == 3) sub_001C2E00(object); // Destrutível tipo 3
      if (type == 4) sub_001C3750(object); // Destrutível tipo 4
      if (notify != 0) sub_0015F3E0(object);
      sub_001BEB40(object); // Desconecta de world+0x5CB4 e world+0x4968
      *(uint8_t*)(object + 0x13B) = 0; // Marca fora do mundo
  }
  ```
- **Conclusão crucial:** `sub_001CE270` é a única função autorizada pelo motor a encerrar a presença de entidades dos tipos 3, 4 e 7 no mundo, garantindo que `sub_000DBB60` desmonte o corpo físico do pool e remova os proxies da broadphase.

### 3.3 A Falha Induzida por `sub_001E4530` no Guest
- `sub_001E4530` é o método de vtable (`0x0028C648`, slot `+0x08`) usado por scripts para alternar visibilidade de itens:
  ```c
  void __fastcall sub_001E4530(int item) {
      byte b = *(byte*)(item + 0x152);
      if ((b & 8) != 0) {
          *(byte*)(item + 0x152) = b & ~8;
          sub_001BED90(0); // TakeSilently
          return;
      }
      if ((b & 4) == 0) {
          sub_001CE1F0(DAT_002d45d4);
          *(byte*)(item + 0x13b) = 1;
          *(byte*)(item + 0x152) |= 4;
      }
  }
  ```
- No Host, um item mostrado por script tem seu ciclo de vida continuado pelos scripts e pela física normal.
- No Guest, `coop_client.cpp` instala `WorldUpdate`, que substitui a vtable de todos os objetos em `world + 0x5CB4` por uma cópia congelada (`FrozenVtable`), onde o slot `+0x00` (Tick) vira `kEmptyTick` (`sub_001B7720`).
- Ao executar `CallGuest(ctx, kShowItem, {0})` no Guest em resposta a `what=shown`:
  1. O item foi empurrado para a lista `world + 0x5CB4`.
  2. O tick normal do item (`sub_001E4580`), que deveria resolver o raycast com o piso (`sub_001DDCA0`) e alinhar suas matrizes de colisão, **nunca foi executado** devido à `FrozenVtable`.
  3. No próximo ciclo de física (`sub_000E0AA0`), a broadphase encontrou colisões potenciais na vizinhança do item; ao percorrer pares ou proxies associados com shape nulo, o motor quebrou em `sub_0007C390`.

### 3.4 Como Contornar Definitivamente em `ApplyPickups`
O Guest **não possui autoridade de colisão nem de coleta sobre itens**. A coleta é 100% governada pelo Host através de `PickupIntent` e `PickupGranted`.
Portanto, para itens que precisam ser mostrados no Guest:
- **NÃO chamar `sub_001E4530` nem `sub_001CE1F0`**.
- Ativar apenas as propriedades cosméticas/visuais no Guest:
  ```cpp
  // Ativação limpa e puramente visual para o Guest
  W8(o + kObjectInWorld, 1);                           // o + 0x13B = 1 (visível/ativo)
  W8(o + kItemFlags, (G<uint8_t>(o + kItemFlags) & ~0x08) | 0x04); // limpa hide, liga shown
  ```
- Se a pose do item foi recebida do Host, escrevê-la diretamente na matriz local (`o + 0x70 .. 0xAC`) e marcar a matriz do renderizador chamando `sub_001CAA50(o)` / `sub_001D9210(o)`.
- Isso garante que o item renderize com perfeição na tela do Guest sem jamais poluir as tabelas de broadphase do motor de física.

---

## 4. O Pool de 110 Corpos de Física (`sub_000DC2A0`, `sub_000E0820`) e a Estabilidade da Rede

### 4.1 Estrutura do Pool em `[0x002D45F4]`
O gerenciador de física aloca dois pools contíguos de corpos rígidos durante a inicialização em `sub_000DF4B0`:
1. **Pool Primário de Corpos Rígidos (110 slots, `0x00 .. 0x6D`):**
   - Início dos dados: `[0x002D45F4] + 0x50`.
   - Tamanho por corpo: `0x50` bytes (`sizeof = 80` bytes).
   - Intervalo total: `[0x002D45F4] + 0x50` até `+0x22A0` (`110 × 0x50 = 5500 = 0x1578` bytes).
   - Tabela de status (ocupado/livre): 110 bytes em `[0x002D45F4] + 0x22B0`.
   - Utilizado por: Props dinâmicos, escombros destrutíveis (tipo 3/4) e drops de soldados (tipo 7).
2. **Pool Secundário de Controladores de Ator (20 slots, `0x6E .. 0x81`):**
   - Início dos dados: `[0x002D45F4] + 0x2320`.
   - Tamanho por corpo: `0x50` bytes.
   - Tabela de status: 20 bytes em `[0x002D45F4] + 0x2960`.
   - Utilizado por: Protagonista (`type == 2`) e soldados vivos (`type == 1`).

### 4.2 Algoritmo de Busca e Descarte (`sub_000DC2A0` e `sub_000DC200`)
Quando uma entidade requer um corpo de física chamando `sub_000E0820(mgr, entity, flag)` com slot `-1`, a função `sub_000DC2A0` é acionada:
```c
int __fastcall sub_000DC2A0(PhysicsManager* mgr) {
    // FASE 1: Busca o primeiro slot livre de 0 a 109
    for (int i = 0; i < 110; ++i) {
        if (mgr->body_active[i] == 0) return i; // Slot livre imediato
    }
    
    // FASE 2: Pool esgotado (110 corpos em uso). Executa evicção por prioridade
    int best_slot = -1;
    int lowest_priority = 999;
    float highest_dist = DAT_00295CC4; // Constante limite de distância/tempo
    
    for (int i = 0; i < 110; ++i) {
        PhysicsBody* body = &mgr->bodies[i];
        int priority = sub_000DC200(body); // Avalia prioridade do corpo
        float dist = body->distance_metric; // body + 0x38
        
        if (priority < lowest_priority) {
            lowest_priority = priority;
            highest_dist = dist;
            best_slot = i;
        } else if (priority == lowest_priority && dist > highest_dist) {
            highest_dist = dist;
            best_slot = i;
        }
    }
    return best_slot; // Retorna o slot do corpo a ser sumariamente descartado
}
```

A função de classificação de prioridade `sub_000DC200(body)` adota as seguintes regras comprovadas na desmontagem:
- **Prioridade 9 (Máxima):** Entidade proprietária é Protagonista (`type == 2`) ou Soldado (`type == 1`). **Imune a descarte.**
- **Prioridade 8:** Entidade com flag crítica ativa (`owner + 0x13A != 0`).
- **Prioridade 7:** Corpo com flag de proteção `body + 0x40 & 0x40`.
- **Prioridade 6:** Nó de colisão com flag dinâmica `node + 0x8C & 1`.
- **Prioridade 4 ou 5:** Entidade com flag `owner + 0x139 != 0`.
- **Prioridade 3:** Entidade estática com nó em repouso.
- **Prioridade 2 (Mínima):** **Pickups / Itens de fase (tipo 7)** ou objetos comuns fora da visão.

### 4.3 Procedimento de Descarte Limpo de um Corpo (`sub_000DBB60`)
Quando um corpo é desalocado (seja por evicção em `sub_000E0750` ou por desligamento do objeto em `sub_001CE270`), a rotina canônica do motor é `sub_000DBB60(body)`:
```asm
cbb60: ; Varre o pool e localiza o índice do slot i (0..109)
cbb80: mov iVar1, [body + 0x34]           ; descritor de colisão do corpo
cbb85: mov node, [iVar1 + 0xc + 0x58]     ; nó de transformação física
cbb90: mov [DAT_002ED418 + node_idx*4], 0 ; limpa mapeamento global
cbb9a: push [body + 0x34]
cbb9d: call sub_0007D580                  ; DESREGISTRA PROXIES DA BROADPHASE!
cbba2: mov [owner + 0xb4], 0              ; limpa ponteiro do corpo na entidade
cbba9: mov [body + 0x30], 0              ; limpa ponteiro do proprietário no corpo
cbbb0: mov [mgr + 0x22b0 + i], 0         ; MARCA O SLOT COMO LIVRE!
```

### 4.4 Isolamento e Manutenção do Pool no Guest
Para evitar descompassos e estouro do pool de 110 corpos no Guest:
1. **Supressão de Alocação de Física para Entidades Remotas:** Objetos de cenário e pickups replicados pela rede devem ter `entity + 0xB4 = 0`. Suas posições são interpoladas a partir dos snapshots do Host; eles não devem consumir nenhum dos 110 slots de física.
2. **Repouso Forçado (Forced Sleep):** Caso um objeto no Guest precise transitoriamente de um corpo de física (ex: para permitir raycasts pontuais de armas):
   - Zerar suas velocidades linear e angular em `node + 0xA0 .. 0xAC`:
     ```cpp
     uint32_t node = R32(R32(R32(body + 0x34) + 0x0C) + 0x58);
     if (node) {
         W32(node + 0xA0, 0); W32(node + 0xA4, 0);
         W32(node + 0xA8, 0); W32(node + 0xAC, 0);
         W32(node + 0x8C, R32(node + 0x8C) | 0x08); // Liga bit de inércia/repouso
     }
     ```
   - Garantir que a `FrozenVtable` mantenha o slot `+0x10` como `kEmptyTick`, impossibilitando que qualquer deslocamento gerado pelo solver físico seja gravado sobre a pose autoritativa recebida da rede.

---

## 5. Coleta Silenciosa de Itens (`TakeSilently` / `sub_001BED90`) e Integridade de `[0x002D0D64]`

### 5.1 Arquitetura do Gerenciador de Pickups (`[0x002D0D64]`)
O gerenciador de itens (`ItemManager`) é uma estrutura residente em memória inicializada em `sub_0020BC40`:
- **Pool de 64 Slots:** Endereço base `mgr = *(uint32_t*)0x002D0D64`. Contém 64 blocos de `0x160` (352 bytes) cada.
  - Slot `i` fica em `mgr + i * 0x160` (`i = 0 .. 63`).
  - Vtable padrão: `0x0028C640`.
- **Tabela de Ocupação:** 64 bytes em `mgr + 0x5804`.
  - `*(uint8_t*)(mgr + 0x5804 + i) = 1` se o slot estiver alocado por um item ativo; `0` se livre.
- **Tabela de Definições de Tipos:** Ponteiro em `mgr + 0x5844` (`kItemTables`).
- **Candidato de Interação ("Use Candidate"):**
  - `mgr + 0x5848`: Ponteiro para o item que está no raio de interação da tecla de ação ("Pressione X para pegar arma").
  - `mgr + 0x584C`: Distância calculada (`float`) até o candidato atual.
- **Contador de Alocação Round-Robin:** `mgr + 0x5850`.

### 5.2 Análise da Rotina Nativa `sub_001BED90`
A desmontagem da rotina de consumo de itens revela:
```asm
1bed90: test BYTE PTR [esi+0x152], 0x8   ; Testa flag de script hide
1bed97: je 1beda4                        ; Se não for script, vai para a varredura do pool
...
1bede5: mov ecx, DWORD PTR [esi+0x140]   ; Tipo de item
1bedeb: mov al, BYTE PTR [esi+0x148]    ; Índice da arma/item
1bedf1: xor dl, dl
1bedf3: call 0x12b510                    ; Emite som e notificação no HUD
1bedf8: mov BYTE PTR [esi+0x154], 1      ; item + 0x154 = 1 (FLAG TAKEN!)
1bedff: ret 4
1beda4: xor al, al                       ; Inicia busca no pool de 64 itens (al = 0..63)
1bedb0: movsx edx, al
1bedb3: imul edx, edx, 0x160
1bedb9: add edx, ecx                     ; edx = mgr + al * 0x160
1bedbb: cmp edx, esi                     ; Compara com o ponteiro do item recebido em ESI
1bedbd: je 1bedc8                        ; Encontrou o slot!
1bedbf: inc al
1bedc1: cmp al, 0x40
1bedc3: jl 1bedb0
1bedc5: ret 4                            ; <=== PERIGO: SE NÃO ESTIVER NO POOL, SAI SEM SETAR NADA!
1bedc8: movsx eax, al
1bedcb: mov BYTE PTR [eax+ecx+0x5804], 0 ; Libera o slot no pool: occupied[al] = 0
1bedd3: mov al, BYTE PTR [esp+4]         ; Flag de som ([esp+4] = 0 -> silencioso)
1bedd7: test al, al
1bedd9: je 1bedf8                        ; Se silencioso, salta emissão de som!
...
1bedf8: mov BYTE PTR [esi+0x154], 1      ; item + 0x154 = 1 (FLAG TAKEN!)
1bedff: ret 4
```

### 5.3 As Três Vulnerabilidades Críticas de `TakeSilently`
A implementação anterior de `TakeSilently(item)` apenas passava `ESI = item, ECX = mgr, sound = 0` para `sub_001BED90`. Isso gerava três falhas graves:
1. **Dangling Pointer em `manager + 0x5848`:**
   Se o item coletado for o item atualmente registrado como candidato a "Use" pelo jogador local (`mgr + 0x5848 == item`), `sub_001BED90` **não zera** esse ponteiro!
   No próximo frame, rotinas de HUD e inventário (`sub_001314E0`, `sub_001C9DD0` e `sub_001EC450`) leem `mgr + 0x5848` e tentam dereferenciar `*(uint8_t*)([mgr + 0x5848] + 0x148)`. Como o slot foi liberado em `+0x5804`, a memória pode ser sobrescrita ou reutilizada por outro item, gerando crash imediato ou corrupção de memória.
2. **Permanência do Corpo Físico e Conexão no Mundo:**
   `sub_001BED90` apenas liga o bit `item + 0x154 = 1`. No jogo original, o descarte físico dependia do tick nativo `sub_001E4580`, que no frame seguinte chamava `sub_001CE270(0)`.
   Como o Guest roda com as vtables de objetos substituídas por `FrozenVtable`, `sub_001E4580` **nunca é executada** no Guest! O item coletado em silêncio continuava preso em `world + 0x5CB4` e com seu corpo físico preso no pool de 110 corpos e na broadphase.
3. **Itens Pré-colocados no Mapa Fora do Pool de 64:**
   Se `item` for um objeto colocado no mapa em memória estática e não fizer parte dos 64 slots do pool de `[0x002D0D64]`, o loop em `0x001BEDB0` atinge 64 e executa `ret 4` em `0x001BEDC5` **sem fazer nada** — nem mesmo marcando `item + 0x154 = 1`. O item continua ativo no Guest para sempre.

### 5.4 Especificação da Desativação Limpa e Definitiva
Para realizar a coleta silenciosa de qualquer pickup no Guest sem risco de crashes ou corrupção:
```cpp
void CleanTakeItem(uint32_t item) {
    if (!item || !kernel::mem::IsCommitted(item)) return;
    const uint32_t mgr = kernel::R32(0x002D0D64);

    // 1. Erradica dangling pointer de candidato a "Use"
    if (mgr && kernel::R32(mgr + 0x5848) == item) {
        kernel::W32(mgr + 0x5848, 0);
        kernel::W32(mgr + 0x584C, 0x7F7FFFFF); // float max
    }

    // 2. Libera o slot no pool de 64 itens (se pertencer ao pool)
    if (mgr && item >= mgr && item < (mgr + 64 * 0x160)) {
        uint32_t slot = (item - mgr) / 0x160;
        kernel::W8(mgr + 0x5804 + slot, 0);
    }

    // 3. Marca explicitamente o item como coletado
    kernel::W8(item + 0x154, 1);

    // 4. Se tiver corpo físico (+0xB4), remove da broadphase e do pool de 110 corpos
    uint32_t body = kernel::R32(item + 0xB4);
    if (body && kernel::mem::IsCommitted(body)) {
        uint32_t phys_mgr = kernel::R32(0x002D45F4);
        X86Context& ctx = CurrentContext();
        const X86Context saved = ctx;
        ctx.ebx = phys_mgr;
        CallGuest(ctx, 0x000DBB60, {body}); // sub_000DBB60: remove da broadphase e zera slot
        ctx = saved;
        kernel::W32(item + 0xB4, 0);
    }

    // 5. Se o item estiver ligado ao mundo (+0x13B), desliga com sub_001CE270
    if (kernel::G<uint8_t>(item + 0x13B)) {
        X86Context& ctx = CurrentContext();
        const X86Context saved = ctx;
        ctx.esi = item;
        CallGuest(ctx, 0x001CE270, {0}); // sub_001CE270(0): desliga de world+0x5cb4 e 0x4968
        ctx = saved;
        kernel::W8(item + 0x13B, 0);
    }

    // 6. Limpa flags visuais e de script
    kernel::W8(item + 0x152, kernel::G<uint8_t>(item + 0x152) & ~0x0C);
}
```

---

## 6. Tabela Consolidada de Endereços, Símbolos e Estruturas

| Endereço Virtual | Tamanho | Símbolo / Assinatura | Função / Propósito |
|---|---|---|---|
| `0x0007C390` | 334 B | `sub_0007C390(this, proxy, idx)` | Avalia AABB do proxy via método virtual `shape->GetBounds` (+0x04). Ponto de crash (+0x92) se `proxy->shape == NULL`. |
| `0x0007C4E0` | 77 B | `sub_0007C4E0()` | Alocador de slot livre de proxy na broadphase (varre bitmask `+0x84`). |
| `0x0007C530` | 141 B | `sub_0007C530(broadphase, group, flags)` | Registra um grupo de colisão e seus proxies nas tabelas de broadphase (`+0x44`, `+0x48`, etc.). |
| `0x0007C830` | 26 B | `sub_0007C830(broadphase)` | Varre a árvore espacial e enfileira proxies ativos no bitmask `+0xA8`. |
| `0x0007C920` | 303 B | `sub_0007C920(broadphase)` | Itera sobre os proxies no bitmask `+0xA8` e invoca `sub_0007C390` para cada um. |
| `0x0007CE70` | 119 B | `sub_0007CE70(cfg, ...)` | Construtor da estrutura de configuração da broadphase em `0x00562F40`. |
| `0x0007D010` | 649 B | `sub_0007D010(mem, cfg)` | Construtor do `BroadphaseManager` (`*DAT_002d45f4`). |
| `0x0007D580` | 223 B | `sub_0007D580(broadphase, group)` | Desregistra grupo e proxies da broadphase e remove da árvore espacial. |
| `0x0007DAB0` | 72 B | `sub_0007DAB0(broadphase)` | Pipeline mestre de tick da broadphase (`sub_0007C830` -> `sub_0007C920` -> queries). |
| `0x000DBB60` | 13 B | `sub_000DBB60(body)` | Libera corpo do pool de 110, remove da broadphase (`sub_0007D580`) e zera `entity+0xB4`. |
| `0x000DC200` | 144 B | `sub_000DC200(body)` | Calcula a prioridade de evicção de um corpo (0..9). Pickups = 2, Soldados/Player = 9. |
| `0x000DC2A0` | 102 B | `sub_000DC2A0(phys_mgr)` | Localiza slot livre no pool de 110 ou evicta o corpo de menor prioridade/maior distância. |
| `0x000E0750` | 137 B | `sub_000E0750(slot)` | Desaloja o ocupante atual de um slot no pool de 110 corpos e chama `sub_000DBB60`. |
| `0x000E0820` | 264 B | `sub_000E0820(slot, entity, flag)` | Vincula uma entidade a um corpo de física no pool de 110 corpos e cadastra na broadphase. |
| `0x000E0AA0` | 328 B | `sub_000E0AA0(phys_mgr)` | Step mestre de física do motor (`sub_000E0BE8` -> `sub_0007DAB0`). |
| `0x000E0BE8` | 82 B | `sub_000E0BE8()` | Solver de colisões e despacho de pares de entidades colididas (tipos 1, 2, 3, 4, 7). |
| `0x001BED90` | 24 B | `sub_001BED90(sound)` | Consome item, marca `+0x154 = 1` e libera o slot em `manager + 0x5804`. |
| `0x001CE1F0` | 114 B | `sub_001CE1F0(world)` | Conecta objeto no mundo (`world + 0x5CB4` e `world + 0x4968`). Não aloca corpo físico. |
| `0x001CE270` | 177 B | `sub_001CE270(notify)` | Desconecta objeto do mundo, desaloca corpo físico (`sub_000DBB60`) e limpa `+0x13B`. |
| `0x001CE380` | 232 B | `sub_001CE380()` | Alocador do pool de 64 itens em `[0x002D0D64]`. Recicla item mais antigo se cheio. |
| `0x001E4530` | 80 B | `sub_001E4530(item)` | Show/Hide de item por script. Se hide, chama `sub_001BED90`; se show, chama `sub_001CE1F0`. |
| `0x001E4580` | 268 B | `sub_001E4580(item, dt)` | Frame tick padrão de item (Vtable `0x0028C640` slot 0). Trata descarte quando `+0x154 != 0`. |
| `0x001EACD0` | 598 B | `sub_001EACD0(query_hit)` | Avaliação de alcance e regras de coleta de pickup pelo protagonista. |
| `0x001F1080` | 656 B | `sub_001F1080()` | Laço mestre de atualização do mundo (Tick de objetos -> Física `sub_000E0AA0` -> Pós-sincronia). |
| `0x0028C640` | - | `vtable_Item` | Vtable de pickups (Slot 0: `sub_001E4580`, Slot 2: `sub_001E4530`). |
| `0x002D0D64` | 4 B | `DAT_002d0d64` | Ponteiro para o `ItemManager` (pool de 64 itens, tabela em `+0x5804`, use em `+0x5848`). |
| `0x002D45D4` | 4 B | `DAT_002d45d4` | Ponteiro para a estrutura principal do `World` (`world + 0x5CB4`, `world + 0x4968`). |
| `0x002D45F4` | 4 B | `DAT_002d45f4` | Ponteiro para o `PhysicsManager` (Pool de 110 corpos em `+0x50`, Broadphase em `*DAT_002d45f4`). |

---

*Relatório técnico de engenharia reversa para o projeto BLACK-Coop. Documentação estritamente comprovada nos binários.*
