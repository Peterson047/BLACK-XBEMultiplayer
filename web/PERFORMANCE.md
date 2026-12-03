# Performance do port web — 2026-11-06

Base examinada: `f3905a0` (avanços do Gemini preservados). A página continua
experimental. As medições abaixo usam Node24.19.0 + Dawn/Vulkan offscreen com a
mesma ISO local, não FPS de gameplay em um navegador.

## Alterações

- Recomp, kernel, host e link passam a usar `-O2` por padrão. `BLACK_WEB_OPT=0`
  mantém uma opção de diagnóstico. Não foi ativado fast-math. Memory64, pthreads,
  exceções, tradução de endereços e verificações de acesso são mantidos.
- Tradução de RAM: cache de64páginas por thread. Cada entrada só é preenchida
  após validar limites/commit; spans que cruzam páginas continuam no caminho
  verificado. Uma geração atômica invalida os caches após alterações do mapa.
  Backings são retidos para evitar ponteiro pendente durante release concorrente;
  entradas antigas são liberadas no próximo acesso após a invalidação.
- Texturas: a otimização anterior enviava apenas a imagem inicial de cada
  descriptor. Agora há revisões por conteúdo/paleta, incluindo escrita direta
  sem MarkDirty. Snapshots CPU têm limite de32MiB e1024entradas, com descarte LRU.
  Sem alteração, não há nova decodificação nem payload de pixels; com alteração,
  a imagem é atualizada na ordem do encoder, reutilizando a alocação GPU.
- Pace respeita `Settings::fps_cap`; o limite fixo de33ms do host de diagnóstico
  deixa de reaparecer ao recompilar. Não são necessários patches no Wasm binário.
- `BLACK_WEB_SIMD=1` permite experimentar `-msimd128`. Continua desligado por
  padrão: neste boot, a diferença não foi consistente (786 contra815
  apresentações em20s); não se concluiu melhoria.

## Evidências

- Tradução de memória em Wasm64, duas threads/4milhões de acessos: aproximadamente
  19,1→30,7milhões de traduções/s. O benchmark nativo mostrou ganho maior, mas não
  deve ser usado como estimativa do jogo Wasm.
- Boot em20s: a base produziu128apresentações; o primeiro build final sem SIMD,
  com atualizações dinâmicas corretas, produziu815. A base ainda estava no vídeo
  LO_N_UK; o candidato já tinha aberto AK_N. Isso mede progresso do boot,
  **não FPS constante da mesma cena**. Há quedas para aproximadamente5–15FPS
  no vídeo mais pesado; não há homologação de30/60FPS ou missão.
- Wasm diminuiu de aproximadamente65MiB para17MiB.
- ASan/UBSan: testes de cache, aliases/REP e alocador real passaram.
- Wasm64: invalidação entre threads, decommit/recommit, release/reset, bordas,
  regiões desalinhadas e alocador real passaram. A variante SIMD também passou
  e executou a rotina recompilada real sub_00011000.
- Dawn:47fixtures de shaders/pipelines e testes de pixels do renderer passaram.
  O teste de atualização de textura verifica dois draws com cores distintas no
  mesmo encoder, preservação do primeiro draw, reutilização da GPUTexture e
  ausência de payload para revisão inalterada.

Logs locais ficam em `out/web64-perf` e `out/web64-perf-simd`; não entram no Git.
O probe agora registra bytes de upload, bindings sem payload e mudanças de
revisão. Isso permite verificar que um cache não melhora contadores congelando
as texturas dinâmicas.

## Reproduzir

