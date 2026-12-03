# Scripts de execução e validação do PvP

Execute os comandos abaixo a partir da raiz do repositório. O jogo requer os assets locais e uma build configurada; eles não são fornecidos pelos scripts. Os lançadores usam as opções `--coop` do transporte existente e selecionam as regras PvP pela sessão.

## Scripts criados

### `tools/pvp_play.sh`: uma instância para jogar

```bash
./tools/pvp_play.sh host [porta]
./tools/pvp_play.sh join [endereço-do-host] [porta]
```

Padrões: porta UDP 15099, endereço `127.0.0.1`, nomes `PvpHost`/`PvpGuest`, binário `out/build/release/BLACK`. Exemplos entre computadores:

```bash
./tools/pvp_play.sh host 15099
./tools/pvp_play.sh join 192.168.1.10 15099
```

O script não compila: exige binário executável. No host, exporta `BLACK_PVP_ARENA=1`; no convidado, remove essa variável e deixa a negociação de sala definir o modo. Remove variáveis conhecidas de teste de tiro, stick, warp, câmera e morte/vida. Usa `exec`, portanto a saída do jogo continua no terminal e não cria uma pasta própria de sessão. O jogo também tem seus logs em `out/build/release/logs/`.

### `tools/pvp_check.py`: gate dos logs de combate

```bash
python3 tools/pvp_check.py /caminho/host.out /caminho/guest.out
```

Aceita também os arquivos `.log` do harness. Lê logs completos e atribuídos às duas instâncias. Retorna sucesso somente se encontrar:

- Ausência das assinaturas de crash verificadas pelo script.
- Amostra sem NPCs e com corpo remoto ativo em cada lado; nenhuma amostra com NPC sobrevivente.
- Dano confirmado pelo host nos dois sentidos.
- Spawn inicial e geração posterior para cada participante.
- Todas as gerações de spawn do convidado recebidas no log dele.
- Eliminação de cada jogador por tiro do adversário.

Falha termina com código diferente de zero e lista os requisitos ausentes. Uma sessão curta sem tiros pode funcionar e reprovar esse gate: ele exige evidência de combate completo. Não verifica sozinho animação, headshot, variedade dos pontos sorteados, sensação da mira ou todos os possíveis crashes. Esses itens exigem inspeção específica dos logs/modelos.

## Script adaptado

### `tools/coop_window.sh`: duas janelas PvP no desktop

O nome histórico foi mantido. Agora inicia host à esquerda e convidado à direita, com input normal na janela focada.

```bash
./tools/coop_window.sh             # até fechar uma janela ou Ctrl+C
./tools/coop_window.sh 120 15161   # duração e porta
```

| Opção | Comportamento |
| --- | --- |
| Primeiro argumento | Duração em segundos; padrão 0, sem prazo |
| Segundo argumento | Porta UDP; padrão 15161 |
| `COOP_NO_BUILD=1` | Usa a build atual sem recompilar |
| `COOP_BIN=/caminho/BLACK` | Usa outro executável e não o recompila |
| `COOP_BUILD_JOBS=4` | Paralelismo do build incremental; padrão 4 |
| `BLACK_PVP_SEED=3178734609` | Seed do sorteio no host |
| `BLACK_PVP_HITBOXES=1` | Mostra volumes de cabeça, tronco e membros |

Sem override de binário ou build, configura o preset Release se necessário e compila antes de abrir as janelas. Remove todas as variáveis `BLACK_COOP_TEST_*`, warp e takeover de câmera, além de overrides de simulação/física diagnóstica. Isso impede que o teste manual herde movimento, mira ou disparo automático.

Cria `/tmp/pvp-window-XXXXXX/host.out` e `guest.out`. Ao encerrar, inclusive com Ctrl+C, copia os logs para `out/pvp-sessions/<data-hora>-<pid>/`. O encerramento usa os grupos dos dois processos. Ao terminar normalmente, apresenta HP, K/D, número de acertos, pontos de spawn e última auditoria de NPC/corpo. Com Ctrl+C os arquivos são preservados, mas o resumo pode não ser impresso.

Não executa o gate PvP automaticamente: o usuário pode apenas abrir as janelas e caminhar. Para conferir o combate completo, passe depois os dois arquivos a `pvp_check.py`.

## Ferramentas existentes reutilizadas

### `tools/coop_run.sh`: captura automatizada com Xvfb

```bash
bash tools/coop_run.sh 30 15206
```

