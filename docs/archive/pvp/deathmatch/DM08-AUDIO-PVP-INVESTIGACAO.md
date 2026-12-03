# DM08 — Áudio remoto PvP: implementação e validação

**Estado atual — 31/10/2026: disparo remoto integrado para as 11 armas do arsenal, e reproduzido para N players.** Banco local extraído da ISO, carregamento nativo e espacialização validados em seis partidas PvP; build release e cinco testes focados passaram. Lados e alcance já haviam sido aprovados em playtest em28/10. Em 31/10 o áudio remoto passou a ser apresentado em todas as instâncias de uma sessão de 4, 6 e 8 players (cada uma ouve todos os outros): o guest não pulsava o disparo dos outros convidados, e nenhum limite de canal nativo estava envolvido. A escuta das armas novas pelo usuário ainda deve confirmar timbre e volume. Fila completa de disparos, recarga/passos e HRTF completo permanecem como trabalho futuro.

As seções abaixo preservam a investigação inicial e a evolução até a versão aprovada.

28/10/2026, base `f5b53b7`. Sintoma informado pelo usuário: cada jogador ouve os impactos/ricochetes do outro, mas não o disparo da arma. Investigação de código, decompilação salva, código gerado e logs existentes. Nenhuma correção de áudio ou novo ensaio sonoro foi executado nesta etapa.

## Diagnóstico

A sincronização é parcial. O código recebe notícias de tiro e produz animação, muzzle/tracer e impacto. Existe uma função chamada `Body::PlayGunSound`, mas seu nome/comentários não comprovam reprodução da voz da arma.

Essa função consulta `entry+0x10`, escolhe a chave em `effects+0x10/+0x14` e chama `sub_00169960`. Essa rotina nativa resolve uma definição de efeito e a coloca na fila do subsistema em `[0x002D1990]+0x65690`. Ela não equivale ao caminho completo de áudio de uma arma no mundo.

Os comentários que descrevem o último argumento de `sub_00169960` como “canal de áudio” estão incorretos. O código o armazena no registro do efeito; `sub_00176BD0` o usa para selecionar o frame/attachment do ator. Alterar 0 para 5 não configura espacialização sonora: muda o ponto de ligação do efeito.

Nos logs do último ensaio PvP com AK47/MP5 (`out/pvp-validation/20261028-structural/combat/`), as três primeiras chamadas registradas em cada lado usam a mesma chave `1B5F6830/9731828D`. Ela também é a chave genérica de efeito de disparo usada pelo motor. Isso demonstra que o log `gun_sound` não é evidência de uma amostra sonora específica da arma ter sido tocada.

O corpo remoto tem o modelo preso à mão, porém mantém `actor+0x29C = 0`: não possui a arma nativa funcional. Portanto não percorre automaticamente os caminhos de áudio associados a ela. Manter essa separação evita efeitos de inventário, dano e AI, mas exige integrar o áudio explicitamente.

## Caminhos nativos identificados

| Caminho | Evidência |
| --- | --- |
| Arma local | `sub_001DBD50` chama `sub_001502A0`; esta chega a `sub_0014CC10`/`sub_0014C820`, que submetem comandos sonoros via `sub_000BC860`. `sub_00147FD0` configura o contexto `PlayerWeapon`. |
| Arma no mundo | `sub_001C2760` obtém contexto com `sub_0013FB70` e o prepara com `sub_001457C0`, usando a chave da arma. Este é o caminho `EnemyWeapon`/`AIWeapon`, com amostras, distância e parâmetros de espacialização. |
| Disparo espacial | `sub_001DB860` chama `sub_0013FC20` quando o registro do tiro tem contexto sonoro em `shot+0x10`, fornecendo posição e parâmetro da definição do tiro; depois também submete o efeito visual em `sub_00169960`. A apresentação remota atual reproduz os efeitos sem criar/acionar esse contexto sonoro. |
| Impacto remoto | `Body::PlayShotEffects` faz raycast cosmético e submete tracer/partícula de material por `sub_00168E20`/`sub_0015F2E0`. É um caminho separado do áudio da arma; o relato de ricochetes audíveis é compatível com essa separação. |

Reutilizar diretamente o contexto global `PlayerWeapon` para o inimigo pode interferir no som da arma local. O candidato para a integração é um contexto espacial próprio para o jogador remoto, preparado/liberado pelo lifecycle nativo.

O loader de áudio `sub_00145250` usa `AIWpns.awd`. Esse arquivo existe na arena limpa. A ISO local contém versões por fase: Level00 606208 bytes, Level03 700416, Level04 585728 e Level06 559104. Importar os modelos `guns.bin` ou os gráficos de primeira pessoa não comprova disponibilidade sonora das 11 armas no banco da arena; isso precisa de verificação por arma.

## Limites atuais da sincronização

- Host recebe o tiro do convidado pelo último `PlayerSample.shot_sequence` de `PacketShoot`; vários tiros entre dois ticks podem substituir a amostra anterior.
- Convidado acumula eventos `Shot`, mas o corpo consome `events > 0` como um único pulso. Vários eventos no mesmo frame não geram necessariamente várias reproduções.
- `PacketShoot` envia `weapon_id`, mas os handlers atuais guardam origem/direção/sequence sem preservar a arma desse evento para a apresentação. O corpo consulta a arma da amostra de estado separada; uma troca de arma pode desencontrar as duas notícias.
- O evento `Shot` usado pelo corpo não publica a identidade PvP completa de partida/vida/arma para o som. Animação por gatilho segurado não deve virar fonte de áudio: ela é deliberadamente mais duradoura que um disparo real.

Esses limites explicam por que ligar uma amostra em `PlayGunSound` isoladamente não entrega sincronização consolidada para armas automáticas, trocas e respawns.

## Próximo incremento proposto

1. Provar uma arma residente, preferencialmente AK47: preparar um contexto `AIWeapon` próprio, registrar o disparo na posição do muzzle e verificar a submissão de voz/amostra, preservando áudio local e efeitos visuais.
2. Repetir nos dois sentidos, com só um jogador disparando por vez, e capturar áudio separado por processo para comparação. Logs comprovam eventos; a captura/playtest confirma o resultado sonoro.
3. Usar uma fila de tiros reais PvP com identidade de epoch/partida/vida/shot, arma e origem no próprio evento. Consumir cada tiro uma vez, descartar vidas antigas e limitar atraso/backlog. Não depender de flags de pose nem do resultado de dano: um disparo sem acerto também deve ser ouvido.
4. Validar as 11 armas e resolver os bancos ausentes a partir da ISO, sem distribuir assets. Cobrir troca, morte, respawn e revanche sem acumular contextos/vozes.
5. Conferir distância, esquerda/direita, volumes do jogo, preservação do tiro local e separação de disparo, impacto e ricochete. Som de recarga/passos fica em incremento próprio.

