# Build no Windows

Desde a branch `feat/windows-multiplayer`, o Windows usa o mesmo host da build Linux: `src/common/main_sdl.cpp`, com janela SDL3, renderer Vulkan (`src/d3d/vulkan.cpp`) e áudio SDL3. O multiplayer (`--host`, `--connect`, `--name`, menu F10 › MULTIPLAYER e descoberta na LAN) funciona igual nos dois sistemas. Ver [`src/common/host.h`](../src/common/host.h).

O host original do port (Win32 + D3D12 + XAudio2, `sdk/runtime/app/main.cpp`) continua disponível com `build.bat win32host`, sem multiplayer.

## Requisitos

- Visual Studio 2022 com "Desktop development with C++", "C++ Clang tools for Windows" e "C++ CMake tools for Windows". O `build.bat` oferece instalar o que faltar.
- Git.
- **Vulkan SDK** (LunarG), com os componentes padrão: https://vulkan.lunarg.com/sdk/home#windows. Ele traz loader, headers e `shaderc`, e define `VULKAN_SDK`. Depois de instalar, abra um prompt novo.
- Placa de vídeo com Vulkan 1.2 (qualquer NVIDIA/AMD/Intel recente com driver atualizado).
- Python 3, só para o `setup.bat`, que gera os arquivos multiplayer a partir do ISO.
- **OpenSSL**, só para `-DBLACK_TDM_TLS=ON` (servidor dedicado TDM, ver abaixo): instale o "Win64 OpenSSL" completo (não "Light") em https://slproweb.com/products/Win32OpenSSL.html, caminho padrão `C:\Program Files\OpenSSL-Win64`.

## Compilar