Executa duas instâncias em displays Xvfb independentes, sem precisar focar janelas. Usa o binário já compilado; requer Xvfb e assets locais. Os argumentos são duração e porta. `HOST_ENV` e `GUEST_ENV` recebem atribuições `VAR=valor` separadas por espaços, específicas de cada instância; não são um shell para comandos arbitrários ou valores complexos com espaços.

O diretório `/tmp/coop-run-XXXXXX/` contém `host.out`, `guest.out`, cópias `.log` ao final e `display.host`/`display.guest`. Os arquivos de display guardam somente o número: para captura externa, o endereço X é `:<número>`. Os displays são encerrados ao terminar. O diretório de logs é preservado.

O harness ativa logs verbosos e, por padrão, um pulso diagnóstico de tiro (`BLACK_COOP_TEST_SHOT=1`). Para validar tiros realmente disparados pelo input nativo, use `BLACK_COOP_TEST_SHOT=0`. Ao final, invoca `tests/coop/assert_coop_log.py`; confira a mensagem do verificador, pois o script imprime o resultado sem propagar necessariamente sua falha como código de saída.

Exemplo do cenário bilateral usado na validação PvP:

```bash
HOST_ENV='BLACK_PVP_ARENA=1 BLACK_PVP_SEED=3178734609 BLACK_COOP_TEST_STICK=0.5,0 BLACK_COOP_TEST_STICK_DELAY=25 BLACK_COOP_TEST_STICK_FOR=30' \
GUEST_ENV='BLACK_COOP_TEST_STICK=-0.5,0 BLACK_COOP_TEST_STICK_DELAY=35 BLACK_COOP_TEST_STICK_FOR=25' \
BLACK_COOP_TEST_SHOT=0 BLACK_COOP_LOOK_AT_PARTNER=1 BLACK_COOP_TEST_TRIGGER=1 \
bash tools/coop_run.sh 90 15203
```

Depois, use o diretório impresso pelo comando:

```bash
python3 tools/pvp_check.py /tmp/coop-run-XXXXXX/host.out /tmp/coop-run-XXXXXX/guest.out
```

Esse cenário usa câmera e input diagnósticos; não é o modo manual. Tempos, framerate, obstruções e deslocamento podem mudar o combate observado: a seed não garante a repetição de todos os eventos.

Foi acrescentada a opção de diagnóstico `BLACK_PVP_AIM_BONE=<0..24>` em `Body::LookAtPartner`: só atua junto de `BLACK_COOP_LOOK_AT_PARTNER=1`, em PvP. O teste com osso 18 confirmou headshots nativos; apontar a câmera para um osso não garante o resultado de cada disparo durante movimento/recoil. O lançador manual limpa o takeover de câmera.

### `tools/dev_check.sh`: testes sem executar uma partida

```bash
bash tools/dev_check.sh cpp
```

Foi incluído `tests/test_coop_pvp.cpp` na lista C++. A suíte verifica geometria das cápsulas, regiões/multiplicadores e seleção de spawn, além dos testes existentes, incluindo sessão UDP. Não substitui o gate nativo. Os modos existentes `syntax`, `e2e` e a execução completa continuam disponíveis, com seus pré-requisitos próprios.

Para compilar o jogo já configurado:

```bash
cmake --build out/build/release -j 4
```

## Leitura rápida dos logs

| Registro | Significado |
| --- | --- |
| `pvp: round ... seed=` | Rodada e seed usada no host |
| `pvp: spawn result=blocked` | Criação de NPC de campanha interceptada |
| `pvp: arena ... npcs=0 ... body_live=1` | Auditoria do isolamento e do corpo remoto |
| `pvp: spawn result=waiting` | Nenhum candidato seguro disponível |
| `pvp: spawn result=applied` | Host escolheu ponto e geração de vida |
| `pvp: spawn result=received` | Convidado recebeu/aplicou spawn |
| `pvp: shot ... result=hit ... region=... rig=...` | Dano confirmado; `animated` ou `local_proxy` identifica o rig do alvo |
| `pvp: shot ... result=rejected reason=...` | Recusa por proteção, vida, arma, origem, parede, miss ou outro requisito |
| `pvp: death_pose phase=start/hold/reset` | Entrada no clip, retenção da pose e retorno após respawn |

Evidências locais do marco: `out/pvp-validation/20261027-playable/` e `out/pvp-validation/20261027-death-hits/`. Essas pastas são ignoradas pelo Git; o código, scripts e documentação são versionados.

## Ciclo de partida (primeira fase do deathmatch)

