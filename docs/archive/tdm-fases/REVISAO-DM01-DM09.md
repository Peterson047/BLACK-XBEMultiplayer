# Revisão dos macros DM01–DM09 para TDM

Revisão de escopo em 29/10/2026. Os IDs são preservados para rastreabilidade. Os documentos em `../deathmatch/` permanecem como registro do duelo; seus checkboxes não são transportados como aceite TDM. Esta revisão substitui seus contratos de produto conflitantes. Detalhamento técnico e execução continuam nas tarefas da fase 0.

| IDs originais | Contrato TDM vigente / tarefa resultante | Dependência e aceite |
| --- | --- | --- |
| DM01.1 | 8 clientes, 4 por facção, mínimo 1×1; servidor não é jogador; entrada durante partida com equilíbrio | Identidade/capacidade da fase 1; entradas concorrentes não excedem vagas |
| DM01.2 | 10min ou 50 eliminações de equipe; kill +1; suicídio/ambiente sem ponto; empate sem prorrogação; fogo amigo off | Definir precedência temporal técnica antes de implementar o fim |
| DM01.3, DM01.5 | Espera com circulação livre quando equipe vazia; recompor 1×1 conta 5s e inicia nova partida; perder mínimo cancela contagem. Reset Admin imediato, sem contagem, aplica regras pendentes; sem mínimo mantém espera | Configurações ativas/pendentes separadas; nenhum evento antigo muda partida nova |
| DM01.4 | Somente mapa 1; bases Black Ops no início e Seventh Wave no fim; menu gratuito; remover drops; arsenal obrigatório inclui granadas/coronhada/Remington/SPAS12/M240 | Recursos e perímetro precisam de investigação; banco é hipótese de encontro |
| DM02.1 | Auditar todos os consumidores de identidade; generalizar para oito clientes reais e sala sem jogador local | T0.1/T0.4 e prova de servidor; abrir processos não prova capacidade |
| DM02.2–DM02.3 | Preservar separação sessão/partida/vida; sincronizar entrada tardia antes de spawn e ações; entrada comum não reinicia partida ativa | Estado por peer e protocolo versionado; validar conexão no decorrer da partida |
| DM02.4–DM02.5 | Resultado por equipe, término único, reset/revanche sem resíduos; saída de cliente mantém servidor; equipe vazia inicia espera | Fase 2; validar saídas em todas as fases e três partidas consecutivas |
| DM03.1–DM03.2 | Homologar rig/impactos em ambos os modelos nativos das facções, para todos os participantes | Medidas e aprovação visual; evidência do duelo não homologa modelos novos |
| DM03.3 | Autoridade por jogador de arma, equipamento, tiro, cadência, munição e recarga | Identidade partida/vida/arma e confirmação; recusar replay e ações inválidas |
| DM03.4–DM03.6 | Movimento/colisão, dano por arma/região/distância com mínimo dentro do alcance e reação de precisão ao dano; medir latência antes de escolher compensação | Matriz bilateral/múltiplos clientes e limites medidos |
| DM04.1–DM04.5 | Vida por participante, respawn 3s e proteção 2s sem causar/receber dano; reset de câmera/input/arma/efeitos; troca M pendente somente no próximo respawn e revalidada | Estado de equipe da fase 2, ocupação de base DM05; falha de ponto seguro exige contrato |
| DM05.1–DM05.3 | Auditar início→banco→fim, carga e colisão; perfil versionado com grupos exclusivos por facção | Recursos nativos e pontos medidos; não reutilizar rua como perímetro aprovado |
| DM05.4–DM05.6 | Segurança/ocupação simultânea dentro da base; medir camping, rotas e vantagem por lado | Rejeições geométricas nunca contornadas por fallback; playtest do mapa |
| DM06.1–DM06.3 | Reutilizar concessão/menu já existentes; catálogo e estado autoritativo por jogador, vida e partida | Replicar equipamento real e validar munição/recarga; nenhuma economia |
| DM06.4 | **Pickups cancelados no TDM**; substituir a tarefa por remoção de drops/coletas da campanha | Fase 2; não criar entidades, reposição ou disputa de pickups |
| DM06.5 | Apresentação e balanceamento de todo arsenal, pegada, som/modelo/animação e munição | Fase 3; substituir feedback de coleta por equipamento/munição |
| DM06.6 | **Granadas obrigatórias**, com trajetória, colisão, explosão, raio, oclusão, autoria, auto-dano e política de fogo amigo; coronhada obrigatória com alcance/cadência/autoria | Gate da primeira versão exige integração e validação; não classificar como expansão |
| DM07.1–DM07.2 | Handshake Server/Client incompatível com duelo antigo, estado/acks por peer e identidade de partida/vida/equipe; filas limitadas | Fase 1; saída de um cliente não confirma nem apaga dados dos outros |
| DM07.3–DM07.5 | Timeout por participante, sala persistente, espera por equipe vazia; perfis RTT/jitter/perda, limites de consultas/comandos e custo medido | Fases 1/2/5; LAN não comprova internet homologada |
| DM08.1 | Client padrão → F10 Multiplayer → LAN1508/favoritos/IP → conexão/lobby/equipe → partida/espera; sem criar host implicitamente | Consultas assíncronas, ping/capacidade/compatibilidade e erros acionáveis |
| DM08.2–DM08.3 | HUD por facção e TAB por equipes/jogadores; feed confirmado e identificação sem depender só da cor | Estado autoritativo; preservar selo HS e revisar apresentação |
| DM08.4 | Disparos/passos/recarga e demais feedbacks; preservar identidade/contagem por vida/arma, sem sons obsoletos | Revisão auditiva e eventos não coalescidos; coleta deixa o escopo |
| DM08.5 | F8 é Admin; autenticação e autorização no servidor por configuração; regras pendentes/ativas e reset; controlador local limitado de clientes de teste; chat global Y/equipe U com logs no servidor | Fase 4; sem Admin por nome/IP/primeiro cliente; chat de equipe não vaza |
| DM08.6 | Limpar objetivos/notificações/introdução e demais resíduos da campanha no TDM | Inspeção visual do fluxo completo; preservar infraestrutura técnica reutilizada |
| DM09.1–DM09.3 | Rastreabilidade por requisito, gates incrementais e launcher servidor+N clientes reais com logs isolados; preservar duas janelas manuais | Escopo de testes PvP/TDM; não executar suítes de gameplay/missão co-op |
| DM09.4–DM09.6 | Homologar capacidade alvo, arsenal obrigatório, partidas prolongadas, falhas/revanches, build e pacotes Server/Client reproduzíveis e aceite manual | Fase 5; definir matriz Windows/Linux com usuário; deploy e SDK de mods V2 adiados |

## Contratos transversais obrigatórios

- Balanceamento: entrada respeita capacidade/equilíbrio; M pede troca aplicada no próximo respawn com revalidação. Após saída, esperar mais de 120s sem reposição; apenas time menor perdendo recebe o mais forte do outro no respawn dele. Força: mais eliminações, depois menos mortes; empate completo requer critério técnico estável. Cancelar se equilibrar ou deixar de perder e limpar pendência no fim/reset.
- Admin, descoberta LAN e chat exigem contratos técnicos próprios. O número 1508 não define sozinho transporte de descoberta. Autenticação e senha ainda precisam de proposta.
- Servidor independente deve ser provado antes da migração; execução em Xvfb não comprova headless. Recursos exigidos e alvos Server/Client ainda não foram definidos.

## Pendências da revisão técnica

Faixas Admin; precedência no término; empate completo de força; falta de spawn seguro; autenticação/senha; descoberta/favoritos/logs; assets das facções e Server. Essas investigações continuam abertas, sem reutilizar defaults do duelo como decisões aprovadas.
