# Arquitetura Técnica e Plano Diretor de Implementação: BLACK-Coop 100% Funcional

**Projeto:** BLACK-Coop (Port Nativo C++ para PC com XboxXBE-Recomp)  
**Autor:** Arquiteto Chefe de Sistemas e Engenharia de Rede  
**Data:** 25 de Outubro de 2026  
**Status:** **Aprovado para Implementação Baseado em Evidências de Engenharia Reversa (Ghidra)**  
**Documentos de Referência:**
- `docs/COOP-RE-GHIDRA-DESCOBERTAS.md`
- `docs/re-weapons-combat.md`
- `docs/re-ia-targeting.md`
- `docs/re-mission-triggers.md`
- `docs/re-lifecycle-flow.md`
- `docs/re-guest-stability.md`

---

## 1. Sumário Executivo e Visão Geral da Arquitetura

O projeto *BLACK-Coop* visa entregar a experiência de campanha cooperativa completa para dois jogadores no jogo *BLACK* (Criterion Games / Electronic Arts, 2006), recompilado estaticamente para execução nativa em plataformas modernas de PC via ecossistema *XboxXBE-Recomp*.

As análises aprofundadas de engenharia reversa no binário executável (`out/ghidra/black.exe`, 15.001 funções descompiladas) comprovaram categoricamente que o motor proprietário (*RenderWare / Criterion Black Engine*) foi desenhado com forte acoplamento estático para um único jogador humano local (`world + 0x30`). Contudo, o motor possui subsistemas modulares extremamente determinísticos — como tabelas de alvos de IA com slots abstratos (`ai_manager + 0xFB4`), despachantes genéricos de eventos de gatilho (`sub_001B7FF0`), pools estáticas de projéteis e corpos rígidos, e uma máquina de estados de alto nível polimórfica (`GameManager`).

### 1.1 O Paradigma Arquitetural: Host-Autoritativo com Cliente Espelhado (Guest)
Para viabilizar o co-op sem reescrever a física interna ou a inteligência artificial do jogo, adota-se o modelo **Host-Autoritativo**:
- **Host (Servidor / Jogador 1):**
  - Mantém o mundo ativo (`DAT_002D45D4`), o solver de física e broadphase (`DAT_002D45F4`), o grafo de colisão e octree.
  - Executa a IA inimiga completa (`ai_manager = [0x002D1988]`), tomadas de decisão tática e sensores de visão.
  - Avalia autoritativamente o cumprimento de objetivos, gatilhos de fase (`DAT_002D45D0`), script e abertura de portas.
  - Governa os pools de entidades, contagem de munição/vida real e despacha snapshots compactados de estado (30 Hz).
  - Instancia e governa o corpo físico/visual do parceiro remoto (**Puppet / Pawn**).
- **Guest (Cliente / Jogador 2):**
  - Executa sua instância local do jogo para fins de renderização gráfica, feedback de câmera e controles locais do protagonista.
  - Possui o tick de atualização de objetos do mundo e da IA **congelado** (`FrozenVtable`), operando como um renderizador e preditor visual responsivo.
  - O protagonista local do Guest colide com o cenário estático para andar, subir escadas e agachar com física nativa imediata (sem latência de input).
  - Reporta sua pose corporal (`x, y, z`, yaw, pitch, estado de animação e arma ativa) a 30 Hz para o Host via pacotes UDP leves.
  - Submete intenções de disparo (`HitIntent`), arremesso de projéteis (`FireProjectile`) e coleta de itens (`PickupIntent`) para validação e execução autoritativa no Host.

---

## 2. Trade-offs de Rede e Balística: Granadas, Projéteis Pesados e Sensação de Disparo

O combate no *BLACK* é caracterizado pela intensidade visceral de destruição ambiental e balística pesada. O design de rede para armas e projéteis deve balancear a responsividade imediata (sensação tátil do jogador remoto) com a estrita autoridade do servidor (integridade da simulação de destruição e dano).

```mermaid
sequenceDiagram
    autonumber
    actor Guest as Jogador Convidado (Guest)
    participant GW as Motor Local do Guest
    participant Net as Camada de Rede (UDP)
    participant HW as Motor do Host (Autoritativo)
    actor Host as Servidor / Jogador 1 (Host)

    Note over Guest,GW: Disparo de Granada ou RPG
    Guest->>GW: Pressiona Botão de Arremesso/Disparo
    GW->>GW: Inicia Animação 1P Local Instantânea
    GW->>GW: Decrementa HUD local (actor+0x286 / pente)
    GW->>GW: Emite Áudio Local de Disparo / Pino
    
    GW->>Net: Envia NetMsg_FireProjectile (origem, vetor, tipo, seed)
    Net->>HW: Entrega Pacote ao Host
    
    Note over HW: Validação e Spawn Autoritativo
    HW->>HW: Valida Inventário e Cooldown do Parceiro
    HW->>HW: Injeta na Pool Real (sub_001DD000 ou sub_001E35F0)
    HW->>HW: Simula Balística, Gravidade e Quiques Físicos
    HW->>HW: Detonação (sub_001E3680 / sub_001E0970)
    HW->>HW: Dano Radial (sub_0013FF80) destrói cenários e atinge IA
    
    HW->>Net: Transmite Snapshot de Entidades e EventType::Explosion
    Net->>GW: Entrega ao Guest
    GW->>GW: Toca FX de Explosão, Partículas e Shake de Tela
    GW->>Guest: Inimigos caem em ragdoll e cenários quebram sincronizadamente
```

