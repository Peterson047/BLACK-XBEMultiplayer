# M1 — Primeiro ciclo jogável de deathmatch

Estado em 27/10/2026: integrado e testável. Esta entrega fecha o ciclo básico preparação → contagem → jogo → resultado → revanche, com HUD mínimo. Não conclui os nove macros nem as investigações restantes de M0 sobre equivalência de rig e concessão de armas.

## Implementação

O host dirige `Match` na thread do motor, em `coop_pvp.cpp`. `current_match` é independente do epoch da missão. Estado, relógio, regras e placar assinado são enviados em `PvpMatch=28`, usando payload versionado de64bytes em `EventState.text`. O convidado valida versão, limites, ID e revisão monotônica e publica uma cópia sincronizada para o HUD. O relógio visual interpola a última duração restante recebida; só o host decide término.

A revisão PvP exige tag0x81 no byte alto do Ready, preservando os pedidos do byte baixo. Clientes anteriores ao ciclo de partida não liberam a barreira. A sala continua anunciando `PvpArena=1`; não há mudança no tamanho dos pacotes. É necessário usar a mesma build nos dois computadores.

A preparação publica o novo match_id antes de qualquer spawn. O host espera os dois pontos aplicados e observa o convidado perto do destino antes de iniciar a contagem. Após30s sem concluir a preparação, produz resultado interrompido. A contagem dura3s; proteção inicial dos dois começa ao final dela e dura2s. Movimento e disparo ficam bloqueados fora da fase Playing e durante morte.

Tiros levam match_id em `native_b`; eventos de vida levam match_id em `native_a`. O host verifica fase e ID antes de resolver dano. O convidado recusa estado de vida de outra partida. Gerações de vida continuam crescentes entre revanches, como guarda adicional. Epoch e sequência confiável continuam sendo responsabilidade da sessão existente.

A partida usa20frags ou600s por padrão. Suicídio/limites retiram um frag, com placar assinado separado dos contadores diagnósticos K/D. O núcleo resolve o limite temporal antes do tiro no instante do prazo e congela o resultado. A vítima do último frag permanece morta até a próxima partida; não há respawn depois do término.

No resultado, F6 solicita revanche individualmente. A thread de renderização só registra uma solicitação atômica. O convidado envia `PvpRematch=29` pelo canal confiável, identificado pelo match_id encerrado. O host registra consentimentos e aguarda os dois, além de10s mínimos de resultado. Só então reinicia players/placar/timers/proteção/feedback e aplica novos spawns na mesma carga. A fila de comando não recebe uma solicitação nova a cada frame.

A posição de morte tem validade explícita: durante preparação, um jogador sem spawn não é congelado por engano em coordenadas zero. A concessão de armas continua a do protótipo; inventário e pickups serão tratados em DM06.

## Teste manual

```bash
BLACK_PVP_TIME_LIMIT=30 BLACK_PVP_FRAG_LIMIT=1 ./tools/coop_window.sh
```

Jogar até uma eliminação ou até terminar o tempo. Conferir fase, relógio, placar e resultado. F6 em apenas uma janela deve marcar prontidão sem iniciar revanche; F6 na outra libera após o prazo de resultado. Repetir sem fechar as janelas. Para as regras padrão, executar somente `./tools/coop_window.sh`.

Os overrides são do host e têm faixas validadas: tempo1–86400s e limite1–1000frags. `BLACK_PVP_TEST_REMATCH=1` existe apenas para o harness; ambos os lançadores manuais removem essa variável.

## Evidências

| Cenário | Resultado |
| --- | --- |
| Build Release | Concluída |
| Oito testes C++ | Aprovados, incluindo regras/estado e rejeição de Ready da arena anterior |
| Tempo e revanches automáticas,100s | Quatro partidas completas e início da quinta, resultados/reset/consentimentos iguais;1762snapshots224eventos, zero divergências |
| Combate com limite de1frag,95s | Eliminação por tiro encerrou primeira partida: convidado vencedor, placar0–1; segunda encerrou por tempo e terceira iniciou;1631snapshots300eventos, zero divergências |
| F6 pelo HUD real, sem auto-ready,50s | Host sozinho não reiniciou; após F6 no convidado iniciou revanche. Duas partidas completas;776snapshots101eventos, zero divergências |
| Regressão coop normal,30s |394snapshots16eventos, zero divergências |
| Gate PvP bilateral existente | A captura de combate também passou: dano, eliminações e respawn nos dois sentidos, entrega ao convidado e zero NPCs |
| Gate nativo novo | `tools/pvp_match_check.py` aprovado nos cenários acima, conferindo fases/resultados/reset e acertos só durante partida |

Capturas: `/tmp/coop-run-tkPcv4` (tempo), `/tmp/coop-run-SER6FB` (combate), `/tmp/coop-run-MZ3fcf` (F6), `/tmp/coop-run-XrdDdH` (coop). Logs e imagens preservados localmente em `out/pvp-validation/20261027-deathmatch-phase1/`, ignorado pelo Git. A captura por tempo precede o pequeno ajuste de timestamp único do tiro; combate/F6/regressão usam a build posterior.

As garantias de descarte de evento de outra partida têm testes do núcleo e guardas na integração. Não houve ensaio nativo específico de injeção/reordenação maliciosa neste marco. `pvp_check.py` exige eliminações nos dois sentidos e respawns: não deve ser exigido de qualquer captura curta encerrada no primeiro frag. Nesta captura de95s ele também passou graças ao combate ao longo das revanches; seu cenário bilateral continua necessário para validar alterações futuras de combate.

## Pendências

- Medir/unificar proxy local e pose remota; provar concessão de duas armas e implementar inventário/pickups.
- Fluxo completo de sala/configuração no jogo, controles de revanche por gamepad e layout final do HUD.
- Tratar e homologar desconexão/saída em todas as fases: há encerramento no núcleo e checagem de presença, mas a sessão pode deixar InMission antes do motor; não se declara esse fluxo completo.
- Remover avisos de objetivos da campanha ainda visíveis na captura e refinar câmera/apresentação de morte.
- Repor explicitamente o mesmo kit/munição por partida quando DM06 estiver integrado. Hoje preserva arma e política de carregador do protótipo.
- UI/tempo sob latência ainda dependem da homologação DM07; não existe relógio global sincronizado nem compensação de tiro nesta entrega.

A revanche é confirmada no HUD; não há retorno completo à sala/menu. O resultado persiste após10s até ambos confirmarem, em vez de reiniciar automaticamente.
