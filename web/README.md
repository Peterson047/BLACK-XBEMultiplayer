# BLACK no navegador — port experimental

Atualização de desempenho e reprodução dos testes: [PERFORMANCE.md](PERFORMANCE.md).
Os builds agora usam `-O2` por padrão; SIMD é opt-in (`BLACK_WEB_SIMD=1`).

O runtime Wasm64 já executou o entry point real e enviou draws e apresentações
reais ao WebGPU, com texturas, fontes e vídeo de abertura da ISO local.
A missão também renderizou cenário, arma e HUD em testes Node/Dawn na RTX 3070.
O desempenho e a estabilidade de jogo prolongado ainda estão em validação;
esses resultados não representam aprovação de um produto jogável.

A branch é `codex/web-mvp`. O target opt-in `BLACK_WEB_MULTIPLAYER=1` integra
os módulos multiplayer nativos 0.4.1; a partida renderizada segue em validação.
A instalação da ponte está em [WEB-MULTIPLAYER.md](../server/WEB-MULTIPLAYER.md). ISO, XBE,
código gerado, Wasm derivado do jogo e capturas ficam fora do Git.

Para compilar esse target, execute `python3 web/prepare-native-deps.py` antes
de `BLACK_WEB_MULTIPLAYER=1 python3 web/build-boot.py`, mantendo as variáveis
de toolchain e os caminhos dos archives usados no build single-player.
O preparador verifica commits fixos do ImGui e tomlplusplus, iguais às versões
do SDK nativo; não baixa arquivos do jogo.

## Arquitetura atual

- **Tela:** o canvas acompanha o tamanho disponível, o DPR do monitor e
  a tela cheia. Render targets de cor/profundidade, viewports, scissors e
  clears acompanham a resolução interna; readback reduz para a resolução
  guest antes de escrever RAM. Trocas ocorrem entre apresentações e respeitam
  os limites do adaptador. O target multiplayer reutiliza os hooks de HUD,
  proporção de câmera e âncoras nativos, com piso de proporção 4:3.
- **Online:** o runtime compila o gerenciador, sessão, replicação, spawn e
  equipamento nativos. JavaScript fornece transporte WebSocket e interface;
  a ponte preserva os datagramas UDP do servidor existente. Modelos de armas
  são montados por slices da ISO do usuário. Áudio customizado PvP e saída
  de som ainda estão pendentes.

- **CPU e memória:** alvo dedicado `--target wasm64`, C++ com `MEMORY64=1`,
  pthreads e exceções Wasm nativas. Os
  endereços Xbox continuam `uint32_t`; ponteiros host têm 64 bits. Os aliases
  físicos de 64 MiB compartilham armazenamento. Reserva/commit/decommit e
  tradução usam o alocador original com backing web, sem endereços fixos nativos.
- **ISO:** `File.slice()` no parser JS e WORKERFS/`kernel::Disc` em worker. A ISO
  não é copiada inteira para o heap nem enviada a um servidor. O XBE Europe
  conhecido é normalizado pelo patch existente e validado pelo hash USA.
  O caminho remoto usa HTTP Range (206), blocos de1MiB, cache de32MiB em
  memória por leitor e cache persistente OPFS por versão/ETag. Um worker de
  I/O fornece leituras síncronas à interface do filesystem; o parser e o
  carregador do kernel continuam iguais. Não há download inicial do disco
  inteiro. O cache é limitado pela quota do navegador e pode ser removido ao
  limpar os dados do site. `localStorage` guarda somente preferências.
- **GPU:** implementação C++ de `gpu::Backend` em `src/web/native_gpu.cpp`,
  usando o port oficial Emdawnwebgpu. Vulkan permanece como referência.
  `prepare-emdawn.py` prepara uma cópia local da versão fixada e corrige os
  ponteiros nulos dos imports para Memory64, verificando o SHA-256 do fonte.
  Constantes de draw ficam em `sdk/runtime/gpu/draw_constants.h`, compartilhadas
  com o Vulkan. Vértices e índices usam o caminho compacto de `gpu::Assemble`,
  já usado no nativo, incluindo os decoders do shader. Layouts fora dos limites
  retornados pelo dispositivo usam `AssembleConverted`; os payloads são
  copiados antes de a thread guest continuar. `BLACK_WEB_RAW_VERTICES=0`
  mantém o caminho convertido para diagnóstico.
- **Shaders:** o gerador HLSL existente passa pelo Slang2026.21 para WGSL.
  Bindings são VC=0, DC=1, texturas=2..5, samplers=6..9 e viés de LOD=10. Layout column-major e
  modo FP preciso são preservados. O compilador é um módulo separado com memória
  privada; não recebe ponteiros guest e não rebaixa o runtime Memory64.
- **Comandos:** superfícies guest persistem fora do canvas. Clears, uploads,
  draws, snapshots de feedback, apresentação e gamma são ordenados por encoder.
  Draws são agrupados em C++ e encaminhados sincronamente ao proprietário GPU
  via Emscripten. O lote preserva os payloads até o renderer consumi-los.
  O limite de frames pendentes aguarda `OnSubmittedWorkDone`, incluindo a
  execução GPU; a validação prolongada desse controle ainda está pendente.
