# Replicação do mundo v2 (especificação)

Desenho de 2026-10-25 para o guest como cliente (COOP-CLIENTE fases 2, 3 e 6). Objetivo: um pacote perdido se corrige sozinho, a banda cai e o guest vê um mundo suave e consistente. Linhas citadas são da árvore em 3e231c0; se moveram, procure pelo nome da função. Cada função do jogo só pode ser sobrescrita uma vez com `X86_FUNC(sub_X)`; `sub_001E4690` (coop_world.cpp) e `sub_001BED90` (coop_pickups.cpp) já têm definição — estenda, não duplique.

## 0. Fatos usados

- Hook do frame do mundo `sub_001F1080` (coop_world.cpp ~3180-3201): antes do original rodam `actors::Frame`, `objects::Frame`, `pickups::Frame`; depois, `objects::HostFrame`. A aplicação nova do guest entra antes; a captura nova do host, depois.
- `WriteActorState` (coop_world.cpp 539-600): persegue 35% por frame, encaixa acima de 4.0 u; host morto e guest vivo só loga `dead_mismatch`.
- `ReplayDamage` (605-788): vida antes = `activation.transform[0]`, depois = `transform[1]`; loga `apply kind=damage ... seq=`.
- Restrições do gate (`tests/coop/assert_coop_log.py`): toda linha do guest com `seq=` cresce estritamente por rodada; o guest nunca loga `publish`; último `pair` com `unpaired=0`; `divergent` 0; snapshots do guest ≤ host. **Linha nova do guest não usa `seq=`; use `snap=`.**
- Pickup por item: `sub_001EACD0` (callback em 0x001EB049). Item `[[esp+4]+0x34]`, exige tipo 7 e `+0x154 == 0`; alcance vertical `world+0x310` (0x001EAD27), horizontal `[0x002888E4]` (0x001EAD46); despacha por `item+0x140` (0..4) em 0x001EAD62; tipo 0 só guarda candidato de "usar" em `mgr+0x5848`; os outros dão por `sub_001B56C0`/`sub_00014090`/`sub_001EA730`, tocam `sub_00149340`, pegam com `sub_001BED90` em 0x001EAF18; `ret`, AL=1.
- Pool de itens `[0x002D0D64]`: 64 × 0x160, vtable `0x0028C640`, criado em `sub_0020BC40`; ocupado `mgr+0x5804+i`; alocador `sub_001CE380` (EAX=mgr → EAX=item), recicla pelo frame `[0x2F4368]`.
- Drops de soldado: `sub_001EA8A0(actor,[+0x308],[+0x30C])` `ret 0xC` (do tick do ator em 0x001F0909, `actor+0x3AD`) e `sub_001E7090` (0x001F0929, `actor+0x3AC`). Ambos: `sub_000DC2A0` → `sub_001CE380` → `sub_001DDD90` → `sub_000E0820` → `sub_001CE1F0` → `+0x13B=1` → impulso. No guest os atores morrendo tickam, então o guest larga a própria cópia com a própria física (a divergência 26/26 medida).
- Liga ao mundo: `sub_001CE1F0` (EAX=obj, `[esp+4]`=world, empilha em `world+0x5CB4`; `ret 4` inferido — conferir). Desliga: `sub_001CE270` (ESI=obj, 1 arg na pilha; solta corpo com `sub_000DBB60`). `+0x13B` = no mundo.
- Mostrar/esconder por script: `sub_001E4530` (ECX=item, `ret 4`); `+0x152 & 8` esconde (pega em silêncio), senão liga e `+0x152 |= 4`. O script não roda no guest, então itens que o script mostra nunca aparecem lá.
- Pedaços de destroços: `sub_001E4690` (EAX=pool → EAX=peça).

## 1. Registro de entidades

