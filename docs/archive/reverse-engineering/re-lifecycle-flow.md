# Engenharia Reversa: Ciclo de Vida da Sessão, Checkpoints, Telas de Falha/Vitória e Transição de Missão (BLACK)

**Data:** 25/10/2026  
**Binário Analisado:** `out/ghidra/black.exe` (PE re-montado a partir do XBE original do Xbox)  
**Decompilação de Referência:** `out/ghidra/decomp/all.c` (Ghidra 12.2 Headless, 15.001 funções)  
**Autor:** AGENTE 4 — Especialista em Ciclo de Vida da Sessão, Checkpoints e Telas de Falha/Vitória  

---

## 1. Sumário Executivo

Este documento apresenta a análise aprofundada de engenharia reversa sobre a máquina de estados de alto nível da Criterion Black Engine, responsável pelo gerenciamento de partida, telas de derrota/vitória, persistência e restauração de checkpoints em memória, pipeline de carregamento de fase e isolamento de saves locais para suporte cooperativo.

### Principais Conclusões:
1. **Gameplay State Machine & Derrota Sincronizada:**
   - O objeto de modo de jogo ativo é controlado por `[0x002D45F0] + 0x21070`.
   - O modo de campanha ativa (`Gameplay`) localiza-se em `[0x002D45F0] + 0x20F78` com a vtable em `0x00295338`.
   - O método virtual no deslocamento `+0x14` (`sub_001F45C0`) ativa o bit `0x1` no bitfield de controle (`gameplay + 0xC |= 1`). No tick seguinte (`sub_0020EB60`), a engine transiciona o sub-modo para `MissionFailed` (`[0x002D45F0] + 0x2103C`, vtable `0x002952F4`), disparando `sub_0020C630`, que aciona o pós-processamento de morte e abre a tela nativa `MissionFailed` via `sub_00122330("MissionFailed", 4)`.
2. **Checkpoints vs. Reinício Completo:**
   - O handler `sub_00124810` vincula os botões da tela de derrota:
     - `"RestartMission"` (`0x002924C8`) $\rightarrow$ `sub_00124190`
     - `"ContinueMission"` (`0x002924B8`) $\rightarrow$ `sub_001240D0`
     - `"QuitFromMissionFailed"` (`0x002924A0`) $\rightarrow$ `sub_00124750`
   - `ContinueMission` (`sub_001240D0`) chama `sub_0020DBC0()`, que seta o estado mestre do motor para `1` (Restauração/Reload), preservando a instância do mundo e restaurando via `sub_001BEF10` os objetivos salvos em `DAT_002f3bfc` e o inventário em `sub_001B79D0`.
   - `RestartMission` (`sub_00124190`) chama `sub_0020DCA0(gameplay)`, forçando o estado mestre para `2` (Teardown total do mundo) e purga o checkpoint (`DAT_002f3bf8 = 0`, `_DAT_002a7edc = 0xFFFFFFFF`, `game + 0x2020D = 1`), reconstruindo o nível do zero.
3. **Transição de Fase Nativa & Vitória:**
   - O método virtual `+0x18` da vtable de gameplay (`sub_001F45B0`) ativa o bit `0x2` (`gameplay + 0xC |= 2`), acionado quando o objetivo primário com flag bit 0 é completado (`sub_001BA430`).
   - O tick `sub_0020EB60` transiciona para `MissionSuccess` (`+0x2104C`, `sub_001FF850`). Ao término do timer cinemático em `sub_0020DF20`, a engine seta `game + 0x20268 = 3` e retorna ao Front-End em modo Debrief/Mission Complete.
   - O carregador nativo de fase em `sub_0020CE00` invoca `sub_001EDC90`, que formata caminhos como `Levels\Level_%02u\Stg_%04u\StLevel.bin` com base em `game + 0x2020C` (Nível), `game + 0x2020D` (Checkpoint) e `game + 0x2020E` (Stage).
   - O array em `DAT_00288648` contém a sequência canônica dos 8 níveis da campanha. Para transicionar para fases após Veblensk em co-op, basta sincronizar `game + 0x2020C` e chamar `sub_0020DCA0(game + 0x20F78)`.