```sh
# Emscripten4.0.19 ativo; variáveis EMXX/EM_CONFIG normais do ambiente.
BLACK_WEB_THREADS=1 BLACK_WEB_OPT=2 BLACK_WEB_SIMD=0 \
  BLACK_WEB_RECOMP_OUT=out/web64-perf/recomp \
  python3 web/build-recomp.py out/web-game/generated
BLACK_WEB_OPT=2 BLACK_WEB_SIMD=0 BLACK_WEB_KERNEL_OUT=out/web64-perf/kernel \
  python3 web/build-kernel.py
BLACK_WEB_OPT=2 BLACK_WEB_SIMD=0 BLACK_WEB_BOOT_OUT=out/web64-perf \
  BLACK_WEB_KERNEL_ARCHIVE=out/web64-perf/kernel/libblack-kernel.a \
  BLACK_WEB_RECOMP_SOURCE=out/web-game/generated \
  BLACK_WEB_RECOMP_ARCHIVE=out/web64-perf/recomp/libblack-recomp.a \
  python3 web/build-boot.py
BLACK_WEB_BOOT_MODULE=out/web64-perf/black-boot-probe.mjs \
  BLACK_WEBGPU_MODULE=/caminho/node_modules/webgpu/index.js \
  BLACK_WEB_PROBE_MS=20000 node web/run-boot-probe.mjs /caminho/Black.iso
```

`tests/bench_web_memory.cpp` mede apenas traduções, com checksum do resultado;
compilar baseline e candidato com as mesmas flags e rodar uma e duas threads.
A versão anterior para A/B pode ser obtida do commit base, sem modificar o
checkout. A compilação do benchmark Wasm usa `-pthread -sPTHREAD_POOL_SIZE=2`
e `-sEXIT_RUNTIME=1`.

Próximas medições precisam separar decode XMV/CPU do tempo GPU e usar uma cena
fixa de gameplay; o contador de Present sozinho não demonstra fluidez visual.

Repetição do candidato: 791 apresentações em 20 segundos (primeiro ensaio: 815),
com 1.389 de 1.693 bindings sem payload e 298 mudanças reais de revisão.
O candidato sem SIMD foi promovido para `out/web64-game`; o runtime anterior
foi preservado em `out/web64-perf/baseline-runtime`.

## Mission rendering and stability work (2026-11-06)

