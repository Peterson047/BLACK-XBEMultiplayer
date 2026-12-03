# DM06 — Menu de armas ao nascer

## Decisão de produto

O usuário priorizou um menu inspirado na escolha de armas do CS e confirmou: **deathmatch, escolher ao nascer, sem dinheiro**. Não há rounds de compra, preços, saldo nem recompensas econômicas. A lista e as condições são iguais para os dois jogadores; a escolha individual substitui o kit obrigatório idêntico previsto anteriormente. Pickups ficam para depois.

O painel atual organiza **11 armas em três colunas**, inspirado na lista por categorias do CS:

| Categoria | Armas |
| --- | --- |
| Pistolas | DC3 Elite, Magnum, Glock |
| SMGs | Uzi, MAC10 Elite, P90, MP5 |
| Rifles | AK47, G36C, M16 A2, Walther 2000 |

Cada cartão permite selecionar com um clique e destaca a arma equipada após a confirmação do host. Durante o carregamento, os cartões ficam desabilitados. A janela se adapta ao viewport e as listas têm rolagem quando necessário. O arsenal é gratuito e igual para ambos. A escolha define a arma equipada nesta vida. O inventário nativo de dois slots continua existindo: o menu não remove todas as armas já possuídas, nem oferece ainda um editor completo de kit.

## Fluxo atual — B no spawn

1. O host aplica o spawn e confirma o equipamento nativo inicial. Sem interação, mantém a arma atual se estiver na lista; caso contrário usa pistola. O menu não abre automaticamente.
2. A primeira confirmação abre uma janela de **5 segundos de tempo real** para pressionar **B**. O HUD informa o tempo restante. Na primeira vida, a contagem inicial da partida consome parte desse prazo.
3. B solicita autorização ao host. O prazo limita a abertura: um menu aberto dentro do prazo continua permitindo escolher depois dos5s. B também fecha o menu; só é possível reabrir se o prazo ainda permitir.
4. **Andar encerra imediatamente a oportunidade naquela vida**, inclusive com o menu aberto. São considerados os atalhos de movimento configurados e os eixos do controle. O host também verifica deslocamento horizontal superior a4cm em relação ao spawn; esse limiar evita cancelar por ruído de posição. Não há nova oportunidade ao parar de andar; ela volta no próximo respawn.
5. A escolha concedida aciona a máquina nativa de carregamento/troca. A interface captura cursor e input de combate. A seleção tem identidade de partida, vida e sequência, e o host verifica o catálogo autorizado.
6. O proprietário confirma após equipar. O host espera observar o convidado no ponto seguro e o ID equipado em seu estado. Esse estado ainda é reportado pelo cliente, sem autoridade integral do inventário.
7. A confirmação inicial permite começar a partida. **Escolhas posteriores não renovam a proteção de spawn** nem tornam o jogador invulnerável enquanto o menu está aberto. A proteção padrão da partida permanece.

O primeiro equipamento bloqueia dano causado/recebido até sua confirmação. Nas trocas opcionais posteriores, o jogador continua vulnerável. Falha nativa após15s mostra uma opção de recuperação; confirmações antigas não confirmam uma escolha diferente.

## Integração nativa

O catálogo observado tem17entradas. A lista aceita os IDs wire1/12/15 (pistolas),4/9/10/16 (SMGs),6/5/13/3 (rifles). `kLoadoutWeapons` contém categoria, nome e chave nativa de cada entrada. Cada executável confere a chave antes de conceder; não aceita endereços de memória do cliente. Espingardas, metralhadora pesada, explosivos e arma bônus ficam fora dessas três categorias. O incremento mantém a regra de dano por balas; não implementa o lança-granadas secundário do M16.

A investigação está ancorada na decompilação já existente em `out/ghidra/decomp/all.c`, no código gerado `generated/game/x86_recomp.52.cpp` e nas capturas nativas. O REA estava conectado, mas sem Ghidra configurado e sem Hopper disponível; não foi feita nova decompilação nem instalação de ferramentas nesta etapa.