- `NetId` u16: índice nos 10 bits baixos (1..1023, 0 inválido), geração nos 6 altos. Alocador com fila FIFO, quarentena de 5 s, geração +1 a cada reuso.
- **Host:**
  1. Varredura uma vez por época, no primeiro frame em `InMission`: objetos de `world+0x5CB4` (próximo `+0xB0`) com tipo 3/4/7 e `+0x13B != 0` (com ou sem chave) e atores vivos de `EnumerateActors`.
  2. Atores nos hooks de spawn (`ReadSpawnActor`); `uint16_t netid[4]` depois de `actors[4]` em `ScriptSpawnState` (≤ 192 B). Rede de segurança: diff de `EnumerateActors` a cada frame dá NetId a quem não tem.
  3. Hook de `sub_001CE1F0`: depois do original, tipo 3/4/7 sem registro → registra. Escopo de drop thread-local nos hooks de `sub_001EA8A0`/`sub_001E7090` (ator `[esp+4]`, rotina 1/2, ordinal) → `kind=Drop` com `dropper`. Item ligado por `sub_001E4530` → `kind=Pickup` (só endereço liga).
  4. Destroços de `sub_001E4690`: não replicados na v2 (cosméticos).
- **Remoção:** hook em `sub_001CE270` marca lápide ("left"). Varredura a cada 1 s: vtable igual (`client::OriginalVtable`), `+0x13B`, chave igual. Ator sai ao deixar a lista viva, estado 1, ou chave/geração mudada no mesmo endereço (regra `Puppet::Same`). Todo NetId aposentado gera `TombRec` e vai para quarentena.
- **Guest liga um `DefRec` por:** (1) endereço com mesma vtable/classe, chave, tipo, no mundo (`SameObject`); (2) busca única por chave+classe+tipo+posição ≤ 2 u (`ResolveObject`), nunca adivinha entre dois; (3) atores por chave, geração e tipo (`PairActors`); `ScriptSpawn` liga já em `actors::Spawn` com `spawn.netid[h]`; (4) drops: o guest mantém seu drop nativo e liga por (netid do dono, rotina, ordinal). Tenta a cada 500 ms por 5 s; depois loga `repl what=unbound` uma vez (nunca conta como divergente).
- **Época:** `Registry::Reset(epoch)` adiado para a thread do motor, junto dos outros resets; registro com época diferente é descartado.

## 2. Formato (`src/net/coop_replication_wire.{h,cpp}`, `MsgType::CoopWorld = 18`)

Mensagem nova (não mexe em `SnapshotHeader`). Despacho em `network.cpp`, `CoopHandler::OnCoopWorld` com padrão vazio, `MSG_COOP_WORLD = 18` em `tests/e2e/common.py`.

```cpp
namespace net::coop::repl {
constexpr uint8_t kWireVersion = 1;
constexpr size_t kDatagram = 1200, kPacketHeader = 12;
constexpr size_t kPartRecordBytes = kDatagram - kPacketHeader - 24; // 1164
constexpr uint8_t kMaxParts = 4;
#pragma pack(push,1)
struct WorldHeader { uint8_t version, part_index, part_count, flags; // bit0: tem LiveSet
  uint32_t session_id, start_epoch, snap_seq, host_frame, host_time_ms; };
static_assert(sizeof(WorldHeader) == 24);
enum RecType : uint8_t { kActor=1, kObject=2, kObjectMatrix=3, kDestruct=4, kPickup=5, kDef=6, kTomb=7, kLiveSet=8 };
struct ActorRec { uint8_t type, flags; uint16_t netid; // dead1 firing2 aiming4 crouch8 teleport16 dying32
  float pos[3]; int16_t vel[3] /*1/256 u/s*/; uint16_t yaw; int16_t pitch;
  uint16_t health /*x8*/; uint8_t state /*+0x384*/; uint8_t anim /*+0x32C*/; uint16_t reserved; };
static_assert(sizeof(ActorRec) == 32);
struct ObjectRec { uint8_t type, flags; uint16_t netid; // rest1 body2 teleport4 hidden8
  float pos[3]; int16_t quat[4]; };
static_assert(sizeof(ObjectRec) == 24);
struct ObjectMatrixRec { uint8_t type, flags; uint16_t netid; float rows[12]; };
static_assert(sizeof(ObjectMatrixRec) == 52);
struct DestructHead { uint8_t type, flags /*done1 released2*/; uint16_t netid; uint8_t kind, part_count; uint16_t reserved; };
struct DestructPart { float life; int8_t stage; uint8_t taken /*+0x1A8*/; uint16_t reserved; };
static_assert(sizeof(DestructHead) == 8 && sizeof(DestructPart) == 8);
struct PickupRec { uint8_t type, flags /*taken1 linked2 hidereq4*/; uint16_t netid; };
static_assert(sizeof(PickupRec) == 4);
struct DefRec { uint8_t type, kind /*1 ator 2 objeto 3 pickup 4 drop*/; uint16_t netid;
  uint32_t host_address, key_a, key_b, class_or_gen;
  uint16_t obj_type, aux /*drop: netid do dono*/; uint8_t routine, ordinal; uint16_t reserved; float pos[3]; };
static_assert(sizeof(DefRec) == 40);
struct TombRec { uint8_t type, reason /*1 saiu 2 reciclado*/; uint16_t netid; };
struct LiveSetRec { uint8_t type, reserved; uint16_t bit_count; uint8_t bits[128]; };
static_assert(sizeof(TombRec) == 4 && sizeof(LiveSetRec) == 132);
#pragma pack(pop)
}
```