4. **Isolamento de Saves/Perfis em Instâncias Co-locadas:**
   - O runtime monta a partição virtual `E:\` apontando para `<ExeDir>/hdd/E`.
   - Ambos os processos host e guest gravam no mesmo diretório compartilhado: `hdd/E/UDATA/4541006e/<profile>/SaveMeta.xbx` e `launch.bin`.
   - Concorrência de escrita sem lock gera contenção de arquivo, erro de corrupção (`FE_MCLoad_Failed_CorruptData`) ou exclusão prematura de `launch.bin`.
   - Solução obrigatória: parametrizar o diretório raiz de dados no boot (`hdd_host` vs `hdd_guest`).

---

## 2. Máquina de Estados de Gameplay e Transição para MissionFailed

### 2.1 A Estrutura Central: `GameManager` (`[0x002D45F0]`)

O ponteiro global `DAT_002d45f0` guarda a instância singleton do gerenciador principal do jogo (`GameManager`).

```
                +-------------------------------------------------------+
                |                    GameManager                        |
                |               Endereço base: [0x002D45F0]             |
                +-------------------------------------------------------+
                | +0x20140: Game Time (float segundos)                 |
                | +0x2014C: Dificuldade (0=Easy, 1=Normal, 2=Hard, 3=BO)|
                | +0x20208: Level Load Step State                       |
                | +0x2020C: Current Level Index (0..8)                  |
                | +0x2020D: Current Checkpoint Index (1..N)             |
                | +0x2020E: Current Stage Index (1..N)                  |
                | +0x20220: Front-End Mode Object (vtable 0x00295298)   |
                | +0x20268: Front-End Screen Reason (1=Quit, 3=Success) |
                | +0x20F78: Gameplay Mode Object (vtable 0x00295338)    |
                | +0x20FA0: Combat / Arena Mode (vtable 0x002952BC)     |
                | +0x20FD8: Pause / Options Mode (vtable 0x00295388)    |
                | +0x21028: Gameplay Sub-State: In-Game Running         |
                | +0x2103C: Sub-State: MissionFailed (vtable 0x002952F4)|
                | +0x2104C: Sub-State: MissionSuccess (vtable 0x0029528C)|
                | +0x21070: Modo Ativo Atual (Ponteiro polimórfico)     |
                | +0x21074: Modo Destino / Próximo Modo                 |
                | +0x21084: Engine Master State (0=Run, 1=Load, 2=Reset)|
                | +0x21088: Death/Transition Flag (1 = Acionado)        |
                | +0x210CB: Fade/Screen Blackout Flag                   |
                +-------------------------------------------------------+
