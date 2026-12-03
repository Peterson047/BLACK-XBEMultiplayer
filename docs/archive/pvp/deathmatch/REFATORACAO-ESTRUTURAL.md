# Refatoração estrutural PvP — 28/10/2026

Base `5c922bf`, branch `codex/pvp-arena`. Escopo confirmado pelo usuário: apenas PvP, sem executar regressão ou suíte de gameplay co-op. Os prefixos `coop_*` continuam por compatibilidade com a estrutura existente do port.

## Alterações

- **Rede:** Ready `0x8C` distingue a interpretação de `PvpShot.extra` como ID wire começando em 1, o input de pulo e o metadado do kill feed. A verificação de compatibilidade usa `ReadyModeMatches`; a revisão anterior `0x8B` é recusada. O tamanho dos pacotes não muda.
- **Dano:** a arma declarada deve coincidir com a arma equipada. O host consulta a arma nativa para si e a amostra de equipamento do convidado para o outro jogador. A seleção do menu não substitui essa evidência. Falta de amostra ou definição desconhecida recusa o tiro; não inventa pistola ou arma do loadout. Uma troca cuja amostra ainda não chegou pode recusar temporariamente um tiro, em vez de aceitar dano de equipamento diferente. Inventário/munição inteiramente autoritativos continuam no plano DM06.
- **Pulo:** a leitura direta da tecla pela física foi substituída por uma caixa de entrada protegida pelo mutex do módulo. O poll consome a borda, aplica permissões de menu/partida/vida e publica o agachamento filtrado. A engine revalida as permissões. Pedidos bloqueados são descartados; não reaparecem ao renascer. Quedas de borda agora entram no estado aéreo.
- **Duck-jump:** removido o cálculo de ganho de clearance que era descartado. Mantida a postura de agachamento nativa; transposição adicional de obstáculos permanece pendente de medição de colisão. A documentação foi corrigida para não apresentar esse ganho como entregue.
- **HUD:** somente o thread da interface altera o timer de supressão do target ID. O thread da engine comunica disparos pelo evento atômico `shoot_pending_`, já existente; o processamento desse evento arma o timer.
- **Kill feed:** mortes por limite continuam suicídio no placar e passam a indicar ambiente (`killer=255`, `native_b=256`, arma `0xFFFF`) no feed. IDs de arma desconhecidos mostram `Unknown`; removidos fallbacks que fabricavam nome/ponteiro de arma.

## Gate específico

```bash
bash tools/pvp_dev_check.sh
```

Compila e executa cinco testes: regras/dano/câmera PvP, rig PvP, pulo, kill feed e contrato wire PvP. Inclui o teste do kill feed, que estava fora do gate habitual. Não executa os cenários de sessão, missão ou gameplay co-op.

O teste wire verifica a rejeição da revisão antiga pela mesma função usada na sessão e preservação do ID de arma e da morte de ambiente na serialização. Os testes de arma recusam mismatch/amostra vazia; os de input verificam consumo único e descarte durante bloqueios. Um teste de sessão preexistente também teve sua revisão antiga atualizada, mas não foi executado nesta etapa.

## Validação nativa

Evidências locais ignoradas pelo Git: `out/pvp-validation/20261028-structural/`. Os ensaios usam duas instâncias por vez, sempre em modo PvP, com encerramento automático.

- Release e `tools/pvp_dev_check.sh`: aprovados, cinco executáveis.
- Combate PvP de 95 s, AK47/MP5, seed 27 e mira de diagnóstico no osso 18: 881 snapshots/340 eventos, zero divergências; nove confirmações de equipamento e 19 hits. Gates de dano bilateral, eliminações, respawns, entrega ao convidado e zero NPCs aprovados. Nenhuma definição desconhecida ou divergência de arma equipada registrada nesse ensaio. Os dois jogadores completaram quatro ciclos de câmera de morte.
- Entrada real em PvP por 80 s: 684 snapshots/144 eventos, zero divergências. Space segurado por 1,5 s produziu um salto, a nova pressão após soltar produziu o segundo. Ambos pousaram. Com F10 aberto, Space não gerou salto; após fechar e aguardar o restante do ensaio, a contagem permaneceu em dois. Capturas do menu e do retorno inspecionadas.
- Os testes puros também verificam descarte de entrada bloqueada, queda sem salto, mismatch de arma e rejeição da revisão de rede anterior. Não foram injetados eventos de arma forjados nem comandos de Space durante morte na engine; esses casos dependem das guardas/predicados cobertos e da inspeção do caminho de integração.
- Nenhuma sessão de gameplay ou suíte de co-op executada. Todos os processos nativos encerrados.

O lançador headless e o comparador de logs ainda têm nomes históricos `coop_*`; neste uso só recebem sessões/logs PvP. A matriz completa de física em tetos, bordas e obstáculos, o ganho de transposição do duck-jump e a autoridade completa de munição/dispersão continuam fora desta refatoração.