### 2.1 Análise Comparativa dos Modelos de Rede para Projéteis

| Critério | Simulação Física Concorrente nos Dois Lados | Predição Local Pura no Guest | Host Autoritativo com Predição Cosmética (Arquitetura Escolhida) |
|---|---|---|---|
| **Determinismo Balístico** | **Péssimo:** Diferenças em floating point, atrasos de frame e quiques na geometria fazem a granada ir para lados diferentes. | **Nulo:** O Guest destrói objetos que continuam inteiros no Host; a IA não morre no Host. | **Total:** Apenas uma trajetória física real existe (no Host). O resultado é 100% determinístico. |
| **Sensação do Jogador (Feel)**| Boa localmente, mas frustrante ao ver descompasso de explosão e dano. | Instantânea, mas causa desync catastrófico em segundos. | **Excelente:** Feedback tátil instantâneo no Guest (animação, som e HUD), enquanto o projétil voa no Host. |
| **Custo de CPU / Rede** | Alto (duplicação de física e reconciliação constante). | Médio. | **Baixo:** Apenas 1 pacote de disparo emitido e posições compactadas na replicação comum. |
| **Risco de Crash** | **Extremo:** O Guest precisaria gerenciar proxies na broadphase local (`sub_0007C390`). | Alto. | **Zero:** O Guest não aloca corpos dinâmicos de física na broadphase. |

### 2.2 Ciclo Interno das Granadas de Mão (`Pool 1`)
- **Ponto de Ignição Nativo:** `sub_001E8830` captura o evento de animação `param_1 = 0x95228000`, `param_2 = 0x73063d2f`.
- **Decremento Real de Granadas:** `actor + 0x286` (uint16_t, reserva tipo 7, máximo 9).
  > *Nota de Correção Arquitetural:* Documentos antigos supunham que `controller + 0x8E1` guardava granadas. Ghidra comprovou que `0x8E1` é o contador de **Health Packs** (máximo 3).
- **Capacidade do Pool:** `[0x002D1998]` gerencia 32 slots de `0x120` bytes cada. Flags de ocupação em `+0x3700`.
- **Fábrica de Spawn:** `sub_001DD000(matrix, velocity, tipo=3, cooked=0)`.
- **Fusível:** `slot + 0xDC` armazena o tempo em segundos (padrão 3,5 s).
- **Detonação:** `sub_001E3680` invoca `sub_001E0970` com poder de impacto `0x43b60000` (**`364.0f`**) e enfileira dano radial em `sub_0013FF80`.

### 2.3 Projéteis Pesados: Foguetes de RPG-7 e Granadas de M203 (`Pool 2`)
- **Capacidade do Pool:** 16 slots em `[0x002D1998] + 0x2400`. Flags em `manager + 0x3720`.
- **Disparo:** `sub_001E35F0(manager, matrix, velocity, sound1, sound2)`.
- **Detonação:** `sub_001E34C0` invoca `sub_001E0970` com poder de destruição maciça `0x43DD0000` (**`442.0f`**), raio ampliado e impulso balístico nos corpos ao redor.

### 2.4 Especificação do Pacote de Disparo Remoto (`NetMsg_FireProjectile`)
```cpp
#pragma pack(push, 1)
enum class ProjectileKind : uint8_t {
    HandGrenade = 0,
    RpgRocket   = 1,
    M203Grenade = 2
};

struct NetMsg_FireProjectile {
    uint8_t        header;          // PacketType::FireProjectile
    ProjectileKind kind;
    uint8_t        weapon_wire_id;  // ID do catálogo de armas
    float          origin[3];       // Posição de saída (cano da arma / mão)
    float          direction[3];    // Vetor frontal de mira
    float          velocity[3];     // Vetor de impulso inicial aplicado
    uint32_t       client_time_ms;  // Timestamp local para compensação de lag
};
#pragma pack(pop)
```

---

## 3. Inteligência Artificial: O Stub Controller, Percepção e Targeting do Parceiro

No motor do *BLACK*, os soldados inimigos não buscam diretamente ponteiros soltos de atores. Eles consultam a tabela global de slots de percepção do `ai_manager` (`[0x002D1988]`) e o slot de time (`TeamRecord` do Time 1). Para que a IA inimiga mire, persiga e atire contra o parceiro remoto sem causar falha de segmentação (`SIGSEGV`), uma estrutura de emulação formal deve ser introduzida.