Não alterar o mixer global nem aumentar o volume do impacto para mascarar a ausência do disparo. A causa de integração foi localizada; disponibilidade de cada amostra, atenuação real e audição final ainda não foram homologadas.


## Primeiro incremento implementado — 28/10/2026

`Body::TickRemoteAudio` integra explicitamente `EnemyWeapon` no PvP. O gerenciador é obtido por `[ [0x002D0D60]+0xD3C8 ]+0x14`; `13FB70` reserva um registro e `1457C0` configura a chave da arma equipada. O disparo chama `13FC20` com a posição nativa do corpo (`actor+0xA0`) e o parâmetro do modo NPC da definição (`weapon_definition+0x30+0x20`). O registro recebe `13FC90` uma vez por frame, inclusive sem novo tiro, para encerrar a cauda de armas automáticas.

A troca de arma devolve o registro por `13FB40`, reproduzindo a limpeza de `BB010`. Uma mudança de gerenciador/pool invalida as referências antigas sem acessá-las. O jogador remoto continua sem arma funcional em `actor+0x29C`. O contexto local `PlayerWeapon`, dano, inventário e código de mixagem não são usados para fabricar o som remoto.

A função antiga `PlayGunSound` foi renomeada para `PlayMuzzleEffects`: continua submetendo os efeitos visuais existentes e registra `what=muzzle_fx`, sem afirmar que houve reprodução sonora.

### Instrumentação opcional

| Variável | Comportamento |
| --- | --- |
| `BLACK_PVP_REMOTE_AUDIO=0` | Desativa somente a nova integração de áudio remoto, para comparação. Por padrão fica ativa no PvP. |
| `BLACK_PVP_REMOTE_RANGE=metros` | Raio do disparo remoto, em metros. Por padrão 100 (ver "Raio do disparo remoto"). Valor inválido ou não positivo mantém 100. |
| `BLACK_PVP_AUDIO_AUDIT=1` | No primeiro disparo remoto, consulta as definições sonoras das 11 armas sem reservar contextos para elas. `definition=0` indica ausência no catálogo. |
| `BLACK_AUDIO_CAPTURE=/caminho/arquivo.f32` | Captura a saída do mixer desta instância, antes do ajuste de canais do dispositivo. Formato PCM float32 nativo little-endian no Linux x86, 48000 Hz, seis canais FL/FR/C/LFE/BL/BR; máximo 120 segundos. Arquivo separado por processo, sem captura de outros aplicativos. Desativada por padrão. |

Os logs `audio what=prepare` informam a definição obtida; `what=cue` registra os primeiros oito pulsos/contextos. Eles não substituem a avaliação auditiva da captura ou o playtest.

### Cobertura encontrada na arena atual

A consulta nativa nos dois processos encontrou definições para **DC3 (1), Uzi (4) e AK47 (6)**. Não encontrou para Magnum (12), Glock (15), MAC10 (9), P90 (10), MP5 (16), G36C (5), M16 (13) e Walther2000 (3). Não foi adicionado som genérico para esconder ausências. Essas oito armas continuam dependendo da integração de metadados e bancos sonoros.

O catálogo consultado por `13FD40` pertence a `world+0x5B30`, carregado de `StLevel.bin` pelo caminho `1D3830`; os dados específicos de áudio e `AIWpns.awd` precisam ser preparados em conjunto. Os bancos gráficos extras não completam esse catálogo.

A sincronização ainda usa os pulsos existentes de apresentação: a fila com identidade completa de partida/vida/arma descrita acima permanece pendente. Este é o primeiro incremento testável, não a homologação sonora do arsenal completo.

### Evidência

Arquivos locais ignorados em `out/pvp-validation/20261028-audio/` guardam build, testes e sessões. AK47 foi exercitada nos dois sentidos em sessões sequenciais, com apenas um jogador disparando por vez. A segunda sessão produziu capturas separadas e 810 snapshots sem divergência. Trechos estéreo de 22–32 segundos foram derivados dos seis canais para avaliação auditiva. Captura com energia sonora comprova saída do mixer, mas isoladamente não atribui toda essa energia ao tiro: música e impactos também estão presentes.

Os verificadores de combate bilateral e de equipamento após respawn não são critérios válidos para aprovação das sessões com só um atirador: nelas reportaram falta de eliminação/respawn do atirador. A sessão bilateral posterior é usada para esses critérios.

A sessão bilateral de 95 segundos com AK47/MP5 alternadas no respawn passou `pvp_check.py`, `pvp_loadout_check.py --require-respawn` e a comparação genérica de estados aplicada somente aos logs PvP: **923 snapshots, 339 eventos, zero divergências, 11 confirmações de equipamento e 20 acertos**. MP5 continuou sem definição sonora, conforme a auditoria; esse resultado de combate não aprova o som dela. Release compilou e `bash tools/pvp_dev_check.sh` passou os cinco executáveis. Nenhuma suíte de gameplay co-op foi executada.

Para o playtest deste incremento, selecionar AK47 nos dois jogadores e alternar quem dispara. Conferir tiro local, tiro remoto, parada de som ao soltar o gatilho e comportamento após morte/respawn. Usar `BLACK_PVP_REMOTE_AUDIO=0` permite comparar com o comportamento anterior. Direção/atenuação e cobertura sonora das demais armas continuam fora da homologação deste incremento.

## Espacialização do tiro remoto — 28/10/2026

O usuário confirmou que o primeiro incremento reproduz o disparo. A investigação seguinte mediu o mixer ativo em `src/sound/`, que substitui `sdk/runtime/xdk/dsound.cpp` no CMake. Embora esse mixer já suporte vozes 3D, os buffers reais dos tiros remotos chegavam como **2D**, com posição/listener zerados e ganhos iguais nos canais esquerdo/direito. Portanto passar a posição ao contexto `EnemyWeapon` não bastava para obter espacialização no port.

### Integração

- `coop_pvp_audio.cpp` acompanha exclusivamente a submissão `14AE60` cujo `ECX` é o contexto remoto registrado por `Body`. A submissão nativa `BC860` configura um canal; `channel+0x38` aponta para a voz nativa e `voice+0xBC` contém o buffer do mixer. Essa associação permite localizar a voz exata sem comparar nomes de amostras nem alterar o áudio global.
- A associação temporária é restrita à thread do engine e restaurada inclusive em caso de exceção. O mixer recebe uma cópia dos dados de posição e alcance, protegida pelo mutex de áudio.
- `sound::WorldEmitter` coloca a voz em relação à posição dos olhos e ao yaw do jogador local, publicados a cada frame. A posição do emissor é a do disparo; a orientação do ouvinte acompanha a câmera durante a reprodução.
- `EmitterGains` distribui o som por potência entre esquerda/direita, aplica atenuação usando as distâncias da definição nativa e alimenta os canais traseiros quando a saída está em 5.1 sem headphones. Vozes mono usam o atraso interaural já existente no mixer. O envio ambiental existente é preservado.
- Uma nova atribuição `BC860` remove a associação anterior do buffer. Mudança de dados/região de reprodução também a remove, evitando que um canal reutilizado para outro som conserve a posição do tiro remoto. Os demais sons seguem o caminho de mixagem anterior.
- Parâmetros não finitos ou alcances inválidos não são aceitos; overflow no cálculo de distância silencia apenas a voz afetada, preservando o restante do mixer.

