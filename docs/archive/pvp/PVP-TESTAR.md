# Teste do PvP experimental

Branch: `codex/pvp-arena`. Use a mesma build nos dois computadores.

## Duas janelas no mesmo computador

```bash
./tools/coop_window.sh
```

O script compila incrementalmente e abre host PvP à esquerda e convidado à direita. Teclado e mouse controlam a janela focada. Feche uma janela ou pressione Ctrl+C no terminal para encerrar ambas. Opcional: `./tools/coop_window.sh 120 15161` limita a sessão a 120 segundos na porta indicada. `COOP_NO_BUILD=1` pula a compilação; `COOP_BIN=/caminho/BLACK` usa outra build.

Ao terminar normalmente, imprime HP, K/D e pontos de spawn. Salva os logs em `out/pvp-sessions/`, inclusive ao encerrar com Ctrl+C. Variáveis de diagnóstico de tiro, stick, warp e câmera são removidas antes de iniciar os jogos. `BLACK_PVP_SEED` continua disponível para reproduzir o sorteio.

## Iniciar em computadores separados

No computador que hospeda:

```bash
./tools/pvp_play.sh host
```

No convidado, substitua o endereço pelo IP do host:

```bash
./tools/pvp_play.sh join 192.168.1.10
```

Para testar duas janelas no mesmo computador, execute o host em um terminal e `./tools/pvp_play.sh join 127.0.0.1` em outro. Só a janela focada recebe teclado e mouse. O menu F10 continua disponível. Porta UDP padrão: 15099; pode ser passada como argumento final dos comandos.

O host começa a carga quando o convidado conecta. Depois da abertura da missão, ambos são reposicionados automaticamente na rua da missão 1. Não é preciso usar os comandos de warp de diagnóstico. `Preparing arena` significa que o host ainda procura pontos seguros ou aguarda os recursos do jogador.

## Ciclo de deathmatch

A versão atual inicia com contagem de três segundos após confirmar os dois spawns. A partida termina por 20 frags ou dez minutos. O host decide o relógio, placar e resultado; empate por tempo não tem prorrogação. Movimento e tiro são bloqueados na preparação, contagem e resultado. Sair da arena custa um frag e uma morte; frags podem ficar negativos.

Ao terminar, cada jogador pressiona **F6 na própria janela** para confirmar a revanche. Ela só começa com os dois prontos e após dez segundos de resultado. A revanche preserva a carga do mapa e reinicia placar/vidas; não é necessário fechar o jogo.

Para testar o ciclo rapidamente, use uma partida de 30 segundos ou um frag:

```bash
BLACK_PVP_TIME_LIMIT=30 BLACK_PVP_FRAG_LIMIT=1 ./tools/coop_window.sh
```

Essas opções são definidas pelo host e enviadas ao convidado. `BLACK_PVP_TIME_LIMIT` aceita 1–86400 segundos; `BLACK_PVP_FRAG_LIMIT`, 1–1000. Valores inválidos usam o padrão e deixam aviso no log. Use a mesma build nos dois lados: esta revisão exige suporte ao ciclo de partida no Ready.

## O que testar

1. Confirme que vê o outro jogador e não encontra bots.
2. Andem e atirem um no outro com a pistola inicial. O painel `PVP ARENA` mostra sua vida, a vida do oponente e K/D. A barra nativa também acompanha a vida, exceto na eliminação, quando o controlador permanece vivo internamente.
3. Ao chegar a zero HP, o jogador reaparece após aproximadamente 2,2–3,2 segundos, com 100 HP e proteção de dois segundos. A morte não deve abrir a tela de derrota da campanha. O outro jogador vê a animação de queda e o corpo permanece caído até o respawn. Movimento e disparo ficam bloqueados durante a eliminação.
4. Confira o aumento do placar de quem acertou a eliminação e do contador de mortes da vítima.
5. Repita para observar os pontos aleatórios. A escolha é do host entre candidatos com piso e espaço livre, a pelo menos cinco metros do oponente. Se nenhum ponto for elegível, o respawn aguarda; ele não deve colocar o jogador dentro de uma parede.
6. Uma parede deve bloquear o dano. A mira precisa cruzar o volume do oponente; não há assistência de mira no modo normal.
7. Sair da área delimitada provoca reaparecimento, uma morte e menos um frag; não dá ponto ao oponente.
8. Termine por tempo e por frags; confirme o mesmo resultado nas duas janelas. Pressione F6 em apenas uma: a revanche deve aguardar a outra. Repita três partidas sem fechar o jogo.

Os controles de movimento, mira, disparo e recarga são os configurados no jogo. O carregador observado da arma atual é reposto no reaparecimento; recarregue normalmente entre combates.

## Limitações desta versão

- Duelo para dois jogadores, somente missão 1 e área delimitada da rua; sem equipes ou reconexão.
- Dano PvP por balas. Granadas, explosões e dano ambiental não reduzem a vida PvP nesta versão.
- Acertos por cápsulas nos ossos: cabeça ×2, tronco ×1, braços e pernas ×0,75. O modelo remoto usa a pose animada; o corpo do próprio host usa uma aproximação de terceira pessoa calculada no host, pois o protagonista nativo só tem braços em primeira pessoa. Ainda é necessário refinar essa correspondência, principalmente agachamento e mira. Sem compensação histórica de latência.
- Morte por clip animado existente, sem ragdoll nem câmera de morte. Sair dos limites mantém o retorno imediato à arena.
- Dano calculado pelo host a partir do catálogo da arma e distância, com teto de 100 por tiro e intervalo mínimo de 90 ms. O balanceamento é provisório.
- Movimento ainda usa a colisão do protagonista de cada processo e a réplica do parceiro do coop. Esta build é para validação funcional em ambiente de teste; não é um servidor competitivo com movimento e inventário totalmente simulados no host.
- Os pontos candidatos pertencem à área inicial e passam por consultas geométricas em execução. Ainda precisamos testar movimento manual, escadas, coberturas e partidas prolongadas.

## Compilar e diagnosticar

```bash
cmake --build out/build/release -j 4
bash tools/dev_check.sh cpp
```

Os logs do jogo ficam em `out/build/release/logs/`. Para reproduzir o sorteio de uma captura, execute o host com `BLACK_PVP_SEED=<número>`; a seed aparece como `pvp: round`. A geometria e a posição do adversário também afetam quais pontos são elegíveis.

O lançador limpa variáveis de input e câmera usadas nos testes automáticos, para que o jogo não mire nem dispare sozinho.

Para visualizar os volumes durante o teste manual:

```bash
BLACK_PVP_HITBOXES=1 ./tools/coop_window.sh
```

Cores: cabeça vermelha, tronco verde, braços azuis e pernas amarelas. O HUD informa a região do último acerto confirmado pelo host.

O fluxo completo de sala/menu, tratamento visual de perda do host e remoção de avisos nativos da campanha ainda pertencem a fases seguintes. Esta entrega usa inicialização pelos scripts e confirmação F6 no HUD.


## Escolha de arma ao nascer

Na revisãoReady0x87, cada jogador escolhe gratuitamente **Pistola** ou **AK** na janela de equipamento. Ambos precisam escolher na primeira vida para começar a contagem. Durante aplicação/espera, o combate fica bloqueado. Após morrer, escolha novamente; experimente AK→Pistola e Pistola→AK e confira primeira pessoa, arma do adversário, carregador e disparo. Não há dinheiro nem rounds de compra. A escolha equipa a arma inicial; o inventário nativo de dois slots continua preservado neste incremento.