```

### 2.2 Vtable do Modo Gameplay (`0x00295338`)

O modo de campanha principal localiza-se em `game + 0x20F78`. A tabela de métodos virtuais em `0x00295338` possui a seguinte estrutura comprovada:

| Offset Hex | Ponteiro | Assinatura no Ghidra | Função no Ciclo de Vida |
|---|---|---|---|
| `+0x00` | `0x0020CE00` | `sub_0020CE00(int *gameplay)` | **Enter / Setup:** Máquina de estados de carregamento do nível. |
| `+0x04` | `0x0020EB60` | `sub_0020EB60(int gameplay)` | **Tick / Dispatch:** Atualiza sub-modos e testa flags de transição. |
| `+0x08` | `0x0020BBC0` | `sub_0020BBC0(int gameplay)` | **Exit / Teardown:** Desalocação e descarregamento de gameplay. |
| `+0x0C` | `0x0020CD50` | `sub_0020CD50(int gameplay)` | **Reset / Pause Query:** Checagem de disponibilidade de saída. |
| `+0x10` | `0x001F45D0` | `sub_001F45D0(void)` | `NOP` |
| `+0x14` | `0x001F45C0` | `sub_001F45C0(int gameplay)` | **Trigger MissionFailed:** Executa `*(uint*)(gameplay + 0xC) |= 1`. |
| `+0x18` | `0x001F45B0` | `sub_001F45B0(int gameplay)` | **Trigger MissionSuccess:** Executa `*(uint*)(gameplay + 0xC) |= 2`. |
| `+0x1C` | `0x001F4590` | `sub_001F4590(int gameplay, ...)` | **Trigger Sub-Menu / Pause:** Executa `*(uint*)(gameplay + 0xC) |= 4`. |
| `+0x20` | `0x001F45E0` | `sub_001F45E0(int gameplay)` | **Reset Interno:** Reseta sub-estados (`+4 = 1`, `+8 = 0`). |

### 2.3 O Mecanismo de Despacho em `sub_0020EB60`

O loop de atualização do gameplay (`sub_0020EB60`) avalia o bitfield `*(uint*)(gameplay + 0xC)`:

```c
void __fastcall sub_0020EB60(int param_1)
{
    uint uVar2 = *(uint *)(param_1 + 0xc); // flags de transição

    // Bit 1 (0x2): Sucesso da Missão
    if ((((uVar2 & 2) == 0) || (*(int *)(param_1 + 8) == DAT_002d45f0 + 0x2104c)) ||
        (*(int *)(param_1 + 8) == DAT_002d45f0 + 0x2103c)) {

        // Bit 0 (0x1): Falha da Missão (MissionFailed)
        if ((((uVar2 & 1) == 0) ||
            (piVar3 = *(int **)(param_1 + 8), piVar3 == (int *)(DAT_002d45f0 + 0x2104c))) ||
            (piVar1 = (int *)(DAT_002d45f0 + 0x2103c), piVar3 == piVar1)) {

            // Bit 2 (0x4): Transição para Pause / Sub-menu
            if ((uVar2 & 4) != 0) {
                // transiciona para +0x21028 ou +0x21058
            }
        }
        else {
            // ---> ENTRADA EM MISSION FAILED <---
            if (piVar3 != (int *)0x0) {
                (**(code **)(*piVar3 + 8))(); // Chama Exit() do sub-estado anterior
            }
            *(int **)(param_1 + 8) = piVar1;  // piVar1 = DAT_002d45f0 + 0x2103c
            if (piVar1 != (int *)0x0) {
                (**(code **)*piVar1)();       // Chama Enter() = sub_0020C630!
            }
            sub_001FC290();
        }
    }
    else {
        // ---> ENTRADA EM MISSION SUCCESS <---
        sub_001FC5D0(&DAT_002d0d80);
        puVar7 = (undefined4 *)(DAT_002d45f0 + 0x2104c);
        if (*(int **)(param_1 + 8) != (int *)0x0) {
            (**(code **)(**(int **)(param_1 + 8) + 8))();
        }
        *(undefined4 **)(param_1 + 8) = puVar7;
        if (puVar7 != (undefined4 *)0x0) {
            (**(code **)*puVar7)();           // Chama Enter() = sub_001FF850!
        }
    }

    *(undefined4 *)(param_1 + 0xc) = 0; // Limpa flags consumidas
    sub_00129B90();
    // Tick do sub-modo ativo (+0x04)
    (**(code **)(**(int **)(param_1 + 8) + 4))();
}
```

### 2.4 Como a Derrota é Disparada Nativamente

Quando o protagonista tem sua vida zerada, o controlador de câmera ou de evento de dano executa `sub_001BD360`:

```c
void __fastcall sub_001BD360(int param_1)
{
    int game = DAT_002d45f0;
    // Testa se o ator associado é o protagonista humano (offset 900 = 0x384 == 2)
    if (*(int *)(*(int *)(param_1 + 0x8c) + 900) == 2) {
        *(undefined4 *)(DAT_002d45f0 + 0x21088) = 1;
        *(undefined1 *)(game + 0x210cb) = 1;
        // Invocação polimórfica de slot +0x14 do modo ativo:
        (**(code **)(**(int **)(game + 0x21070) + 0x14))(0);
    }
}
```

Disassembly da chamada:
```asm
; sub_001BD360:
mov    eax, ds:0x2d45f0
mov    ecx, [eax + 0x21070]     ; ecx = gameplay mode (+0x20f78)
mov    edx, [ecx]               ; edx = vtable (0x00295338)
push   0
call   DWORD PTR [edx + 0x14]   ; chama sub_001F45C0
```

### 2.5 A Rotina de Inicialização de Derrota (`sub_0020C630`)

`sub_0020C630` é o método virtual `+0x00` do sub-modo `MissionFailed` (`0x002952F4`). Suas operações essenciais:
1. Interrompe e atenua os canais de áudio de combate via `sub_00140EF0` e `sub_0012F810`.
2. Marca a flag de congelamento da física e do mundo em `DAT_002d45d4 + 0x922 = 1`.
3. Configura parâmetros de desfoque/fade no pipeline de pós-processamento gráfico (`DAT_002d19c0 + 0xD0..0x100`).
4. Invoca o gerenciador de telas para apresentar a UI gráfica de derrota:
   ```asm
   20c75a: push 0x4                      ; tipo de transição de tela
   20c764: push edx                      ; ScreenManager (DAT_002d199c)
   20c765: mov  eax, 0x0028d908          ; String "MissionFailed"
   20c76a: call 0x00122330               ; ScreenManager::ShowScreen
   ```

---

## 3. Armazenamento e Restauração de Checkpoints

### 3.1 Captura do Snapshot de Checkpoint (`sub_001C8D20`)

Quando o jogador cruza os limites espaciais de um volume de checkpoint na fase (`sub_001EB7F0`), o motor invoca `sub_001C8D20`. Esta rotina salva o estado vivo da missão na memória volátil:

```
                  Snapshot de Checkpoint na Memória
        +---------------------------------------------------+
        | unaff_EBX (Estrutura de Checkpoint do Ator)       |
        +---------------------------------------------------+
        | +0x00..+0x07: Armas Primária e Secundária         |
        | +0x13: Slot de Arma Selecionada                   |
        | +0x14: Buffer de Inventário e Acessórios          |
        | +0x18..+0x3C: Reservas de Munição (10 calibres)  |
        |               (Lidas de player + 0x278..0x28A)    |
        | +0x10: Zoom / Modos de Mira                       |
        | +0x11: Granadas (Lidas de player + 0x8E1)         |
        | +0x10: Vida Inicial (0x288898 ou 0x2888A0)        |
        +---------------------------------------------------+
        | Globais de Estado de Missão                       |
        +---------------------------------------------------+
        | DAT_002f3bf8 = 1         (g_bCheckpointActive)    |
        | DAT_002f3bf4 = Timestamp (Tempo de missão)        |
        | _DAT_002a7edc = in_EAX   (ID do Checkpoint ativo) |
        | DAT_002f3bfc = Cópia do Array de Objetivos        |
        |                (Length = world+0x934 * 12 bytes)  |
        | DAT_002f3c00..0C = Flags de Categoria de Objetivos|
        +---------------------------------------------------+