- Registro nunca dividido entre partes; cada parte vale sozinha (sem remontagem). Decode recusa tipo desconhecido, tamanho curto, NaN/inf, `part_index >= part_count`, `part_count > kMaxParts`.
- Rotação: quaternion das linhas `+0x70/0x80/0x90`; linha fora de 1e-3 ou determinante negativo → `ObjectMatrixRec`.
- **Cadência:** a cada 50 ms de tempo do motor do host; orçamento normal 2 partes, teto 4. Sempre: todos os atores, lápides dos últimos 0,5 s, LiveSet a cada 20º snapshot (1 Hz). O resto por prioridade: score = base × peso de distância ao boneco do guest (<20 u 4, <50 u 2, senão 1) × (4 se sujo) + 2 × idade / período; acima de 2× o período vai para a frente.
- **Autocorreção garantida:** atores 50 ms; objeto/destrutível/pickup 3 s; definições 10 s; LiveSet 1 s. Objeto em movimento (mudança > 0,002) é sujo a cada snapshot; parado 10 frames → 3 envios com bit de repouso, depois só refresh.
- Banda estimada: ~12-13 KB/s parado; 24 objetos se movendo ≈ 11,5 KB/s (hoje ~76 KB/s mais reenvios).

## 3. Delta ou sujo + refresh

**Escolhido: sujo + refresh periódico, último vence, registros absolutos.** Delta com baseline exigiria histórico dos dois lados e ack por snapshot (um terceiro espaço de sequência), e uma parte perdida invalida a baseline. O volume já é pequeno (1 guest, ≤ 16 atores, ~100 corpos). Cada registro se aplica sozinho; reordenação resolvida por entidade e componente comparando `snap_seq`; ausência nunca é remoção (isso é o LiveSet e as lápides). Caminho de upgrade: um bit "inalterado desde K" por registro.

## 4. Aplicação no guest