- **Readback:** cópia color BGRA para RAM guest, respeitando pitch de64bytes.
  `mapAsync` roda no proprietário GPU; a thread guest aguarda um estado atômico
  compartilhado, deixando o event loop livre. Padding da RAM guest é preservado.
  Recursos somente CPU não têm resultado GPU a copiar.

## Limitações em aberto

`Copy`, `SyncLate`, readback de profundidade, relatórios de oclusão, expansão de
pontos, wireframe e border sampling ainda não estão completos. O viés de LOD
usa tradução de shader e passou por testes de mipmaps com leitura de pixels. Operações
não portadas falham explicitamente. Não se pulam draws para esconder shader
pendente. A coerência de render targets após escrita CPU e a gestão de orçamento
dos caches precisam de validação adicional antes de gameplay prolongado.

A página inicia o alvo C++ WebGPU por padrão; `?backend=js` seleciona o caminho
anterior para diagnóstico. O nome histórico `black-boot-probe` é compartilhado
pelos scripts de build. A página contém uma ponte AudioWorklet, mas o host
atualmente ligado consome o mixer sem saída de som; áudio nativo ainda está pendente.

Mouse e teclado reutilizam a adaptação nativa: a tabela de ações é extraída de
`src/common/mouse_keyboard.cpp`, e o cálculo de movimento/zoom é compartilhado
com `src/game/engine/mouse.cpp`. Os hooks `MouseLook`, `AimAssist` e `HoldAim`
são incluídos na geração web. Clique no canvas durante a fase captura o mouse;
Escape libera a captura. Perda de foco solta teclas e botões. Os componentes e a integração na primeira fase passaram: câmera, tiro, mira,
avanço e abertura do menu nativo de pausa. Estabilidade prolongada permanece
em validação.

No build multiplayer, F10 abre o server browser **ImGui da versão desktop**.
O adaptador `src/web/native_ui.cpp` desenha os mesmos menus, arsenal, chat,
placar e HUD nativos sobre o passe final WebGPU, com scissor, fontes, alpha
blending e índices/vértices do ImGui. Não há cópias desses menus em HTML.
T/Y abre chat geral, U abre chat do time, Tab mantém o placar aberto, B abre
ou fecha o arsenal na janela permitida e F6 sinaliza revanche. Os atalhos
continuam vindo da tabela nativa. A página encaminha mouse, teclado, texto
Unicode/composição e colagem ao ImGui; os painéis bloqueiam o pad e liberam
o cursor sem emitir uma pausa do jogo. O campo da conexão recebe o endereço
`wss://` da ponte; descoberta LAN e hospedagem continuam na versão desktop.
Nome e último endereço ficam no localStorage; senhas não são persistidas.

A página precisa ser aberta por `python3 web/serve.py` em localhost (com os
artefatos compilados), não por `file://`: WebGPU, workers e memória compartilhada
precisam do contexto e dos cabeçalhos HTTP corretos. O site público não foi
publicado. A ISO remota de desenvolvimento tem acesso restrito por IP na VPS;
a seleção de ISO local continua disponível.

## Ferramentas

Validados Emscripten4.0.19 e Node24.19.0. Compilação **e link** usam
`-sMEMORY64=1`; não há lowering `MEMORY64=2`. O heap pode crescer até8GiB, sem
alocação inicial desse tamanho. `features.mjs`, assertions C++ e inspeção do
binário verificam Memory64; o piso de versão Node do toolchain não foi reduzido.

Prepare o compilador oficial, preservando licenças e SHA-256 fixo:

```sh
# Arquivo oficial: https://github.com/shader-slang/slang/releases/download/v2026.21/slang-2026.21-wasm.zip
python3 web/prepare-shader-compiler.py /caminho/slang-2026.21-wasm.zip
```

Ele fica em `out/web-tools/slang-2026.21`. Emscripten deve estar no PATH ou ser
selecionado com `EMXX`/`EMAR` e seu `EM_CONFIG` normal.

## Página de bootstrap

```sh
bash web/build.sh
python3 web/serve.py
```

Esse comando histórico compila apenas o bootstrap em `out/web64`. Para executar
o jogo, use o alvo completo abaixo. O servidor prefere `out/web64-game`. Os
processos antigos em8080/8081 mantêm as saídas capturadas quando iniciaram.
Para uma saída/porta isolada:

```sh
BLACK_WEB_OUT=out/web64-next bash web/build.sh
BLACK_WEB_SERVE_DIR=out/web64-next BLACK_WEB_PORT=8082 python3 web/serve.py
```

Servidor local em `127.0.0.1`, somente arquivos estáticos, com COOP/COEP. A página
seleciona a ISO e verifica disco/XBE/memória, mas ainda não abre o jogo.

## Recompilação e boot com a ISO local