Os lançadores mantêm as opções do host `BLACK_PVP_TIME_LIMIT` (segundos, padrão600) e `BLACK_PVP_FRAG_LIMIT` (padrão20), com validação de faixa. A negociação exige a revisão PvP com suporte a partida; usar a mesma build nos dois processos. F6 confirma revanche individualmente no resultado. `coop_window.sh` também imprime o último estado/placar de partida; os contadores K/D anteriores continuam no relatório para diagnóstico.

`BLACK_PVP_TEST_REMATCH=1` é exclusivamente diagnóstico: solicita prontidão automaticamente quando a partida termina. Os dois lançadores manuais removem essa variável. Para capturas com `coop_run.sh`, ela pode ser fornecida explicitamente e permite exercitar várias partidas. A confirmação F6 foi validada separadamente, sem essa opção.

Novo verificador nativo:

```bash
python3 tools/pvp_match_check.py HOST_LOG GUEST_LOG 3
```

O argumento final define o mínimo de partidas completas (padrão3). Confere preparação/contagem/jogo/resultado nos dois lados, placares/resultados iguais e imutáveis, reset de frags e consentimento dos dois para revanche. Também recusa acertos registrados fora da fase ativa. Não substitui testes de combate do `pvp_check.py`: com limite de um frag, a partida pode terminar antes de haver eliminações bilaterais, portanto os dois gates têm cenários distintos.

Eventos: `PvpMatch=28` transporta estado versionado de64bytes em `EventState.text`; `PvpRematch=29` confirma o match_id finalizado. Tiros levam match_id em `native_b`, estados de vida em `native_a`. O Ready usa tag PvP0x81 no byte alto para recusar versões de arena anteriores ao ciclo. O epoch continua representando a carga de missão; gerações de vida permanecem crescentes entre revanches.

Na calibração nativa posterior, a tag Ready passou a0x83 (a descrição0x81 acima refere-se ao primeiro marco do ciclo). `BLACK_PVP_RIG_TRACE=1` registra o pareamento de ossos; `tools/pvp_rig_report.py HOST_LOG GUEST_LOG` mede as regiões e `--moving` filtra pares em movimento. `pvp: rig_reference result=captured` indica referência neutra adquirida no próprio motor e `pvp: rig source=local base=native_reference` confirma seu uso. Ver [calibração e limites](deathmatch/DM03-CALIBRACAO-NATIVA.md).

A revisão de cobertura do topo da cabeça usa Ready0x84. `BLACK_PVP_HITBOXES=1` agora desenha o contorno3D das mesmas cápsulas usadas no tiro, sem o antigo limite de60pixels por círculo.

A sincronização de passada usa Ready0x85 e os mesmos scripts. Para testar visualmente: `BLACK_PVP_HITBOXES=1 ./tools/coop_window.sh`; observe caminhada lateral, giro, parada, agachamento e respawn nas duas janelas. O teste manual também deve confirmar que a arma continua estável durante a marcha. Para medir, capture com `BLACK_PVP_RIG_TRACE=1` e rode `python3 tools/pvp_rig_report.py --moving HOST_LOG GUEST_LOG` com logs da mesma máquina.

A identidade de disparo exige Ready0x86. Ambos os executáveis precisam dessa revisão; logs de `pvp: fire` e `pvp: shot ... result=hit` passam a incluir `shot=`. O launcher e os comandos de teste permanecem os mesmos.


## Menu de equipamento — Ready0x87

`./tools/coop_window.sh` abre o seletor em cada vida, sem dinheiro. O launcher limpa `BLACK_PVP_TEST_LOADOUT` e probes de equipamento para manter a interação real. Não há tecla de compra nem economia nesta versão.

No harness, `BLACK_PVP_TEST_LOADOUT=1` escolhe pistola automaticamente (padrão); `6` escolhe AK; `0` mantém o menu aberto; `1,6` alterna por geração. `HOST_ENV`/`GUEST_ENV` permitem valores diferentes. `BLACK_PVP_PROBE_WEAPONS=1` registra catálogo/slots, sem conceder armas sozinho.

Novo script gerado: `tools/pvp_loadout_check.py`.

```bash
python3 tools/pvp_loadout_check.py HOST_LOG GUEST_LOG --require-respawn
```

Confere que cada confirmação tem concessão correspondente e equipamento nativo no log do proprietário, que a contagem só inicia depois dos dois equipados e que não há acertos antes dessas confirmações. `--require-respawn` exige escolhas confirmadas em pelo menos duas vidas de cada participante. O gate de equipamento pode passar sem eliminações bilaterais; mantenha também `pvp_check.py` no cenário de combate apropriado. Não mede ergonomia visual nem faz injeção de pacote adulterado no processo nativo.