1. Coloque `default.xbe` (USA) e o resto dos arquivos do jogo, ou o `Black.iso`, em `assets\`.
2. Rode `build.bat`. A primeira build recompila o `default.xbe` e leva de 30 a 90 minutos.
3. O executável sai em `out\build\win-release\BLACK.exe` (pasta própria do Windows, para não colidir com o build Linux quando a árvore é compartilhada).

**Pasta compartilhada / máquina virtual.** O `build.bat` funciona a partir de um compartilhamento (`\\vmware-host\...`): ele usa `pushd`, que mapeia uma letra de unidade. Mesmo assim, compilar em disco local é bem mais rápido e confiável: são milhares de arquivos e cerca de 1 GB de objetos. Numa VM, o VMware e o VirtualBox não expõem Vulkan para convidados Windows. O jogo só abre lá com um Vulkan por software (Mesa lavapipe, lento), então para jogar use uma máquina Windows física.

Se o CMake reclamar de `Vulkan` ou `shaderc_combined`, o `VULKAN_SDK` não está no ambiente do prompt: reabra o prompt ou reinstale o SDK.

## Rodar numa VM (Vulkan por software)

A VM compila normalmente, com o Vulkan SDK instalado nela. Para **rodar**, falta um driver Vulkan: use o lavapipe do Mesa, que é Vulkan por software.

1. Baixe o `mesa3d-*-release-msvc.7z` mais recente em https://github.com/pal1000/mesa-dist-win/releases e extraia, por exemplo, em `C:\mesa`.
2. No prompt que vai abrir o jogo, aponte o loader do Vulkan para o lavapipe:
   ```bat
   set VK_DRIVER_FILES=C:\mesa\x64\lvp_icd.x86_64.json
   ```
   (loaders antigos usam `VK_ICD_FILENAMES` com o mesmo valor.)
3. Rode `tools\windows\join.bat <ip-do-host>` nesse mesmo prompt. O log deve mostrar o dispositivo `llvmpipe`.

É lento: dá para testar conexão, menus, spawn e sincronização, não o desempenho. No F10 › Settings, baixe a Render Resolution e desligue MSAA, SMAA e oclusão de ambiente. O host pode ficar no Linux, numa máquina com GPU.



Os scripts ficam em `tools\windows\`:

| Script | O que faz |
| --- | --- |
| `setup.bat` | Gera `assets\levels\level_mp00`, o arsenal e `assets\pvp_audio` a partir do seu `Black.iso`. Roda uma vez. |
| `host.bat [porta] [nome]` | Hospeda a partida (UDP 1508 por padrão). |
| `join.bat <ip[:porta]> [nome]` | Entra na partida de um host. |

Os arquivos que o `setup.bat` gera são iguais aos do Linux. Se preferir, copie a pasta `assets\levels\level_mp00` e `assets\pvp_audio` da máquina Linux.

As duas pontas precisam ser o **mesmo commit**: o protocolo não negocia versões entre builds diferentes.

Rede:
- **Host:** libere a entrada **UDP 1508** (jogo, padrão — é a porta que quem for entrar usa) e **UDP 1510** (descoberta na LAN, padrão) no firewall. O Windows pergunta na primeira execução; aceite "Redes privadas".
- **Pela internet:** o host precisa encaminhar a porta do jogo (`host_port`) no roteador. Na mesma LAN não precisa.
- **`host_port` e `discovery_port` são configuráveis** em `black.toml` (ou no campo "Host Port" do menu de multiplayer). Não deixe os dois com o mesmo valor: no Windows, dois sockets UDP conseguem abrir na mesma porta sem erro (`SO_REUSEADDR` é mais permissivo que no Linux), mas aí os dois recebem os mesmos pacotes e o host processa cada entrada de jogador em duplicidade (log cheio de `"Client N joined"` repetido). Por isso o jogo recusa abrir o responder de descoberta quando `discovery_port == host_port` (fica só sem descoberta automática na LAN; hospedar continua funcionando normalmente para quem entra direto pelo IP).
- No Linux, `./host.sh` e `./join.sh` do pacote de teste fazem o mesmo papel.

## Servidor dedicado TDM com TLS (`-DBLACK_TDM_TLS=ON`)

Já portado para Windows (sockets via Winsock, ver [`src/net/tdm/socket_compat.h`](../src/net/tdm/socket_compat.h)). Para habilitar:

```bat
cmake --preset debug -B out\build\win-debug -DBLACK_TDM_TLS=ON
cmake --build out\build\win-debug
```

**Pegadinha do `find_package(OpenSSL)` com Clang no Windows:** o `FindOpenSSL.cmake` do CMake só procura no layout `lib\VC\x64\MD\...` do pacote Win64 da slproweb quando a variável interna `MSVC` do CMake é verdadeira. Como este projeto compila com `clang++` no modo "GNU-like command-line" (não `clang-cl`), `MSVC` fica falso mesmo gerando código para o ABI do MSVC — então o módulo cai num branch genérico que só olha em `lib\` plano e nunca acha `libcrypto.lib`/`libssl.lib`, **mesmo passando `-DOPENSSL_CRYPTO_LIBRARY` manualmente** (o módulo sobrescreve essa variável internamente a partir de `LIB_EAY`, ignorando o que foi passado). O [`CMakeLists.txt`](../CMakeLists.txt) já contorna isso sozinho (pré-popula `LIB_EAY`/`SSL_EAY` quando `WIN32 AND NOT MSVC AND NOT MINGW`, com o caminho padrão de instalação) — não precisa de flags extras com a instalação padrão do OpenSSL-Win64.

**DLLs em tempo de execução:** o pacote da slproweb só traz as DLLs dinâmicas (`libssl-3-x64.dll`/`libcrypto-3-x64.dll`). Copie-as para a pasta do `BLACK.exe`, ou garanta que `C:\Program Files\OpenSSL-Win64\bin` esteja no `PATH`.

Validação feita até agora: a build base (SDL3+Vulkan, sem `BLACK_TDM_TLS`) compilou e rodou nesta máquina — Vulkan inicializou (GPU física), o host TDM subiu e a descoberta LAN funcionou. A build com `-DBLACK_TDM_TLS=ON` ainda não foi compilada e executada de ponta a ponta; falta validar o servidor+cliente TLS rodando de fato no Windows.