```
       ESTRUTURA DA PERCEPÇÃO DA IA DO BLACK NO HOST
+---------------------------------------------------------------+
| ai_manager = [0x002D1988]                                     |
|                                                               |
|  +0xFA8: Máscara 32-bit de ocupação (bit i = ocupado)         |
|  +0xFAC: Tabela de 32 slots de percepção (stride 12 bytes)    |
|          Slot 0: [Kind: 0 (Actor), ActorPtr: HostPlayer]      |
|          Slot 1: [Kind: 0 (Actor), ActorPtr: Puppet (Guest)]  | <--- REGISTRO CO-OP
|                                                               |
|  +0x22C40: TeamRecord Time 0 (Aliados/Líder = HostPlayer)     |
|  +0x22C44: TeamRecord Time 1 (Inimigos)                       |
|            +0x2C: Índice do Alvo Global de Esquadrão          |
|                                                               |
|  +0x2B00: 16 Controladores de Soldados Inimigos               |
|           Cada Soldado possui Sensor em controller + 0x160    |
|           (3 slots de memória imediata com pontuação)         |
+---------------------------------------------------------------+
```

### 3.1 Anatomia das Armadilhas Técnicas do Stub Controller

A implementação do `StubController` no corpo do parceiro (`puppet_actor + 0x324`) possui armadilhas de baixo nível que, se ignoradas, geram instabilidade catastrófica:

#### Armadilha 1: Tamanho de Alocação e Out-of-Bounds Reads
- **Risco:** O passo nativo de um controlador de IA na tabela em `ai_manager + 0x2B00` é de **`0x1FE0` bytes (8.160 bytes)**. Funções da engine como `sub_00193CF0` (cálculo de utilidade), `sub_001B63C0` (reação a dano), e `sub_001AB6B0` acessam offsets profundos como `+0x280`, `+0x554`, `+0x704` e `+0x768`. Alocar uma estrutura menor (ex: 256 bytes) gera leitura fora dos limites (out-of-bounds), causando `SIGSEGV` em páginas de memória não mapeadas.
- **Solução Arquitetural:** O `StubController` deve ser declarado estaticamente com tamanho exato de `0x1FE0` bytes, com alinhamento de 16 bytes (`alignas(16)`), e preenchido integralmente com zeros e sentinelas na inicialização.

#### Armadilha 2: Corrupção de Pilha por Vtable Sintética Incorreta (Stack Misalignment)
- **Risco:** Quando o motor invoca callbacks de eventos no controlador do ator através da sua vtable, ele utiliza convenções de chamada com parâmetros na pilha. Por exemplo:
  - `OnDamage` (`vtable[3]`, offset `+0x0C`): recebe 7 argumentos empilhados (`28 bytes`). A rotina chamadora espera convenção `__thiscall`, onde a função chamada desempilha os argumentos com `ret 0x1C`!
  - `OnEvent` (`vtable[4]`, offset `+0x10`): recebe 4 argumentos empilhados (`16 bytes`), esperando `ret 0x10`.
  - `OnNotify` (`vtable[5]`, offset `+0x14`): recebe 3 argumentos empilhados (`12 bytes`), esperando `ret 0x0C`.
  - Se colocarmos um gadget genérico `ret` (`0xC3`) em `OnDamage`, a pilha não será limpa. O registrador `ESP` ficará desbalanceado em 28 bytes na volta, corrompendo o frame do chamador e gerando um crash imprevisível pouco depois.
- **Solução Arquitetural:** Utilizar gadgets nativos do executável que executem o desempilhamento estrito:
  ```cpp
  alignas(16) static const uint32_t s_stub_vtable[16] = {
      0x001BD2F0, // [0] +0x00: Tick (ret)
      0x001BD2F0, // [1] +0x04: OnAttach (ret)
      0x001BD2F0, // [2] +0x08: OnDetach (ret)
      0x001D5B66, // [3] +0x0C: OnDamage (ret 0x1c) -> Limpa 7 argumentos da pilha!
      0x001CC923, // [4] +0x10: OnEvent (ret 0x10)  -> Limpa 4 argumentos da pilha!
      0x001BDC3D, // [5] +0x14: OnNotify (ret 0x0c) -> Limpa 3 argumentos da pilha!
      0x001BD2F0, // [6..15]: ret simples
      0x001BD2F0, 0x001BD2F0, 0x001BD2F0,
      0x001BD2F0, 0x001BD2F0, 0x001BD2F0,
      0x001BD2F0, 0x001BD2F0, 0x001BD2F0
  };
  ```

#### Armadilha 3: Dereferência de Hierarquia de Ossos e Nós Espaciais
- **Risco:** Em `sub_00193B90`, antes de disparar, o soldado traça um raio de visibilidade contra a cabeça do alvo. Ele obtém as coordenadas lendo a matriz do osso do crânio em `*(actor + 0x328) + bone_offset`. Se `actor + 0x328` for nulo, haverá crash imediato.
- **Solução Arquitetural:** O puppet do parceiro no Host é instanciado através da fábrica de soldados do jogo (`World::CreatePartnerBody`), garantindo que a hierarquia esquelética (`actor + 0x328`) e a caixa de colisão de visibilidade da IA (`actor + 0x344`) estejam alocadas no motor. A cada snapshot de 30 Hz recebido do Guest, as matrizes de juntas são atualizadas pela rotina de pose.

