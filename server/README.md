# Servidor dedicado (Linux)

Para conectar o cliente de navegador aos mesmos servidores nativos, consulte
[a instalação da ponte WebSocket/UDP](WEB-MULTIPLAYER.md).

O servidor dedicado é o mesmo binário do jogo rodando com `--tdm --host <porta> --dedicated`, sem ninguém no teclado. O código fica em `src/` (o modo dedicado é `NetworkManager::StartHost(port, /*dedicated=*/true)`, em [`src/net/network.h`](../src/net/network.h)); esta pasta só reúne o que é preciso para montar, rodar e manter o servidor.

## O que o modo dedicado faz

- O slot 0 (o do host) nunca vira jogador: os clientes entram como players 1 a 7, e o servidor não conta no placar nem no número de jogadores da descoberta LAN.
- O protagonista que o engine sempre cria para o servidor fica de fora da partida: não nasce, não toma dano, não manda pose nem estado.
- O cliente fica sabendo que o host é dedicado pelo `JoinAck` (`kJoinAckDedicated`) e não cria corpo para o player 0. Clientes antigos continuam entrando, mas ainda veem o protagonista parado do servidor.

## Arquivos

| Arquivo | Para quê |
|---|---|
| `setup.sh` | Confere os pacotes (Xvfb, Python, Mesa lavapipe) e gera o mapa, as armas e o áudio a partir da sua cópia do jogo em `assets/`. Roda uma vez. |
| `run.sh [porta] [nome]` | Sobe o servidor em segundo plano, sem tela: o renderizador nulo não precisa de display, Xvfb nem Vulkan. Log em `server/logs/`. Usa `server/server.toml` se existir. |
| `server.toml.example` | Modelo das configurações: nome, vagas, senha, MOTD, limites da partida e arquivo de bans. Copie para `server/server.toml`. |
| `cmd.sh <comando>` | Manda um comando para o console do servidor e mostra a resposta (`cmd.sh help`). |
| `query.py <ip[:porta]>` | Pergunta nome, mapa, jogadores e versão a um servidor sem entrar nele. Serve para monitoramento. |
| `stop.sh` | Para o servidor iniciado pelo `run.sh`. |
| `black-server.service` | Exemplo de unidade systemd para deixar o servidor ligado. |
| `metrics.sh` + `black-metrics.timer` | A cada minuto, uma linha em `server/logs/metrics-AAAAMMDD.csv`: CPU e memória do jogo, carga, memória livre, tráfego de rede e jogadores. |
| `maintain-logs.sh` + `black-logs.timer` | Uma vez por dia, comprime os logs de execuções encerradas e apaga os com mais de 30 dias (`SERVER_LOG_DAYS`). |
| `collect.sh <user@host> [chave]` | Na sua máquina: copia logs, métricas e o journal do servidor para `out/server-logs/<host>/` e gera um `summary.md`. |
| `summarize.py <pasta>` | O resumo: execuções, jogadores (entradas, tempo, timeouts, IPs), kills, partidas, chat, erros e carga. |

## Passo a passo

```bash
./build.sh                    # out/build/release/BLACK
server/setup.sh               # uma vez
server/run.sh 1508 "Meu Servidor"
server/stop.sh
```

O servidor dedicado não desenha nada (renderizador nulo, `src/d3d/null_backend.cpp`): cada quadro é a atualização do jogo e a rede, num tick fixo de 60 Hz (`BLACK_SERVER_TICK=20..128`). Antes ele renderizava por software (lavapipe no Xvfb) a 7–13 quadros por segundo, e cada tiro, morte e respawn andava nesse ritmo. No WSL o servidor nulo usa cerca de 45% de um núcleo e 135 MB. `SERVER_RENDER=1` volta ao renderizador de verdade, para diagnóstico (aí o Xvfb e o lavapipe são necessários).

Requisitos de runtime (Ubuntu 24.04, testado numa VPS de 2 vCPUs e 4 GB; `xvfb` e `mesa-vulkan-drivers` só para `SERVER_RENDER=1`):

```bash
sudo apt install xvfb python3 mesa-vulkan-drivers libvulkan1 libshaderc1 libssl3t64 libx11-6 libxext6 libxrandr2 libxcursor1 libxi6 libxfixes3 libxkbcommon0 libwayland-client0 libasound2t64
```

