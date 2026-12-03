# DM08 — Kill Feed do PvP (CS2)

Incremento de 28/10/2026 sobre a branch `codex/pvp-arena`. Implementa o sistema de notificações de eliminações (*Kill Feed*) no canto superior direito do HUD para o Deathmatch PvP.

---

## 1. Funcionamento e Apresentação Visual

O Kill Feed exibe as notificações de frags e mortes em tempo real:

### Posição e Empilhamento
- **Canto superior direito com posicionamento responsivo**: as entradas respeitam a geometria do frame do jogo (`game::Aspect()`) e seu viewport em qualquer resolução (480p, 720p, 1080p, ultrawide). A posição vertical inicia em `frame_y + std::max(115px, frame_h * 0.245f)`, garantindo que fique sempre abaixo do modal nativo de munição e granadas. A margem direita e altura dos cartões escalam proporcionalmente à resolução.
- **Ordem cronológica**: a eliminação mais recente aparece sempre no topo (`index 0`), empurrando as anteriores para baixo.
- **Capacidade**: armazena e exibe até **5 entradas simultâneas** (`kMaxEntries = 5`).
- **Duração e transição**: cada entrada permanece visível por **5.0 segundos**, com *fade out* suave de transparência nos últimos 0.8s antes de expirar e ser removida.

### Identidade dos Participantes e Destaque
- **Jogador Local como Matador (Frag próprio)**:
  - Borda dourada destacada (`IM_COL32(235, 190, 80)` com espessura de 1.5px), replicando o destaque do CS2 quando você consegue uma eliminação.
  - Nome do matador em ciano (`IM_COL32(100, 215, 255)`).
  - Nome da vítima em vermelho (`IM_COL32(245, 75, 75)`).
- **Jogador Local como Vítima (Morte própria)**:
  - Borda avermelhada (`IM_COL32(210, 50, 50)`).
  - Nome do adversário em vermelho e nome local em ciano.
- **Identificação da Arma**:
  - Exibe o badge da arma utilizada, ex: `[AK47]`, `[P90]`, `[M16 A2]`, `[DC3 Elite]`, etc.
  - Eliminações fora dos limites da arena indicam `[Boundary]`.
- **Indicador de Tiro na Cabeça (*Headshot*)**:
  - Quando a região de acerto fatal for a cabeça (`HitRegion::Head`), é adicionado o selo em vermelho `[HS]`.

---

## 2. Replicação de Rede e Autoridade

- **Host (Autoridade de Dano)**:
  - Ao zerar a vida do adversário em `ResolveShot`, registra o frag localmente no `KillFeedManager` e despacha o evento via `Publish(victim, false, region, shooter, weapon)`.
  - O campo `reserved` de `EventState` transporta o ID wire da arma (`s.extra`).
- **Guest / Convidado**:
  - Ao processar a atualização de estado do jogador (`s.value <= 0`), se a vida anterior era positiva (`was_alive`), extrai o shooter (`s.native_b - 1`), região (`s.object_type`) e arma (`s.reserved`), registrando a eliminação em seu Kill Feed local.
- **Limpeza e Reset**:
  - Ao reiniciar partidas, preparar revanche (`PrepareMatch`) ou trocar de sessão/epoch, `ClearKillFeed()` limpa as notificações antigas para a nova disputa.

---

## 3. Arquivos Envolvidos e Testes

- `src/game/coop_killfeed_pure.h`: lógica pura de lista de entradas, temporização, expiração, fade out e mapeamento de nomes de armas.
- `src/game/coop_pvp.h` / `src/game/coop_pvp.cpp`: registro de eliminações no host e cliente, suporte a armas no `Publish`, e renderização ImGui em `DrawKillFeed`.
- `src/game/multiplayer.cpp`: chamada de `UpdateKillFeed(dt)` no loop principal de HUD e integração de `DrawKillFeed` no `DrawCoopHUD`.
- `tests/test_coop_killfeed.cpp`: testes unitários automatizados validando inserção, ordenação, expiração, limite de 5 itens e resolução de nomes de armas.