O gerenciador de armas é embutido em `player+0x278`: slots em+0x20, arma atual+0x24, chave solicitada+0x30/+0x34, estado de troca+0x38, espera+0x3C, carregador+0x40, capacidade de slots+0x42, slot atual+0x43, ID do catálogo+0x44 e flag de troca+0x45. O fluxo normal de aquisição (`sub_001C9DD0`) agenda esses campos, e `sub_001F0650` carrega os recursos em `sub_001D4F30` antes de `sub_001E2920` criar/equipar a arma.

A implementação agenda essa mesma máquina. Para arma já possuída, pede a troca nativa de slot. Para arma nova, pede a concessão nativa. Não fabrica um pickup nem substitui apenas a arma do boneco remoto. A engine mantém seus dois buffers de primeira pessoa e sua pool de armas. Carregador e reserva usam a capacidade e o máximo nativos; o latch de arma vazia é limpo após preencher. Isso é reposição no spawn, ainda sem contabilidade autoritativa de munição durante combate.

## Rede e código

Ready0x89 exige o arsenal categorizado com11armas; recusa o menu anterior0x88. O tamanho do pacote permanece igual.

- `PvpLoadoutCommand`30: flags0 solicita escolha, flags1 confirma equipamento local, flags2 pede abertura, flags3 cancela por movimento e flags4 fecha por B. `native_b` é partida, `generation` vida, `native_a` sequência da escolha, `extra` ID wire da arma.
- `PvpLoadoutState`31: host publica `event_id` jogador, mesmos campos de identidade; flags0 concede, flags1 confirma, flags2 recusa, flags3 autoriza abertura e flags5 fecha/recusa abertura. `radius` transporta os milissegundos restantes da janela.
- `SpawnLoadout` em `coop_pvp_loadout_pure.h` valida contexto e ordem das escolhas. Retry pendente substitui o pedido anterior; confirmação atrasada não libera um pedido diferente.
- `coop_pvp.cpp` mantém os estados na thread da engine. A interface lê atomics e envia escolha e comandos de abertura/cancelamento por atomics; não acessa memória nativa.
- `common/menu.cpp` incorpora o seletor à captura de input existente. `multiplayer.cpp` desenha a janela junto ao HUD.

## Scripts e diagnóstico

O uso manual permanece `./tools/coop_window.sh`. Use B nos primeiros5s após o equipamento do spawn, antes de andar. O launcher limpa os automatismos para que a escolha seja feita pelo usuário.

`tools/coop_run.sh` escolhe pistola automaticamente por padrão, porque o teste headless não tem operador. `BLACK_PVP_TEST_LOADOUT=0` mantém a arma nativa atual permitida, sem escolha forçada; qualquer ID autorizado força a arma correspondente no equipamento inicial do teste. Dois valores, como `1,6`, alternam por geração de vida. `HOST_ENV` e `GUEST_ENV` permitem escolhas diferentes. Esse diagnóstico não representa interação manual.

`BLACK_PVP_PROBE_WEAPONS=1` registra catálogo, layout do inventário, tabela de armas do mapa e pickups presentes na pool uma vez por epoch. O spike temporário `BLACK_PVP_TEST_EQUIP` foi removido depois de provar o fluxo nativo. O novo verificador `tools/pvp_loadout_check.py` confere concessão, equipamento e confirmação por vida, contagem e bloqueio de dano; `--require-respawn` exige confirmação em duas vidas de cada jogador.

## Evidências anteriores e limites

Evidências em `out/pvp-validation/20261027-loadout-menu/`, ignoradas pelo git. O probe observou17entradas e dois slots. O spike anterior à interface equipou AK nos dois lados, carregador60/reserva500, e passou no gate bilateral de combate/eliminação/respawn/zeroNPCs:524snapshots230eventos, zero divergências.