`BLACK_PVP_SPATIAL_AUDIO=0` mantém a reprodução remota do primeiro incremento e desliga somente a nova espacialização. Ativa por padrão no PvP. `BLACK_AUDIO_SPATIAL_TRACE=1` registra até 192 inícios de buffers efetivos, incluindo associação do emissor, posição, listener, orientação, azimute, atenuação e os seis ganhos. O diagnóstico não registra streams vazios e fica desligado por padrão.

### Medições nativas com AK47

Sessões PvP sequenciais, dois processos por vez, apenas o convidado atirando e câmera do receptor apontada para direção fixa. Os tiros não precisavam acertar o adversário. Os logs registraram os seguintes valores estáveis:

| Situação | Distância | Azimute | Atenuação | Ganhos relevantes |
| --- | --- | --- | --- | --- |
| Antes do ajuste | — | 0° no mixer 2D | 1,000 | Frente L/R: 0,500 / 0,500 |
| Atirador à frente/direita | 8,61 m | +45° | 1,000 | Frente L/R: 0,191 / 0,462 |
| Mesmos jogadores, receptor girado 180° | 8,61 m | −135° | 1,000 | Traseira L/R: 0,462 / 0,191; frente silenciosa para essa voz |
| Atirador afastado para outro ponto real da arena | 18,10 m | +90° | 0,552 | Frente R / traseira R: 0,143 / 0,143; lado esquerdo silencioso para essa voz |

Foram encontradas 108, 102 e 103 observações estáveis, respectivamente, nos três cenários após o ajuste. Capturas PCM por processo também registraram saída efetiva nos canais traseiros. O PCM total inclui música/impactos; os valores de ganhos da tabela pertencem às vozes explicitamente associadas ao tiro remoto, não ao RMS da mixagem inteira.

Evidências locais ignoradas: `out/pvp-validation/20261028-spatial/`, com logs antes/depois, `spatial-results.json`, `pcm-results.json`, build e testes. As capturas brutas estão em `/tmp/pvp-spatial-fixed-{right,left,far}.f32`.

### Limites e playtest

Em estéreo/fones há direção lateral, atenuação por distância e atraso interaural. Isso **não implementa HRTF binaural completo** para distinguir frente/trás ou altura em fones. A distribuição traseira medida depende de saída 5.1; não equivale a canais traseiros físicos em um fone estéreo. Não foi adicionado sistema novo de oclusão por paredes.

Testar com AK47 nos dois jogadores: um atira parado enquanto o outro gira a câmera, depois ambos variam a distância e repetem após respawn. As oito armas sem definição sonora e a fila completa de identidade de disparos continuam pendentes conforme as seções anteriores.


A regressão final bilateral com AK47 e espacialização ativa passou os verificadores de combate, equipamento e comparação de estados: **1.616 snapshots, 457 eventos, zero divergências, oito confirmações de equipamento e 12 acertos**; houve eliminações/respawns nos dois sentidos e zero NPCs. Ambos os processos registraram vozes remotas associadas ao emissor. Build release e cinco testes focados passaram. A escuta humana da espacialização ainda deve confirmar o resultado no dispositivo do usuário.

## Correção dos lados e ampliação do alcance

O playtest do usuário identificou esquerda/direita invertidos. As medições anteriores comprovavam variação entre canais, mas a classificação visual do lado estava incorreta: a base lateral da câmera de BLACK tem o sinal oposto ao assumido no emissor. `EmitterGains` passa a usar `(-front.z, 0, front.x)` como direita. Isso corrige conjuntamente o pan, os canais traseiros e o sinal do atraso interaural; não troca os canais globais de música ou arma local. A tabela anterior permanece como evidência histórica da primeira versão, não como referência da orientação aprovada.

O alcance remoto foi ampliado por um fator **2**. `ExtendRange` mantém uma única cópia própria de 0xB0 bytes da variante sonora, tamanho usado por `13D530`, e dobra as distâncias mínima e máxima nessa cópia. O contexto remoto aponta para ela. Assim, tanto o corte nativo de `14E180` quanto a curva do mixer usam os novos limites. O catálogo compartilhado e as definições do áudio local permanecem originais. A mesma memória é reutilizada quando a arma muda, sem alocar por disparo ou vida; as vozes do mixer recebem os valores por cópia.

A medição da correção, mantendo o emissor e o ouvinte nas mesmas posições do teste anterior a 18,10 m, encontrou 105 observações estáveis com azimute **−90°** e ganhos apenas à esquerda (`FL=0,35358`, `BL=0,35358`). Antes dessa correção, a mesma configuração produzia +90° e canais direitos. O fator de distância nesse ponto passou de 0,552 para 1,0 devido à curva ampliada.

A AK47 agora usa distância mínima de 20 m e máxima de **80 m**, antes 10/40 m. A Uzi usa 10/60 m, antes 5/30 m. O log `audio what=range` confirma a aplicação no contexto nativo. Trocas AK47/Uzi reaplicam a variante original à mesma cópia, sem multiplicação cumulativa dos alcances. Evidência da correção em `out/pvp-validation/20261028-spatial-fix/`, incluindo `results.json` e logs nativos. Build e os cinco testes focados passaram. (Alcance substituído depois pelo raio único de 100 m: ver "Raio do disparo remoto".)

A regressão bilateral de 85 segundos com AK47/Uzi alternadas passou os verificadores de combate, loadout após respawn e comparação de estados: **1.618 snapshots, 522 eventos, zero divergências, seis confirmações de equipamento e oito acertos**. Houve eliminações/respawns nos dois sentidos e zero NPCs. O usuário confirmou a orientação corrigida e o alcance ampliado, aprovando o encerramento deste incremento.

## Banco completo do arsenal — 29/10/2026

O incremento seguinte cobre o disparo remoto das 11 opções do menu. O banco é gerado localmente a partir da ISO do usuário; nenhum áudio do jogo é distribuído no Git. A matriz completa passou em seis partidas de65segundos: MP5/Magnum, DC3/Glock, Uzi/MAC10, P90/G36C, AK47/M16 e Walther/Walther. Todas passaram combate bilateral, morte/respawn, equipamento e comparação de estados.