The live Chrome capture identified a real mission-load failure in
`GuestTextures.bind`: nonzero sampler LOD bias was explicitly unsupported.
The browser shader adapter now lowers numbered texture samples to HLSL
`SampleBias`, using a four-float per-draw uniform, preserving the native DC
layout. The shader generator remains shared with Vulkan. See Microsoft's
[SampleBias semantics](https://learn.microsoft.com/en-us/windows/win32/direct3dhlsl/dx-graphics-hlsl-to-samplebias).
A real Dawn readback checks negative/zero/positive bias against distinct mip
colors. Sampler bias on render-target aliases remains zero, matching Vulkan.
Sparse guest vertex registers now retain their shader locations while their
CPU-converted payload remains packed; a 0/3/9 fixture tests the distinction.

Single-player timing hooks were ported from the native implementation. Real
recompiled timer bodies are extracted locally by `tests/run_web_timing.py`;
no guest code is committed. Native sanitizers and Wasm64 checks cover elapsed
time, register/stack parity, divisor, pause, same-frame caching, menu carry,
and the original 33 ms safety clamp. This corrects acceleration above 30 FPS;
**below 30 FPS the native clamp still permits slow motion**. Safe recovery
requires engine substeps and is not claimed here.

Mission tests reached Level_00 and produced real scene/weapon/HUD pixels.
A 120-second RTX 3070 test with scripted Start/A and movement completed
without WebGPU validation errors, but remained around 4–6 FPS in the measured
mission segment. This is not stable or playable performance acceptance.
Earlier isolated Dawn runs used llvmpipe, not the discrete GPU; their FPS
must not be interpreted as hardware performance. The probe now logs adapter
vendor/architecture/device explicitly.

Measured CPU draw preparation initially spent 40–75% of sampled intervals
formatting thousands of state integers with iostreams. Complete state arrays
now cross the ABI as copied binary words; numeric metadata uses `to_chars`.
Full-content bounded shader caches retain original HLSL semantics and use
never-reused source IDs across the ABI. Pipeline keys use compiler IDs,
compiled-shader results use source IDs, and bounded bind-group caches use
actual resource identities plus dynamic uniform offsets. Vertex/index/uniform
uploads are staged on the CPU and flushed once per used buffer before submit,
with tests for two colors in one encoder, buffer growth and reuse over six
frames. None of these changes skip draws or reduce effects.

`BLACK_WEB_PROFILE=1` enables per-draw CPU phase aggregation.
`BLACK_WEB_MEMORY_PROFILE=1` enables per-thread translation counters; use a
kernel built with that same option. `BLACK_WEB_TRANSLATION_CACHE_PAGES` is an
experimental power-of-two kernel setting (default 64). Larger tables are not
selected without a real mission comparison and memory invalidation checks.


Draw batches now preserve complete C++ snapshots until synchronous consumption
by the WebGPU renderer. The Wasm64 fixture checks six overwritten source
snapshots and Flush/Clear/Present ordering. A 90-second RTX 3070 mission run
with input and movement completed without GPU errors in
`out/web64-batch-views/mission-hardware.log`; sampled late frames were around
6–8 FPS. This remains below playable performance.

An isolated 100-second SIMD build also rendered the mission without GPU errors,
but showed no consistent improvement (late sampled median 6.77 FPS versus
7.82 for the non-SIMD run). Scenes and camera positions differ, so this is not
a deterministic comparative benchmark. SIMD remains disabled by default.

`BLACK_WEB_SYMBOLS=1` emits function names for CPU profiling. Node profiles
show considerable guest wait time and native adapter event-loop activity;
Node/Dawn timings must not be treated as Chrome measurements. Headless Chrome
on this host selected software rendering or failed to create a Vulkan adapter.
A separate headed Chrome profile successfully selected NVIDIA Ampere.

An isolated headed Chrome 154 / NVIDIA Ampere trial loaded the local ISO,
skipped introductions using real Start/A key events and reached Level_00.
The 100-second run ended with 379303 draws and 5615 presentations; sampled
mission FPS ranged 12–18 (final 13), with no WebGPU errors recorded. The
screenshot shows the scene, weapon and HUD. Evidence is local in
`out/web64-browser/chrome-real-run.log` and `chrome.png`. This is a short
mission test, not sustained gameplay acceptance. The validated non-SIMD runtime
and matching web modules were promoted to the existing localhost:8080 build.

The ISO loading hypothesis was tested separately in real Chrome/NVIDIA using
preloaded file blocks. Removing all file fallbacks in a 45-second mission
window did not improve throughput (13.47 FPS direct, 13.20 FPS memory).
Read callbacks totaled 51.04 ms direct versus 0.54 ms in memory. See
[ISO_IO.md](ISO_IO.md) for reproduction, raw artifact paths and limitations,
including filesystem proxy wait time that this probe does not isolate.

## Candidato C++ WebGPU / entrada nativa

As otimizações posteriores do Gemini foram preservadas. A validação atual usa
VBlank de60Hz e registra `vblankHz` separadamente das apresentações: o padrão
anterior de600Hz impede usar apenas o contador de FPS como evidência de velocidade
correta. A fila de frames passa a aguardar a conclusão GPU, não só a codificação
CPU. Ainda não há uma nova medição aprovada de desempenho da missão.

A reconstrução limpa encontrou duas dependências antes presentes apenas no
binário: imports Emdawn com ponteiros nulos tipados para Memory64 e associação
do canvas transferido ao worker. A primeira agora é preparada no fonte fixado
do port; a segunda usa `specialHTMLTargets` do Emscripten no backend C++.

Os testes de entrada passaram em Node, C++ nativo, Wasm64/Node24 e eventos DOM
reais do Chrome (pointer lock, movimento relativo, tiro/mira e reset por blur).
Isso verifica os componentes; a aceitação dos controles dentro da missão depende
do teste de integração do candidato completo.

Teste real do candidato `out/wasm64-clock60` no Chrome/NVIDIA RTX3070:
boot e Level_00 visíveis, cenário/arma/HUD/inimigos conferidos nas capturas.
Sessão de aproximadamente94s sem erro WebGPU registrado; entrada relativa,
tiro, mira e avanço foram executados. Na janela45–89s,88 amostras variaram
25–100 apresentações/s (mediana48), com VBlank médio59,9975Hz. A cena muda
durante essa janela; isso não é uma comparação controlada de desempenho.
Após movimentar a câmera houve queda até12FPS. Estabilidade de uma missão
completa e tempo de simulação abaixo30FPS continuam pendentes.
Evidências locais: `native-clock60-canvas*.png/.jsonl` no diretório do candidato
e sessão de telemetria `67ffe533-c54e-47e8-82e5-186945c7d2ae`.

A integração foi confirmada visualmente na primeira fase e no menu nativo de
pausa (`native-pause-once.png/.jsonl`). O teste usa saída real de pointer lock
pela API do navegador: Escape via CDP entrega a tecla mas não reproduz a saída
reservada do Chrome. A aplicação traduz o desbloqueio focado em um único pulso
Start; o modo de entrada passou a menu. Candidato promovido para
`out/web64-game`, com backup em `out/web64-browser/pre-native-input-20261106`.

## Vértices compactos e limites do dispositivo

O alvo Wasm64 passa a reutilizar os streams e índices do assembler nativo,
com formatos WebGPU correspondentes (incluindo BGRA e normais compactadas).
Os decoders HLSL existentes continuam responsáveis por completar componentes
e desempacotar os formatos. Dados guest são copiados para pacotes próprios
antes da codificação assíncrona. Não há redução de resolução, efeitos ou draws.

A escolha verifica `maxVertexBuffers`, `maxVertexAttributes`,
`maxVertexBufferArrayStride`, alinhamento e extensão dos atributos. O dispositivo
é solicitado com os limites de vértices informados pelo adaptador; layouts
incompatíveis usam a conversão existente. Nenhuma seleção depende do fabricante
ou modelo da GPU. `powerPreference: high-performance` é somente a indicação
padrão do [WebGPU](https://gpuweb.github.io/gpuweb/#dom-gpurequestadapteroptions-powerpreference)
para seleção do adaptador pelo navegador. O padrão não impõe limite de FPS.

Comparação instrumentada, mesma ISO/rota de boot, janela40–50s após iniciar
a página, uma execução por variante na RTX3070/Chrome154:

| Medida | Convertido | Compacto |
|---|---:|---:|
| Preparação, ns/vértice | 35,61 | 6,39 |
| CPU da captura, us/draw | 19,53 | 14,96 |
| FPS médio,20 amostras | 36,0 | 38,75 |
| FPS mediano | 36 | 40 |
| VBlank médio,Hz | 60,00 | 59,90 |

A captura por draw caiu23,4%; isso não equivale ao mesmo ganho no FPS. A cena
e os efeitos evoluem durante a janela; o par não demonstra significância
estatística ou desempenho em outros dispositivos. Os traces apontaram
`writeBuffer` como maior custo do worker gráfico. Evidências em
`out/wasm64-profile-native/baseline-cpu-only.*`,
`out/wasm64-raw-profile/raw.*` e `comparison.json`.

A primeira captura incluía categorias gerais do Chrome e terminou com falta
de memória GPU; foi descartada da comparação. A captura foi restringida a
`-*,disabled-by-default-v8.cpu_profiler`. As duas execuções comparadas terminaram
sem erro GPU. O log nativo agora inclui contagem de imagens, pipelines, bind
groups e targets para acompanhar retenção; isso não mede a VRAM total.

Verificação: assembler com alocador guest real, índices16/base vertex, strips,
coleta esparsa e fallback convertido passaram em C++/ASan/UBSan e Wasm64.
A seleção de layout foi exercitada com limites menores e offsets/formatos
inválidos. A fase foi inspecionada visualmente com o candidato compacto.

### Reutilização de constantes e recursos temporários

O ring de uniformes reutiliza o último bloco de cada domínio (constantes VS,
constantes do draw e bias) somente após comparação completa dos bytes. A cache
é invalidada em cada troca de slot; alterações ganham outro offset. Um teste
Wasm64 com cópia e leitura real da GPU conferiu os valores antigos/alterados,
domínios separados, crescimento de chunks e invalidação entre slots.

A falha de memória também foi reproduzida no candidato sem trace, com caches
estáveis (155imagens/55pipelines/868bind groups/13targets). O renderer mantinha
upload buffers e cópias de feedback sem destruição explícita. Agora retém esses
recursos até `queue.Submit` e chama `Destroy` depois; o WebGPU preserva usos já
enfileirados. Targets substituídos seguem a mesma aposentadoria. O canvas do
navegador permanece sob responsabilidade do próprio navegador.

O candidato final `out/wasm64-native-reuse` completou aproximadamente128s com
fase, movimento, tiro, mira e pausa, sem erro GPU registrado. Na janela40–110s,
140amostras deram média57,51FPS, mediana58 e faixa46–66; VBlank médio60,0004Hz.
É uma execução na máquina de teste, não uma previsão para outros dispositivos
ou uma comparação direta com os builds instrumentados da tabela.
Evidências: `gameplay*.png/.jsonl`, sessão
`60257372-6031-44c5-b1e0-17b23041de59`. A contagem final foi163imagens,
57pipelines,893bind groups e13targets. Não é medição de VRAM nem aprovação
de missão completa. O desempenho ainda fica abaixo do nativo e o envio de
buffers/execução recompilada continuam sendo próximos alvos de perfil.

Build promovido para `out/web64-game`; backup em
`out/web64-browser/pre-native-performance-20261106`.

### Consultas de shaders sem alocações em hits

A cache de HLSL agora consulta chaves emprestadas (cabeçalho na stack e programa
original) e só copia a chave quando há um miss. A comparação continua cobrindo
todas as palavras, em ordem numérica, sem hashes ou identidade de ponteiros.
Mantém os limites de memória/entradas, LRU, IDs e bypass de hooks mutáveis.

`tests/bench_web_shader_cache.cpp`, com200mil consultas quentes eO2, mediu:

| Medida | Antes | Depois |
|---|---:|---:|
| Alocações no heap | 900000 | 0 |
| Tempo nativo,ms | 40,432 | 24,377 |
| Tempo Wasm64/Node24,ms | 86,010 | 41,720 |

É um microbenchmark de consulta, não uma previsão de ganho de FPS. O checksum
foi idêntico. Testes do conteúdo HLSL, programas com prefixos iguais e tamanhos
diferentes, mutação, limites/LRU e hooks passaram em Wasm64 e ASan/UBSan.

A primeira comparação de FPS foi descartada: confirmações automáticas depois
da entrada na fase levaram os builds a cenas diferentes. O probe agora para
essas confirmações quando o hook nativo informa gameplay. Repetição sem trace,
mesma sala inicial inspecionada visualmente, janela60–110s,100amostras por build:

| Medida | Anterior | Consulta sem alocação |
|---|---:|---:|
| FPS médio | 54,94 | 56,12 |
| FPS mediano | 56 | 56 |
| Faixa de FPS | 46–62 | 44–64 |
| VBlank médio,Hz | 60,0005 | 60,0157 |

A diferença média foi2,15%, mas é um único par e as faixas se sobrepõem;
não demonstra ganho estatisticamente significativo nem melhor frame pacing.
O ganho comprovado da mudança é a eliminação das alocações nas consultas.
Ambos completaram~128s com movimento/tiro/mira/pausa e sem erros de GPU nos logs.
Artefatos: `out/wasm64-native-reuse/idle-baseline*` e
`out/wasm64-shader-lookup/idle-gameplay*`, `idle-comparison.json`; sessões
`3729d024-bc54-42fc-9f2a-4a3f700ab3d0` e
`8527cd49-0cc6-4a08-8669-dcc3ba795598`.

O candidato foi promovido em8080 com hashes HTTP conferidos e backup em
`out/web64-browser/pre-shader-lookup-20261106`. A aba do usuário não foi
recarregada. O desempenho perfeito/nativo e a estabilidade de missão completa
continuam sem comprovação. O perfil adicional em `gameplay.trace.json` mantém
`writeBuffer` como custo relevante (715,9ms em10s de amostragem do worker
WebGPU); frames Wasm de espera no trace não devem ser tratados como CPU ativa.

## Renderer C++: cache de vértices, uniformes e pacotes menores (v0.5, 2026-11-09)

Perfil (`BLACK_WEB_PROFILE=1`, que agora também separa as fases do renderer em
`NATIVE GPU PROFILE`) em Veblensk mostrou dois gargalos. A thread guest gastava
~740ms/s capturando draws, metade copiando o pacote (8KiB de `State::simple`
e 3KiB de constantes VS por draw). O dono WebGPU gastava ~100ms/s preparando
dados e ~100–380ms/s em `writeBuffer`: ~3,7MB por frame, quase tudo vértices
estáticos reenviados a cada frame.

- `native_gpu.h`/`draw.cpp`: o pacote leva só os 15 estados simples que o
  encoder lê (`kPacketSimpleMethods`, verificados em compilação por
  `PacketSimpleSlot`). As constantes VS só são copiadas quando `vsc_version`
  muda (`vscFresh`); o renderer guarda o bloco atual e confere a ordem.
  `ClearParams` guarda só rt/zs/viewport (antes um `State` de ~45KiB em cada
  pacote do pool).
- Cache de vértices na GPU: um stream lido direto da memória guest, igual byte a
  byte em capturas seguidas, ganha um buffer próprio. Uma diferença volta para o
  ring e aposenta o buffer depois do Submit. Endereços que mudam três vezes viram
  dinâmicos. Limites: 64MiB e 4096 entradas, com LRU. A chave (endereço,
  tamanho) só indica o candidato; o reuso exige bytes iguais.
- Uniformes: dedupe dentro do frame com tabela de hash por domínio, com hit
  confirmado por comparação completa (antes só o bloco anterior era reaproveitado).
- Um stream único é colocado no ring alinhado ao stride e ligado uma vez por
  chunk; o draw usa firstVertex/baseVertex. O ring de índices também é ligado uma
  vez, com firstIndex. Isso elimina SetVertexBuffer/SetIndexBuffer por draw.
- Comparações em palavras de 64 bits (`SameBytes`), porque o `memcmp` da libc
  em Wasm compara um byte por vez.

Medição: Chrome 154/RTX3070, um cliente, servidor dedicado reiniciado antes de
cada execução (mesmo spawn e mesma cena), janela de 20s após 30s do join. Base
= mesma árvore sem estas mudanças, duas execuções por variante:

| Cena | FPS médio base | FPS médio novo | p10 base | p10 novo | CPU renderer/frame |
|---|---:|---:|---:|---:|---|
| Veblensk (567 draws) | 77,4 / 76,8 | 137,3 / 135,1 | 75 / 74 | 132 / 132 | 5,4–7,3 → 4,9ms |
| Cemitério (255 draws) | 170,9 / 175,3 | 200,9 / 203,9 | 163 / 169 | 195 / 196 | 4,4–4,9 → 2,6ms |

Upload por frame no cemitério caiu de ~3,7MB para ~0,7MB; 86% dos blocos de
uniforme são reaproveitados. As capturas antes/depois diferem só em partes
animadas (fogo, folhagem, balanço da arma); HUD, ImGui e banner de apoio iguais.
Sem erros WebGPU nos logs. Evidências locais em `out/web-perf-evidence`.

Limitação: com o buffer inteiro ligado, um índice fora do intervalo do draw lê
vértices vizinhos em vez de zeros do robust access. O jogo não deveria gerar
esses índices. Próximos alvos: a cópia de vértices na thread guest (o guest
poderia comparar com seu snapshot e mandar só um id); `Assemble`/HLSL no SDK; e o
custo de GPU em aparelhos fracos, que não foi medido aqui.