A primeira captura de menu100s, com host usando pistola e convidado AK, aplicou as escolhas e renovou seleções após mortes do host:691snapshots321eventos, zero divergências. O gate bilateral não passou porque o convidado não foi eliminado; isso não foi contado como aprovação de combate bilateral nem como balanceamento validado.

Não declarar DM06 completo com esse menu. Arsenal ampliado, kit exato por vida, inventário e munição autoritativos, pickups, explosivos e balanceamento permanecem em seus objetivos próprios. O tronco nativo e a referência de rig devem ser medidos novamente ao ampliar o arsenal; a referência atual não é um avaliador independente por arma.


Verificação da interface: captura `menu-host.png` inspecionada e cliques automatizados nos botões reais em Xvfb, sem seleção pelo ambiente. Ambos escolheram AK; no próximo spawn do convidado, o botão Pistola acionou a troca de uma arma já possuída. Três seleções confirmadas; a contagem esperou as escolhas até cerca de110s de captura, sem abandono prematuro.935snapshots227eventos, zero divergências. Isso é teste automatizado da UI real, não aceite manual do usuário.

A captura posterior100s com AK nos dois lados passou no gate bilateral:903snapshots393eventos, zero divergências. A revisão identificou confirmação de equipamento cerca de0,5s antes da observação de alguns spawns do convidado. A confirmação passou a exigir `!awaiting_spawn`, e o verificador ganhou essa exigência explícita; a captura anterior foi preservada com sua falha nesse gate mais estrito, em vez de reclassificada como aprovação da ordem final.


Após o ajuste de observação do spawn, captura80s `/tmp/coop-run-wcOY00` aprovada nos dois gates: combate bilateral completo e equipamento com `--require-respawn`. Oito seleções confirmadas,29acertos após as confirmações,665snapshots282eventos, zero divergências. O gate negativo também recusou uma cópia de log sem confirmações do host. Release e nove testes C++ aprovados, incluindo escolha por vida, retry substituindo pedido pendente, confirmação antiga e recusa de seleção após entrar em combate; sessão recusaReady0x86 e aceita0x87.

O relatório da captura com armas diferentes teve medianas de cabeça0,64–0,86cm e braços1,33–3,11cm; no jogador0 o p95 foi17,30cm na cabeça e22,23cm nos braços. São pares de poses com recarga/tiro e latência de apresentação, não uma homologação nova de cobertura da mesh ou da matriz completa. DM03.1/DM03.2 continuam abertos.

Regressão coop40s aprovada:267snapshots11eventos, zero divergências e nenhuma concessão de loadout PvP. Sintaxe dos scripts shell e Python aprovada. O menu ainda aguarda o aceite visual/manual do usuário.

## Recursos do arsenal e preparação reproduzível

A inspeção da ISO local encontrou `bg1_P90.db` (676763bytes) e `bg1_P90.wdd` (65536bytes) somente em `levels/level_03/fpguns`, ausentes em `level_00/fpguns`. O catálogo global sozinho não garantia carregamento: o teste sem esses arquivos ficou esperando o recurso de primeira pessoa. Essa execução não conta como validação de combate.

`python3 tools/prepare_pvp_weapons.py` reutiliza o leitor XDVDFS de `extract_mp_map.py` para preparar pares DB/WDD das11armas a partir da ISO do usuário para `assets/levels/level_mp00/fpguns`. Para cada arma, encontra o primeiro nível da ISO que contém o par completo de recursos. Confere o conteúdo contra a origem em execuções posteriores e recusa sobrescrever um arquivo diferente. Aceita `--iso` e `--package`; exige o pacote multiplayer já extraído. Os recursos continuam ignorados pelo git e não são distribuídos com o código.

