# Relatório de Engenharia Reversa: Missão, Triggers, Portas e Objetivos do BLACK

Data: 25/10/2026  
Status: **Comprovado diretamente no binário `out/ghidra/black.exe`, desmontagem x86 e descompilação Ghidra**  
Binário analisado: `out/ghidra/black.exe` (PE i386, Image Base = `0x00010000`, 15.001 funções)  
Mapeamento de Nível: Fase 1 — Veblensk (`assets/levels/level_mp00/LevelDat.bin`, `speech.slb`)

---

## 1. Sumário Executivo

Este documento apresenta a análise aprofundada de engenharia reversa sobre a lógica nativa de ativação de eventos da campanha no jogo *BLACK*. O objetivo é permitir que ambos os jogadores (Host e Guest) compartilhem e avancem a missão de forma cooperativa e transparente, garantindo que:
1. **Qualquer um dos dois jogadores** possa atravessar e ativar volumes de gatilho (abertura de portas, spawns de inimigos, avanços de fase e checkpoints).
2. **Portas e destrutíveis que bloqueiam progressão** abram e sincronizem suas matrizes de colisão e física em ambos os lados, evitando que o Guest fique travado atrás de passagens abertas pelo Host.
3. **Objetivos de missão** avancem e concluam com precisão matemática, documentando o layout exato dos 11 pares de chaves `uint32_t` em Veblensk e o mecanismo da barreira de saída nativa.
4. **Diálogos de rádio e falas de história (`speech.slb`)** sejam sincronizados no Guest como eventos de apresentação limpos, sem duplicação de áudio nem divergência de scripts.

---

## 2. Avaliação de Volumes de Gatilho e Injeção do Parceiro (Puppet)

### 2.1 A Arquitetura do Sistema de Triggers

O motor do *BLACK* utiliza uma arquitetura modular de eventos baseada em:
- **Gerenciador Global de Gatilhos / Registro de Ações:** Instância global em `DAT_002D45D0` (alocada em `0x0020BDCC` / `sub_001F3FC0`, tamanho `0x36` dwords / `0xD8` bytes).
- **Volumes Espaciais de Gatilho (Trigger Volumes):** Objetos instanciados no carregamento da fase (`sub_001D7AAD`, caso `0x1E`) com vtable `0x0028EB98`.
- **Despachante Central de Gatilhos:** `sub_001B7FF0`.

#### Estrutura da Vtable de Trigger Volume (`0x0028EB98`)
| Slot | Offset | Endereço | Função | Papel |
|---|---|---|---|---|
| `[0]` | `+0x00` | `0x001BA1A0` | `sub_001BA1A0` | `OnExit`: Acionado ao sair do volume; dispara chaves de saída |
| `[1]` | `+0x04` | `0x001B48A0` | `sub_001B48A0` | `OnTick`: Itera listeners encadeados |
| `[2]` | `+0x08` | `0x001BA090` | `sub_001BA090` | `OnEnter`: Acionado ao entrar no volume; dispara chaves de entrada |
| `[3]` | `+0x0C` | `0x001B4D30` | `sub_001B4D30` | `Reset`: Limpa flags de estado |
| `[4]` | `+0x10` | `0x001B4D50` | `sub_001B4D50` | Destrutor / Nop |

---

### 2.2 Desmontagem e Análise de `sub_001BA090` (OnEnter)

Endereço: `0x001BA090` (271 bytes).