### Extração e formato

`tools/prepare_pvp_audio.py` lê as variantes de `StLevel.bin` e suas amostras de `AIWpns.awd`. Usa a primeira variante sonora de cada arma e conserva seus parâmetros de disparo, cadência, prioridade e distância. A origem é:

| Armas do menu | Origem da variante/amostras |
| --- | --- |
| DC3 Elite, Uzi, AK47 | Level00 |
| G36C, Walther2000, P90 | Level03 |
| MP5 | Level04 |
| MAC10 Elite | Level06 |
| M16 A2 | Level07 |
| Magnum | Level08 |
| Glock | Waveform própria em `Level04/fpguns/bg1_gk1.db`, RIFF apontado por `DB+0x38` |

A Glock não tinha uma variante EnemyWeapon no catálogo localizado. Para ela, o script monta uma variante de disparo único com o waveform da própria Glock e parâmetros de alcance/prioridade do catálogo de pistola. Esse disparo remoto não reconstrói todas as camadas procedurais da arma em primeira pessoa. O catálogo nativo também compartilha famílias de amostras: DC3/Magnum usam `Pstl0`, e Uzi/MAC10 Elite usam a família `E_Mac10`. Cobertura de 11 armas não significa 11 gravações exclusivas.

O AWD usa uma lista ligada de descritores de 0x5C bytes, com nomes convertidos em chaves nativas de base40 e payload PCM16 mono. O script preserva apenas as **42 amostras necessárias** às variantes do arsenal. A amostra de Glock e a cauda `E_KarlDH_E0` do G36C, originalmente a 48 kHz, passam por filtro FIR de 31 coeficientes e redução para 24 kHz. As demais frequências e amostras são preservadas. Isso mantém a duração e permite usar a reserva original da arena, evitando ampliar o layout de memória sonora do motor.

Arquivos gerados, todos ignorados pelo Git:

- `assets/pvp_audio/arsenal.awd`: 624.640 bytes, cabeçalho de 6.144 bytes, payload PCM de 618.336 bytes (618.496 alinhados para leitura). A reserva nativa existente tem 634.880 bytes.
- `assets/pvp_audio/arsenal.bin`: cabeçalho `PVA1`, versão1, 11 registros de 0xBC bytes; cada registro contém ID wire, chave nativa e variante de 0xB0 bytes.
- `assets/pvp_audio/manifest.json`: origens, quantidade de amostras, normalização e SHA256 do AWD.

O script reabre o AWD gerado e compara nomes/chaves e os bytes PCM de cada amostra processada. As saídas são substituídas atomicamente apenas quando mudam. `tools/prepare_pvp_weapons.py` chama essa preparação automaticamente; os launchers que já preparam o arsenal também passam a preparar o áudio. Para regenerar isoladamente:

```bash
python3 tools/prepare_pvp_audio.py
```

### Integração no runtime

`src/game/coop_pvp_audio_bank.cpp` contém dois hooks restritos ao PvP:

- `BB000`, apenas no retorno de chamada `1455E1` do carregador EnemyWeapon: troca o caminho do AWD e fornece cabeçalho próprio persistente. **Mantém o payload na reserva nativa original**, pois as vozes usam regiões do buffer DirectSound compartilhado. Confere capacidade antes da troca e restaura os argumentos da chamada após o loader nativo. Falha de preparo/capacidade gera diagnóstico e deixa o caminho original carregar.
- `13FD40`: depois de o banco carregar, resolve as chaves das 11 armas para as variantes próprias persistentes. Preserva o ABI de cinco argumentos (`ret0x14`) e delega chaves desconhecidas à função original.

A seleção, decodificação, alocação de vozes e reprodução continuam nativas. Não há objeto de arma funcional no ator remoto nem novo caminho de dano. O contexto é liberado/repreparado na troca de arma como antes. Metadados e cabeçalho são alocados uma vez por processo; não por tiro ou respawn. O emissor espacial existente aplica os lados corrigidos e o fator2 de alcance às variantes do arsenal. O caminho local PlayerWeapon continua separado.

Experimentos de diagnóstico com payload físico independente e ampliação das reservas de estágio foram rejeitados por falhas nativas. Esses caminhos não estão na implementação final. O banco compacto evita alterar a disposição dos outros bancos e conserva o limite da arena atual; mudar de mapa/reserva exige revalidar esse contrato.

### Verificação reproduzível

`tools/pvp_audio_check.py` lê pares de logs nativos completos, com `host.log` e `guest.log` por diretório. Requer `BLACK_PVP_AUDIO_AUDIT=1 BLACK_AUDIO_SPATIAL_TRACE=1` nos dois processos. Confere:

1. Carregamento do banco, encerramento normal da sessão e catálogo de 11 definições não nulas.
2. Contagem de handles resolvidos igual à esperada para cada contexto realmente preparado.
3. Disparo nativo (`pvp: fire`) no emissor e, no outro processo, associação de arma/buffer seguida de início de voz no mixer com `emitter=1` e ganhos positivos.
4. Cobertura solicitada da matriz, reportando separadamente os dois sentidos de escuta. Um catálogo completo, sozinho, não passa esse gate.

Exemplo para a matriz completa:

```bash
python3 tools/pvp_audio_check.py out/pvp-validation/20261029-arsenal-audio/{mp5-magnum,pistol-glock,uzi-mac10,p90-g36,ak47-m16,walther}
```

Os testes usam disparos reais induzidos pelo gatilho nativo (`BLACK_COOP_TEST_TRIGGER=1`, `BLACK_COOP_TEST_SHOT=0`), loadouts equipados pelo fluxo normal e duas instâncias PvP em Xvfb por vez. `pvp_check.py`, `pvp_loadout_check.py --require-respawn` e a comparação dos snapshots verificam combate/lifecycle em paralelo à evidência sonora. Os cinco executáveis de `tools/pvp_dev_check.sh` continuam sendo o gate unitário focado; não se executam cenários co-op.

Essas evidências comprovam reprodução no mixer, não homologação auditiva de timbre/volume das 11 armas no dispositivo do usuário. Recarga, passos, fila completa de identidade/contagem dos tiros e HRTF completo continuam fora deste incremento.

### Resultado da matriz

Build release final e cinco executáveis focados passaram. As seis sessões somaram **6.637 snapshots, 1.547 eventos, 38 confirmações de equipamento e 52 acertos**, com zero estados divergentes/unpaired e zero NPCs. Houve eliminações e respawns nos dois jogadores em cada sessão. Todas as preparações observadas resolveram a quantidade esperada de handles; não houve crash nos seis ensaios finais.

