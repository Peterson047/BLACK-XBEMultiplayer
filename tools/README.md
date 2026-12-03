# Ferramentas do repositório

| Uso | Entrada | Observação |
| --- | --- | --- |
| **Gate de testes** | `bash tools/check.sh` (`core` sem toml++) | TDM core com ASan/UBSan, regras PvP/TDM e testes puros. Sem jogo nem assets |
| **Pacote de teste** | `tools/package_mp_test.sh` | Release com `BLACK_DEV_HOOKS=OFF` em `out/mp-test/`; ver [teste multiplayer](../docs/TESTE-MULTIPLAYER.md) |
| Sessão local TDM | `tdm_play.sh` (2 janelas), `tdm_debug_4p.sh` (4 janelas) | Host/guest em loopback; `COOP_BIN` escolhe o binário |
| Gravar spawns | `record_spawns.sh` | Host sozinho; o pulo grava o ponto (`BLACK_SPAWN_RECORDER`) |
| Gates parciais | `tdm_dev_check.sh`, `pvp_dev_check.sh` | Chamados pelo `check.sh` |
| Duelo PvP | `coop_window.sh`, `pvp_play.sh`, `pvp_*check.py`, `pvp_rig_report.py` | Base PvP; ver [scripts PvP](../docs/archive/pvp/PVP-SCRIPTS.md) |
| Recursos derivados do ISO | `extract_mp_map.py`, `prepare_pvp_weapons.py`, `prepare_pvp_audio.py`, `extract_radio_audio.py` | Saídas em `assets/` (ignorado) |
| Áudio TDM | `tdm_audio_check.py`, `audition_tdm_audio.cpp` | Verificação de logs N jogadores e audição das vozes |
| Servidor dedicado (experimental) | `tdm_local_setup.py`, `tdm_auth_*`, `tdm_persistent_*`, `tdm_native_*`, `tdm_menu_check.py` | Abaixo |
| Engenharia reversa/animação/build | `ghidra/`, `anim/`, `build_info.cmake`, `europe_patch.py` | Infraestrutura |

## Servidor dedicado (experimental)

Gate TDM isolado: `bash tools/tdm_dev_check.sh`. Compila o registro de participantes sem engine/recursos do jogo; não inicia sockets nem processos de jogo. Detalhes em [ID01](../docs/archive/tdm-fases/ID01-REGISTRO-DE-PARTICIPANTES.md).

Autenticação isolada Linux: `python3 tools/tdm_auth_check.py` compila o probe C++/OpenSSL, cria PKI temporária e executa doze cenários de controle TLS em loopback. Não inicia o jogo nem configura um Server de produção. O gate TDM completo requer toml++; `bash tools/tdm_dev_check.sh core` cobre identidade e codec sem essa dependência.

Probe nativo parcial: `python3 tools/tdm_native_probe.py --seconds 35`, após build release. Usa flag exclusiva, Xvfb/grupo próprios e hdd_tdm_probe. Ver [T0.2A](../docs/archive/tdm-fases/T0.2A-BOOTSTRAP-NATIVO.md): protagonista ainda presente e nenhum listener/servidor jogável.

Variante com dois corpos cosméticos: `python3 tools/tdm_native_probe.py --proxies --seconds 35`. Mede isolamento nativo e captura imagem quando ImageMagick está disponível. Os corpos não são clientes de rede; escopo e evidência em [T0.2B](../docs/archive/tdm-fases/T0.2B-DOIS-PROXIES-NATIVOS.md).

Variantes procedurais do probe, sempre explícitas e sem participantes de rede:

| Comando adicional | Verificação |
| --- | --- |
| `--proxies --procedural --seconds 35` | Duas posturas e contextos independentes ([T0.2C](../docs/archive/tdm-fases/T0.2C-POSE-POR-CORPO.md)) |
| `--proxies --procedural --transitions --seconds 45` | Recuo/recarga, morte/hold e reinício por geração |
| `--proxies --procedural --lifecycle --seconds 55` | Dois reinícios nativos do mesmo mapa e recriação dos corpos |

As duas últimas variantes rodam separadamente. Critérios e limites em [T0.2D](../docs/archive/tdm-fases/T0.2D-TRANSICOES-E-CICLO-DE-VIDA.md).

Autoridade por entidade com rigs e oclusão nativos: `python3 tools/tdm_native_probe.py --proxies --combat --seconds 45`. Executar separadamente das variantes procedural/transitions/lifecycle. Usa entidades de diagnóstico com vida/geração/sequência próprias; não há arma funcional ou clientes conectados. Critérios e limites em [T0.2E](../docs/archive/tdm-fases/T0.2E-AUTORIDADE-POR-ENTIDADE.md).

O probe TLS também valida criação/revogação de vínculos após autenticação: `python3 tools/tdm_auth_check.py --report out/tdm-validation/auth-binding.json`. São doze trocas seriais, não conexões persistentes de gameplay. O gate TDM inclui oito executáveis; ver [T0.2F](../docs/archive/tdm-fases/T0.2F-VINCULO-DE-PARTICIPANTES.md).

O pipeline de intenção é exercitado após autenticação com `python3 tools/tdm_auth_check.py --report out/tdm-validation/auth-shot-pipeline.json`. O backend dessa prova é uma cena vazia do servidor; não há disparos de gameplay enviados pelo cliente. Contrato e limites em [T0.2G](../docs/archive/tdm-fases/T0.2G-INTENCAO-DE-DISPARO.md).

Pipeline com rigs e oclusão nativos: `python3 tools/tdm_native_probe.py --proxies --shots --seconds 45`. Variante separada das demais; duas entidades com identidades de fixture, sem clientes de rede. Critérios e limites em [T0.2H](../docs/archive/tdm-fases/T0.2H-PIPELINE-E-RAYCAST-NATIVO.md).

Sessões TLS persistentes com oito clientes de protocolo: `ASAN_OPTIONS=detect_leaks=0 python3 tools/tdm_persistent_check.py`. Inclui transporte C++ com ASan/UBSan, PKI temporária, gates de disparo pela rede, reconexão e isolamento. Usa pose/equipamento fixos e colisão vazia; não inicia o BLACK. Ver [T0.2I](../docs/archive/tdm-fases/T0.2I-SESSAO-PERSISTENTE.md).