```asm
001ba090:  push   ebp
001ba091:  mov    ebp,esp
001ba093:  and    esp,0xfffffff0
001ba096:  sub    esp,0x84
001ba09c:  push   ebx
001ba09d:  mov    ebx,ecx                ; ebx = ponteiro do Trigger Volume (this)
001ba09f:  mov    eax,DWORD PTR [ebx+0x20]; eax = descritor de volume da fase
; ... Cópia da matriz de transformação 4x4 (16 floats em eax+0x30) para a pilha ...
001ba162:  mov    ecx,DWORD PTR ds:0x2d12b8 ; Gerenciador de Colisão/Câmera/Espacial
001ba168:  mov    edx,DWORD PTR [ecx]
001ba16a:  lea    eax,[esp+0x24]
001ba16e:  push   eax
001ba16f:  push   0x7                    ; Tipo de consulta espacial
001ba171:  call   DWORD PTR [edx+0xc]    ; Query espacial nativa
001ba174:  mov    eax,DWORD PTR [ebx+0x20]
001ba177:  movzx  ecx,BYTE PTR [eax+0x98]; ecx = contagem de chaves de ativação
001ba17e:  mov    edx,DWORD PTR [eax+0x90]; edx = array de pares de chaves uint32_t
001ba184:  mov    eax,ds:0x2d45d0        ; eax = Trigger Manager
001ba189:  push   0x0                    ; param_3 = contexto (0)
001ba18b:  push   ecx                    ; param_2 = count
001ba18c:  push   edx                    ; param_1 = chaves
001ba18d:  call   0x1b7ff0               ; sub_001B7FF0: Despacha chaves
001ba194:  mov    BYTE PTR [ebx+0x1c],0x1; Marca volume como ATIVADO (estado = 1)
001ba199:  mov    esp,ebp
001ba19b:  pop    ebp
001ba19c:  ret    0x4
```

Em `sub_001BA1A0` (OnExit), o processo é análogo, mas lê as chaves de saída em `[eax+0x94]` (contagem em `[eax+0x99]`), chama `sub_001B7FF0` e zera `[ebx+0x1c] = 0`.

---

### 2.3 Desmontagem e Análise de `sub_001B7FF0` (Trigger Dispatcher)

Endereço: `0x001B7FF0` (1511 bytes).  
Assinatura nativa:
```cpp
void sub_001B7FF0(uint32_t* keys_array, int count, void* context_param);
// Entrada em EAX: pointer para DAT_002D45D0 (Trigger Manager)
```

O Trigger Manager (`DAT_002D45D0`) mantém múltiplos arrays encadeados de ouvintes/ações:
- `+0x00`: contagens de ouvintes (`uint16_t count_0`, `count_1`, etc.)
- `+0x48`: lista de ponteiros para ouvintes (`void** array_0`)
- `+0x4C`: lista de ponteiros para ouvintes (`void** array_1`)
- `+0x78`: lista de ouvintes adicionais

Trecho central de correspondência em `sub_001B7FF0`:
```asm
001b8017:  mov    eax,DWORD PTR [esi+0x48] ; tabela de ações
001b801a:  mov    edx,DWORD PTR [eax+ebx*4]; ação atual
001b801d:  mov    eax,DWORD PTR [edx+0x8]  ; chave low registrada na ação
001b8020:  mov    edx,DWORD PTR [edx+0xc]  ; chave high registrada na ação
; Loop de comparação com o array recebido:
001b8035:  cmp    eax,DWORD PTR [ebp+edi*8+0x0] ; compara chave low
001b8039:  jne    0x1b8059
001b803f:  cmp    edx,DWORD PTR [ebp+edi*8+0x4] ; compara chave high
001b8043:  jne    0x1b8059
; Casamento perfeito encontrado! Executa vtable slot +0x8 da ação:
001b8045:  mov    eax,DWORD PTR [esi+0x48]
001b8048:  mov    ecx,DWORD PTR [eax+ebx*4]
001b804b:  mov    eax,DWORD PTR [esp+0x28] ; param_3 (context_param)
001b804f:  mov    edx,DWORD PTR [ecx]      ; vtable da ação
001b8051:  push   eax                      ; passa context_param
001b8052:  call   DWORD PTR [edx+0x8]      ; chama Action::Execute(context)
```

---

### 2.4 Como o Motor Checa a Presença do Jogador a Cada Frame: `sub_001B8D50`

No ciclo de atualização do mundo (`sub_001F1080`, offset `+0x21A`, endereço `0x001F10B7`), o motor chama `sub_001B8D50` passando `DAT_002D45D0` em `ESI`:

```asm
001f10aa:  mov    esi,DWORD PTR ds:0x2d45d0
001f10b0:  lea    eax,[edi+0xd0]
001f10b6:  push   eax
001f10b7:  call   0x1b8d50
```