#### Armadilha 4: Isolamento Estrito do Tick Nativo da IA
- **Risco:** Se o motor tentar processar a máquina de estados comportamental (FSM) de um soldado sobre o puppet, tentará ler diretivas de patrulha e ordens de esquadrão, corrompendo as poses recebidas da rede.
- **Solução Arquitetural:** O `StubController` é alocado em memória isolada fora do array `ai_manager + 0x2B00`. No cabeçalho do stub, `stub + 0x88 = 0` (flag inativa para o laço `sub_001B3420`), assegurando que o motor nunca processe IA sobre o corpo do parceiro.

#### Armadilha 5: Configuração de Classe e Prevenção de Fogo Amigo
- **Classe do Protagonista (`stub + 0x90 = 2`):** Permite que o sensor de inimigos em modo 1 (`sub_001A7BD0`) aceite o puppet como protagonista humano válido.
- **Sentinela de Sub-controlador (`stub + 0x554 = -1`):** Evita que rotinas de propagação de dano em `sub_001B63C0` dereferenciem índices de sub-máquinas de estado.
- **Identificação de Time (`puppet_actor + 0x39C = 0`):** Define o puppet no Time 0 (Aliados). A validação de tiro amigo em `sub_001A7930` rejeita soldados do mesmo time, impedindo que soldados aliados atirem contra o parceiro, enquanto os inimigos (Time 1) atacam-no com prioridade máxima.

### 3.2 Estratégia Anti-Starvation de Alvos na IA
Para que os soldados não fiquem "presos" alvejando exclusivamente o Host ou exclusivamente o Guest:
1. **Injeção Idempotente nos Sensores:** A função nativa `sub_001A7930(sensor, slot_index, priority)` é idempotente (verifica se o alvo já existe na memória imediata do soldado antes de alocar).
2. A cada tick de frame no Host, o mod oferece ambos os slots para os 16 soldados ativos:
   ```cpp
   sub_001A7930(soldier_sensor, host_ai_slot, 0);
   sub_001A7930(soldier_sensor, puppet_ai_slot, 0);
   ```
3. O algoritmo utilitário nativo da Criterion (`sub_0019F6E0`) pontua automaticamente os alvos com base em distância Euclidiana, linha de visão desobstruída e perigo iminente. Inimigos próximos ao parceiro concentram fogo nele; inimigos próximos ao Host combatem o Host. A experiência cooperativa flui de maneira 100% dinâmica e orgânica.

---

## 4. Triggers Espaciais, Portas e Sincronização de Objetivos

### 4.1 O Despacho de Gatilhos Espaciais (`sub_001B8D50` e `sub_001C1310`)
No laço de atualização do mundo (`sub_001F1080`), o motor executa `sub_001B8D50` passando hardcoded o jogador local (`world + 0x30`). A avaliação geométrica é executada por `sub_001C1310` (vtable slot `+0x4C` do volume), que testa a posição contra os limites da Bounding Box AABB do volume.

### 4.2 O Desafio da Concorrência e Duplicação (Race Condition / Double Trigger)
Se o Host simplesmente duplicar a chamada de avaliação para a posição do Guest a cada frame, surgem dois riscos operacionais:
1. **Double-Trigger no Mesmo Frame:** Se ambos os jogadores cruzarem a entrada da área no mesmo instante, o volume executaria sua ação duas vezes (ex: acionando duas vezes a fábrica de spawn de soldados, duplicando o número de inimigos da fase, ou tocando o mesmo diálogo de rádio em eco).
2. **Fechamento Prematuro de Passagem (`OnExit`):** Se um gatilho abre uma porta quando o jogador está dentro e fecha quando sai (`sub_001BA1A0`), e o Jogador 1 sai da sala enquanto o Jogador 2 ainda está coletando munição, o volume fecharia a porta na cara do parceiro, prendendo-o.

### 4.3 Algoritmo de Hysteresis e Curto-Circuito Lógico (Dual-Presence Filter)

A semântica cooperativa correta é modelada através de uma máquina de estados de presença dupla com filtro de histerese:

$$\text{Presença Co-op} = \text{Inside}(P_1) \lor \text{Inside}(P_2)$$

```
                                MÁQUINA DE ESTADOS DO TRIGGER CO-OP
                             +---------------------------------------+
                             |              ESTADO: FORA             |
                             | (vol + 0x1C = 0, vol + 0x195 = 0)     |
                             +---------------------------------------+
                                        |                 ^
      Entrada de QUALQUER jogador       |                 | Saída de AMBOS os jogadores
      (Inside(P1) || Inside(P2))        |                 | (!Inside(P1) && !Inside(P2))
                                        v                 |
                             +---------------------------------------+
                             |             ESTADO: DENTRO            |
                             | (vol + 0x1C = 1, vol + 0x195 = 1)     |
                             | Ação do Gatilho Disparada (1 ÚNICA VEZ)|
                             +---------------------------------------+
                                        |                 |
                                        +-----------------+
                                         Ignora avaliações adicionais
                                         enquanto qualquer um permanecer
```