```sh
node web/prepare-recomp.mjs /caminho/Black.iso
python3 web/prepare-game-config.py
/caminho/xbe_recomp out/web-game/game.toml \
  "$PWD/out/web-private/default.xbe" "$PWD/out/web-game/generated" \
  --xdk "$PWD/sdk/xdk" --target wasm64
export BLACK_WEB_TARGET=wasm64
BLACK_WEB_THREADS=1 BLACK_WEB_RECOMP_OUT=out/web64-game/recomp \
  python3 web/build-recomp.py out/web-game/generated
BLACK_WEB_KERNEL_OUT=out/web64-game/kernel python3 web/build-kernel.py
BLACK_WEB_BOOT_OUT=out/web64-game \
  BLACK_WEB_RECOMP_SOURCE=out/web-game/generated \
  BLACK_WEB_RECOMP_ARCHIVE=out/web64-game/recomp/libblack-recomp.a \
  BLACK_WEB_KERNEL_ARCHIVE=out/web64-game/kernel/libblack-kernel.a \
  python3 web/build-boot.py
# Copie os módulos da página junto ao runtime; nenhum asset do jogo é incluído.
cp web/*.mjs web/index.html web/style.css out/web64-game/
cp src/common/europe.patch out/web64-game/
mkdir -p out/web64-game/slang
cp -R out/web-tools/slang-2026.21/. out/web64-game/slang/
BLACK_WEB_SERVE_DIR=out/web64-game python3 web/serve.py
```

Abra localhost:8080 no Chrome com WebGPU e selecione a ISO local. Nenhum dado da
ISO é incluído no repositório. O probe Node/Dawn anterior permanece disponível
para o backend JS de diagnóstico; o alvo C++ atual requer canvas do navegador.

`prepare-game-config.py` deriva a configuração e conserva os dois hooks
nativos `GameLanguage`, com os mesmos endereços e implementação existentes,
e o ponto de input de vídeo `WebSkipVideo` (A ou Start, sem pular automaticamente).
Isso permite que o XBE normalizado escolha `MainUK.bin` quando a ISO Europe
contém UK em lugar de US. Nenhum arquivo é renomeado; vídeos só são encerrados por um comando do jogador.
O caminho anterior `prepare-boot-config.py` continua produzindo um probe stock
sem hooks para comparação. A configuração desktop original permanece intacta.

## Verificação GPU

```sh
c++ -std=c++20 -Isdk/runtime tests/web_shader_fixtures.cpp \
  sdk/runtime/gpu/shaders.cpp -o /tmp/black-shader-fixtures
/tmp/black-shader-fixtures /tmp/black-shader-data
BLACK_SLANG_MODULE="$PWD/out/web-tools/slang-2026.21/slang-wasm.js" \
  BLACK_WEBGPU_MODULE=/caminho/node_modules/webgpu/index.js \
  node tests/test_webgpu_shaders.mjs /tmp/black-shader-data
BLACK_WEBGPU_MODULE=/caminho/node_modules/webgpu/index.js \
  node tests/test_webgpu_targets.mjs
```

- 47 fixtures do gerador e um vertex shader capturado do primeiro draw real
  passaram tradução, validação de módulos e criação de pipelines. O shader real
  adicional é mantido localmente, fora do Git.
- Rasterização dos shaders compartilhados e do executor de draws: pixels,
  recorte, uploads, gamma, apresentação e readback color conferidos na GPU.
- Clear completo/retangular: cor, profundidade e stencil lidos e conferidos;
  alterar um aspecto preserva os outros.
- Offsets/tamanho das constantes refletidas comparados a `offsetof`/`sizeof`
  do C++ original.
- `tests/web_backend_proxy.cpp` + `tests/test_webgpu_proxy.mjs` exercitam a ponte
  real Wasm64/pthread→threadGPU. Com `BLACK_WEB_GAME_RENDERER=1`, também verificam
  cópia de pixels para a memória guest e preservação do padding.
- `src/d3d/vulkan.cpp` passou compilação sintática nativa após a extração das
  constantes; não houve aceitação visual de equivalência de frames entre APIs.

Loader, alocador, aliases físicos, REP e uma rotina recompilada real têm testes
separados em `tests/test_web_*`. Esses testes não comprovam missão/menu jogável.

Referências: [ports examinados](PORT_REFERENCES.md),
[Memory64](https://emscripten.org/docs/tools_reference/settings_reference.html#memory64),
[pthreads](https://emscripten.org/docs/porting/pthreads),
[Slang](https://shader-slang.org/slang-playground/).

### Validação da interface nativa

`tests/probe_native_web_ui.mjs` usa um perfil Chrome separado e o adaptador
WebGPU físico. Os testes observam mensagens de diagnóstico e interagem com
mouse/teclado reais; não chamam funções exportadas de join, arma ou chat.
Com dois clientes, verificam admissão no servidor nativo, escolha de rifle,
chat entre clientes, placar, menu F10 em tela cheia e redimensionamento.
`BLACK_PROBE_PEER=0` permite testar apenas uma janela; o TDM espera um jogador
em cada time para iniciar. O probe anterior delega a este quando
`BLACK_PROBE_BRIDGE` está definido.