- **Recepção (thread da rede):** decodifica, confere sessão e época, descarte de teste `BLACK_COOP_TEST_DROP_WORLD=<pct>` (semente fixa). Guarda em `Reader` sob mutex; `last_snap` por netid e componente; anel de 8 amostras de posição. `HostClock`: offset = `host_time_ms − local_ms`; amostra acima entra na hora, abaixo decai 2 ms/s.
- **Relógio (thread do motor):** `render += FrameSeconds()`; alvo = local + offset − 100 ms; erro > 250 ms encaixa, senão corrige 10% do erro limitado a ±10% de dt. Host pausado → guest segura.
- **Interpolação pura:** lerp de posição, yaw pelo arco curto, slerp de quaternion; extrapola com velocidade até 150 ms (atores) / 100 ms (objetos) e depois segura; encaixa com teleport do host (> 4 u num frame) ou distância > 3 u (atores) / > 2 u (objetos).
- **Atores (coop_actors.cpp):** `WriteStates` vira laço por netid ligado; `World::WriteActorPose` = só a parte nativa set-direction/set-position, sem a perseguição. Velocidade do `Animate` vem de |vel|. Vida em `+0x2F0` quando os dois vivos e `rec.host_frame >= host_frame do último ActorDamaged` (host põe `EventState.extra = host_frame` em `PublishDamage`). Em v2, desliga a escrita do guest em `AfterActorTick`.
- **Reconciliação de morte:** `host_dead_snaps` ≥ 2 snaps distintos, primeiro morto há ≥ 250 ms, guest em estado 0, nenhum `ActorDamaged` pendente para a chave → evento como o test kill (vida do guest + 1000, raio 1, tipo 1, `transform[0]` = vida do guest, `transform[1]` = 0, `event_seq` 0) e `ReplayDamage` com flag `reconcile`: linha **sem `seq=`**, com `reason=reconcile`, contada em `repl reconciled_deaths`. Host vivo e guest morto: só `resurrect_mismatch`.
- **Remoção de atores:** `ReleaseGone` solta por lápide ou ausência em 2 LiveSets seguidos; corpos (estado 4 ou 2) nunca são soltos de fora.
- **Objetos:** solta para a física uma vez quando o host marca corpo e o guest tem `+0xB4 == 0`; escreve `sub_001CE6C0` só ao interpolar ou quando a amostra mais nova difere > 1e-4 do último escrito; para ao repousar. Saída (lápide ou 2 LiveSets): `sub_001CE270` atrás de `BLACK_COOP_REPL_REMOVE=1`, desligado até medir.
- **Destrutíveis:** host acrescenta o pós-estado em `PublishObjectDamage` (`activation.third` = vida depois, `arg9` = estágio depois). Guest já no pós-estado → `already_reconciled`, sem divergência. Reconciliação quando o `DestructRec` do host está estável ≥ 500 ms e o guest atrás: tipo 3 monta `Destruction` (raio = vida do guest, valor = vida guest − vida host, +0,001 se host ≤ 0) e chama `ReplayObjectDamage`, uma por objeto por frame, respeitando `ObjectReplayFrames`, até 4 tentativas e então `destruct_stuck`; tipo 4 por parte casada por estágio (`ResolveObjectPart`), contagem de partes diferente → `parts_mismatch`. Pendência multipartes: após replay tipo 4, objeto entra em `repl::TickOnce()` e o `WorldUpdate` não troca a vtable dele por uma atualização, para o tick nativo limpar `+0x1A8`. Validar com `BLACK_COOP_TEST_BREAK_CHAIN`.
- **Pickups:** bit taken e guest com `+0x154 == 0` → `Take()` silencioso; ligado no host e guest com `+0x13B == 0` → `CallGuest(ecx=item, 0x001E4530, {0})` se `(+0x152 & 0x0C) == 0`.

## 5. Pickup: pedir antes de pegar

- **Guest:** `X86_FUNC(sub_001EACD0)` em modo cliente, fora de concessão, item tipo 7 não pego e tipo `+0x140` em 1..4: espelha o teste de alcance (`d = world+0xD0 − item+0xA0`; recusa `d.y > world+0x310` ou horizontal > `[0x002888E4]`); dentro → `SubmitCommand(PickupIntent)` com `generation = netid`, `extra = endereço`, um por item em voo (3 s de timeout, 1 s de espera após recusa); retorna sem chamar o original (`AL=1`, `esp += 4`). Tipo 0 roda nativo.
- **Host:** `Grant` resolve por netid, depois endereço. Sucesso: publica `PickupGranted` (EventType 22, confiável) **antes** de `Take(item)`. Recusa: `PickupRefused` (23, `event_id` = motivo 1 item, 2 já pego, 3 longe). Espelhar em `tests/e2e/common.py`.
- **Guest na concessão:** no topo do frame, `g_granting`, chama `sub_001EACD0` com registro de acerto de rascunho cujo `+0x34` = item; o hook de `sub_001BED90` vê `g_granting` e não pede. Alcance nativo falhou → `Take()` silencioso. Concessões antes dos bits taken no mesmo frame.
- **Tipo 0 ("usar"):** caminho de dar não mapeado (chamadores de `sub_001BED90`: 0x001C9EB9, 0x001E454D, 0x001EAF18; de `sub_001EA730`: 0x001EAE16, 0x001ECDA7). Etapa S6b: `BLACK_COOP_PROBE_PICKUP=1` loga `R32(esp)` e o tipo; depois mesmo padrão. Até lá, pega-e-pede como hoje.

## 6. Eventos

- **Aposentar (mantendo os números):** `ObjectMotion` (19) após S4; `PickupTaken` (20) após S6; publicação de `ActorActivated` (8) e `ScriptSignal` (16) com o guest cliente (mantidos sob `BLACK_COOP_GUEST_SIM`); o snapshot legado de atores em S7.
- **Apresentação, estado é a verdade:** `Destruction` (7), `ActorDamaged` (0), `Shot` (9).
- **Confiáveis:** `ScriptSpawn` (14), eventos de missão (4, 5, 6, 12, 13), `BodyTemplate` (18), comandos (`HitIntent`, `ObjectHitIntent`, `PickupIntent`, `TriggerIntent`), `PickupGranted`/`PickupRefused`.

