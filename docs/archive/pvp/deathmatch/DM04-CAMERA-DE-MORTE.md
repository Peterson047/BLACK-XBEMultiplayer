# DM04 — Câmera de morte em primeira pessoa

Incremento de 28/10/2026 sobre `666e55d`. O usuário escolheu uma câmera em primeira pessoa caindo, em vez de mostrar o próprio corpo em terceira pessoa.

## Diagnóstico e decisão

A morte lógica PvP já reproduzia a animação `death` no corpo visto pelo adversário. Para quem morreu, o protagonista nativo continua internamente vivo, impedindo que a campanha encerre a missão. Portanto, sua câmera normal permanecia ativa até o respawn.

A investigação da sequência nativa identificou o dano do protagonista em `sub_001ED2B0`: ao zerar a vida, ele envia a transição 5 ao controlador (`vtable+0x10`). A cadeia de controladores de morte também altera estados do ator e da campanha (`sub_001D54C0`/`sub_002002C0`). Chamar essa sequência inteira não fornece uma operação isolada de câmera que possamos desfazer apenas com um respawn.

Este incremento usa uma animação própria da transformação da câmera no PvP. Não executa o clip ou o fluxo completo de “Mission Failed”. A animação de corpo que o adversário já vê permanece no caminho anterior.

## Funcionamento

- Só inicia com morte local confirmada, posição de morte válida, sessão pronta e epoch atual. HP zero durante preparação da partida não inicia a queda.
- Captura a transformação da câmera do mundo uma vez por vida. A direção fica congelada; mouse, recoil e o takeover de câmera dos testes não conduzem a visão durante a morte.
- Em 0,85 s, desce suavemente até 0,24 m acima da superfície encontrada abaixo da câmera e inclina cerca de 63° lateralmente, com 10° de pitch. Se não houver superfície, usa a posição de morte como referência; nunca sobe em relação à altura inicial. Mantém X/Z para não atravessar paredes lateralmente.
- Mantém essa pose até o respawn. O prazo normal de respawn continua sob autoridade do host (2,2 s após eliminação por tiro); a câmera não adia ou solicita spawns.
- Oculta a lista nativa dos modelos de primeira pessoa (arma, braços e muzzle mesh) enquanto o jogador está morto. Outros jogadores e o mundo continuam renderizados.
- Ao voltar à vida, mudar epoch/mundo ou sair do PvP, abandona a câmera de morte e usa novamente a câmera nativa atual.

O hook existente de `sub_0002B830` aplica temporariamente a transformação antes de o motor construir a visão/frustum. `sub_0002F760` fornece a matriz da câmera. Depois da instalação da visão, a matriz original é restaurada: a câmera visual não teleporta o protagonista nem altera os raios dos tiros. `CaptureMultiplayerCamera` captura a visão que foi efetivamente instalada. Passes ortográficos e da arma são excluídos pelo filtro da câmera do mundo.

Não há novos campos de rede ou mudança do Ready tag: trata-se de apresentação local sobre a morte e a geração já replicadas.

## Arquivos e diagnóstico

- `src/game/coop_death_camera_pure.h`: amostragem da transformação de queda.
- `src/game/coop_pvp.cpp/.h`: início, superfície de apoio, identidade da vida e reset.
- `src/game/hooks.cpp`: instalação temporária da câmera e ocultação dos modelos de primeira pessoa.
- `tests/test_coop_pvp.cpp`: identidade inicial, altura intermediária, pose final estável, ausência de deslocamento horizontal/subida e base ortonormal.

Logs `pvp: death_camera state=falling|settled|restored` permitem conferir o ciclo por jogador/geração. Não substituem a inspeção visual da transição.

## Validação

Evidências locais em `out/pvp-validation/20261028-death-camera/` (ignoradas pelo Git).

- Build Release e nove testes C++ passaram.
- Ensaio PvP de 85 s, P90/MP5, seed 27, gatilho nativo e mira de diagnóstico no osso 11: 807 snapshots/337 eventos, zero divergências; oito confirmações de equipamento, 22 hits. Gates de combate bilateral, eliminação, respawn, entrega ao convidado e zero NPCs passaram.
- Queda, pose final e retorno foram registrados nos logs dos dois lados. Capturas do convidado inspecionadas mostram inclinação, arma oculta e restauração no respawn. As primeiras capturas do host ainda exibiam a introdução preta da fase e não contam como aprovação visual do host.

O ajuste final de sensação da queda depende do playtest. Não há corpo local em terceira pessoa, câmera de perseguição ou reprodução integral da sequência nativa de missão fracassada.