`coop_window.sh` prepara os arquivos antes de abrir PvP; `pvp_play.sh` faz o mesmo para host e convidado. `coop_run.sh` prepara quando PvP é solicitado no ambiente do host. O redirecionamento de arquivos existente permite que a máquina nativa abra os recursos em `Level_00/fpguns` usando o pacote `level_mp00`.

Hashes SHA256 da ISO local:

- DB: `caa3f2d307a3b764400f4db165e2d73ec52d14d1d7c88ebf064687749a6542a2`.
- WDD: `dc26c143c184f5c7b60fb5e9757d2f4c081ebc8015f21c09fb17dde3bd5e7652`.

Os testes C++ cobrem abertura em4999ms, recusa em5000ms, escolha com menu já aberto após o prazo, fechamento sem reabertura expirada, cancelamento permanente por movimento, renovação na próxima vida e confirmação de troca sem apagar a prontidão inicial. O limiar físico do host é complementar à intenção de movimento detectada imediatamente no proprietário.

Validação deste incremento (`out/pvp-validation/20261027-armory-b/`): captura nativa80s com P90 nos dois lados passou os gates de combate bilateral, eliminação, respawn, entrega ao convidado e zeroNPCs. Seis confirmações de equipamento,15acertos verificados,745snapshots302eventos e zero divergências. A captura intermediária durante alteração do launcher abriu um convidado extra; foi encerrada e descartada como aprovação, seguida dessa repetição com launcher estável.

Teste da UI real em Xvfb, com foco e teclado/clique: B abriu para ambos; W em combate fechou o menu do convidado por movimento e B não reabriu. O host abriu aos15,114s e escolheu P90 aos23,565s, após o prazo iniciado aos14,384s; equipamento confirmado aos25,453s. Nova tentativa de B após o prazo manteve o menu fechado. Capturas `menu-final.png` e `expired-b.png` inspecionadas. São testes automatizados da interface, sujeitos ao aceite visual do usuário. A preparação também foi repetida e um arquivo divergente foi corretamente preservado/recusado.

Regressão final: nove testes C++ aprovados; co-op40s com267snapshots11eventos e zero divergências, sem concessões PvP. Sintaxe dos launchers/Python e `git diff --check` aprovados. `coop_window.sh` permanece o comando de teste manual; B abre o menu durante a oportunidade indicada no HUD.


## Painel por categorias — 2026-10-28

`LoadoutCategory` mantém as três categorias junto à lista autorizada. A interface usa tabela ImGui com três colunas e filhos com rolagem, cartões com feedback de hover, estado equipado e espera de equipamento. A arma equipada vem de um atomic atualizado na thread da engine após confirmação; o desenho não lê memória nativa. Não há saldo, preço ou economia. Mantém B, janela de5s, cancelamento por movimento e escolha após o prazo se o menu já estava aberto.

O preparador agora confere22arquivos (DB/WDD de cada arma), reaproveitando recursos existentes e importando os ausentes. Seleciona recursos normais, sem conceder variantes silenciadas nem a arma bônus. Não distribui recursos da ISO. Os nomes foram conferidos na tabela de strings `language/strings/MainUK.bin` e nos modelos do catálogo nativo. A validação de primeira pessoa não homologa a matriz de rig/modelos remotos de todas as armas; essa medição permanece em DM03.


A ampliação revelou uma falha no caminho de inventário cheio: a terceira arma acionava descarte físico da arma atual em `sub_001E2920` → `sub_001E0EB0`, atingindo uma consulta de colisão inválida na arena. A captura com falha foi preservada e não conta como aprovação de troca. O menu agora retira a arma do **slot inativo** pela destruição nativa `sub_001C2A30` e devolve sua entrada à pool; a arma equipada continua viva até a concessão assíncrona preencher o slot vazio. São conferidos slot atual, endereço/alinhamento/ocupação da pool e capacidade antes da operação. Assim, o menu não cria pickups ao substituir uma arma. O inventário continua com dois slots e o kit exato por vida permanece aberto.