#### Regras de Implementação no Hook de `sub_001B8D50`:
1. **Curto-Circuito Pré-Avaliação:** Antes de avaliar o Jogador 2 contra um volume, checar se o volume já se encontra no estado ativo (`vol + 0x1C != 0` ou `vol + 0x195 != 0`). Se já estiver ativo, a avaliação é suprimida imediatamente.
2. **Filtro de One-Shot:** Volumes com flag de destruição após disparo (`vol + 0x11C == 0`) são marcados em uma bitmask estática do mod, garantindo que suas ações jamais sejam executadas mais de uma vez por missão.
3. **Desativação Segura de Saída (`OnExit`):** O callback de saída só é despachado quando ambos os jogadores tiverem suas coordenadas geométricas atestadamente fora da caixa delimitadora (`AABB`).

### 4.4 Portas Destrutíveis e Movers de Script
- **Portas Destrutíveis (Tipo 3):** Em fases como Veblensk, a porta inicial (`669C4800 / 90CD810C`) possui 10 HP e resiste a disparos leves. O arrombamento é governado por `sub_001E8F20`, que invoca `sub_001DDF50` para remover a colisão estática do mundo e ativar a física dinâmica antes de aplicar o impulso balístico `sub_000DCF80`.
  - **Sincronia no Guest:** Ao receber o evento de destruição do Host, o Guest invoca compulsoriamente `sub_001DDF50(guest_door)`. Isso expurga a barreira invisível sólida do mundo do Guest, permitindo que a passagem fique livre e o Guest atravesse sem colisões fantasmas.
- **Movers Animados (Tipo `0x2E` e `0x30`):** Portas automáticas que abrem por rotação/translação de script têm suas matrizes continuamente propagadas pelo canal de rede `ObjectMotion` e aplicadas no Guest via `sub_001CE6C0`.

### 4.5 Avanço de Objetivos e Saída da Missão
- A tabela de objetivos reside em `world + 0x930` (11 objetivos na Fase 1 — Veblensk).
- A conclusão de cada etapa é processada por `sub_001BA430`.
- O objetivo índice **5** (`0x885EF000 : 0x8C4788BC`, Target Count = 1) possui a flag `0x01` (`Category Flags & 1 != 0`). Ele é a **Barreira de Saída da Campanha**.
- Ao ser completado, invoca o método virtual `+0x18` da vtable do modo de jogo (`gameplay->vtable[6]`), ligando o bit 1 em `gameplay + 0xC` para iniciar a cinematográfica de vitória.

### 4.6 Diálogos de História e Rádio (`speech.slb` / `sub_001CE930`)
- **Problema de Concorrência:** Se ambos os computadores processassem os gatilhos de áudio de forma autônoma, haveria eco de voz, falas truncadas ou perda de sincronicidade.
- **Solução Arquitetural:** O Host detém a autoridade total do roteiro.
  - Ao entrar em `sub_001CE930`, o Host publica o evento de apresentação:
    `EventType::PlaySpeech { hash_low, hash_high, volume }`.
  - No Guest, a função `sub_001CE930` é hookada para suprimir disparos autônomos locais.
  - Ao receber o pacote de rede, o Guest toca o cue localmente via `sub_000BC260` e `sub_000BD490`. O áudio toca de forma limpa, estéreo e perfeitamente sincronizada em ambos os ouvidos.

---

## 5. Ciclo de Vida: Morte, Menus de Falha, Checkpoints e Isolamento de Armazenamento

A máquina de estados de alto nível da Criterion Black Engine é regida pelo singleton `GameManager` (`[0x002D45F0]`).

```
                    MÁQUINA DE ESTADOS DO GAMEMANAGER ([0x002D45F0])
+-------------------------------------------------------------------------------+
| +0x20F78: Gameplay Mode (vtable 0x00295338)                                   |
|           +0x00: Setup/Enter (sub_0020CE00)                                   |
|           +0x04: Tick/Dispatch (sub_0020EB60)                                 |
|           +0x08: Teardown/Exit (sub_0020BBC0)                                 |
|           +0x14: Dispara MissionFailed (sub_001F45C0 -> flags |= 1)            |
|           +0x18: Dispara MissionSuccess (sub_001F45B0 -> flags |= 2)           |
|                                                                               |
| +0x2103C: Sub-Modo MissionFailed (vtable 0x002952F4)                          |
|           +0x00: Enter (sub_0020C630: congela mundo e exibe UI gráfica)       |
|                                                                               |
| +0x2104C: Sub-Modo MissionSuccess (vtable 0x0029528C)                         |
|           +0x00: Enter (sub_001FF850: timer cinemático e transição)           |
|                                                                               |
| +0x21070: Modo Ativo Atual (Ponteiro Polimórfico)                             |
| +0x21084: Master State do Motor: 0 = Running, 1 = Quick Reload, 2 = Teardown  |
+-------------------------------------------------------------------------------+
```

### 5.1 O Protocolo de Derrota Sincronizada (`MissionFailed`)
1. **Detecção de Óbito:**
   - Se o Jogador Local (Host) atingir `0 HP` em `actor + 0x2F0`, o controlador dispara `sub_001BD360`.
   - Se o Parceiro (Guest) atingir `0 HP` no Host, a rotina de replicação do mod detecta a morte do parceiro.