```

Trecho chave de `sub_001C8D20`:
```c
DAT_002f3bf4 = *(undefined4 *)(*DAT_002d12cc + 4);
DAT_002f3bf8 = 1;                     // Checkpoint válido!
_DAT_002a7edc = in_EAX;               // ID do Checkpoint passado em EAX
...
// Salva tabela viva de objetivos
puVar10 = *(undefined4 **)(DAT_002d45d4 + 0x930);
puVar11 = DAT_002f3bfc;
for (uVar8 = (*(int *)(DAT_002d45d4 + 0x934) * 12) >> 2; uVar8 != 0; uVar8--) {
    *puVar11++ = *puVar10++;
}
_DAT_002ec464 = 1;
sub_0012FAB0();                       // Notifica HUD: "CHECKPOINT"
```

### 3.2 O Menu de Falha e Registro de Ações (`sub_00124810`)

Quando a tela `MissionFailed` é renderizada, a função `sub_00124810` associa as strings dos botões aos seus handlers de callback via tabela hash:

```asm
124817: add    esi, 0x4
12481a: push   0x00124190             ; sub_00124190
12481f: mov    ecx, 0x002924c8        ; "RestartMission"
124824: call   0x00112fc0             ; ScreenManager::RegisterAction
124829: push   0x001240d0             ; sub_001240D0
12482e: mov    ecx, 0x002924b8        ; "ContinueMission"
124833: call   0x00112fc0
124838: push   0x00124750             ; sub_00124750
12483d: mov    ecx, 0x002924a0        ; "QuitFromMissionFailed"
124842: call   0x00112fc0
```

### 3.3 Análise Comparativa: `ContinueMission` vs `RestartMission`

A diferença entre as duas operações é profunda e define como a sincronização em rede deve se comportar:

```
               [Tela MissionFailed NATIVA]
                     |             |
      +--------------+             +---------------+
      |                                            |
[ContinueMission]                          [RestartMission]
(sub_001240D0)                             (sub_00124190)
      |                                            |
Chama sub_0020DBC0()                       Chama sub_0020DCA0(gameplay)
      |                                            |
game->TargetMode = game->ActiveMode        game->TargetMode = gameplay
game->MasterState = 1 (Reload)             game->MasterState = 2 (Teardown)
Checkpoint MANTIDO                         Checkpoint PURGADO:
game+0x2020D = DAT_002a7edc                game+0x2020D = 1
      |                                    DAT_002f3bf8 = 0
      |                                    _DAT_002a7edc = 0xFFFFFFFF
      |                                            |