Dentro de `sub_001B8D50` (`0x001B8D50`, 149 bytes):
```asm
001b8d50:  mov    eax,DWORD PTR [esi+0x48]
001b8d54:  mov    ebx,DWORD PTR ds:0x2d45d4 ; ebx = world ([0x002D45D4])
001b8d5f:  add    ebx,0x30                  ; ebx = world + 0x30 (PROTAGONISTA LOCAL!)
; Itera volumes ativos em esi+0x48 e esi+0x4c:
001b8d70:  mov    eax,DWORD PTR [esi+0x48]
001b8d73:  mov    eax,DWORD PTR [eax+edi*4]
001b8d76:  mov    cl,BYTE PTR [eax+0x11c]   ; volume está ativo?
001b8d7c:  test   cl,cl
001b8d7e:  je     0x1b8d96
001b8d80:  cmp    DWORD PTR [eax+0x120],0x3 ; tipo de volume espacial
001b8d87:  jne    0x1b8d96
001b8d89:  mov    ecx,DWORD PTR [esi+0x48]
001b8d8c:  mov    ecx,DWORD PTR [ecx+edi*4]
001b8d8f:  mov    edx,DWORD PTR [ecx]       ; vtable do volume
001b8d91:  push   ebx                       ; PUSH world + 0x30 (LOCAL PLAYER!)
001b8d92:  push   ebp                       ; param_1
001b8d93:  call   DWORD PTR [edx+0x4c]      ; vtable slot +0x4c -> sub_001C1310
```

#### O Teste Geométrico em `sub_001C1310` (Vtable Slot `+0x4C`)
`sub_001C1310` recebe `param_2 = world + 0x30`:
1. Invoca `sub_00012600(vol + 0x1c, param_2)`:
   - A rotina `sub_00012600` realiza a multiplicação de vetor por matriz 4x4.
   - **Crucial:** Ela acessa `param_2` **apenas e exclusivamente como `float[3]`** (`pos[0] = *param_2`, `pos[1] = param_2[1]`, `pos[2] = param_2[2]`). Não dereferencia vtable nem campos internos do ator!
2. Calcula a distância Euclidiana local (`SQRT(x² + y² + z²)`).
3. Testa a Bounding Box AABB:
   ```c
   if (vol[0x50] <= local_x && local_x <= vol[0x4c] &&
       vol[0x51] <= local_y && local_y <= vol[0x4d] &&
       vol[0x52] <= local_z && local_z <= vol[0x4e])
   {
       // O JOGADOR ENTROU NO VOLUME!
       sub_001B8DF0();
       (**(code **)(*vol + 4))(param_3); // Dispara a ação do gatilho!
       vol[0x195] = 1;
       vol[0x196] = 1;
   }
   ```

---

### 2.5 Estratégia de Injeção da Posição do Parceiro (Puppet)

Como o motor nativo avalia apenas `world + 0x30` (o jogador local no Host), se o Guest for o primeiro a alcançar um gatilho de porta, corredor ou elevador, o script não dispara e o jogo trava.

#### Ponto de Injeção Comprovado: Hook em `sub_001B8D50`
Ao interceptar `sub_001B8D50` no Host:
1. Executar a rotina nativa para o jogador local (`world + 0x30`).
2. Se o Host possuir um parceiro (Guest) conectado com posição válida `puppet_pos` (`float[3]`):
   - Chamar o loop de avaliação para `puppet_pos`:
   ```cpp
   void Hook_sub_001B8D50(X86Context& ctx, uint32_t base) {
       // 1. Execução nativa para o host
       __imp__sub_001B8D50(ctx, base);

       // 2. Avaliação para o parceiro remoto (Guest)
       auto& world = game::coop::World::Get();
       if (world.IsHost() && world.HasRemotePartner()) {
           float puppet_pos[3];
           world.GetRemotePartnerPosition(puppet_pos);

           uint32_t trigger_mgr = ctx.esi; // DAT_002D45D0
           uint32_t param_1 = R32(ctx.esp + 4);

           // Itera arrays de triggers do trigger_mgr
           uint16_t count_0 = R16(trigger_mgr);
           uint32_t array_0 = R32(trigger_mgr + 0x48);
           if (array_0 && count_0 > 0) {
               for (uint16_t i = 0; i < count_0; ++i) {
                   uint32_t vol = R32(array_0 + i * 4);
                   if (vol && R8(vol + 0x11c) != 0 && R32(vol + 0x120) == 3) {
                       uint32_t vtable = R32(vol);
                       typedef void (__thiscall *TriggerEvalFn)(uint32_t this_ptr, uint32_t p1, const float* pos);
                       TriggerEvalFn eval_fn = (TriggerEvalFn)R32(vtable + 0x4C);
                       eval_fn(vol, param_1, puppet_pos);
                   }
               }
           }
       }
   }
   ```