## 7. Arquivos, testes e etapas

- Novos: `src/net/coop_replication_wire.{h,cpp}`; `src/game/coop_replication_pure.h` (NetId e alocador, `BindingTable`, quantização, quaternion ↔ linhas, `PriorityScheduler`, `PartWriter`, `SampleRing`/`Interpolate`, `HostClock`, `ShouldReconcileDeath`, `DestructDecision`, LiveSet); `src/game/coop_registry.{h,cpp}` (hooks `sub_001CE1F0`/`sub_001CE270`/`sub_001EA8A0`/`sub_001E7090`); `src/game/coop_replication.{h,cpp}` (`HostFrame`, `GuestFrame`).
- Sessão: `PublishWorldParts(...)` só enfileira na thread do motor, a rede envia; guarda os 2 conjuntos mais novos (`world_sets_dropped`); `SetWorldHandler(...)`.
- Teste novo `tests/test_coop_replication.cpp` em `tools/dev_check.sh` (`"tests/test_coop_replication.cpp|src/net/coop_replication_wire.cpp"`); o header puro não inclui `xdk/hle.h`. Casos: tamanhos, ida e volta, recusas, empacotador ≤ 1164 B sem dividir registro, quantização, quaternion < 1e-3, matriz espelhada → registro de matriz, quarentena e geração, agendador sem fome (3× carga), interpolação, relógio, LiveSet, decisões de morte e destrutível, último vence sob reordenação.

| Etapa | O quê |
|---|---|
| S0 | Formato, header puro, teste, MsgType 18 e espelho e2e. Sem mudança de comportamento. |
| S1 | Registro e hooks no host; log `repl what=netid`. |
| S2 | Escritor do host (Def, Actor, LiveSet, Tomb) e transporte; guest recebe, liga e só loga. |
| S3 | Atores pela v2: interpolação, remoção, reconciliação de morte. Linha `pair` pelas ligações. |
| S4 | Objetos (Object e ObjectMatrix); aposenta `ObjectMotion`. |
| S5 | Destrutíveis, pós-estado, tick-once. |
| S6 | Pickups: PickupRec, pedir antes, Granted/Refused, drops; S6b tipo 0; aposenta `PickupTaken`. |
| S7 | Aposenta o snapshot legado e a publicação de ativação/sinal no modo cliente; `repl what=summary` no `assert_coop_log.py` (`unbound_actor=0`, sem morte divergente no fim). |

Cada etapa compila e passa `tools/coop_run.sh` + `tests/coop/assert_coop_log.py`.

## 8. Riscos e validação

| Risco | Como validar |
|---|---|
| Vocabulário do gate | Sem `seq=` nem `publish` no guest; contadores de reconciliação fora de divergent; `python3 tests/coop/test_assert_coop_log.py` e o gate completo. |
| Endereços diferentes | Contagens `repl what=bind how=address\|search\|failed`; `netid=` no fim das linhas do `DumpWorld` (o `coop_world_diff.py` põe o fim em `rest`); `BLACK_COOP_PROBE_WORLD=900`. |
| Perda de pacotes | `GUEST_ENV="BLACK_COOP_TEST_DROP_WORLD=20 BLACK_COOP_PROBE_WORLD=900"`, 120 s: diff zero após 3 s parado. |
| Morte perdida | `BLACK_COOP_TEST_SKIP_EVENT=0:1` + `BLACK_COOP_TEST_KILL=1`: guest loga `reconcile what=death`, ator estado 2. Combate de 150 s (`BLACK_COOP_WARP=-70,0.3,25 BLACK_COOP_LOOK_AT=enemy BLACK_COOP_TEST_TRIGGER=1`). |
| Destruição perdida | `BLACK_COOP_TEST_BREAK_OBJECT=669C4800,90CD810C` + `SKIP_EVENT=7:1`: porta igual no diff, guest passa (z 61.3 → 70.4). Multipartes: `BLACK_COOP_TEST_BREAK_CHAIN`. |
| Drops sem chave | Combate: entradas tipo 7 / `0028C640` só no host caem de 26 para perto de 0; contagem `drop_unbound`. |
| Remoção por `sub_001CE270` | Atrás de `BLACK_COOP_REPL_REMOVE`; linhas `object_left` do `BLACK_COOP_PROBE_POOL=1` batem nos dois lados. |
| Suavidade | `repl what=interp extrap_ms=... snaps=... clock_err=...` por segundo; `tools/coop_shot.sh`; `BLACK_COOP_PROBE_ACTORS=1`. |
| Banda | `repl what=bw` por tipo e idade máxima; < 20 KB/s parado, < 40 KB/s em combate, nenhuma idade acima de 2× o período. |
| Pickups | Cenário da porta da fase 3 (`BLACK_COOP_LOOK_AT_POINT=-5.67,0.67,61.71 BLACK_COOP_TEST_STICK=0,1 BLACK_COOP_TEST_USE=1 BLACK_COOP_TEST_TRIGGER=1`): espingarda só depois de `granted`; recusa forçada não duplica. |

