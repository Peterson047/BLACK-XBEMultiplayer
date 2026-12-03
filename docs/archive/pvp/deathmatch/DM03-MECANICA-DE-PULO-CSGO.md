# DM03 — Pulo no PvP

O pulo usa cinemática própria sobre o ator nativo. A implementação original do Gemini foi revisada em 28/10/2026 para respeitar os bloqueios do PvP e distinguir o que funciona do que ainda precisa de investigação.

## Entrada e ciclo de vida

`Space` gera uma borda de pressionamento no teclado. `game_info.cpp` consome essa borda e entrega ao módulo uma caixa de entrada com a permissão de jogar e o agachamento do pad filtrado. Morte lógica, contagem, menu de configurações, menu de equipamento e equipamento pendente descartam o pedido. Ele não fica guardado para o respawn. A engine confere novamente as permissões antes de alterar a física.

Segurar Space não gera novos saltos. O jogador precisa soltar e pressionar novamente; a decolagem requer solo, postura em pé e cooldown concluído. Pressionar no ar é consumido sem criar salto duplo. O estado é zerado nos teletransportes/spawns e fora do PvP.

Os nomes `coop_*` são históricos e compartilhados pelo port; este incremento e seu gate tratam apenas de PvP.

## Física e postura

- Impulso inicial: `5.2 m/s`.
- Gravidade do integrador de salto: `11.5 m/s²`.
- Referência puramente teórica: ápice em cerca de `0.45 s`, elevação de `1.18 m`. Colisão e integração nativas podem alterar esses valores; não são altura homologada no mapa.
- Cooldown após pousar: `0.12 s`.
- O hook `sub_001D2950` impede o corte do impulso na subida.
- Perder o chão sem pressionar Space também entra no estado aéreo, a partir da velocidade nativa, e passa a aplicar a política de postura/dispersão de queda.
- Agachar no ar usa o comando explícito e a postura/colisão nativas.

**Não há bônus adicional de clearance homologado.** O cálculo anterior de `0.35 m` era descartado e não modificava colisão. Esse código sem efeito foi retirado. Um duck-jump com ganho de transposição exige medir hull, teto, bordas e retorno à postura em pé; permanece pendente.

## Dispersão

A intenção de tiro PvP recebe dispersão angular no ar: base `0.045 rad`, mais `0.025 rad` por unidade de velocidade vertical absoluta, limitada a `0.175 rad`. No pouso, começa em `0.080 rad` e decai linearmente durante `0.28 s`.

Esse mecanismo foi preservado. A correspondência com impactos/tracers nativos e uma política de dispersão imposta pelo host ainda precisam de homologação própria. Os testes de fórmulas não comprovam essas integrações.

## Arquivos e validação

- `src/game/coop_jump_pure.h`: estado, timers, caixa de entrada e dispersão.
- `src/game/coop_jump.cpp/.h`: integração de engine e consumo da entrada validada.
- `src/common/game_info.cpp`: filtro das permissões e publicação do input.
- `src/game/hooks.cpp` / `coop_world.cpp`: pontos de integração da física.
- `tests/test_coop_jump.cpp`: borda consumida uma vez, descarte em bloqueios, queda de beirada, agachamento explícito, cinemática e dispersão.

Executar `bash tools/pvp_dev_check.sh` para o gate específico de PvP. Evidências da refatoração estão em `out/pvp-validation/20261028-structural/`; resultados nativos e limites ficam em [REFATORACAO-ESTRUTURAL.md](REFATORACAO-ESTRUTURAL.md).
