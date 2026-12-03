# Team Deathmatch

> Estado em 01/11/2026: o TDM jogável roda por host/guest e já tem build de teste ([teste multiplayer](../TESTE-MULTIPLAYER.md)). Este diretório trata do servidor dedicado, que continua experimental. Os incrementos T0.2*, ID01/ID02 e a revisão DM01–DM09 estão em [archive/tdm-fases](../archive/tdm-fases/).

## Ordem de leitura

1. [Plano de execução](TDM-PLANO-DE-EXECUCAO.md): decisões, fases, dependências e gates.
2. [Pendências consolidadas](TDM-PENDENCIAS.md): requisitos e backlog completo.
3. [Revisão DM01–DM09](../archive/tdm-fases/REVISAO-DM01-DM09.md): substituição dos contratos antigos, preservando IDs.
4. [Inventário inicial](TDM-FASE0-INVENTARIO.md): módulos, limites e tarefas técnicas.
5. [Auditoria multicliente](AUDITORIA-MULTICLIENTE.md): identidade, filas, confirmações e consumidores de gameplay.
6. [Investigação Server/Client](SERVER-CLIENT-INVESTIGACAO.md): dependências e prova mínima ainda necessária.
7. [Identidade, configuração e Admin](IDENTIDADE-CONFIGURACAO-ADMIN.md): contrato proposto e tarefas de integração.
8. [Organização do repositório](ORGANIZACAO.md): estrutura, limpeza realizada e pendências.
9. [Evidências da base PvP](../archive/pvp/deathmatch/README.md): resultados e limitações do duelo executável.
10. [Segundo mapa e rotação](SEGUNDO-MAPA-E-ROTACAO.md): inventário do acoplamento ao mapa 1, candidatas a segundo mapa e design de rotação entre partidas.

## Contrato resumido

Oito clientes, quatro por facção, Black Ops e Seventh Wave, mapa 1/Veblensk; início com 1×1. Padrões de 10 minutos/50 eliminações, fogo amigo desligado, suicídio/ambiente sem ponto, respawn 3s e proteção 2s. Regras detalhadas de equilíbrio, espera, reset e troca estão no plano.

Server independente sem vaga/avatar; Client padrão. Granadas, coronhada, Remington, SPAS12 e M240 são obrigatórias no primeiro teste. F10 Multiplayer/LAN1508/favoritos, F8 Admin autenticado e chat Y/U fazem parte da entrega. Deploy e SDK de mods V2 ficam para depois.

## Incrementos isolados

- [ID01 — registro de participantes](../archive/tdm-fases/ID01-REGISTRO-DE-PARTICIPANTES.md): implementado e validado unitariamente; ainda sem integração ao transporte.
- [ID02/AUTH01/CFG01 — incremento isolado](../archive/tdm-fases/ID02-AUTH01-CFG01-ENTREGA.md): negociação/codec, prova TLS real e configuração/política Admin; integração ao jogo pendente.

- [Controle e configuração transacional](CONTROLE-CONFIG-TRANSACIONAL.md): enquadramento do canal, estado/revisão/permissões atômicos e12 cenários TLS reais.

- [T0.2A — bootstrap nativo experimental](../archive/tdm-fases/T0.2A-BOOTSTRAP-NATIVO.md): mapa/tick/colisão observados, sem listener e com protagonista interno; prova parcial.

- [T0.2B — dois proxies nativos](../archive/tdm-fases/T0.2B-DOIS-PROXIES-NATIVOS.md): estado explícito por instância, animação nativa sem camada procedural e prova visual/de memória; ainda sem clientes.

- [T0.2C — pose procedural por corpo](../archive/tdm-fases/T0.2C-POSE-POR-CORPO.md): contextos independentes e duas posturas simultâneas verificadas no runtime nativo.

- [T0.2D — transições e ciclo de vida](../archive/tdm-fases/T0.2D-TRANSICOES-E-CICLO-DE-VIDA.md): prova de estados procedurais independentes e reinício nativo do mapa, com critérios e evidências de cada ensaio.

- [T0.2E — autoridade por entidade](../archive/tdm-fases/T0.2E-AUTORIDADE-POR-ENTIDADE.md): vida, geração e sequência independentes do protagonista, com rigs e oclusão nativos em entidades de diagnóstico.

- [T0.2F — vínculo de participantes](../archive/tdm-fases/T0.2F-VINCULO-DE-PARTICIPANTES.md): propriedade por referência autenticada, revogação, reconexão e reset de entidades; prova integrada ao instrumento TLS.

- [T0.2G — intenção de disparo](../archive/tdm-fases/T0.2G-INTENCAO-DE-DISPARO.md): pose/perfil do servidor, consumo de sequência, cadência e munição; consulta de colisão por backend confiável.

- [T0.2H — pipeline e raycast nativo](../archive/tdm-fases/T0.2H-PIPELINE-E-RAYCAST-NATIVO.md): seleção do corpo mais próximo, oclusão e gates de disparo no mesmo caminho experimental.

- [T0.2I — sessão persistente](../archive/tdm-fases/T0.2I-SESSAO-PERSISTENTE.md): oito clientes de protocolo TLS concorrentes, intenção recebida pela rede, reconexão e isolamento de canais; integração nativa ainda pendente.

- [T0.2J — sessão nativa e regras](../archive/tdm-fases/T0.2J-SESSAO-NATIVA-E-REGRAS.md): oito rigs autenticados no servidor, dois clientes BLACK espelho, dano pela rede e regras competitivas; input jogável e entrega completa pendentes.

## Estado da fase 0

- Organização documental inicial concluída; fontes e ferramentas ativas preservadas.
- Revisão de escopo DM01–DM09 registrada; contratos técnicos detalhados ainda abertos.
- Auditoria estática de transporte/sessão e consumidores de gameplay registrada; integração multicliente ao jogo ainda pendente.
- Proposta de identidade/configuração/Admin registrada; prova de servidor sem jogador, transporte autenticado de produção e alvos Server/Client continuam pendentes; o transporte experimental persistente foi validado em T0.2I.

O gate da fase 0 continua aberto. Consultar o plano antes de iniciar refatoração de runtime.