2. **Disparo do Modo de Falha:**
   - O Host aciona o método nativo `gameplay->vtable[+0x14]()` (`sub_001F45C0`), que seta `*(uint*)(gameplay + 0xC) |= 1`.
   - No tick seguinte (`sub_0020EB60`), o motor transiciona para `MissionFailed` (`sub_0020C630`), aplicando os filtros de imagem em preto e branco e abrindo a tela gráfica de derrota.
3. **Propagação de Rede:**
   - O Host envia imediatamente o pacote confiável:
     `NetMsg_LifecycleState { state: STATE_MISSION_FAILED, checkpoint_id: _DAT_002A7EDC }`.
   - O Guest recebe o pacote e força a chamada `gameplay->vtable[+0x14]()` em seu próprio motor.
   - **Resultado:** Ambos os jogadores vêem a transição cinematográfica de derrota nativa simultaneamente na tela.

### 5.2 Decisão Autoritativa no Menu de Falha: `ContinueMission` vs `RestartMission`

A tela nativa de derrota (`sub_00124810`) vincula os botões aos callbacks de reinício:

| Botão da UI | Rotina Callback | Mecanismo Interno da Engine | Comportamento no Co-op |
|---|---|---|---|
| **"ContinueMission"** | `sub_001240D0` | Chama `sub_0020DBC0()`. Seta `MasterState = 1` (Reload rápido). **Preserva a instância do mundo e broadphase.** Restaura objetivos via `sub_001BEF10` e armas/vida via `sub_001B79D0`. Spawna os jogadores nas coordenadas do último checkpoint ativo (`_DAT_002A7EDC`). | **Restauração Rápida de Checkpoint:** O Host envia comando de recarga. Ambos reaparecem no checkpoint com inventário preservado. |
| **"RestartMission"** | `sub_00124190` | Chama `sub_0020DCA0(gameplay)`. Seta `MasterState = 2` (Teardown total). **Destrói o mundo, broadphase, atores e física.** Purga o checkpoint (`DAT_002F3BF8 = 0`, `game+0x2020D = 1`). Recarrega `StLevel.bin` do zero via `sub_0020CE00`. | **Reconstrução Total de Fase:** Ambos recarregam a missão do zero no ponto inicial da fase. Requer recriação limpa do Puppet. |
| **"QuitFromMissionFailed"**| `sub_00124750` | Seta `game + 0x20268 = 1` e chaveia para o Front-End (`+0x20220`). | Encerra a sessão co-op e retorna ambos ao menu principal. |

#### Regra de Ouro da UI no Co-op:
Para evitar descompassos em que um jogador clica em "Continue" e outro clica em "Restart" (deixando um no checkpoint e outro no início do mapa):
- **O Host possui a autoridade de escolha.**
- Na tela `MissionFailed` do Guest, os botões têm seus callbacks de clique interceptados para apenas notificar intenção, ou o cursor é governado pela escolha do Host.
- Quando o Host confirma a seleção, ele despacha `NetMsg_LifecycleAction { action: CONTINUE / RESTART }`, e ambos os clientes invocam a respectiva função nativa no mesmo tick.

### 5.3 Teardown Limpo e Ciclo de Vida do Puppet
Durante uma recarga total via `sub_0020DCA0` (`RestartMission` ou transição de nível):
1. O motor executa `sub_0020BBC0` (`Exit Gameplay`), destruindo todas as alocações da fase.
2. Se o mod mantiver ponteiros desatualizados do puppet (`m_partner_body`), haverá corrupção de memória (Use-After-Free) no início da próxima fase.
3. O mod intercepta `sub_0020BBC0` para executar compulsoriamente:
   - `TeardownPuppetAI(m_partner_body)` (desregistra do `ai_manager + 0xFA8` e limpa o stub).
   - Limpeza de referências de bodies e tabelas de mapeamento de `NetId`.
   - Quando o novo nível completar `sub_0020CE00` (`Enter Gameplay`), o Host reinscreve o parceiro e recria o puppet com os recursos da nova fase.