## 9. Etapa 2a (S0–S3): o que foi feito e onde difere

Código: `src/net/coop_replication_wire.{h,cpp}`, `src/game/coop_replication_pure.h`, `src/game/coop_registry.{h,cpp}` (hooks `sub_001CE1F0`/`sub_001CE270`, ambos `ret 4`), `src/game/coop_replication.{h,cpp}` (`HostFrame`, `GuestFrame`, `OnWorldPart`), `tests/test_coop_replication.cpp`.

- **Relógio do host no guest:** a amostra é `host_time_ms − tempo do motor do guest` (soma dos dt), não o relógio de parede: os dois motores rodam dt fixo e, abaixo de 30 fps, o tempo do motor anda ~0,8× a parede. E o offset é o **máximo da janela de 500 ms** em vez de "decai 2 ms/s": em combate o tempo do host andou 5–20% mais devagar que o do guest por dezenas de segundos, e com 2 ms/s o guest desenhava à frente de toda amostra (extrapolação média 107 ms, 500 quadros segurados em 120 s; com a janela: ~1 ms, 0 segurados).
- **Morte:** o motor tira o soldado morto da lista viva na hora (estado 1; um corpo toma o lugar), então "host morto em ≥ 2 snapshots" não acontecia. `PublishDamage` avisa o registro (`registry::NoteDeath`) e a entrada fica 600 ms "morta" (último pose, bit dead) antes da lápide. Além disso, uma lápide de ator cujo último registro dizia morto vira reconciliação (não `release`), e um ator do host que saiu antes de o guest ligá-lo vira órfão: o guest o liga quando aparecer (`how=orphan`) e reconcilia/solta. Teste: `HOST_ENV=BLACK_COOP_TEST_KILL=1 GUEST_ENV=BLACK_COOP_TEST_SKIP_EVENT=0:1` (novo; pula a aplicação, mantém a contagem).
- **Reset da rodada:** `order_.Reset` e `counters_.Reset` ficam na thread da rede (o `order_` só é lido/escrito lá; os contadores são atômicos e contam os primeiros eventos da rodada antes do próximo quadro do motor). Só `ResetPartner` foi para o motor (`World::EngineFrame`).
- `repl what=bw` é por segundo de parede; `repl what=probe` (`BLACK_COOP_PROBE_REPL=<quadros>`) dá a posição por NetId nos dois lados; `netid=` no fim do `DumpWorld`.
- Objetos, destrutíveis e pickups: só registrados, definidos e ligados (contagens `address/search/failed/unbound`); nada é escrito neles até S4–S6. Os não ligados medidos são os drops sem chave (`0028C640`, S6).

### Etapa 2b (S4–S7): o que foi feito e onde difere

Código: `src/game/coop_replication.{h,cpp}` (escritor de `ObjectRec`/`ObjectMatrixRec`/`DestructRec`/`PickupRec`, aplicação no guest, drops, `TickOnce`), `src/game/coop_replication_pure.h` (`ObjectRing`/`InterpolateObject`, `ObjectMotionWatch`, `DropOrdinals`/`DropBook`, `PickupAsks`, `DestructBehind`/`DestructDamage`/`DestructHash`), `src/game/coop_registry.{h,cpp}` (escopo de drop, hooks `sub_001EA8A0`/`sub_001E7090`, ambos `ret 0xC`, ator em `[esp+4]`), `src/game/coop_pickups.{h,cpp}` (hook `sub_001EACD0`, `Grant`, `PickupGranted`/`PickupRefused`), `src/game/coop_client.cpp` (tick dos que morrem, `TickOnce` no `WorldUpdate`). `coop_objects.{h,cpp}` saiu (o `ObjectMotion` acabou).