Como `sub_001C1310` consome apenas `float pos[3]`, essa injeção é **100% segura contra falhas de segmentação (SIGSEGV)** e faz o motor acionar portas e scripts instantaneamente quando o Guest entrar na área do gatilho.

---

## 3. Portas de Script e Destrutíveis que Bloqueiam Passagens

### 3.1 Portas Destrutíveis (Tipo 3 — Shotgun / Explosão)

Em Veblensk, a barreira inicial é a porta trancada (`669C4800 / 90CD810C`):
- **Estrutura interna:** É um objeto do mundo Tipo 3 (`Destructible`), com vida inicial = 10.0f em `object + 0x1A0`.
- **Condição de Dano:** Aceita dano apenas de dispersão/escopeta (máscara de impacto `0x400 / 0x800 / 0x1000`).
- **Mecanismo de Liberação Física:**
  - Reduzir a vida a 0 **não abre a porta**.
  - O que destrava a passagem é a chamada de impacto em `sub_001E8F20`:
    1. Verifica se a vida antes do impacto já estava no limiar de destruição do estágio:
       `vida <= (1.0f - estagio[0x30]) * estagio[0x28]`.
    2. Remove o proxy de colisão estática do mundo e ativa o corpo de física dinâmica chamando `sub_001DDF50(ESI = object)`.
    3. Aplica o vetor de impulso balístico via `sub_000DCF80`:
       `EAX = body (object + 0xB4)`, `ECX = direção`, `[esp+4] = ponto de impacto`, `XMM0 = força do tiro / [0x00289B14]`.

#### Como Garantir que o Guest Não Fique Travado:
1. Quando a porta for derrubada no Host, o Host envia o evento `EventType::Destruction` com a nova vida e estágio.
2. Na thread do Guest, ao receber o estágio final ou vida zerada, invocar obrigatoriamente `sub_001DDF50(guest_object)`.
3. Isso remove a colisão estática sólida do mundo do Guest e libera o corpo rígido (`object + 0xB4`), permitindo que a replicação de matriz de pose (`ObjectMotion` via `sub_001CE6C0`) sincronize a porta aberta e o Guest atravesse sem colisões fantasmas.

---

### 3.2 Portas de Script e Mecanismos (Movers Animados)

Para portas que não são destruídas com armas, mas acionadas por script da missão:
- São configuradas em `LevelDat.bin` com ações do tipo `0x2E` e `0x30` (vtable `0x0028EE80` e `0x0028ED40`).
- Ao receber o sinal do trigger, `sub_001B3FD0` inverte o bit de estado em `entity + 0x11c` (`open = !open`).
- A rotação ou translação do mover é interpolada pelo step de animação/física do motor.
- O Host envia atualizações contínuas de matriz pelo canal `ObjectMotion` (evento `19`).
- No Guest, a função nativa `sub_001CE6C0(EAX = object, ECX = float[16])` copia a matriz do Host diretamente para a entidade e atualiza a broadphase de colisão no mesmo frame, garantindo sincronização visual e física total.

---

## 4. Avanço e Conclusão de Objetivos: `sub_001BA710` e `sub_001BA430`

### 4.1 Layout da Tabela de Objetivos na Memória

- Endereço da tabela de objetivos vivos no mundo: `world + 0x930` (`[0x002D45D4] + 0x930`).
- Contagem de objetivos da fase: `world + 0x934` (em Veblensk: 11 registros).
- Cada registro de objetivo vivo possui **12 bytes (`stride 0xC`)**:
  - `+0x00`: ponteiro para o Descritor de Objetivo (24 bytes em `LevelDat.bin`).
  - `+0x04`: contagem atual de progresso (`int progress_count`).
  - `+0x08`: estado atual (`int state`):
    - `0`: Inativo / Dormente (`Dormant`)
    - `1`: Ativo (`Active`)
    - `2`: Em Progresso (`In Progress`)
    - `3`: Concluído (`Completed`)

