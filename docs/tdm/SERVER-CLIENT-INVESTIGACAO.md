# T0.2 — investigação inicial Server/Client

Estado: investigação e instrumentação nativa parcial, 29/10/2026. O bootstrap experimental não é servidor jogável e mantém protagonista interno. T0.2 e gate da fase0 permanecem abertos.

## Dependências encontradas

- CMakeLists.txt gera um alvo Black/BLACK com imagem recompilada, runtime, renderer, áudio e host da plataforma. Não há alvo sem engine que possa assumir colisão/combate nativos.
- main_sdl.cpp inicializa transporte antes de FindGame, mas depois exige arquivos do jogo, SDL vídeo/gamepad, janela Vulkan, ImGui e kernel::Boot. Abrir socket cedo não prova servidor funcional sem esses componentes.
- src/common/menu.cpp chama sessão e transporte a partir de DrawUi; pvp::Frame é chamado na thread da engine por coop_world.cpp. São dois caminhos de execução a preservar e desacoplar.
- O adaptador inicia a missão quando detecta convidado; o PvP usa protagonista local e Body remoto para rig, equipamento, tiro e spawn. Remover o avatar do servidor não é apenas ocultá-lo.
- src/common/game_files.cpp valida o XBE correspondente ao código recompilado e localiza recursos do jogo. Mapas/colisão/modelos ainda são dependências nativas; lista mínima de assets Server não comprovada.
- Recursos e gerados foram copiados para este worktree; dependências locais em out/tdm-deps permitiram configurar e compilar release offline. Logs/resultados próprios ficam em out/tdm-validation. O binário do checkout principal não foi usado como evidência da branch.

## Direção técnica proposta

Compartilhar contratos de protocolo, registro de participantes e regras de partida; manter autoridade e apresentação separadas. Client padrão nunca chama StartHost implicitamente. Server possui configuração/logs próprios e não entra no registro de jogadores.

Primeiro provar Server com runtime nativo e janela, sem jogador participante, mantendo ciclo do mapa e tick de autoridade. Esse caminho conserva dependências conhecidas e reduz mudanças simultâneas. Em paralelo, rastrear dependências para possível CLI. Não prometer headless nem escolher plataforma final antes da prova; CLI pode exigir backend/tick próprios, enquanto a versão Windows também precisa de bootstrap explícito e validação.

Alvos candidatos após a prova: biblioteca compartilhada de contratos/regras e entradas BLACK-Client/BLACK-Server sobre infraestrutura comum. São nomes propostos, não alvos CMake existentes. Os pacotes devem indicar versão/capacidades e verificar compatibilidade antes de liberar sessão.

## Prova mínima necessária

1. Preparar build identificado e assets locais válidos sem modificar os originais.
2. Criar modo experimental explícito que carrega mapa 1 e mantém autoridade sem registrar avatar/vaga de servidor; separar pump de rede/sessão de DrawUi.
3. Permanecer com zero clientes, entrar/sair com clientes reais e voltar a zero sem encerrar sala nem recriar jogador fictício.
4. Demonstrar simulação/consultas de colisão e resolução de combate entre dois clientes sem usar protagonista local como alvo; medir dependências de render/input/áudio.
5. Registrar plataforma, recursos exigidos, logs, processos encerrados e limitações. Só então decidir alvos/pacotes e eventual CLI.

Uma prova só de transporte UDP ou execução sob Xvfb não atende esses critérios. O mínimo1×1 inicia competição; a sala e a simulação devem existir antes dele.

## Próximas dependências

Contrato de identidade/estado por peer antes de alterar a autoridade. Construção de proxies múltiplos e representação de colisão exigem investigação nativa. T0.3 tem contrato e núcleos isolados de identidade/configuração/política, com prova TLS Linux. Integração de serviço/provisionamento e transporte gameplay ainda pendentes; não conceder Admin por nome, IP ou primeiro cliente.

## Atualização após o incremento de autenticação/configuração

O checkout principal contém assets/default.xbe, Black.iso, animações, banco de áudio PvP, generated/ e binário nativo da base. Eles foram apenas inventariados por leitura; não há bloqueio de obtenção de recursos que exija nova decisão do usuário. A prova nativa deve preparar uma árvore de execução/build isolada, sem escrever logs/config/hdd no checkout principal nem tratar seu binário antigo como build do TDM. out/ deste worktree agora contém o relatório AUTH01, mas ainda não um build de jogo.

A inspeção do hook coop_world.cpp confirmou que pvp::Frame roda após a atualização nativa do mundo, enquanto o pump de sessão permanece no DrawUi. O caminho de client::WorldUpdate também distingue protagonista local de atores replicados; um servidor não pode herdar automaticamente esse papel de cliente congelado.

## Prova parcial executada

[T0.2A](../archive/tdm-fases/T0.2A-BOOTSTRAP-NATIVO.md) registra o bootstrap experimental Linux: carga do mapa sem habilitar host legado, pump fora de DrawUi, geometria consultada na engine e zero participantes. Protagonista interno permanece presente; nenhum listener foi aberto. Isso reduz o risco de carga/tick, mas não fecha servidor independente. O próximo corte precisa provar proxies/autoridade sem usar protagonista como jogador0.

[T0.2B](../archive/tdm-fases/T0.2B-DOIS-PROXIES-NATIVOS.md) comprovou duas instâncias cosméticas no tick de mundo com memória/estado separados, usando animação nativa. A camada procedural global, desmontagem em nova carga e independência do protagonista seguem abertas.
