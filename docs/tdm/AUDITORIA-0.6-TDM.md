# Auditoria TDM para a 0.6

Revisão independente solicitada pelo usuário, realizada pelo agente `tdm_opportunities` em 22/11/2026, somente leitura, na base `bf09d85`. Root conferiu os pontos de times, catálogo, arma fixa do co-op, ragdoll e limite do Cemetery. Não houve partida ou homologação de runtime nesta auditoria.

Call of Duty, CS e CrossFire são referências de clareza, resposta das armas e ritmo; as propostas não alegam reproduzir mecânicas específicas de versões desses jogos. Plano principal: [Refinamento 0.6](../REFINAMENTO-0.6.md).

## Sistemas já existentes

- Dano autoritativo, regiões do corpo, queda de dano por distância, coronhada, granadas, proteção e confirmação de acerto.
- Arsenal com 11 armas, três categorias, seleção confirmada pelo host e janela de seleção no nascimento.
- Corrida, pulo, momentum, agachamento, pose remota, blend direcional, torso/mira e reload.
- Placar/tempo, morte/respawn, killfeed, medalhas, locutor e vozes de facção.
- Limite de frags/tempo, contagem, resultado, revanche/voto e rotação de mapas.
- Chat geral/time, identificação de aliados, ping no placar e controles web/toque.

Não apresentar esses sistemas como novidades da 0.6: a entrega é sua integração e refinamento.

## P0 — confiabilidade e justiça

### Dano AK/pistola

`src/game/mp/match/mp_match.cpp:805–856` rejeita tiros por fase, vida/epoch, sequência, loadout pendente, arma concedida, cadência e arma equipada antes do hitscan. A arma equipada vem da última pose recebida; `mp_match_pure.h::EquippedShotMatches` exige igualdade exata.

Hipótese: a troca pode chegar antes da pose que anuncia a arma. Isso, sozinho, não explica falha persistente por minutos. Correlacionar motivo de rejeição, match/epoch/generation, arma do evento, equipada, concedida/carregada da vida anterior, sequência e idade da pose. Não remover autorização para mascarar o problema.

Aceitação: partida prolongada, ambos os lados causando dano, vários respawns, AK ↔ pistola, troca rápida/durante reload, entrada tardia e atraso/jitter medidos.

### Modos e prontidão

`web/multiplayer.mjs` abre o painel TDM ao inicializar o runtime; isso deve seguir o modo escolhido. Separar visualmente equipando, esperando confirmação de spawn, protegido e pronto. `src/game/mp/ui/multiplayer.cpp` já apresenta parte desses estados.

Aceitação: nenhum menu/input/câmera/arma/áudio de um modo fica ativo no outro. Prontidão visual acompanha confirmação real, não apenas cronômetro local.

## P1 — acabamento e equilíbrio

| Área | Achado | Entrega e aceitação |
| --- | --- | --- |
| Times | `mp_mode_tdm.cpp::GetTeam` usa paridade do slot. | Atribuição autoritativa por ocupação, estabilidade em combate e reequilíbrio entre partidas. HUD/chat/dano/spawns devem consumir a mesma atribuição. |
| Spawns | `mp_match.cpp` já considera distância, visão e aliados, sorteando entre os três melhores. | Ajustar pontos com dados de mortes logo após nascer; não reimplementar avaliação do zero. |
| Limites | `mp_cemetery_boundary.h` retorna contorno vazio. | Levantar coordenadas no mapa antes de ativar restrição. Não inventar um polígono. |
| HUD | Placar, proteção, espera, resultado, killfeed e medalhas existem. | Topo placar/tempo; centro mira/acerto/interação; laterais comunicação; base vida/munição. Escala, tradução, forma/texto e dicas de teclas remapeadas. |
| Arsenal | `mp_loadout_pure.h` lista 11 armas: DC3 Elite, Magnum, Glock, Uzi, MAC10 Elite, P90, MP5, AK47, G36C, M16 A2, Walther 2000. | Catálogo real compartilhado para nomes/ícones/modelos/killfeed. Diferenciar escolhida, confirmada e equipada; não inventar atributos ou disponibilidade. |
| Animação | Estado de reload/disparo e suavização visual já existem. | Testar correr → pular → pousar → recarregar, strafe/agachar, pés sem deslizar, torso/mira, arma firme e FX no cano. Não mudar colisão para corrigir pose. |
| Morte | Câmera de queda/congelamento existe; ragdoll nativo exige flag experimental e depende de AI brain ausente. | Identificar quem eliminou/arma e respawn real; não prometer ragdoll nem killcam pronta. |
| Áudio | Tiros, passos, facções e locutor existem; `mp_footsteps.cpp::Tick` só roda em PvP. | Prioridade para sinais de combate, volumes por categoria; adaptar passos para co-op somente sem duplicar os nativos. |

## P2 — amigos e continuidade

- Convite que identifica sala/servidor/modo/versão e parceiro carregando, sem exigir contas.
- Comandos curtos como reagrupar/apoio, com limite de frequência, expiração e escopo de aliados.
- Assistências somente após um registro autoritativo de contribuição de dano: o último atacante não basta.
- Resultado com continuidade da sessão; sem progressão que dê vantagem competitiva.
- Votação entre mapas já homologados depois da estabilidade da rotação atual.
- Preferências locais de escala e intensidade de feedback, sem esconder mudanças de regra competitiva.

O chat de time já é filtrado pelo servidor em `src/net/network.cpp`; não há necessidade de inventar esse recurso novamente.

## Cuidado ao reaproveitar a arma do co-op

`coop_npcs.cpp::MakeBody` usa hashes fixos `0xD7970000/0x5446127A`, identificados como G36C no catálogo TDM. O jogador descreve uma SPAS-12; sem playtest, registrar apenas **arma fixa do parceiro** e verificar a identificação visual. O fato confirmado é a ausência de equipamento persistente no snapshot co-op, não o nome percebido da arma.

## Recorte recomendado

P0 completo; interface com catálogo real; transições de animação/equipamento; spawns/limites medidos; dois recursos sociais leves. Conquista, Zombies, progressão e killcam ficam fora da entrega principal.
