# DM08 — HUD e Target ID de Inimigo (CS2)

Incremento de 28/10/2026 sobre a branch `codex/pvp-arena`. Revisa a apresentação visual do adversário no Deathmatch, eliminando balões 3D permanentes no mundo e implementando o sistema de identificação de alvo (*Target ID*) e *spotting* no estilo do Counter-Strike 2 (`hud_showtargetid`).

---

## 1. Motivação e Decisão de Design

No modo cooperativo de campanha, o parceiro é um aliado e exibe uma barra de vida verde persistente sobre a cabeça para acompanhamento da equipe. No modo PvP (Deathmatch), manter balões de vida ou nomes flutuantes no mundo 3D entregava a posição do adversário atrás de coberturas, folhagens e sombras, quebrando a tensão do combate e agindo como um indicador involuntário.

### Diretrizes Adotadas
1. **Ocultação por padrão**: nenhum balão de vida, barra de HP ou texto 3D fica fixado no modelo do inimigo no PvP.
2. **Menu de Admin (F8)**: inclusão de uma opção de override para depuração e testes visuais: `"Always show enemy health tag (PvP)"` (desativada por padrão).
3. **Target ID no estilo CS2**: identificação tática limpa, centralizada na mira do jogador no HUD, sem poluição visual no cenário 3D.

---

## 2. Comportamento e Regras do Target ID

O Target ID segue os princípios competitivos do CS2:

### Posição e Estilo no HUD
- **Centralização sob a mira**: posicionado exatamente abaixo do centro da tela (`cx`, `cy + 28px`), alinhado com a retícula da arma.
- **Visual limpo**: exibe `Enemy: <Nome>` em vermelho vibrante (`IM_COL32(235, 65, 65, 255)`).
- **Contorno de alto contraste**: traçado de 1px em preto ao redor das letras, assegurando legibilidade imediata contra fundos claros (céu, neve, concreto) ou escuros (corredores, sombras).
- **Sem caixas ou setas 3D**: nenhuma caixa translúcida, sem setas `▼` ou valores de distância em metros flutuando no mapa.

### Detecção de Mira e Linha de Visão (Raycast & Hitboxes)
- **Traçado de raios nas hitboxes**: utiliza `coop::pvp::RayBones` projetando o vetor de visão da câmera (`view_eye_`, `view_forward_`) contra os 25 volumes de colisão do esqueleto do soldado (cabeça, tronco, braços e pernas).
- **Fallback de silhueta justa**: caso os ossos estejam em transição, projeta o segmento cabeça-pés com margem estrita de $16\%$ da altura do corpo.
- **Verificação de obstrução (*Line of Sight*)**: chamada a `coop::pvp::EnemyLineOfSight()`, executando `Trace()` na engine entre a posição dos olhos e o adversário. Paredes, caixotes ou coberturas sólidas impedem o disparo do Target ID.

### Tempo de Mira Contínua (*Dwell Time*)
- Para impedir o uso da mira como "scanner" rápido em varreduras ou *flicks*, o nome **não** aparece instantaneamente.
- O jogador precisa manter o centro da mira repousando de forma contínua sobre o modelo do inimigo por pelo menos **0.25 segundos** (250 ms).
- Se a mira sair do inimigo antes desse prazo, o contador de tempo de mira é zerado na hora.

### Supressão Total ao Disparar (*No Target ID while firing*)
- Durante o combate ativo, o nome é completamente suprimido.
- Se o jogador estiver segurando o gatilho (`trigger_held`) ou se houver disparo recente / recuo ativo (`firing_suppress_timer_ > 0.0f`), o Target ID é ocultado e o contador de mira é zerado.
- Isso impede que o jogador utilize o texto como assistência de mira em meio a rajadas (*sprays*) ou fumaça de disparos.

---

## 3. Arquivos Envolvidos e Testes

- `src/game/coop_pvp.h` / `src/game/coop_pvp.cpp`:
  - `bool EnemyLineOfSight()`: avaliação por raycast de desobstrução entre a câmera local e o corpo/cabeça do oponente.
- `src/game/multiplayer.h`:
  - `AdminAlwaysShowEnemyTag()`, `SetAdminAlwaysShowEnemyTag(bool)`: controle atômico do override de admin.
  - Timers internos: `enemy_spotted_timer_`, `enemy_aim_dwell_time_`, `firing_suppress_timer_`.
- `src/game/multiplayer_debug.cpp`:
  - Checkbox `"Always show enemy health tag (PvP)"` na seção PvP & Combat HUD da janela F8.
- `src/game/multiplayer.cpp`:
  - Integração do Target ID em `DrawPartnerTag`, cálculo de raycast com `RayBones`, temporizadores de *dwell* e renderização minimalista abaixo da mira.
- `tests/test_coop_pvp.cpp`: validação do ciclo de vida PvP e regras de dano/revanche.