---

### 4.2 Layout do Descritor Nativo (24 bytes / `0x18`)

Lido a partir do offset `0x4E210` de `LevelDat.bin` (`assets/levels/level_mp00/LevelDat.bin`):
```
Offset  Tamanho  Tipo       Significado
+0x00   4 bytes  uint32_t   Chave Low (ID primário)
+0x04   4 bytes  uint32_t   Chave High (ID secundário)
+0x08   4 bytes  uint32_t   Não utilizado / Reservado (0)
+0x0C   4 bytes  uint32_t   Não utilizado / Reservado (0)
+0x10   4 bytes  uint32_t   Text ID (Hash de texto / HUD)
+0x14   1 byte   uint8_t    Target Count (Quantidade necessária para concluir)
+0x15   1 byte   uint8_t    Category Flags (Flags de categoria e tipo)
+0x16   2 bytes  uint16_t   Padding
```

#### Significado dos Bits de `Category Flags` (`+0x15`):
- **Bit 0 (`0x01`): SAÍDA DE MISSÃO / TRANSIÇÃO DE NÍVEL.**  
  Quando concluído em `sub_001BA430`, invoca imediatamente `gameplay_mode->vtable[6]` (`offset +0x18`) para encerrar a fase com vitória.
- **Bit 1 (`0x02`):** Quota secundária de destruição de alvos.
- **Bit 2 (`0x04`):** Documentos de inteligência / Reconhecimento.
- **Bit 3 (`0x08`):** Quota de destruição ambiental.
- **Bit 4 (`0x10`):** Objetivo bônus de ação especial.
- **Bit 5 (`0x20`):** Armas / Coletáveis secretos.

---

### 4.3 Mapeamento Completo dos 11 Objetivos de Veblensk (Level 1)

Valores verificados diretamente dos bytes de `assets/levels/level_mp00/LevelDat.bin` a partir de `0x4E210`:

| Índice | Chave Low (`+0x00`) | Chave High (`+0x04`) | Alvos (`+0x14`) | Flags (`+0x15`) | Hash Texto (`+0x10`) | Categoria / Descrição |
|:---:|:---:|:---:|:---:|:---:|:---:|:---|
| **0** | `0xCF11C000` | `0x8C4788B6` | 1 | `0x00` | `0x6860E12F` | Objetivo Primário 1 |
| **1** | `0xCF38D000` | `0x8C4788B6` | 1 | `0x00` | `0xF169B095` | Objetivo Primário 2 |
| **2** | `0x87E9C000` | `0x8C4788BC` | 1 | `0x00` | `0x792EC789` | Objetivo Primário 3 |
| **3** | `0x8810D000` | `0x8C4788BC` | 1 | `0x00` | `0xE0279633` | Objetivo Primário 4 |
| **4** | `0x8837E000` | `0x8C4788BC` | 1 | `0x00` | `0x9720A6A5` | Objetivo Primário 5 |
| **5** | `0x885EF000` | `0x8C4788BC` | **1** | **`0x01`** | `0x09443306` | **GATILHO DE SAÍDA / FIM DA MISSÃO** |
| **6** | `0xF261C000` | `0x8C479365` | 1 | `0x10` | `0xDE0E9C3B` | Quota Bônus Especial |
| **7** | `0x73E9C000` | `0x8C47300B` | 1 | `0x20` | `0x3EE133BA` | Intel / Coletável Oculto |
| **8** | `0x9C3C0000` | `0x8C473519` | 3 | `0x04` | `0x74EDE079` | Documentos de Reconhecimento (3 itens) |
| **9** | `0xA3C00000` | `0x8C475F27` | 3 | `0x08` | `0x387960EF` | Alvos de Destruição Tática (3 itens) |
| **10**| `0x3AE00000` | `0x91149A9F` | 11 | `0x02` | `0x99705C2C` | Destruição Secundária Geral (11 itens) |

> [!IMPORTANT]
> O objetivo índice 5 (`0x885EF000 : 0x8C4788BC`) é o **único com a flag `0x01`**. É exatamente ele que dispara a transição de saída do nível.