### 5.4 Progressão Completa da Campanha (Fases 1 a 8)
A ordem canônica das 8 missões da campanha está gravada no array `DAT_00288648`:
```
Níveis Canônicos: [ 0x00, 0x01, 0x05, 0x03, 0x04, 0x06, 0x07, 0x08 ]
1. Veblensk City (0x00) -> 2. Trenches (0x01) -> 3. Nasran Silo (0x05) ->
4. Tivliz Asylum (0x03) -> 5. Veblensk Port (0x04) -> 6. Graznei Bridge (0x06) ->
7. Spetriniv Gulag (0x07) -> 8. Trenches 2 / Final Spetriniv (0x08)
```
Para transicionar de nível após a vitória:
O Host sincroniza `game + 0x2020C = next_level_id`, zera as variáveis de checkpoint e invoca `sub_0020DCA0(game + 0x20F78)`. O carregador de recursos `sub_001EDC90` monta automaticamente os caminhos correspondentes em `Levels\Level_%02u\` e inicializa o próximo nível nos dois computadores.

### 5.5 Isolamento de Saves e Disco Xbox (`hdd/E/`)
- **A Causa da Colisão de I/O:** Em execuções locais (duas instâncias na mesma máquina de desenvolvimento), ambas apontavam para a mesma pasta física `<ExeDir>/hdd/E/UDATA/4541006e/`. Quando o autosave disparava concorrentemente (`sub_00113550`), ocorria bloqueio de escrita (`EACCES`/`EBUSY`) e corrupção de `SaveMeta.xbx` e `launch.bin`.
- **Solução Arquitetural Definitiva:**
  No arquivo de inicialização da plataforma (`src/common/main_linux.cpp` e equivalentes):
  ```cpp
  std::string hdd_folder = is_host ? "hdd_host" : "hdd_guest";
  kernel::Boot(std::move(game.xbe), IMAGE_XBE, game.dir.string(), (app::ExeDir() / hdd_folder).string());
  ```
  Isso cria árvores completamente isoladas para Host e Guest, eliminando 100% das colisões de arquivo sem exigir modificações no motor original.

---

## 6. Estabilidade de Memória e Broadphase no Guest (Resolução Definitiva de Crashes)

### 6.1 Causa Raiz do Crash `0x100000058` em `sub_0007C390`
A investigação no Ghidra elucidou precisamente o crash ocorrido no Guest:
1. No recebimento de snapshots de itens (`what=shown`), o código invocava `sub_001E4530`.
2. `sub_001E4530` chamou `sub_001CE1F0`, ligando o item nas listas do mundo (`world + 0x5CB4` e `world + 0x4968`).
3. Porém, `sub_001CE1F0` **não aloca corpo no pool de física de 110 slots (`sub_000E0820`)** nem configura proxy de geometria.
4. No Host, o frame tick nativo do item (`sub_001E4580`) completaria o setup.
5. No Guest, a presença da `FrozenVtable` (que substitui o tick por `kEmptyTick` `0x001B7720`) impediu essa inicialização.
6. Quando o step de colisão da engine (`sub_000E0AA0` -> `sub_0007DAB0` -> `sub_0007C920`) percorreu os pares ativos e chamou `sub_0007C390`, a instrução:
   ```asm
   mov edx, DWORD PTR [ecx + 0x58] ; ecx = proxy->shape (nulo!)
   ```
   tentou ler `[0x00 + 0x58]`, provocando `SIGSEGV` imediato no Guest.

### 6.2 Blindagem do Guest contra Corpos Órfãos
Como o Guest não possui autoridade sobre colisões de pickups nem sobre a coleta:
1. **Em `ApplyPickups`:** **Nunca** invocar `sub_001E4530` ou `sub_001CE1F0` no Guest. A exibição do item é feita manipulando exclusivamente suas flags cosméticas de visibilidade:
   ```cpp
   W8(item + kObjectInWorld, 1); // item + 0x13B = 1
   W8(item + kItemFlags, (R8(item + kItemFlags) & ~0x08) | 0x04); // limpa hide, liga shown
   ```
2. **Coleta Silenciosa e Limpa (`CleanTakeItem`):**
   A chamada anterior a `sub_001BED90` (`TakeSilently`) deixava um **dangling pointer** em `manager + 0x5848` (candidato a uso do jogador), que causava crashes quando o HUD tentava ler a arma. A rotina reformulada de coleta limpa deve:
   - Zerar o candidato a uso: se `R32(manager + 0x5848) == item`, gravar `0` e resetar a distância em `+0x584C`.
   - Liberar o slot do pool de 64 itens em `manager + 0x5804`.
   - Se o item tiver corpo físico em `item + 0xB4`, chamar `sub_000DBB60` para removê-lo da broadphase e liberar o slot nos 110 corpos.
   - Desconectar do mundo de forma limpa via `sub_001CE270(0)`.

---

## 7. Estratégia de Implementação em Fases e Plano de Commits

Para preservar rigorosamente a política de **zero regressão**, onde cada passo mantém o gate `tools/dev_check.sh` 100% verde (testes C++ unitários, testes de sessão UDP, suite E2E em Python e checagem de concorrência com dois clientes), a implementação final é estruturada em **5 Fases Atômicas**.

```mermaid
flowchart LR
    F1["Fase 1: Estabilidade do Guest & Isolamento de I/O"] --> F2["Fase 2: IA Targeting & Stub Controller Robusto"]
    F2 --> F3["Fase 3: Triggers Espaciais & Portas Co-op"]
    F3 --> F4["Fase 4: Balística Autoritativa & Granadas"]
    F4 --> F5["Fase 5: Ciclo de Vida, Derrota & Checkpoints"]