- **Objetos (S4):** a flag `hidden` do `ObjectRec` é "fora do mundo" (`+0x13B == 0`); o guest não escreve matriz de objeto fora do mundo (o `sub_001CE6C0` religa o que desenha). Parado = passo do quadro abaixo de `kMoved/4`; um objeto que nunca se mexeu não faz os 3 envios de repouso, só o refresh. O `ObjectRec` não tem velocidade: a extrapolação usa a das duas últimas amostras, e amostra em repouso não extrapola. O refresh de cada entidade vai de 2,25 a 3 s conforme o NetId (os enviados juntos no início não vencem todos juntos: picos de ~27 KB/s viraram ~10–20 KB/s). Definição nova vai em 3 snapshots seguidos (com 20% de perda uma definição perdida esperava o refresh de 10 s e o drop do guest já tinha virado órfão).
- **Drops:** no guest o soldado que morre sai da lista viva (estado 1) e vai para a segunda lista do gerente (`+0x79CC`, `[+0x79C4]`), que o motor também ticka (`sub_001CCA60` monta os ticks das duas); o hook de `sub_001CCBB0` do cliente só tickava a lista viva, então o guest nunca largava nada. Agora ticka essa lista também. O drop vem ~0,6 s depois da morte, às vezes depois dos 600 ms de lápide: o registro guarda o NetId de ator aposentado por 5 s. A arma (`sub_001EA8A0`) é sorteada (`actor+0x2C5`: 1 larga, 0 = 25% por `sub_001CD6C0`, 0x001EA9ED): drop do host que o guest não fez em 1,5 s é refeito na cópia do guest com `+0x2C5 = 1` (`repl what=drop_replay`). Drop do guest que nenhum drop do host pegou em 4 s é pego em silêncio (`drop_orphan`). Item do pool que volta como drop novo perde a ligação antiga (`reason=redropped`). Drop sem chave nunca liga por endereço nem por busca, e o `Grant` do host não resolve item sem chave pelo endereço (cada lado escolhe o slot do pool).
- **`DumpWorld`:** o guest despeja no quadro do host que ele desenha (o do snapshot mais novo não depois do relógio de desenho) e o número do dump é esse quadro / N, então os dois dumps de um número são do mesmo instante do host; tipo 7 traz `taken=`. `tools/coop_world_diff.py` casa por NetId o que tem endereço diferente e não conta item pego que só um lado tem.
- **Destrutíveis (S5):** pós-estado com marcador `activation.descriptor_offset = 1` (`third` = vida depois, `arg9` = estágio depois). Estágio -1 é o mais quebrado (`StageRank`); vida só se compara no mesmo estágio. Tipo 3: um evento pulado se cura sozinho com o seguinte (o replay põe a vida no "antes" do host); a reconciliação só aparece quando todos se perdem (`SKIP_EVENT=7:7`: 1 replay, vida 10 → 0, porta igual nos dois lados). Estágio diferente: dano = vida do guest + 0,001 (um estágio por tentativa). "Estável" conta do recebimento do registro mudado. Todo replay tipo 4 (evento ou reconciliação) põe o objeto em `TickOnce`: os objetos do guest nunca tickam (vtable congelada), então a espera do `ObjectReplayFrames` sozinha nunca limpava `+0x1A8`. `BLACK_COOP_TEST_SKIP_EVENT` vale para qualquer tipo de evento.
- **Pickups (S6):** a tabela de `sub_001EACD0` (0x001EAF28, lida do XBE) é 0 → 0x001EADA0 (contável até 3 / vida), 1 → 0x001EAE55 (munição), 2 → 0x001EAD69 (candidato de "usar"), 3 → 0x001EAF0E (pega direto), 4 → 0x001EAEBA (arma). O "tipo 0 = usar" da seção 0 é o **tipo 2**. Pedir antes de pegar vale para 0, 1, 3, 4; o 2 roda nativo e pede depois (como antes). A espingarda da porta da fase 3 é tipo 2: pegada por `sub_001C9DD0` (chamada 0x001C9EB9, retorno 0x001C9EBE no `BLACK_COOP_PROBE_PICKUP=1`), então ela ainda é pegada antes do `granted` — S6b é um hook de `sub_001C9DD0`. O guest só pede o que o motor pegaria (`WouldTake`: contável < 3, vida abaixo de `[0x002960FC]` por `sub_00013EC0`, munição abaixo do máximo `[0x00288D04]`); o resto o motor recusa sozinho (a mensagem dele). Na concessão o item fica na posição do jogador durante a chamada (o alcance é 1,5625 u e o jogador andou entre pedir e receber). `PickupGranted`/`Refused`: `generation` = NetId, `extra` = endereço do guest, `hit_state` = item do host, `event_id` = motivo. Enquanto um pedido não tem resposta (≤ 10 s) o bit taken não se aplica ao item. Teste de recusa: `BLACK_COOP_TEST_REFUSE_PICKUP=<n>` no host.
- **Remoção:** `BLACK_COOP_REPL_REMOVE=1` desliga do mundo do guest (`sub_001CE270`, argumento 0) o objeto ligado que recebe lápide ou falta em 2 LiveSets.
- **S7:** saíram do jogo `BuildSnapshot`, `ApplySnapshot`, `LatestSnapshot`, `WriteActorState`, `WriteStates`/`ReleaseGone` legados, a escrita no `AfterActorTick` e o `HostPublished`. A sessão ainda decodifica `CoopSnapshot` (e o `PairActors` puro com o teste dele ficou, é a biblioteca do decodificador); ninguém pede. `snapshots` do resumo = snapshots v2 da rodada (host enviados, guest distintos recebidos). `ActorActivated`/`ScriptSignal` só são publicados com `BLACK_COOP_GUEST_SIM=1` **no host** (rodar os dois lados com a variável); nesse modo os atores do guest não são mais corrigidos (não há snapshot legado). `HostActorPosition` vem do registro v2. Gate: o último `repl what=summary side=guest` precisa de `unbound_actor=0` e `dead_mismatch=0` (host morto há ≥ 2 s e guest vivo).