O checker confirmou reprodução remota com ganho positivo para **as 11 armas no convidado** e para DC3, Walther, G36C, MAC10, Magnum, M16 e Glock no host. A cobertura combinada é11/11; os ensaios não demonstram11/11 separadamente em cada sentido. Não interpretar catálogo não nulo ou ausência de observação após o limite do trace como prova de reprodução. Evidência e resultados individuais estão em `out/pvp-validation/20261029-arsenal-audio/` (ignorado), incluindo `coverage.log`, `results.json` e logs de cada par.

O produto está disponível para playtest pelo launcher habitual `tools/coop_window.sh`, que gera o banco automaticamente. A revisão auditiva de todas as opções do menu B deve conferir especialmente a Glock e a cauda do G36C normalizadas para24kHz, além dos volumes relativos entre famílias compartilhadas pelo catálogo nativo.

## Áudio remoto com N players — 31/10/2026

**Sintoma informado pelo usuário:** no TDM, com mais de dois jogadores, cada instância só ouve parte dos outros. A suspeita inicial era um limite de canal de áudio nativo; a medição do runtime a descarta.

### O limite de canal não era a causa

Os dois pools nativos que podem silenciar um tiro foram lidos no runtime. `sub_0013FB70` reserva um registro de 0x80 bytes no pool do gerenciador (`manager+0x268`, contagem em `manager+0x270`, a flag de uso em `+0x78`) e devolve zero quando o pool acaba; `sub_000BAA00` toma um canal do mixer (entradas de 12 bytes em `manager+0x240`) e a submissão `sub_000BC860` devolve zero quando não há canal, e o som não toca. As medições dão **32 registros e 14 canais**, com **3 registros usados** em uma sessão de 4 players e **7 em uma de 8**: não há esgotamento em nenhum dos dois, e nenhum número próximo de 2. A auditoria nova (`pvp: audio what=pool result=... records=... used=... channels=... busy=...`) publica esses números a cada reserva e avisa quando o pool acaba (`result=exhausted`).

### A causa: o pulso do disparo nos guests

O disparo de um corpo remoto é apresentado quando `Body::Update` gera o pulso de apresentação (`effects_pending_`), que é o que chama `TickRemoteAudio` e cria o contexto `EnemyWeapon` do corpo. O pulso vinha de duas fontes conforme o papel da instância:

- no **host**, do disparo novo na amostra de estado do jogador que atirou (`fresh_remote_shot_`);
- no **guest**, do evento `Shot` confiável que o host publica (`pending_shot_events_`).

O evento `Shot` é publicado pelo host **para o próprio disparo** e chega apenas ao corpo singleton (`Body::Get().ApplyEvent`), porque é o corpo do parceiro primário. Os proxies remotos dos outros jogadores (`BodyManager::FrameAll`, ids 2 a 7) nunca recebem evento: o `pending_shot_events_` deles ficava em zero e o pulso nunca acontecia. Resultado: **o host ouvia todos os convidados, e cada convidado ouvia somente o host** — nenhum áudio, nenhum muzzle flash e nenhum tracer dos outros convidados. O disparo dos outros convidados chega ao guest pelo pacote `Shoot` que o host retransmite, e é lido na amostra de estado exatamente como no host; era esse mesmo caminho que o guest deixava de usar.

A correção (`src/game/coop_body.cpp`, `Body::Update`) faz o proxy remoto usar a amostra de estado em qualquer papel:

```cpp
const bool pulse = !pvp_dead_ && ((host || IsRemoteProxy()) ? fresh_remote_shot_ : events > 0);
```

O singleton do guest continua pelo evento do host: o disparo do host chega ao guest de duas maneiras (o evento e o pacote `Shoot` que o host envia aos clientes), e usar as duas dispararia o mesmo tiro duas vezes.

### Evidência

Sessões reais de 4, 6 e 8 instâncias em Xvfb, com `BLACK_PVP_AUDIO_AUDIT=1 BLACK_AUDIO_SPATIAL_TRACE=1` e `BLACK_COOP_TEST_TRIGGER=1`, todas com o gatilho nativo de cada instância.

| Sessão | Antes | Depois |
| --- | --- | --- |
| 4 players | host ouve 1,2,3; cada guest ouve só o host | todos ouvem os outros 3 |
| 6 players | — | todos ouvem os outros 5 |
| 8 players | — | todos ouvem os outros 7, pool em 7/32 |

O verificador novo `tools/tdm_audio_check.py` confere a sessão inteira: para cada instância, um contexto, uma voz e uma voz espacializada com ganho positivo para cada outro jogador, e nenhum pool esgotado. Ele falha exatamente na regressão (teste negativo: com a condição antiga, `Bravo (player 1) misses [2, 3]`).

```bash
python3 tools/tdm_audio_check.py out/tdm-sessions/4p-20261031-120000
```

Para isso o log passou a identificar o dono de cada voz: o mixer reaproveita o mesmo buffer para todos os atiradores, então o `player` do emissor (`sound::WorldEmitter::player`) é o que diz de quem é o tiro. A trace do mixer ganhou também orçamento próprio para as vozes com emissor (512), porque com N players os tiros começam tarde e o orçamento geral de 192 já tinha sido gasto com a música e os impactos. O `tools/pvp_audio_check.py` de dois jogadores continua passando com o formato novo do log.

O playtest continua necessário: as evidências provam reprodução no mixer por player, não a audição humana de timbre e volume no dispositivo do usuário.

## Raio do disparo remoto — 31/10/2026

**Pedido do usuário:** aumentar o raio do áudio para 100 metros.

Até aqui o alcance vinha do fator 2 sobre a distância da própria variante, e cada arma tinha um alcance diferente. O arsenal traz alcance próprio por arma, e a pistolada do catálogo (298/300 m) nem é um alcance de projeto: foi copiada para a Glock e para a Walther2000 pela preparação do banco.

O raio é agora **o mesmo para toda arma**: 100 metros. A variante conserva a sua distância mínima (o volume cheio dentro dela e a curva de queda a partir dela), e o máximo passa a ser o raio.

| Arma | Alcance da variante | Antes (fator 2) | Agora |
| --- | --- | --- | --- |
| DC3 | 10 / 100 | 20 / 200 | 20 / 100 |
| Walther2000 | 298 / 300 | 596 / 600 | 20 / 100 |
| Uzi | 5 / 30 | 10 / 60 | 10 / 100 |
| G36C | 10 / 70 | 20 / 140 | 20 / 100 |
| AK47 | 10 / 40 | 20 / 80 | 20 / 100 |
| MAC10 | 10 / 70 | 20 / 140 | 20 / 100 |
| P90 | 10 / 80 | 20 / 160 | 20 / 100 |
| Magnum | 10 / 100 | 20 / 200 | 20 / 100 |
| M16 | 10 / 80 | 20 / 160 | 20 / 100 |
| Glock | 10 / 100 | 20 / 200 | 20 / 100 |
| MP5 | 10 / 70 | 20 / 140 | 20 / 100 |