---

### 4.4 Mecanismo de Avanço: `sub_001BA710` e `sub_001C2290`

Quando um trigger espacial ou de destruição aciona uma ação de objetivo:
1. `sub_001B7FF0` chama a vtable de ação de objetivo (`0x0028EB2C` slot `+0x08` = `sub_001C2290`).
2. `sub_001C2290`:
   ```c
   void __fastcall sub_001C2290(int action_obj) {
       uint32_t* desc = *(uint32_t**)(action_obj + 0x20);
       char op_type = *(char*)((int)desc + 0xC);
       if (op_type == 0) {
           sub_001BA770(desc[0], desc[1], 1);          // Ativa o objetivo
       } else if (op_type == 1) {
           sub_001BA710(desc[0], desc[1], desc[2]);   // Avança / Conclui o objetivo
       }
   }
   ```
3. `sub_001BA710(key_low, key_high, text_ptr)`:
   - Verifica se o jogo está no modo Gameplay ativo (`[0x002D45F0 + 0x21070] == 0x002D45F0 + 0x20F78`).
   - Varre os 11 registros em `world + 0x930`.
   - Compara `desc->key_low == key_low && desc->key_high == key_high`.
   - Ao encontrar a correspondência, coloca o ponteiro do registro em `ESI`, o texto em `EAX` e chama `sub_001BA430()`.

---

### 4.5 Conclusão e Barreira de Saída: `sub_001BA430`

`sub_001BA430`:
1. Ignora registros dormentes (`state == 0`) ou já concluídos (`state == 3`).
2. Se `target_count == 1`:
   - Marca `state = 3` (Concluído).
   - Se `!(flags & 1)`: exibe notificação de HUD "Objective Completed" via `sub_0012C250`.
3. Se `target_count > 1`:
   - Incrementa progresso (`ESI[1]++`).
   - Se atingiu a cota: marca `state = 3` e anuncia conclusão.
4. **O Ponto Crítico de Saída da Campanha:**
   ```c
   if ((descriptor->category_flags & 1) != 0) {
       *(uint8_t*)(*extraout_EDX + 0x14) = 1;
       // Invoca vtable +0x18 do modo Gameplay ativo:
       (**(code **)(**(int **)(DAT_002D45F0 + 0x21070) + 0x18))(0);
   }
   ```
   A chamada a `vtable + 0x18` liga o bit de vitória em `gameplay_mode + 0xC`, acionando a tela de vitória e transição de nível no frame seguinte.

---

## 5. Diálogos e Áudios de Rádio (`speech.slb` / `sub_0012B8E0`)

### 5.1 O Banco de Áudio `speech.slb`

- Localização: `assets/levels/level_mp00/speech.slb` (6.944 bytes).
- Inicializado de forma assíncrona por `sub_00144730` via `sub_001F37E0`.
- Contém tabelas de ondas e metadados de diálogos de rádio identificados por **hashes de 64 bits** (`uint32_t hash_low, uint32_t hash_high`).

---

### 5.2 Despacho e Execução de Falas pelo Script

1. Ações de diálogo no script de fase usam a vtable `0x0028EE04` (instanciadas no caso `0x16` de `sub_001D7AAD`).
2. Quando acionadas via `sub_001B7FF0`, executam o slot `+0x08` = `sub_001CEB00`.
3. `sub_001CEB00` chama `sub_001CE930`.
4. `sub_001CE930`:
   ```c
   // Lê o hash de 64 bits do diálogo em descriptor + 0x48:
   uint32_t* hash_ptr = (uint32_t*)(*(int*)(this_ptr + 0x30) + 0x48);
   int cue_handle = sub_000BC260(DAT_002D0D60 + 8, hash_ptr, 0);
   if (cue_handle != 0) {
       // Configura parâmetros de reprodução e dispara áudio:
       sub_000BD490(&sound_instance, sound_params);
   }
   ```

---

### 5.3 O Barramento de Notificações (`sub_0012B8E0` e `sub_0012B790`)

- `sub_0012B8E0` formata mensagens e textos de rádio/objetivos e despacha para `sub_0012B790`.
- `sub_0012B790` é um buffer circular de 8 entradas que alimenta o HUD e as mensagens de tela.
- **Regra de Co-op estabelecida:** Mensagens prefixadas com `FE_` ou `HUD_` são notificações locais e **não** devem ser replicadas pela rede para não atribuir ações de um jogador ao outro de forma cruzada.