Validação do painel categorizado em `out/pvp-validation/20261028-categorized-arsenal/`: nove testes C++ aprovados, incluindo contagens3/4/4, IDs únicos, exclusão das demais classes e recusa deReady0x88. Quatro capturas nativas40s confirmaram equipamento de todas as oito entradas novas em pares12/15,4/9,16/5 e13/3. A captura16/5 terminou com111eventos no host e113no convidado, apesar de zero divergências de estado; essa comparação foi mantida como falha, não aprovação de sincronização final.

Após corrigir o descarte, teste de interface55s confirmou MP5→AK47 e G36C→P90 por cliques reais nos cartões, com menus abertos porB. Quatro confirmações,480snapshots105eventos e zero divergências; os dois verificadores de equipamento e sincronização passaram. Capturas em1280×720 e800×600 inspecionadas, com todas as11entradas legíveis. A preparação dos22recursos passou extração em pacote vazio, repetição idempotente e recusa preservando arquivo divergente. Essas capturas automatizadas não substituem o aceite visual do usuário.

Teste final80s alternando MP5/AK47 por vida: gates de combate bilateral, eliminações, respawn, entrega ao convidado, zeroNPCs e equipamento com `--require-respawn` aprovados. Seis confirmações,18acertos,746snapshots279eventos e zero divergências. A retirada nativa do slot inativo ocorreu em ambos os jogadores, seguida de concessão, tiros e novas vidas sem crash. Logs preservados em `repeated-life/`. Build Release e nove testes C++ aprovados; Python/shell/diffcheck também passaram.

## Correção de postura e idioma — 2026-10-28

O usuário relatou retorno à guarda ao atirar andando e pediu toda a interface do menu em inglês. Título, instruções, categorias, cartões, falhas, espera, prazo de reabertura e dica B do HUD foram traduzidos. As regras continuam B/5s/cancelamento por movimento.

A flag de postura de tiro no PvP passa a incluir o gatilho local pressionado, além do pulso de projétil. Isso mantém o tronco elevado entre balas de uma rajada e quando a arma demora a emitir outro projétil. A retenção também considera a flag de movimento, além da velocidade suavizada, e reinicia na nova vida/epoch. A função pura `CombatAimHold` mantém a postura após atirar enquanto há movimento/recarga, permite baixar depois de parar, não eleva apenas por caminhar e limpa na morte. Co-op mantém a semântica anterior de pulso de tiro.

Essa flag só conduz apresentação; tiros confirmados continuam sendo a origem dos eventos de dano, som, flash e recoil. Não ocupa bits novos (a marcha já usa os bits5–31) nem altera tamanho de pacote. Ready0x8A exige a semântica atual e recusa0x89.

Validação em `out/pvp-validation/20261028-fire-posture-english/`: Release e nove testes C++ aprovados. Casos novos cobrem gatilho sem pulso de projétil, co-op sem retenção por gatilho, intervalos longos em movimento, recarga, parada, caminhada sem tiro e morte. Captura nativa55s com M16/G36C registrou cinco amostras do corpo do convidado a1,12–1,29m/s, todas em `SH_AR_S_160`/estado13;471snapshots144eventos e zero divergências. A captura50s seguinte confirmou a interface em inglês e B abrindo/fechando,425snapshots128eventos e zero divergências. O host permaneceu parado nessa segunda captura, portanto ela não conta como aprovação adicional de movimento. Captura `menu-english.png` inspecionada; aceite visual final continua com o usuário.

Regressão co-op40s aprovada:273snapshots11eventos e zero divergências, com logs preservados. Sintaxe e diffcheck aprovados.

A disponibilidade e o vínculo dos modelos das 11 armas em terceira pessoa foram tratados no incremento [DM03 — armas remotas](DM03-ARMAS-REMOTAS.md). Ele importa bancos nativos completos e evita conservar o modelo anterior quando uma busca falha. Isso não encerra a matriz de pegada/animação/hitbox por arma.
