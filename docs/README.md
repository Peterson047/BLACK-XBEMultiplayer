# Documentação do repositório

## Ativo

- **[Execução e retomada da 0.6](v0.6/README.md)**: fases, quadro de tarefas, agentes/coordenador e gates automáticos/manuais antes do deploy. Começar por aqui.

- [Refinamento 0.6](REFINAMENTO-0.6.md): reaproveitamento TDM/co-op, interface web, pendências e aceitação.
- [Elementos da 0.6](ELEMENTOS-0.6.md): lista de refinamentos/adições e comportamento do protótipo do menu interno F10.
- [APIs e segurança 0.6](API-IDENTIDADE-SEGURANCA-0.6.md): identidade sem cadastro, Supabase, painel remoto e webhooks.
- [Conhecimento técnico compartilhado pelo Kreed](CONHECIMENTO-KREED-MODDING.md): patches em execução, cenários/colisão, renderização e limitações das ferramentas relatadas pelo autor.
- [Teste multiplayer (build experimental TDM)](TESTE-MULTIPLAYER.md): como montar o pacote, hospedar, conectar e reportar problemas.
- [Servidor dedicado (Linux)](../server/README.md): montar, rodar e manter o servidor sem jogador no slot 0.
- [Build no Windows](BUILD-WINDOWS.md): mesmo host SDL3 + Vulkan do Linux, Vulkan SDK, scripts de host/join.
- [Arquitetura multiplayer](ARQUITETURA-MULTIPLAYER.md): mapa do código atual, os dois caminhos de rede e o que é legado.
- [Team Deathmatch](tdm/README.md): plano, pendências, inventários e contratos do modo.
- [Build e instalação](../README.md): requisitos do port e arquivos locais do jogo.
- [Ferramentas](../tools/README.md) e [testes](../tests/README.md).

## Arquivo histórico

Tudo em [`archive/`](archive/) é registro de etapas anteriores. Os caminhos de código citados lá podem estar desatualizados.

- [`archive/coop/`](archive/coop/): co-op de campanha e a arquitetura host-autoritativa que deu origem ao transporte atual.
- [`archive/pvp/`](archive/pvp/README.md): protótipo de duelo PvP (DM01–DM09, M0/M1) e seus scripts.
- [`archive/tdm-fases/`](archive/tdm-fases/): incrementos T0.2A–T0.2J, ID01/ID02 e revisão DM01–DM09 do servidor dedicado.
- [`archive/reverse-engineering/`](archive/reverse-engineering/): notas `re-*` de engenharia reversa (alvos de IA, armas, gatilhos, ciclo de vida).
- [`archive/validation/`](archive/validation/): relatório E2E de 19/10/2026, sem valor de homologação TDM.