---

### 5.4 Arquitetura Recomendada: Sincronização como Apresentação sem Duplicação de Scripts

#### O Problema:
Se ambos os computadores executarem o script de falas de rádio simultaneamente, disparidades temporais nos gatilhos espaciais farão com que o rádio toque duas vezes, ou se sobreponha, ou corte falas em andamento no Guest.

#### A Solução:
1. **Autoridade no Host:** O Host executa o script de diálogos normalmente.
2. **Hook de Apresentação em `sub_001CE930`:**
   - No Host: Ao entrar em `sub_001CE930`, o Host obtém o par `hash_low, hash_high` em `[descriptor + 0x48]` e publica um pacote leve de rede:
     `EventType::PlaySpeech { uint32_t hash_low, uint32_t hash_high, float volume }`.
   - No Guest: Hookar `sub_001CE930` para suprimir ativações locais autônomas originadas de scripts locais.
   - Quando o Guest receber o pacote `PlaySpeech` do Host:
     Executar diretamente:
     ```cpp
     uint32_t hash[2] = { packet.hash_low, packet.hash_high };
     uint32_t cue = sub_000BC260(R32(0x002D0D60) + 8, hash, 0);
     if (cue) {
         // Dispara o som no motor de áudio local do Guest
         sub_000BD490(...);
     }
     ```
Isso garante:
- Paridade de áudio e história perfeita nos dois jogadores.
- Zero duplicação de áudio no Guest.
- Guest ouve todas as falas mesmo se estiver distante do ponto exato onde o Host acionou a fala.

---

## 6. Tabela Resumo de Endereços e Estruturas

| Símbolo / Endereço | Descrição / Função | Parâmetros / Registradores |
|---|---|---|
| `DAT_002D45D0` | Gerenciador Global de Gatilhos | `array_0` em `+0x48`, `array_1` em `+0x4C` |
| `DAT_002D45D4` | Instância Global do World | Protagonista local em `+0x30`, Objetivos em `+0x930` |
| `0x001B7FF0` | Despachante de Gatilhos | `EAX = DAT_002D45D0`, `Stack: keys_ptr, count, context` |
| `0x001B8D50` | Tick Frame de Avaliação Espacial | `ESI = DAT_002D45D0`, chama `vtable+0x4C` passando `world+0x30` |
| `0x001C1310` | Avaliador de Bounding Box / Distância | Recebe `float pos[3]` em `param_2`, avalia colisão espacial |
| `0x001BA090` | Callback `OnEnter` de Trigger Volume | `ECX = this`, `vtable = 0x0028EB98` slot `+0x08` |
| `0x001BA1A0` | Callback `OnExit` de Trigger Volume | `ECX = this`, `vtable = 0x0028EB98` slot `+0x00` |
| `0x001C2290` | Ação de Objetivo do Script | Desvia para `sub_001BA770` (ativar) ou `sub_001BA710` (concluir) |
| `0x001BA710` | Casamento de Chave de Objetivo | `Stack: key_low, key_high, text_ptr`, busca em `world+0x930` |
| `0x001BA770` | Ativação de Objetivo Dormente | `Stack: key_low, key_high, notify` |
| `0x001BA430` | Conclusão / Progresso de Objetivo | `ESI = live_record`, `EAX = text`, chama `mode+0x18` se flag `0x01` |
| `0x001CE930` | Execução de Fala de Rádio | `EDI = speech_action`, lê hash 64-bit em `[descriptor + 0x48]` |
| `0x000BC260` | Carregador de Cue em `speech.slb` | `param_1 = audio_mgr + 8`, `param_2 = hash_ptr` |
| `0x001DDF50` | Desacoplamento Físico de Destrutível | `ESI = object`, libera colisão estática para física dinâmica |
| `0x000DCF80` | Impulso de Impacto Balístico | `EAX = body (object+0xB4)`, `ECX = dir`, `XMM0 = força` |

---

*Documento gerado e validado via engenharia reversa automatizada do binário executável do jogo BLACK.*