```

### Fase 1: Hotfix de Estabilidade do Guest e Isolamento de Partição de Saves
- **Objetivo:** Erradicar o crash `0x100000058` no Guest e isolar escritas concorrentes de arquivos no disco.
- **Entregáveis:**
  - Substituição da chamada `sub_001E4530` por ativação de flags visuais em `ApplyPickups`.
  - Implementação de `CleanTakeItem` com limpeza de `manager + 0x5848`, `sub_000DBB60` e `sub_001CE270`.
  - Parametrização da pasta de dados `hdd_host` vs `hdd_guest` em `main_linux.cpp`.
- **Validação de Gate:** Execução de `tools/dev_check.sh` com 100% de aprovação no gate de duas instâncias sem travar em `what=shown`.
- **Commit:**
  `fix(guest): eliminate broadphase crash on shown pickups and isolate hdd partitions`

### Fase 2: Percepção da IA e Integração do Stub Controller no Host
- **Objetivo:** Fazer os soldados inimigos enxergarem, perseguirem e atacarem o parceiro remoto sem crashes.
- **Entregáveis:**
  - Instanciação de `StubController` com `0x1FE0` bytes, vtable sintética com gadgets `ret N` (`ret 0x1C` em `OnDamage`, `ret 0x10` em `OnEvent`, etc.).
  - Registro do Puppet na tabela de 32 slots de IA (`ai_manager + 0xFA8` e `+0xFB4`) como tipo `Actor (0)` e classe `2 (Player)`.
  - Atribuição de Time 0 (`puppet + 0x39C = 0`) para imunidade a fogo amigo aliado.
  - Implementação da injeção idempotente de ambos os alvos nos sensores individuais dos 16 soldados via `sub_001A7930`.
- **Validação de Gate:** Testes de mira e disparo da IA contra o parceiro em `test_coop_world.cpp` e testes unitários de ciclo de sensor.
- **Commit:**
  `feat(ai): integrate puppet into ai targeting table with robust stub controller`

### Fase 3: Triggers Espaciais Co-op, Portas e Sincronização de Áudio
- **Objetivo:** Permitir que o Guest ative portas e scripts avançando na frente, sem disparar gatilhos duplicados.
- **Entregáveis:**
  - Hook em `sub_001B8D50` com filtro de histerese cooperativa ($\text{Inside}_1 \lor \text{Inside}_2$) e proteção contra double-trigger.
  - Sincronização de abertura física de portas destrutíveis com invocação de `sub_001DDF50` no Guest.
  - Replicação de eventos de rádio e história como apresentação pura (`EventType::PlaySpeech` via `sub_001CE930`).
- **Validação de Gate:** `test_coop_mission.cpp` validando o avanço de checkpoints e portas ativadas por ambos os jogadores.
- **Commit:**
  `feat(mission): enable dual-player spatial triggers and synchronized radio cues`

### Fase 4: Combate Balístico Remoto, Granadas e Projéteis Pesados
- **Objetivo:** Permitir que o Guest arremesse granadas e dispare armas pesadas (RPG-7 / M203) com dano real no Host.
- **Entregáveis:**
  - Criação do pacote `NetMsg_FireProjectile` e integração no protocolo UDP confiável.
  - Feedback visual/sonoro imediato no Guest com decremento preditivo de inventário (`actor + 0x286`).
  - Despacho autoritativo no Host via pools nativas `sub_001DD000` (granadas) e `sub_001E35F0` (projéteis pesados).
  - Replicação de detonações radiais (`EventType::Explosion`) e dano balístico no protagonista (`sub_001ED2B0`).
- **Validação de Gate:** `test_coop_replication.cpp` e `test_coop_session.cpp` com validação de troca e arremesso de projéteis.
- **Commit:**
  `feat(combat): implement authoritative grenade and heavy projectile replication`

### Fase 5: Ciclo de Vida Co-op, Derrota Compartilhada e Checkpoint Reload
- **Objetivo:** Sincronizar telas de derrota, recarga de checkpoint e permitir progressão por toda a campanha.
- **Entregáveis:**
  - Sincronização de entrada no modo `MissionFailed` (`gameplay->vtable[+0x14]()`).
  - Autoridade do Host no menu de derrota despachando `ContinueMission` (`sub_0020DBC0`) ou `RestartMission` (`sub_0020DCA0`).
  - Teardown limpo do Puppet no descarregamento de gameplay (`sub_0020BBC0`).
  - Implementação da rotina de transição de fase `LoadCampaignLevel` utilizando a tabela canônica `DAT_00288648`.
- **Validação de Gate:** Testes de ciclo completo de morte, checkpoint reload e transição de nível em `tests/e2e/runner.py`.
- **Commit:**
  `feat(lifecycle): synchronized mission failure, checkpoint reload and campaign level progression`

---

## 8. Conclusão e Parecer do Arquiteto

As descobertas recentes de engenharia reversa desarmaram as últimas "caixas-pretas" que bloqueavam o co-op de *BLACK*. 
- A compreensão exata da **Broadphase de física** erradica o crash de segmentação do Guest.
- A especificação matemática do **Stub Controller com vtable de ret N** e classe 2 soluciona a percepção da IA sem riscos de estouro de pilha.
- A **avaliação espacial com curto-circuito lógico** em `sub_001B8D50` viabiliza a cooperação total em portas e scripts sem corridas de estado.
- A separação cirúrgica entre **`sub_0020DBC0` (Checkpoint Restore)** e **`sub_0020DCA0` (Mission Teardown)** garante um fluxo de partida sólido, robusto e livre de descompassos.

A arquitetura descrita neste documento é sólida, elegante e compatível com as restrições nativas do motor Criterion. Com a execução rigorosa das 5 fases propostas, o *BLACK-Coop* atinge a condição de versão final 100% funcional, estável e pronta para ser jogada cooperativamente do início ao fim.