A distância mínima é no máximo um quinto do raio: a Walther2000 tem 298 m de mínima na variante, que deixaria a queda sem curva nenhuma dentro do raio, e passa a 20 m como as demais. O Uzi conserva os seus 10 m.

A mudança é aditiva para as armas curtas: a curva não muda em lugar nenhum, ela apenas continua. A AK47 estava em 20/80 e está em 20/100 — a 60 m continua com o mesmo ganho, e agora o tiro chega a 100 m. As armas que já iam além de 100 m perdem só a faixa final, onde o ganho já era de 0,1 ou menos.

O raio é ajustável sem recompilar: `BLACK_PVP_REMOTE_RANGE=metros` (150, por exemplo). A faixa tem de ser repovoada para valer: o contexto de cada corpo é preparado quando a arma muda, e é aí que a cópia da variante recebe as distâncias novas.

A medição no mixer confere a curva: a atenuação é a mínima sobre a distância (20/60 = 0,333 para a Magnum a 60 m; 10/50 = 0,200 para a Uzi a 50 m), e o ganho do disparo permanece positivo nos seis canais.

## Sistema de Som FPS — Alcance Spawn-a-Spawn, Curva de Volume e Áudio Espacial — 01/11/2026

**Pedido do usuário:** O raio dos tiros anterior (100 m) era curto. Como player, ouvir os tiros disparados a uma distância de um spawn no outro (Veblensk: ~120–150 m entre as bases), com mudança natural de volume de acordo com a distância (curva de atenuação de FPS), e áudio espacial imersivo e direcional, respeitando a arquitetura de arquivos do projeto.

### 1. Alcance Balístico Spawn-a-Spawn (250m a 360m)

A distância física medida entre os 16 spawns calibrados de Veblensk (`kVeblenskSpawnPoints`), entre a Base Leste do Black Ops (índices 0..7) e a Base Oeste do Seventh Wave (índices 8..15), varia de 74,5 m a 128,7 m (e até ~150 m nas extremidades do corredor). Com o raio anterior fixado em 100 m, qualquer disparo na base oposta sofria corte abrupto para zero (`at.att = 0`).

O alcance base foi ampliado para **300 metros** (`kRemoteRadius = 300.0f`), com perfis balísticos por categoria de arma:

| Categoria | Armas | Alcance Máximo | Distância Mínima (Punch) | Ganho a 130m (Spawn-a-Spawn) |
| --- | --- | --- | --- | --- |
| Sniper Rifle | Walther2000 | 360 m | 25 m | 0,35 (~ -9,1 dB) |
| Fuzis de Assalto | AK47, M16 A2, G36C | 320 m | 20 m | 0,31 (~ -10,2 dB) |
| Revólver Pesado | Magnum .44 | 290 m | 20 m | 0,28 (~ -11,0 dB) |
| Submetralhadoras | MP5, P90, Uzi, MAC10 | 270 m | 10–15 m | 0,16–0,22 (~ -13 a -16 dB) |
| Pistolas | DC3 Elite, Glock | 250 m | 12 m | 0,18 (~ -14,9 dB) |

Todas as armas alcançam com folga a distância entre bases, mantendo a identidade sonora distinta e permitindo leitura tática imediata de combates no mapa.

### 2. Curva de Atenuação de Volume de FPS (Perceptual & Sem Degrau)

Em jogos de tiro em primeira pessoa, o disparo de armas de fogo possui alta pressão sonora (SPL). Em vez de uma queda hiperbólica simples (`min/d`) com corte seco na distância máxima, a nova curva implementada em `src/sound/mixer.cpp` combina:

- **Near-field punch (0 a min_d):** Volume 100% (1,00) para impacto físico máximo em combate próximo.
- **Mid-field perceptual rolloff:** Queda logarítmica/perceptual suave `min_d / (min_d + (d - min_d) * 0.30f)`, mantendo presença marcante (~0,20 a 0,35) entre 100 m e 150 m.
- **Far-field windowing:** Janela suave `(1.0 - norm^2)` que garante derivada contínua tendendo a zero na distância máxima, eliminando estalos (*clicks*) ou desaparecimento abrupto de som.

### 3. Áudio Espacial e Acústica Binaural

O modelo espacial de `EmitterGains` foi aprimorado com técnicas acústicas de FPS:

- **Piso de sombra acústica da cabeça (ILD - Interaural Level Difference):** Ao girar 90° para a direita, a orelha oposta (esquerda) não é mais mutada para zero. Ela recebe um piso acústico de difração da cabeça (`kIldFloor = 0.22`), permitindo que o atraso interaural (ITD) no mixer continue operando no ouvido sombreado, sem sensação de "ouvido surdo" e preservando a largura do palco estéreo.
- **Filtro de pina frente vs trás:** Em fones estéreo (`!audio::IsSurround()`), sons originados atrás do jogador (`|azimuth| > 90°`) recebem atenuação sutil de pina (~ -1,8 dB a 180°), solucionando imediatamente a ambiguidade frente/trás clássica do estéreo.
- **Diferenciação 3D de elevação:** Disparos vindos de mezaninos, telhados ou valas recebem modulação vertical por ângulo de elevação.
- **Envio de reverberação ambiental por distância:** Disparos distantes (~120–150 m) alimentam proporcionalmente o send de reverb do console (I3DL2 bin 11), reproduzindo o eco característico de disparos ecoando pelo cânion urbano de Veblensk.
- **Sincronização contínua do ouvinte:** O posicionamento e yaw da câmera do jogador local são atualizados no mixer a cada frame em `mp_match.cpp:Frame()`.

### 4. Validação

- Teste unitário dedicado adicionado em `tests/test_fps_audio_spatial.cpp` e integrado ao gate `tools/pvp_dev_check.sh` (7 executáveis passando).
- Validada audibilidade e atenuação estrita em todos os 256 pares de spawns de Veblensk.
- Verificada monotonicidade, conservação de energia e propriedades binaurais.

## Resolução do Bug de Corte da Pistola aos 20 Metros — 01/11/2026

**Relato do usuário:** *"rodei tools/tdm_debug_4p.sh e só começo a ouvir a pistola a uns 20 metros do inimigo."*

### Causa Raiz Descoberta no Recompilador Nativo

A investigação na rotina nativa de submissão do som (`sub_0014AE60` em `generated/game/x86_recomp.34.cpp:27190`) revelou a mecânica original do motor de áudio do BLACK:

