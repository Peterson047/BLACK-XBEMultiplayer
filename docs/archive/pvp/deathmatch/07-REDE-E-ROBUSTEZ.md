# DM07 — Rede, consistência e encerramento seguro

> **Referência histórica do duelo.** Para o trabalho TDM, consultar a [revisão DM01–DM09](../../tdm-fases/REVISAO-DM01-DM09.md) e o [plano ativo](../../../tdm/TDM-PLANO-DE-EXECUCAO.md). Regras e checkboxes abaixo registram o escopo antigo e não aprovam entregas TDM.

Status: planejado. Nenhuma tarefa abaixo está concluída por constar neste plano.

## Objetivo macro

Manter uma partida compreensível e consistente em LAN e sob um perfil de rede explicitamente homologado.

## Base atual

Eventos confiáveis e snapshots já existem; validações anteriores sem divergência foram feitas em ambiente local.

## Dependências

Contrato de estado DM02; contratos de combate/inventário DM03/DM06. Instrumentação pode começar antes.

## Objetivos micro

### DM07.1 — Versionar contrato de sessão

- [ ] Negociar versão/capacidades/configuração de partida, recusando incompatíveis antes da carga. Documentar campos de match, vida, tiro, inventário e pickup; preservar coop ou versionar mudanças incompatíveis.

Entrega/aceite: Duas builds incompatíveis recebem mensagem explícita, sem entrar em partida inconsistente.

### DM07.2 — Garantir idempotência e ordem lógica

- [ ] Definir chaves e descarte de repetição/atraso para tiro, dano, kill, spawn, pickup e fim. Fazer snapshots de recuperação do estado da partida; limitar filas e histórico por prazo/capacidade.

Entrega/aceite: Duplicar/reordenar pacotes não duplica kill, item ou respawn; estado converge após entrega.

### DM07.3 — Medir e sinalizar conexão

- [ ] Exibir ping/perda quando mensuráveis e estabelecer timeout. Detectar peer ausente, suspender ações pendentes e aplicar encerramento DM01; limpar recursos ao sair.

Entrega/aceite: Host/convidado perdendo conexão chegam a uma tela acionável sem congelamento indefinido.

### DM07.4 — Homologar perfis de rede

- [ ] Medir RTT, jitter e perda em cenários reais e controlados. Proposta inicial de ensaio: RTT 0/50/100/150 ms, perda 0/1/3%, jitter 0/20 ms; são casos de teste, não promessa de suporte. Definir orçamento final após medições.

Entrega/aceite: Relatório indica perfil aprovado, tempos de convergência e diferenças percebidas; falhas viram backlog ou limite explícito.

### DM07.5 — Verificar custo e abuso básico

- [ ] Medir filas, CPU, memória e taxa de mensagens; limitar comandos excessivos e entradas inválidas. Testar envio sem fase/vida/arma válida. Não confundir validação de protocolo com anticheat completo.

Entrega/aceite: Sem crescimento ilimitado no soak; pacotes inválidos não alteram partida nem travam host.

## Critério de conclusão do macro

Perfil de rede suportado documentado, desconexão tratada, protocolo compatível e estado convergente dentro dos critérios medidos.

## Validação

UDP sob perda/jitter, replay de evento antigo, cliente incompatível, queda do host/convidado e soak. Regressão do coop obrigatório ao alterar protocolo compartilhado.

## Riscos e limites

Reconexão, servidor dedicado, matchmaking público, NAT traversal e migração de host são expansões. LAN funcional não comprova internet homologada.
