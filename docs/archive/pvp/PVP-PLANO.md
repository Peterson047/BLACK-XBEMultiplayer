# PvP: estado da versão de teste

Branch `codex/pvp-arena`, base `152fb66`. Planejamento e execução autorizados em 27/10/2026.

**Pronto para teste manual:** duelo para dois jogadores na rua inicial de Veblensk. Instruções: [PVP-TESTAR.md](PVP-TESTAR.md).

## Implementado

- Host anuncia `PvpArena` na sala; convidado adota o modo antes de carregar e confirma suporte em Ready. Pacotes mantêm o tamanho anterior. Ready legado não libera partida PvP. A barreira exige dois jogadores.
- Três spawners da campanha e caminhos de replay bloqueados. Auditoria contínua conta NPCs e verifica o corpo remoto, sem editar pools ou teleportar bots para escondê-los.
- Corpo remoto criado sem NPC ativo: descritor residente 30 de Veblensk, tipo de animação 6 e mesh 2, resolvidos a partir dos gerenciadores da carga atual. Validações verificam ordinal, tipo, quantidade de meshes, clips e slot. O slot temporariamente emprestado é restaurado pelas rotinas existentes.
- Tiros nativos geram intenção PvP. O host verifica rodada, gerações de vida dos dois jogadores, proteção, cadência mínima, arma equipada reportada, origem, direção, alcance, volume do alvo e obstrução geométrica. Calcula dano pelo catálogo local da arma, sem aceitar o dano numérico do convidado.
- Vida de 100 HP, K/D e spawn publicados pelo host em eventos confiáveis. HUD PvP substitui o painel de objetivos. Morte lógica não executa morte/reinício de campanha; o controlador nativo permanece vivo, enquanto o modelo remoto executa o clip `death` e mantém a pose final até reaparecer. Movimento e disparo bloqueados durante eliminação.
- Respawn após cerca de 2,2–3,2 segundos, vida cheia e dois segundos de proteção. Host observa o convidado próximo ao ponto enviado antes de liberar o participante; isso evita avaliar a posição anterior durante a entrega do teleporte.
- Sorteio entre oito candidatos da rua. Consultas em execução verificam piso, altura e folga do volume; pontos a menos de cinco metros do adversário são excluídos. Sem candidato, aguarda. Eventos de outra rodada/geração não podem causar dano após respawn.
- Limites da área: x de -82 a -40, z de 12 a 43; altura de -38 a 5. Sair provoca respawn e morte sem ponto ao adversário. O carregador observado da arma atual é reposto no respawn.
- Lançador `tools/pvp_play.sh host|join`, gate nativo `tools/pvp_check.py` e testes de geometria/seleção em `tests/test_coop_pvp.cpp`.

## Evidência nativa

Captura de 95 segundos, seed 3178734609, duas instâncias com input nativo de disparo e movimento, câmera diagnóstica olhando o parceiro:

| Evidência | Resultado |
| --- | --- |
| Acertos confirmados host → convidado | 4; uma eliminação |
| Acertos confirmados convidado → host | 7; uma eliminação |
| Spawns do host | pontos 4, 3 e 5, gerações 1, 2 e 3 |
| Spawns do convidado | pontos 6 e 4, gerações 1 e 2; recebidos e observados pelo host |
| Tiros recusados por geometria | 85 |
| Limite da arena | um retorno do host, sem ponto ao oponente |
| NPCs | zero nas amostras; corpos remotos ativos |
| Verificador coop | 1.772 snapshots, 156 eventos, zero entidades sem par e zero divergências |
| Gate PvP | aprovado: dano bilateral, eliminações por tiro, respawn e entrega ao convidado |

Logs, build, resultados C++ e imagens: `out/pvp-validation/20261027-playable/` (ignorado pelo Git). Captura original: `/tmp/coop-run-ILNMNp`. Oito testes C++ passaram, incluindo sessão UDP e PvP. Build Release concluída. A compilação final acrescentou também a guarda de epoch antes de capturar tiros locais; a captura de combate usa o mesmo caminho de jogo, antes dessa guarda adicional de transição.

Os primeiros experimentos recusaram todos os pontos porque a consulta não incluía a geometria dos setores e porque a faixa vertical presumida era curta. O caminho atual usa máscara 3, cobrindo unidades de colisão do nível e objetos sólidos, sem os personagens; a sondagem mediu piso entre aproximadamente -3,69 e -0,35 nos candidatos. Não reaproveitar a interpretação antiga de que retirar o bit 1 preserva paredes e piso estáticos.

## Próxima validação e evolução

- Duas pessoas: sensação da mira, movimento em coberturas/escadas, oclusão, vários respawns, munição e clareza do HUD.
- Verificar novas rodadas/reload e desconexão; não oferecer reconexão como funcionalidade pronta.
- Refinar os pontos medidos e rejeitar superfícies inadequadas por normal/suporte completo; as consultas atuais de piso e folga não equivalem a uma cápsula física completa nem a navegação validada de toda a missão.
- Refinar correspondência do proxy local com o modelo remoto, especialmente mira/agachamento, e tornar a proteção visível.
- Balancear armas, validar inventário e cadência específica por arma no host, simular movimento remoto e adicionar compensação de latência antes de uso competitivo.
- Granadas/explosões, outros mapas, UI de escolha de modo e partidas com regras completas ficam para depois deste teste funcional.

Regressão final do coop padrão na build entregue, 30 segundos: aprovada, 440 snapshots, 18 eventos, zero entidades sem par e zero divergências. Captura `/tmp/coop-run-HOehYe`; cópias dos logs `coop-regression-host.log` e `coop-regression-guest.log` na pasta de evidências.

## Morte e regiões de acerto

Clip `death` residente em `assets/anim/body.bca`, duração de 0,733 s, sem repetição; pose restaurada por geração de vida no respawn. Cápsulas seguem os 25 ossos do parceiro. Cabeça ×2, tronco ×1, membros ×0,75; dano final limitado a 100. O alvo local do host usa um proxy de terceira pessoa no servidor; não recebe ossos declarados pelo cliente. Overlay opcional `BLACK_PVP_HITBOXES=1`.

Validação bilateral de 90 s: 1.655 snapshots, 148 eventos, zero divergências; gate PvP aprovado. Tronco e braços confirmados nos tiros nativos, mortes e respawns nos dois sentidos. Logs registraram início/fim/reset do clip nas duas instâncias. Evidências em `out/pvp-validation/20261027-death-hits/`.

Headshots nativos confirmados: pistola52HP, incluindo eliminação, com ciclo death/start → hold → reset. Regressão coop após as alterações:30s,392snapshots17eventos, zero divergências (`/tmp/coop-run-Dhl93I`).

## Validação manual e encerramento deste marco

Em 27/10/2026, o usuário confirmou o funcionamento do duelo e, após os ajustes, da animação de morte e dos pontos de acerto. Implementação e documentação consolidadas para commit na branch `codex/pvp-arena`. Os refinamentos seguintes serão discutidos separadamente.

## Evolução posterior: ciclo de deathmatch

A primeira fase de partida está integrada: preparação/contagem, relógio, limite de frags, resultado e revanche por F6 dos dois participantes. Consulte [M1-ENTREGA.md](deathmatch/M1-ENTREGA.md) para a implementação, comandos e evidências atuais. As descrições anteriores registram o marco inicial; inventário, refinamento de rig e fluxo completo de menus permanecem em desenvolvimento.