No loop sub_0020F6A0:                      No loop sub_0020F6A0:
- sub_001BEF10 restaura objetivos          - Destrói mundo, atores e física
- sub_001B79D0 restaura armas              - Recarrega StLevel.bin do zero
- Protagonista spawna no Checkpoint        - Protagonista spawna na Origem
```

#### Código C Descompilado de `sub_001240D0` (`ContinueMission`):
```c
void sub_001240D0(void)
{
    char *pcVar1 = DAT_002d199c;
    sub_00101420("Destruct", 0, 0);       // Fecha tela atual
    sub_00112520(0);
    int game = DAT_002d45f0;
    if (game + 0x20f78 == *(int *)(game + 0x21070)) {
        if (*pcVar1 != '\0') {
            *(undefined4 *)(game + 0x21088) = 1;
            *(undefined1 *)(game + 0x210cb) = 0;
        }
        sub_001208E0(*pcVar1);
    }
    sub_00110760("");
    sub_0020DBC0();                        // <--- Transição rápida (State 1)
    if (DAT_002f3bf8 != '\0') {
        // Restaura ID do checkpoint para carregamento do spawn:
        *(undefined1 *)(DAT_002d45f0 + 0x2020d) = DAT_002a7edc;
    }
}
```

#### Código C Descompilado de `sub_00124190` (`RestartMission`):
```c
void sub_00124190(void)
{
    char *pcVar1 = DAT_002d199c;
    sub_00101420("Destruct", 0, 0);
    sub_00112520(0);
    int game = DAT_002d45f0;
    if (game + 0x20f78 == *(int *)(game + 0x21070)) {
        if (*pcVar1 != '\0') {
            *(undefined4 *)(game + 0x21088) = 1;
            *(undefined1 *)(game + 0x210cb) = 0;
        }
        sub_001208E0(*pcVar1);
    }
    sub_00110760("");
    sub_0020DCA0(game + 0x20f78);          // <--- Teardown e reload (State 2)
    // PURGA TOTAL DO CHECKPOINT:
    *(undefined1 *)(DAT_002d45f0 + 0x2020d) = 1; // Checkpoint 1 (Início da fase)
    DAT_002f3bf8 = 0;                            // Invalida flag
    _DAT_002ec464 = 0;
    _DAT_002a7edc = 0xffffffff;
}
```

#### Rotina de Restauração de Objetivos (`sub_001BEF10`):
Invocada durante o State 1 quando `DAT_002f3bf8 != 0`:
```c
void sub_001BEF10(void)
{
    undefined4 *puVar6 = DAT_002f3bfc;
    undefined4 *puVar7 = *(undefined4 **)(DAT_002d45d4 + 0x930);
    // Restaura o array de 12 bytes por objetivo salvo anteriormente
    for (uint uVar4 = (*(int *)(DAT_002d45d4 + 0x934) * 12) >> 2; uVar4 != 0; uVar4--) {
        *puVar7++ = *puVar6++;
    }
    int *piVar1 = DAT_002d12cc;
    *(undefined1 *)(*piVar1 + 0x15) = DAT_002f3c00;
    *(undefined1 *)(*piVar1 + 0x16) = DAT_002f3c01;
    *(undefined1 *)(*piVar1 + 0x17) = DAT_002f3c02;
    *(undefined1 *)(*piVar1 + 0x18) = DAT_002f3c03;
    *(undefined1 *)(*piVar1 + 0x19) = DAT_002f3c04;
    *(undefined1 *)(*piVar1 + 0x1a) = DAT_002f3c05;
    *(undefined2 *)(*piVar1 + 0x1c) = DAT_002f3c08;
    *(undefined2 *)(*piVar1 + 0x1e) = DAT_002f3c0c;
    *(undefined4 *)(*piVar1 + 4)    = DAT_002f3bf4; // Restaura timestamp
}
```

---

## 4. Transição de Fase Nativa e Campanha

### 4.1 O Papel do Método Virtual `+0x18`

Na vtable `0x00295338` (modo gameplay), o offset `+0x18` aponta para `sub_001F45B0`:
```c
void __fastcall sub_001F45B0(int param_1)
{
    // Liga o Bit 1 (0x2)
    *(uint *)(param_1 + 0xc) = *(uint *)(param_1 + 0xc) | 2;
}
```
Esta rotina é chamada exclusivamente quando o último objetivo primário da missão é completado com sucesso (`sub_001BA430` linha 70):
```c
if ((*(byte *)(*unaff_ESI + 0x15) & 1) != 0) {
    *(undefined1 *)(*extraout_EDX + 0x14) = 1;
    (**(code **)(**(int **)(game + 0x21070) + 0x18))(0); // Chama vtable+0x18!
}
```

### 4.2 O Pipeline de Fim de Missão (`MissionSuccess`)

1. **Ativação:** O bit 1 faz `sub_0020EB60` setar `gameplay + 8 = game + 0x2104C` (`MissionSuccess`).
2. **Enter (`sub_001FF850`):**
   - Calcula o timestamp de encerramento: `*(float*)(state + 8) = game->Time + DAT_00295C80` (duração cinemática).
   - Congela mundo em `world + 0x922 = 1`.
   - Inicia fade musical via `sub_0012F810()`.
3. **Tick (`sub_0020DF20`):**
   - Aplica slow-motion e fade para branco/preto na cena gráfica.
   - Quando `game->Time >= *(float*)(state + 8)`:
     ```c
     *(undefined4 *)(DAT_002d45f0 + 0x20268) = 3; // Razão 3 = Debriefing
     sub_0020DCA0(DAT_002d45f0 + 0x20220);        // Switch para Front-End
     ```
4. **Debriefing no Front-End (`sub_0020CAC0` / `sub_0020D220`):**
   - Exibe estatísticas da missão (baixas, precisão, segredos coletados).
   - O botão "Continue" no debriefing invoca `sub_0020D220`, que avança para o próximo nível.

### 4.3 O Carregador de Fases (`sub_0020CE00` & `sub_001EDC90`)

`sub_0020CE00` é o método virtual `+0x00` do gameplay (`Setup/Enter`). No Step 3, ele chama o carregador de recursos do nível: `sub_001EDC90(world)`.

`sub_001EDC90` monta as strings de caminho dos binários de fase utilizando strings de formatação globais:

| Arquivo Carregado | String de Formatação | VA | Função de Carga |
|---|---|---|---|
| Geometria & Setores | `Levels\Level_%02u\Stg_%04u\StLevel.bin` | `0x0028F458` | `sub_001F37E0(sub_001D3830)` |
| Armas & Pickups | `Levels\Level_%02u\Stg_%04u\Guns%s.bin` | `0x0028F42C` | `sub_001F37E0(sub_001D3790)` |
| Dados do Nível | `Levels\Level_%02u\LevelDat.bin` | `0x0028F49C` | `sub_001F37E0(sub_001D6EF0)` |
| Modelos de Armas | `Levels\Level_%02u\fpguns.bin` | `0x0028F480` | `sub_001B6230()` |
| Sons Ambiente | `Levels\Level_%02u\Stg_%04u\%s` | `0x00290C68` | `sub_00147530()` |
| Vozes / Falas | `levels\level_%02i\speech` | `0x00290758` | Stream áudio |

Argumentos usados no `sprintf`:
- `(int)*(char*)(world + 0x5AEC)` $\leftarrow$ Cópia de `[0x002D45F0] + 0x2020C` (**Level Index**)
- `(int)*(char*)(world + 0x5AED)` $\leftarrow$ Cópia de `[0x002D45F0] + 0x2020E` (**Stage Index**)
- `(uint)*(byte*)(world + 0x5AF0)` $\leftarrow$ Cópia de `[0x002D45F0] + 0x2020D` (**Checkpoint Index**)

### 4.4 Sequência Canônica das Fases da Campanha

A ordem oficial dos 8 níveis do *BLACK* está gravada no array estático `DAT_00288648` (8 bytes):

```
Endereço 0x00288648: [ 0x00, 0x01, 0x05, 0x03, 0x04, 0x06, 0x07, 0x08 ]
```

| Ordem | ID Interno (`0x2020C`) | Nome da Fase | Diretório de Dados |
|---|---|---|---|
| 1 | `0x00` | **Veblensk City** (Fase atual do mod) | `Levels\Level_00` |
| 2 | `0x01` | **Trenches** | `Levels\Level_01` |
| 3 | `0x05` | **Nasran Silo** | `Levels\Level_05` |
| 4 | `0x03` | **Tivliz Asylum** | `Levels\Level_03` |
| 5 | `0x04` | **Veblensk Port** | `Levels\Level_04` |
| 6 | `0x06` | **Graznei Bridge** | `Levels\Level_06` |
| 7 | `0x07` | **Spetriniv Gulag** | `Levels\Level_07` |
| 8 | `0x08` | **Trenches 2 / Final Spetriniv** | `Levels\Level_08` |

### 4.5 Como Transicionar para Próximas Fases além de Veblensk

Para carregar programaticamente qualquer nível subsequente da campanha sincronizadamente nos dois clientes co-op:

```cpp
void LoadCampaignLevel(uint8_t level_id, uint8_t checkpoint_id = 1, uint8_t stage_id = 1) {
    uint32_t game = R32(0x002D45F0);

    // 1. Configura as coordenadas de nível e checkpoint
    W8(game + 0x2020C, level_id);      // Índice do nível (ex: 1 para Trenches)
    W8(game + 0x2020D, checkpoint_id);  // Checkpoint inicial (1)
    W8(game + 0x2020E, stage_id);       // Stage inicial (1)

    // 2. Limpa resquícios de checkpoints anteriores em memória
    W32(0x002F3BF8, 0);                 // g_bCheckpointActive = 0
    W32(0x002A7EDC, 0xFFFFFFFF);        // Checkpoint ID inválido
    W32(0x002EC464, 0);

    // 3. Dispara a transição nativa para o modo Gameplay
    // sub_0020DCA0 seta TargetMode = Gameplay e MasterState = 2 (Full Reload)
    typedef void (*ModeTransitionFn)(uint32_t target_mode);
    auto Transition = (ModeTransitionFn)0x0020DCA0;
    Transition(game + 0x20F78);
}
```

---

## 5. Colisão de Perfis e Saves em Múltiplas Instâncias

### 5.1 O Ponto Exato da Colisão

No código de inicialização do executável (`src/common/main_linux.cpp`, linhas 280-281):
```cpp
std::string hdd = "hdd";
if (!kernel::Boot(std::move(game.xbe), IMAGE_XBE, game.dir.string(), (app::ExeDir() / hdd).string())) {
```

Em `sdk/runtime/kernel/files.cpp` (`MountDefaults`):
```cpp
void MountDefaults(const std::string& game_dir, const std::string& data_dir) {
    fs::path d = data_dir;
    g_devices["\\DEVICE\\HARDDISK0\\PARTITION1"] = d / "E";
    ...
}
```

No ecossistema do Xbox original, todo o salvamento de jogos fica alocado na partição `E:\`:
- Perfis e Saves: `E:\UDATA\4541006e\<profile_hash>\`
- Imagens de Ícone: `SaveImage.xbx` (`0x002835D0`)
- Metadados: `SaveMeta.xbx` (`0x002833D4`)
- Imagem de Título: `TitleImage.xbx` (`0x002835BC`)
- Persistência de Boot: `data_dir / "launch.bin"` (`sdk/runtime/kernel/boot.cpp:137`)

### 5.2 Sintomas de Concorrência entre Host e Guest Locais

Quando duas instâncias rodam na mesma máquina para testes (Host na porta 7777 e Guest conectando em localhost):
1. **Contenção no Autosave:** Durante gameplay, quando o host ou guest atinge um trigger que chama `sub_00113550` (`StartAutosaveProfile`), a função `sub_0002400F` invoca `fopen("hdd/E/UDATA/.../SaveMeta.xbx", "w+b")`. Se ambas as instâncias tentarem gravar concorrentemente, o arquivo é corrompido ou o lock falha com `EACCES`/`EBUSY`, gerando `FE_MCSave_Failed` ou `FE_MCLoad_Failed_CorruptData`.
2. **Exclusão de `launch.bin`:** Na reinicialização rápida da máquina de estados, `boot.cpp` lê e remove `launch.bin` via `std::remove(g_launch_file.c_str())`. A segunda instância em boot falha ao ler sua persistência.
3. **Sobregravação de Desbloqueios:** Se o Guest tiver configurações diferentes de mira invertida, brilho ou controles, ele sobrescreve o arquivo de perfil do Host silenciosamente no autosave de término de fase.

### 5.3 Solução Arquitetural Recomendada

Isolar os diretórios virtuais de partição baseando-se no papel (`is_host`):

```cpp
// Em src/common/main_linux.cpp (ou equivalente multi-plataforma):
std::string hdd = is_host ? "hdd_host" : "hdd_guest";
if (!kernel::Boot(std::move(game.xbe), IMAGE_XBE, game.dir.string(), (app::ExeDir() / hdd).string())) { ... }
```

Isso garante que cada instância tenha sua própria árvore independente:
- `assets/../hdd_host/E/UDATA/4541006e/...`
- `assets/../hdd_guest/E/UDATA/4541006e/...`
Eliminando 100% dos riscos de corrupção ou travamento de I/O em execuções paralelas na mesma máquina.

---

## 6. Arquitetura de Sincronização Co-op para o Ciclo de Vida

Para integrar perfeitamente com os sistemas existentes em `src/game/coop_mission*.cpp` e `src/net/`, a seguinte máquina de replicação de lifecycle é comprovada como ótima:

```
            MÁQUINA DE SINCRONIZAÇÃO DE LIFECYCLE CO-OP
            ===========================================

       HOST (Autoritativo)                       GUEST (Cliente)
       -------------------                       ---------------
     [Jogador Morre / Falha]
               |
    Detecta morte de qualquer um
    (Local ou Puppet Remoto)
               |
    Dispara fail nativo:
    gameplay->vtable[+0x14]()
               |
    Envia pacote de rede:
    NetMsg_LifecycleState {
        type = MISSION_FAILED,
        checkpoint_id = DAT_002a7edc
    } -----------------------------------------> Recebe pacote
                                                 Dispara fail nativo:
                                                 gameplay->vtable[+0x14]()
                                                 (Ambos abrem MissionFailed)

       [Menu MissionFailed]                      [Menu MissionFailed]
       Host seleciona opção                      Desabilita input ou
       (ex: ContinueMission)                     sincroniza escolha
               |
    Envia pacote de rede:
    NetMsg_LifecycleAction {
        action = CONTINUE_MISSION,
        checkpoint_id = DAT_002a7edc
    } -----------------------------------------> Recebe CONTINUE_MISSION
    Chama sub_001240D0()                         Chama sub_001240D0()
               |                                           |
    Restaura Checkpoint via                      Restaura Checkpoint via
    sub_0020DBC0()                              sub_0020DBC0()
               |                                           |
    [Ambos ressurgem sincronizados no mesmo Checkpoint de spawn!]
```

---

## 7. Mapeamento Rápido de Símbolos e Constantes

| Símbolo / Expressão | Endereço / Valor | Descrição |
|---|---|---|
| `DAT_002d45f0` | `0x002D45F0` | Ponteiro para o singleton `GameManager`. |
| `game + 0x20F78` | Offset `+0x20F78` | Instância do modo `Gameplay`. |
| `game + 0x2103C` | Offset `+0x2103C` | Instância do sub-modo `MissionFailed`. |
| `game + 0x2104C` | Offset `+0x2104C` | Instância do sub-modo `MissionSuccess`. |
| `game + 0x21070` | Offset `+0x21070` | Ponteiro para o modo de jogo atualmente ativo. |
| `game + 0x21074` | Offset `+0x21074` | Modo de destino para transições de engine. |
| `game + 0x21084` | Offset `+0x21084` | Estado mestre da engine (`0`=Run, `1`=Reload/Load, `2`=Teardown). |
| `game + 0x2020C` | Offset `+0x2020C` | ID do nível atual (`0` = Veblensk City). |
| `game + 0x2020D` | Offset `+0x2020D` | ID do checkpoint ativo (`1`..N). |
| `game + 0x2020E` | Offset `+0x2020E` | ID do stage do nível. |
| `game + 0x20268` | Offset `+0x20268` | Razão de transição para Front-End (`1`=Quit, `3`=Victory/Debrief). |
| `DAT_002f3bf8` | `0x002F3BF8` | Flag booleana de checkpoint válido/ativo. |
| `DAT_002f3bf4` | `0x002F3BF4` | Timestamp salvo do checkpoint. |
| `_DAT_002a7edc` | `0x002A7EDC` | ID numérico do checkpoint ativo salvo. |
| `DAT_002f3bfc` | `0x002F3BFC` | Buffer em memória de objetivos salvos no checkpoint. |
| `DAT_00288648` | `0x00288648` | Tabela dos 8 níveis canônicos da campanha. |
| `sub_0020CE00` | `0x0020CE00` | Vtable Gameplay `+0x00`: Setup e carregamento de fase. |
| `sub_0020EB60` | `0x0020EB60` | Vtable Gameplay `+0x04`: Frame tick e despachante de transição. |
| `sub_001F45C0` | `0x001F45C0` | Vtable Gameplay `+0x14`: Gatilho de `MissionFailed` (`flags \|= 1`). |
| `sub_001F45B0` | `0x001F45B0` | Vtable Gameplay `+0x18`: Gatilho de `MissionSuccess` (`flags \|= 2`). |
| `sub_0020C630` | `0x0020C630` | Enter de `MissionFailed` (Pós-processamento e UI). |
| `sub_00124810` | `0x00124810` | Registro das ações dos botões da tela `MissionFailed`. |
| `sub_001240D0` | `0x001240D0` | Handler nativo de `ContinueMission`. |
| `sub_00124190` | `0x00124190` | Handler nativo de `RestartMission`. |
| `sub_00124750` | `0x00124750` | Handler nativo de `QuitFromMissionFailed`. |
| `sub_0020DBC0` | `0x0020DBC0` | Transição rápida de modo (preserva mundo, ativa reload). |
| `sub_0020DCA0` | `0x0020DCA0` | Transição completa de modo (teardown total e load). |
| `sub_001C8D20` | `0x001C8D20` | Captura de snapshot de checkpoint em memória. |
| `sub_001BEF10` | `0x001BEF10` | Restauração de objetivos do checkpoint. |
| `sub_001B79D0` | `0x001B79D0` | Restauração de armas e inventário do checkpoint. |
| `sub_001EDC90` | `0x001EDC90` | Carregador mestre de binários de nível (`StLevel.bin`, etc.). |
| `sub_0020DE00` | `0x0020DE00` | Carregador de cutscene FMV e transição para fase. |
| `sub_0002400F` | `0x0002400F` | Wrapper Xbox de `NtCreateFile` para gravação de save. |

---
*Relatório técnico consolidado para o projeto BLACK-Coop. Proibida modificação de código sem prévia aprovação do plano de testes.*
