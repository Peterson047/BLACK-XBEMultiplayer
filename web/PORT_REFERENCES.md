# Referências para o backend WebGPU do BLACK

Consulta: 2026-11-05. Estas são fontes dos próprios projetos; seus relatos de
desempenho e compatibilidade não foram reproduzidos neste computador.
Nenhum código desses projetos foi incorporado.

## WiiCompiled / Mario Kart Wii

[Arquitetura e status do port](https://github.com/dynamiteswag81/webcompiled/blob/web-port/docs/web-port.md)
(arquivo consultado: `892f27e032fe3dda53142eb807e8533f065b383d`).

Usa recompilação C++ para Wasm, memória guest com acessos verificados e aurora
com Dawn/WebGPU. O documento descreve JSPI para threads guest cooperativas,
esperas assíncronas e entrega de controle ao navegador a cada frame.

Aplicação ao BLACK: manter tradução de endereços guest e criar explicitamente
os pontos de espera/apresentação. O escalonador Xbox com pthreads não é
equivalente às fibras cooperativas desse Wii; trocar os dois exige análise.
Uploads devem transferir apenas os bytes utilizados, preservando a inicialização
que o consumidor espera. O projeto relata pular draws com pipelines ainda
compilando; não adotaremos essa perda temporária de conteúdo no BLACK.

## SuperTuxKart, fork WebGPU

[Driver implementado](https://github.com/tholtman1-del/stk-code-webgpu/blob/webgpu/lib/graphics_engine/src/ge_wgpu_driver.cpp)
(arquivo consultado: `2b7041468cf32117a3a2a73717238c401c5ab811`).
[Status e limitações](https://github.com/tholtman1-del/stk-code-webgpu/blob/webgpu/tools/webgpu/STATUS.md).

O driver mantém a interface do motor, organiza passes e render targets próprios
e enfileira tarefas produzidas fora da thread que possui o dispositivo. O
código consultado tem uma fila protegida por mutex, drenada no começo da cena.

Aplicação ao BLACK: implementar `gpu::Backend`, reutilizando os dados comuns
do runtime. Definir um proprietário do dispositivo e preservar a ordem dos
comandos entre threads. A existência desse driver não comprova cobertura
integral: o status do fork registra partes ainda incompletas.

## N64Recomp-browser

[Repositório e instruções](https://github.com/n64hub/N64Recomp-browser).

Documenta recompilação para Wasm, pthreads, isolamento COOP/COEP e preparação
de shaders WGSL do renderer RT64/plume usando ferramentas de SPIR-V.

Aplicação ao BLACK: compilar o runtime e os códigos gerados com flags
compatíveis, manter o isolamento necessário aos workers e tratar shaders como
parte do port. Otimizações que eliminem render-to-RAM não servem quando o jogo
lê resultados da GPU; `Sync` e relatórios do BLACK precisam de implementação.
Uma lista de shaders previamente preparada também não substitui automaticamente
o gerador dinâmico de vertex programs e pixel combiners do Xbox.

## DOOM 3, fork com backend WebGPU

[Descrição da implementação](https://github.com/phdev/doom3-rayban-display/blob/main/webgpu-port/WEBGPU_PORT_PLAN.md)
(arquivo consultado: `85343059f2a1303c17e3bbef95b1eb2e8fac5ab8`).

Descreve captura dos dados de desenho do motor e replay em pipelines WGSL,
com comparação entre renderizadores e leitura de resultados offscreen.
Registra efeitos ainda incompletos e um consumidor de pixels que continua
dependendo do backend GL. Portanto não é evidência de substituição integral.

Aplicação ao BLACK: comparar os mesmos comandos, estados e recursos com o
Vulkan existente. A interface `gpu::Backend` já oferece o limite de captura;
não precisamos introduzir interceptação de chamadas Vulkan. Comparação de dois
frames WebGPU testa determinismo, mas só comparação com a referência avalia
fidelidade. Não transportar cortes de conteúdo ou efeitos desse fork.

## Decisão para este projeto

Implementar um backend WebGPU ao lado do Vulkan, mantendo o Vulkan como
referência de comportamento. Não há, nas implementações examinadas, uma camada
pronta que converta o backend Vulkan inteiro do BLACK em WebGPU.

Ordem das dependências:

1. Recursos e render targets identificados pelos recursos guest, incluindo
   profundidade/stencil e clears parciais, sem confundir backbuffer com canvas.
2. Preservação dos estados e tradução completa das semânticas dos shaders
   Xbox para WGSL, reaproveitando decodificação, vértices e texturas existentes.
3. Pipelines, bindings e uploads com cache e vida útil definidos.
4. Apresentação, gamma, cópias, leitura GPU→guest, queries e fences ordenados.
5. Validação de pixels e estados contra o Vulkan, seguida do boot real.

Preservar Memory64 nativo (`MEMORY64=1`), ISO local e execução single-player.
Essas referências não comprovam suporte Memory64 dos próprios ports e não
justificam regredir o BLACK para wasm32. O boot Wasm64 atual chega ao dispositivo
D3D, mas ainda para em `Clear` com profundidade/stencil; não há frame do jogo
renderizado nem aceitação de gameplay.
