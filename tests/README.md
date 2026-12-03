# Testes

Gate único: `bash tools/check.sh` (ou `bash tools/check.sh core` sem toml++). Ele executa:

- `tools/tdm_dev_check.sh`: núcleo TDM (`test_tdm_*`) com ASan/UBSan;
- `tools/pvp_dev_check.sh`: regras PvP/TDM, rig, pulo, kill feed, apresentação, wire, áudio espacial, regeneração de vida e idioma da interface (dez executáveis);
- testes puros de animação, pose, mundo, combate, protocolo, replicação, missão e descoberta LAN.

Os nomes `test_coop_*` são históricos e cobrem código ativo do multiplayer.

`test_mp_health_regen.cpp` verifica espera/interrupção por dano, taxa em diferentes passos de tempo, limite de 100, morte, reinício de vida, inelegibilidade/desativação e pausas longas. O teste de lógica não comprova o console, a configuração TOML ou a replicação em partida; esses caminhos ainda precisam de aceitação com servidor e dois clientes.

Fora do gate:
- `test_coop_session.cpp`: ponta a ponta do transporte host/guest. Hoje falha no cenário 1 (o guest não conecta em 10 s) e precisa de investigação.
- `test_challenger_directory_safety.cpp`: sistema de arquivos do SDK.
- Gates TLS (`tools/tdm_auth_check.py`, `tools/tdm_persistent_check.py`), descritos abaixo.

Testes puros não homologam aparência, áudio ou partidas reais: o teste com jogadores continua necessário ([teste multiplayer](../docs/TESTE-MULTIPLAYER.md)).

## Núcleo TDM isolado

`bash tools/tdm_dev_check.sh` verifica participantes, handshake, framing, autoridade de vida/dano por entidade, vínculo de participantes, pipeline de intenção de disparo, seleção do corpo mais próximo e configuração/política Admin com ASan/UBSan; requer toml++ do build existente (ou TOML_INCLUDE_DIR). O argumento `core` executa participantes/handshake/framing/autoridade por entidade/vínculos/pipeline de disparo/hitscan sem essa dependência. Em ambientes sob ptrace que impedem LeakSanitizer, usar `ASAN_OPTIONS=detect_leaks=0 bash tools/tdm_dev_check.sh`; isso não verifica leaks. Ver [entrega ID01](../docs/archive/tdm-fases/ID01-REGISTRO-DE-PARTICIPANTES.md) para cenários e limites.

Prova TLS Linux com processos reais: `python3 tools/tdm_auth_check.py`. Ver [incremento de autenticação/configuração](../docs/archive/tdm-fases/ID02-AUTH01-CFG01-ENTREGA.md) para escopo, dependências e limites.

O gate TDM passou a incluir `test_tdm_gameplay_wire.cpp` e `test_tdm_server_session.cpp` (dez executáveis com config). O transporte OpenSSL tem gate separado `ASAN_OPTIONS=detect_leaks=0 python3 tools/tdm_persistent_check.py`, que prepara certificados efêmeros e executa `test_tdm_tls_transport.cpp` com ASan/UBSan e oito clientes de protocolo concorrentes. Não são oito clientes jogáveis; ver [T0.2I](../docs/archive/tdm-fases/T0.2I-SESSAO-PERSISTENTE.md).

## Codecs TDM e estado social

O gate `ASAN_OPTIONS=detect_leaks=0 bash tools/tdm_dev_check.sh` inclui agora os codecs de movimento e social/Admin/equipes/partida, além de regras competitivas e sessão. A negociação atual do gameplay é **v4/cap31**, preservando o container `TDG2`; os hellos v1/v2/v3 são incompatíveis antes da admissão. O protocolo isolado de controle v1 continua separado.

`test_tdm_social_wire.cpp` verifica payloads limitados, UTF-8 sem controles, permissões apenas como dados (a autorização permanece no servidor), contadores/épocas, enums conhecidos, ordenação por slot, cauda zerada e projeção de timers relativos de partida. `Committed`, chat aceito ou um campo Admin decodificado não substituem autenticação e a consulta da política atual.

A prova `ASAN_OPTIONS=detect_leaks=0 python3 tools/tdm_persistent_check.py` negocia v4, recusa versões anteriores com oito canais ativos e mantém raízes/colisão como fixtures explícitas. Esse instrumento não executa movimento nativo nem comandos sociais do jogo; o teste de codec não comprova distribuição de chat ou autorização de comandos no runtime.