### Etapa 2c (teste jogado): correções

- **Queda do guest ao mostrar item:** `sub_001E4530` no guest liga o item no mundo sem corpo/forma de colisão (o tick nativo que termina a montagem está congelado) e a colisão das balas lê a forma nula. O caminho `shown` fica desligado (`BLACK_COOP_REPL_SHOW=1` liga).
- **Drops só do host:** no modo cliente as rotinas de drop do guest não rodam (`InDrop` volta com `ret 0xC`); todo drop do host é refeito na cópia do soldado no guest assim que a definição chega (`drop_replay`). `BLACK_COOP_GUEST_OWN_DROPS=1` volta à ligação dos drops dos dois lados.
- **Itens de cada jogador:** arma e item de missão do nível (tipos 2 e 4 com chave) são de cada jogador: o host concede sem pegar o seu, e o bit taken do host não pega o do guest. Drops de soldado, munição e kits de vida do nível continuam compartilhados.
- **Quebras:** depois do replay de dano que quebrou algo (tipo 4 sempre, tipo 3 quando o estágio mudou ou a vida acabou) o objeto ticka nativo por 30 atualizações no guest (`TickOnce(obj, 30)`): é o tick que termina uma quebra. Destrutível (tipos 3/4) que recebe lápide sai do mundo do guest por `sub_001CE270` por padrão (`BLACK_COOP_REPL_REMOVE=0` desliga, `=1` vale para todos os tipos). Não medido no muro do banco.
- **Pose de objetos:** o guest compara a pose interpolada do host com a matriz atual do objeto (não com a última escrita), então qualquer coisa que o mova é corrigida no quadro seguinte.
- **Tiro na troca de arma:** a detecção do tiro do host pela munição zera a referência quando a arma ou o carregador mudam.
- **Clarão:** a quarta coluna da matriz em `flash+0x110` (o desenho guarda o ponteiro, `sub_0015A820`) fica 0,0,0,1. Não verificado na tela.
- **Disco:** host e guest usam `hdd_host`/`hdd_guest` (copiados de `hdd` na primeira vez); um jogador só continua em `hdd`.