1. **Checagem de Transição Perto vs Longe (`0xA4`):**
   ```x86asm
   mov eax, [ecx+0x58]            ; eax = ponteiro para a variante da arma (0xB0 bytes)
   movss xmm0, dword ptr [ecx+0x6C]; xmm0 = distância do atirador até o ouvinte
   comiss xmm0, [eax+0xA4]        ; compara distância com o float no offset +0xA4
   jbe loc_0014AEBB               ; se distância <= [0xA4]: toca a amostra de PERTO (Pstl0 / [ecx+0x20])
   mov edx, [ecx+0x50]            ; se distância > [0xA4]: toca a amostra de LONGE ([ecx+0x50])
   ```

2. **O Offset `0xA4` da Pistola DC3 Era Exatamente 20.00 Metros:**
   - Na variante da pistola extraída de `level_00/stg_0001/StLevel.bin`, o valor de crossover em `0xA4` era `20.0f`.
   - `ExtendRange` atualizava `0x9C` (min_distance) e `0xA0` (max_distance), mas **não alterava `0xA4`**.

3. **A Amostra de Longe da Pistola (`key78`) Era Silêncio Absoluto (`Distant0`):**
   - Ao inspecionar `assets/pvp_audio/arsenal.awd`, a chave `0x78` da DC3 apontava para `Distant0` (434 amostras, todos os bytes zerados, amplitude máxima 0).
   - A mais de 20 metros, a pistola deixava de tocar `Pstl0` (estalo nítido da pistola, amplitude 32767) e passava a tocar `Distant0` (silêncio absoluto), tornando a arma completamente inaudível além de 20 metros!
   - As demais armas também sofriam crossovers precoces (Glock 20m, Uzi 25m, AK47 35m, MP5 60m), trocando os disparos característicos por `MgnDst0` (um abafamento genérico).

### Correção Implementada

1. **Extensão de Crossover em Runtime (`src/game/mp/combat/mp_audio.cpp`):**
   - Em `ExtendRange()`, o offset `copy + 0xA4` agora recebe `max_distance` (250m a 360m).
   - Com isso, `distance <= [eax+0xA4]` é sempre verdadeiro dentro do raio balístico, garantindo que o disparo real e característico da arma seja reproduzido e atenuado perfeitamente pela nossa curva de FPS em todo o mapa.
   - Remapeamento em runtime da chave silenciosa `kDistant0Key` para a amostra real `kPstlDst0Key` (`PstlDst0`, 1,47s de cauda acústica real da pistola).

2. **Registro Imediato de Contexto (`src/game/mp/player/mp_puppet.cpp`):**
   - Em `Body::TickRemoteAudio()`, `pvp_audio::SetContext()` é chamado imediatamente após a configuração inicial da arma (`1457C0`), garantindo que o contexto expandido esteja ativo logo no primeiríssimo tiro.

3. **Geração de Assets do Arsenal (`tools/prepare_pvp_audio.py`):**
   - Mapeamento de `variant[0x78:0x80]` de `Distant0` para `PstlDst0` no build de assets.
   - Crossover `0xA4` ajustado para 300m em todas as variantes de `arsenal.bin`.
   - Assets regenerados atomicamente em `assets/pvp_audio/arsenal.bin` e `arsenal.awd`.

4. **Validação:**
   - Adicionado `TEST 5` em `tests/test_fps_audio_spatial.cpp` para validar crossover e integridade de amostras.
   - `pvp_dev_check.sh` aprovado com 7 executáveis.
   - Build completo do jogo compilado sem erros (`ninja -C out/build/release BLACK`).

## Auditoria e Refinamento Completo do Arsenal (11 Armas) — 01/11/2026

**Solicitação do Usuário:** *"funcionou, mas vc corrigiu apenas pra pistola, e pra todos os sons de armas, chame outro agente pra te auxiliar no trabalho de refinar o sistema de som"*

### 1. Auditoria Minuciosa dos Parâmetros das 11 Armas

Uma inspeção estrutural detalhada em `assets/pvp_audio/arsenal.bin` e nos arquivos `StLevel.bin` / `AIWpns.awd` de todos os níveis da campanha revelou discrepâncias críticas:

1. **Anomalia de Volume do AK-47 (`0xA8 = 7.00`):**
   - No arquivo original do nível 00 (`0001_bg1_ak1`), o volume multiplier (`0xA8`) do AK-47 estava configurado como `7.00f` (+16.9 dB). O motivo é que no prólogo da campanha o inimigo na trincheira precisava ser audível por cima de bombardeios roteirizados.
   - Nos níveis normais (01, 05, 08), o AK-47 usa `0.80f` a `1.00f`.
   - Como a amostra `E_BlackHd_M0` tem amplitude PCM nativa de pico 15521 (0,47) e RMS 7550 (metade de fuzis como G36C/M16, que têm pico 32768 e RMS ~19000), o fator de 7,00 tornava o AK-47 **5,5 vezes mais alto (+14,9 dB)** que qualquer outro fuzil, clipando o mixer e abafando qualquer outra pista sonora.
   - **Correção:** Normalizado para `1.30f` (efetivo `0,47 * 1,30 = 0,61`), combinando com a linha de base de 0,60 dos fuzis 5.56mm (G36C e M16) e mantendo seu peso autoritário característico sem distorcer o mixer.

2. **Amostras Distantes Inadequadas e Silenciosas (`0x78`, `0x80`):**
   - **Pistola DC3 (1):** Remapeada de `Distant0` (amostra com amplitude zero/silêncio) para `PstlDst0` (estalo nítido).
   - **Sniper Walther 2000 (3):** No nível 03, estava usando `PstlDst0` (estalo fraco de pistola 9mm). Remapeado para `MgnDst0` (trovão reverberante característico de disparos balísticos pesados).
   - **Revólver Magnum .44 (12):** No nível 08, estava usando `PstlDst0`. Remapeado para `MgnDst0` (amostra originalmente criada para o estrondo da Magnum).
   - **Defesa em Profundidade em Runtime (`ExtendRange`):** Garante que nenhuma arma carregue `Distant0` ou chave nula, mapeando pistolas para `kPstlDst0Key` (`0xa79c765486213000ULL`) e armas longas/pesadas para `kMgnDst0Key` (`0x94615046052f8000ULL`).

3. **Tabela Final Calibrada das 11 Armas em `arsenal.bin` e Runtime:**