Sem placa de som, o log mostra `audio: failed to open default playback audio stream`; o servidor segue rodando normalmente. Os arquivos do jogo (`assets/default.xbe` e o ISO) e `assets/anim/body.bca` (os clipes dos jogadores remotos, que o servidor usa no rig de hitbox) precisam estar em `assets/`.

## Configurações e console

```bash
cp server/server.toml.example server/server.toml   # edite e reinicie o servidor
server/cmd.sh status                 # partida, placar e jogadores (id, nome, time, kills, ping, IP)
server/cmd.sh say Reinício em 5 minutos
server/cmd.sh kick 3                 # o id vem do status
server/cmd.sh ban 3                  # kick e ban do IP, gravado em server/bans.txt
server/cmd.sh unban 1.2.3.4
server/cmd.sh restart                # reinicia a partida (placar e relógio)
server/cmd.sh fraglimit 30           # também timelimit <min>, grenades <n>, maxplayers <n>
server/cmd.sh password segredo       # "password -" tira a senha
server/cmd.sh reload                 # relê o server.toml sem derrubar ninguém
server/cmd.sh healthregen on         # TDM: ativa regeneração de vida imediatamente
server/cmd.sh healthregen off        # TDM: desativa imediatamente
```

Regeneração de vida é uma regra exclusiva do TDM, desligada por padrão.
Defina `health_regeneration = true` no `server.toml` para persistir e use
`server/cmd.sh reload` para aplicar. Após 5 segundos sem dano, o servidor
recupera 10 HP/s, até 100. Tiros, coronhadas e granadas (inclusive próprias)
reiniciam a espera. Não ressuscita mortos nem cura durante a preparação,
antes da confirmação/equipamento do spawn ou fora da partida em andamento.
O co-op de campanha mantém seu próprio sistema de vida e revive. Os comandos
`healthregen on/off` valem na hora, mas não reescrevem o TOML; `status` mostra a regra.
O servidor informa a regra ao entrar e quando ela muda. A sessão já iniciada
não precisa reiniciar. Pausas longas do motor não acumulam cura instantânea.

O console é um FIFO em `server/logs/console.fifo`, criado pelo servidor; as respostas saem no log com o prefixo `console:`. O `cmd.sh` precisa rodar com o mesmo usuário do servidor (`qkeq` na VPS).

Desde o protocolo 3 (v0.3), o servidor recusa clientes de outra versão com uma mensagem clara, e também recusa quem está banido, quem erra a senha e quem chega com o servidor cheio. Cada jogador recebe o MOTD quando entra na partida, e todos veem quem entrou e quem saiu.

## Logs para análise

O log do jogo (`server/logs/server-*.log`) registra, além da partida, uma linha por minuto com quem está conectado (`NetworkManager: stats`), a entrada e a saída de cada jogador com IP e duração da sessão, os timeouts e o chat. Com `SERVER_VERBOSE=1` (ligado no `black-server.service`) entram também as linhas detalhadas da sessão: cada sala, evento e tiro.

```bash
server/collect.sh qkeq@<ip-do-servidor> ~/.ssh/<chave>
```

Os timers ficam em `/etc/systemd/system/`, com `User` e caminhos ajustados como no `black-server.service`, e são ativados com `systemctl enable --now black-metrics.timer black-logs.timer`.

## Rede

- UDP `1508`: jogo (`host_port` no `black.toml`, ou o primeiro argumento do `run.sh`).
- UDP `1510`: descoberta LAN (`discovery_port` no `black.toml`). Precisa ser diferente da porta do jogo. Numa VPS não serve para nada, porque a busca LAN não sai da rede local: deixe-a fechada no firewall (`ufw deny 1510/udp`).
- O `black-server.service` traz um sandbox do systemd e espera uma conta própria do servidor (`black`, sem shell e sem sudo), diferente do usuário de SSH.
- No WSL2, o IP do servidor é o da VM (`hostname -I`); de outra máquina da rede, é preciso encaminhar as portas do Windows para a VM.

## Conectar do Windows

```bat
windows\join.bat <ip-do-servidor>
```

Ou F10 → aba "Host / Join (LAN)" → Connect by IP. A aba "Connect to Server" é o caminho TDM por TLS, que pede identidade de cliente, e não conecta neste servidor.

Para testar com duas instâncias na mesma máquina, defina `BLACK_COOP_WINDOW_SLOT=1` e `=2` em cada uma: as janelas ficam lado a lado e não pausam ao perder o foco (com a pausa ligada, o servidor derruba por timeout o cliente que fica em segundo plano).
