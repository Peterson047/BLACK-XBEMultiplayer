# Conhecimento técnico — relato do Kreed sobre seus mods

Registrado em 22/11/2026. Fonte: explicação do próprio Kreed, compartilhada pelo usuário nesta conversa. Os detalhes abaixo são declarações do autor; não foram verificados por inspeção das ferramentas ou do código dele.

Este registro preserva conhecimento para consulta. Não adiciona tarefas nem altera o escopo aprovado da 0.6.

## Patches e edição de cenários

- Kreed afirma não modificar os arquivos originais do jogo: sua DLL aplica patches durante o carregamento ou em RAM.
- Os arquivos de unidade de nível (`Unit_XX.bin`) contêm as malhas visuais do cenário e a colisão de caminhada/física.
- As malhas visuais usam triangle strips em coordenadas de mundo, com stride de 28 bytes: posição XYZ, UV e UV de lightmap.
- A colisão está em um bloco `hKDT`, com vértices float4, triângulos u32 e uma árvore de intervalos delimitadores (bounding-interval tree).
- Ele criou uma ferramenta que exporta o nível para `.obj` e reimporta o `.obj` editado. Os triângulos sólidos das peças novas são acrescentados ao `hKDT`, e a árvore é reconstruída com divisões SAH.
- A DLL intercepta a abertura do arquivo e fornece a unidade modificada.

## Renderização de objetos adicionais

- Como alternativa a inserir novas malhas no formato da unidade, ele adicionou uma passagem de malhas de mundo ao renderizador D3D do port.
- Os vértices dessa passagem contêm posição, normal, UV, shade e UV de lightmap. Esse formato é distinto do formato de 28 bytes das malhas da unidade descrito acima.
- Os lightmaps são preparados no Blender com Cycles. As texturas são DDS carregadas por ID.
- Objetos animados, como a tampa da caixa misteriosa e a arma flutuante, usam a mesma passagem, com transformações por instância.

## Reutilização de modelos e limitações

- Ele também reutiliza modelos do jogo, como caixas e geradores, acrescentando registros de posicionamento à unidade.
- Segundo o relato, isso só funciona quando o pacote do modelo já está carregado naquele nível; caso contrário, o jogo pode travar.
- A ferramenta para adicionar novos modelos de inimigos e armas ainda não está concluída.
- No momento do relato, ele modifica a forma dos inimigos mantendo o mesmo esqueleto (armature).

## Limites do conhecimento registrado

- O relato não demonstra importação direta de projetos Blender pelo jogo: descreve exportação/importação intermediária, preparação de lightmaps e ferramentas próprias.
- Não foram fornecidos código-fonte, ferramentas, layouts completos dos formatos ou instruções reproduzíveis.
- Não foi demonstrada compatibilidade dessas técnicas com nosso caminho WebGPU, com o navegador ou com a sincronização multiplayer.
- Renderização adicional, colisão, interação e autoridade de rede são aspectos distintos; o relato não detalha como o mod trata os dois últimos.