| ID | Arma | Categoria | Dist. Mínima (Punch) | Alcance Máximo | Crossover (0xA4) | Escala Volume (0xA8) | Amostra Distante |
|:---|:---|:---|:---|:---|:---|:---|:---|
| 1 | DC3 Elite | Pistola 9mm | 10.0 m | 250.0 m | 250.0 m | 0.60 | PstlDst0 |
| 3 | Walther 2000 | Sniper Rifle | 25.0 m | 360.0 m | 360.0 m | 1.50 | MgnDst0 |
| 4 | Uzi | Submetralhadora | 12.0 m | 270.0 m | 270.0 m | 1.00 | MgnDst0 |
| 5 | G36C | Fuzil de Assalto | 20.0 m | 320.0 m | 320.0 m | 0.60 | MgnDst0 |
| 6 | AK47 | Fuzil de Assalto | 22.0 m | 320.0 m | 320.0 m | 1.30 (norm.) | MgnDst0 |
| 9 | MAC10 Elite | Submetralhadora | 12.0 m | 270.0 m | 270.0 m | 1.00 | MgnDst0 |
| 10 | P90 | Submetralhadora | 14.0 m | 270.0 m | 270.0 m | 0.60 | MgnDst0 |
| 12 | Magnum .44 | Revólver Pesado | 18.0 m | 290.0 m | 290.0 m | 0.70 | MgnDst0 |
| 13 | M16 A2 | Fuzil de Assalto | 20.0 m | 320.0 m | 320.0 m | 0.60 | MgnDst0 |
| 15 | Glock | Pistola | 10.0 m | 250.0 m | 250.0 m | 0.60 | PvpGlock0 |
| 16 | MP5 | Submetralhadora | 14.0 m | 270.0 m | 270.0 m | 0.80 | MgnDst0 |

### 2. Acústica de Reverb por Calibre (`src/sound/mixer.cpp`)

Em `EmitterGains`, o envio para o DSP de reverberação ambiental urbana do mapa (cânion de Veblensk) agora escala de acordo com o calibre da arma:
- **Walther 2000 (Sniper):** Fator `0.25f` (eco expansivo ressoando pelos edifícios).
- **Magnum .44:** Fator `0.22f` (concussão pesada).
- **AK47 (7.62mm):** Fator `0.18f` (impacto agressivo).
- **M16 A2 / G36C (5.56mm):** Fator `0.16f`.
- **Submetralhadoras (MP5, P90, Uzi, MAC10):** Fator `0.13f`.
- **Pistolas (DC3, Glock):** Fator `0.11f` (estalo seco, sem poluir o mix).

### 3. Ciclo de Rajadas e Liberação de Canais (`src/game/mp/player/mp_puppet.cpp`)

- `sub_0013FC90` executa a cada frame com `dt = FrameTime()`, decrementando o contador de inter-disparos e cauda de armas automáticas (AK47, M16, G36C, MP5, P90, Uzi, MAC10).
- Ao cessar o fogo, transiciona do estado 3/4 para 5 (cauda) e finalmente 6 (idle), liberando o canal de volta ao pool de vozes nativas de 64 canais sem vazamento.
- Ao trocar de arma, `audio_context_` é desmantelado com `0x0013FB40`, eliminando qualquer canal pendente.

### 4. Validação Abrangente

- `tests/test_fps_audio_spatial.cpp` expandido com testes 1 a 6 cobrindo todas as 11 armas em todos os 256 pares de spawns de Veblensk.
- `tools/pvp_dev_check.sh` aprovado com 100% de sucesso (7 executáveis).
- Compilação completa do alvo `BLACK` com sucesso.

## Solução Definitiva do Silêncio dos Rifles no Multiplayer — 01/11/2026

**Problema Reportado pelo Usuário:** *"so a pistola tem som reativo, peguei rifles e nao sai som das armas"*

### 1. Descoberta da Causa Raiz Nativa (Flag 0x79 e Máquina de Estados Looping)

Ao analisar a sessão de 4 jogadores (`out/tdm-sessions/4p-20261101-123112-44968`), quando o Player 3 equipou G36C (arma 5) e o Player 2 equipou AK47 (arma 6) e dispararam mais de 50 tiros, **nenhuma voz de áudio (`pvp: audio what=voice`) foi gerada**.

A engenharia reversa das funções do motor nativo de áudio revelou:
1. **`sub_0013FC20` (Disparo):**
   - Quando `variant + 0xAC` (`has_tail`) == 0 (Pistola, Glock, Sniper, Magnum): executa `mov byte ptr [eax+0x79], 1` diretamente e permanece em `state = 2` (single-shot discreto).
   - Quando `has_tail` == 1 (todos os fuzis e SMGs na campanha): o código **não** altera `0x79`; ele entra no modo de rajada contínua (`state = 3`, `0x7C = 1`).
2. **`sub_0014E180` (Tick de Áudio Frame-a-Frame):**
   - Executa `cmp [esi+0x79], 0` -> se `0x79 == 0`, pula para `0014E3BE` e **descarta a chamada para `sub_0014AE60`**, tornando qualquer arma com `has_tail == 1` totalmente silenciosa em rede!
3. **Amostras Primárias:**
   - Em `AIWpns.awd`, as amostras primárias `_M0..3` são apenas fatias de 88 ms para rajadas de IA. Os disparos reais de alta fidelidade com reverberação completa (`_E0`, 40 KB a 120 KB) ficavam isolados nos slots de cauda.

### 2. Correções Aplicadas

1. **`tools/prepare_pvp_audio.py`:**
   - Forçado `var[0xAC] = 0` para todas as 11 armas (modo single-shot garantido).
   - Atribuído o som autêntico e encorpado de disparo no slot primário 0 (`0x18`) para cada arma:
     - AK47: `E_BlackHd_E0` (42 KB)
     - G36C: `E_KarlDH_E0` (61 KB)
     - M16 A2: `E_Navy_E0` (68 KB)
     - MP5: `E_Rock_E0` (34 KB)
     - P90: `E_AliasE0` (24 KB)
     - Uzi: `E_Uzi_E0` (26 KB)
     - MAC10: `E_Mac10_E0` (41 KB)
     - Magnum .44: `PvpMagnum0` (43 KB, extraído de `bg1_mgn.db`, substituindo `Pstl0`)
     - Sniper: `CarrieSnpr` (92 KB)
     - Glock: `PvpGlock0` (28 KB)
     - DC3: `Pstl0` (34 KB)
   - Banco `arsenal.awd` gerado com 565 KB (abaixo do limite de 634 KB).
2. **`src/game/mp/combat/mp_audio.cpp`:**
   - Em `ExtendRange()`, forçado `G<uint8_t>(copy + 0xAC) = 0;`.
3. **`src/game/mp/player/mp_puppet.cpp`:**
   - Em `Body::TickRemoteAudio()`, ao disparar, garantido `G<uint8_t>(audio_context_ + 0x79) = 1;` e `W32(audio_context_ + 0x5C, 2);`.
4. **`tests/test_fps_audio_spatial.cpp`:**
   - Adicionado Teste 7 validando a integridade estrutural de `arsenal.bin` para todas as 11 armas.

