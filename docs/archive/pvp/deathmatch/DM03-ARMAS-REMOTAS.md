# DM03 — Modelos de armas no personagem remoto

Incremento de 28/10/2026 sobre `0ed6fdb`. Escopo: representar a arma realmente equipada pelo adversário, mantendo corpo, slot2, postura de tiro e volumes de acerto aprovados. A calibração de pegada/rig por categoria continua separada.

## Diagnóstico

A primeira pessoa usa recursos `fpguns/bg1_*.db/.wdd`, preparados em DM06. A terceira pessoa consulta outro dicionário: `sub_001C5CD0` transforma a chave de catálogo com `sub_000C09F0` e procura o modelo em `sub_001F83E0`.

Veblensk continha modelos de DC3 Elite, Uzi, AK47, G36C e Walther2000. Os modelos de MAC10, P90, Magnum, M16, Glock e MP5 estavam ausentes. O lookup nativo deixa o attachment anterior intacto quando falha. O código antigo marcava a nova requisição como processada mesmo com a pistola anterior ainda presa à mão.

A medição usa a chave completa de 64 bits. `CallGuest` preserva registradores e retorna apenas EAX; ler EDX depois dessa chamada não dá a metade alta do resultado. `CallGuest64` expõe EDX:EAX com a mesma preservação, e a API de 32 bits mantém seu resultado anterior. O probe inicial que lia os registradores restaurados foi descartado como evidência de disponibilidade.

## Bancos nativos

`guns.bin` contém os dicionários de modelos e texturas, com offsets relativos. A investigação na decompilação salva e no código gerado identificou `sub_000B5F20` como a rotina nativa de relocação, preparação e registro desse pacote. Não é necessário misturar arquivos AWD ou carregar atores da campanha.

| Banco da ISO | Modelos ausentes cobertos |
| --- | --- |
| `Levels/Level_03/Stg_0001/guns.bin` | P90 e Magnum |
| `Levels/Level_04/Stg_0001/guns.bin` | Glock, MP5 e M16 |
| `Levels/Level_06/Stg_0001/guns.bin` | MAC10 |

O motor lê esses arquivos da ISO local pelo resolvedor existente, valida o envelope dos dicionários, copia para memória física contígua e chama o carregador nativo. Essa memória é necessária porque os descritores de textura/vertex buffer usam endereços físicos mascarados; uma alocação na pool virtual permite resolver o modelo pela CPU, mas não comprova desenho correto. Capturas dessa etapa intermediária não homologam renderização.

Os materiais contêm índices locais para uma lista de nomes de textura do modelo. A rotina `sub_001FBCE0` resolve esses nomes nos dicionários do mundo, mas filtra os bancos pela arena de streaming. A alocação persistente fica fora dessas arenas: o modelo era encontrado, mas seus materiais recebiam textura nula e a arma aparecia branca. Priorizar apenas o dicionário não corrigiu esse filtro.

Durante a inicialização de cada pacote, o código salva os 11 slots de texturas, expõe somente o dicionário desse banco e usa o modo nativo de carregamento irrestrito (`0x002D1654 = 13`). O carregador vincula os materiais a ponteiros de textura. Em seguida o código restaura o modo e os slots originais, registrando o novo banco no slot livre. Não altera a busca de texturas durante o desenho normal. O gate de ponteiros não substitui a inspeção visual.

São três bancos persistentes por processo, sem alocação por vida ou revanche. O código confere capacidade das tabelas e evita registrar o mesmo banco duas vezes. Ao mudar mundo/epoch, pode registrar as raízes já relocadas sem aplicar fixups novamente. Não distribui assets da ISO nem modifica os arquivos da fase.

## Troca e verificação

No PvP, o attachment é limpo antes de uma nova arma. A busca retorna o endereço esperado, a rotina nativa prende o modelo à mão e o código só aceita o resultado quando o endereço real coincide com o esperado e é não nulo. Falha deixa a mão sem modelo e registra `result=missing`, em vez de mostrar uma arma anterior como se fosse a nova. A política de fallback do co-op continua no caminho anterior.

`body what=gun_model` informa ID wire, ponteiro esperado, ponteiro real e resultado. `BLACK_PVP_PROBE_WEAPONS=1` registra as chaves e a disponibilidade dos modelos. Os ponteiros são locais; não são enviados ou comparados entre processos.

```bash
python3 tools/pvp_weapon_model_check.py HOST_LOG GUEST_LOG --require 10,16
```

O gate exige os três bancos em memória física, probe das 11 armas nos dois logs, attachment confirmado em ambos, correspondência esperada/real e ausência de crash. `--require` exige que os IDs tenham sido realmente vinculados em pelo menos uma das duas instâncias. IDs apenas disponíveis no banco não contam como armas exercitadas. Uma captura anterior sem os seis modelos novos deve ser recusada.

Ready 0x8B exige essa revisão e recusa 0x8A. O tamanho e a distribuição de bits dos pacotes permanecem iguais.

## Arquivos

- `src/game/coop_weapon.cpp/.h`: carregamento dos bancos e consulta nativa do modelo.
- `src/game/coop_weapon_bank_pure.h`: validação do envelope antes de chamar o parser nativo.
- `src/game/coop_body.cpp`: attachment exato no PvP e preservação do co-op.
- `sdk/runtime/cpu/dispatch.cpp` e `kernel/kernel.h`: retorno de 64 bits da chamada ao código convidado.
- `tools/pvp_weapon_model_check.py`: gate dos modelos.
- `tests/test_coop_pvp.cpp`: limites, contagem, alinhamento e offsets inválidos dos bancos.

## Limites

Disponibilidade e vínculo do modelo não homologam automaticamente sua pegada, mira, muzzle, recarga ou cobertura do hitbox em todas as poses. Essa matriz continua em DM03; não aumentar cápsulas para compensar erros de apresentação. Inventário/munição autoritativos e pickups continuam em DM06. O parser de envelope não é um validador completo de todo recurso gráfico interno; os arquivos vêm da ISO do usuário.

## Validação de 28/10/2026

Evidências locais: `out/pvp-validation/20261028-remote-arsenal/` (ignorado pelo Git, contém capturas de assets locais).

- Release, sintaxe e os nove executáveis C++ passaram. O teste do banco cobre também raiz próxima ao fim do arquivo, evitando subtração sem sinal que aceitaria um objeto fora do envelope.
- Três ensaios estáticos de 80 s após a correção de materiais: P90/MAC10 (`streaming-showcase`, 693 snapshots/146 eventos), Glock/M16 (`textured-static-1`, 684/143) e MAC10/Magnum (`textured-static-2`, 657/137). Todos com zero divergências e gate dos modelos aprovado; capturas inspecionadas mostram texturas em vez da aparência branca anterior.
- Os ensaios anteriores `final-case-1/2/3` exercitaram os seis modelos importados e equipamento após respawns. Eles comprovam vínculo e gameplay, mas foram feitos antes da correção final das texturas; não são evidência de aparência homologada.
- Regressão final PvP de 80 s (`textured-combat-aim`, `/tmp/coop-run-1FkxJF`): P90/MP5, 705 snapshots/302 eventos, zero divergências; seis confirmações de equipamento, 17 hits, eliminações e respawns nos dois sentidos, entrega ao convidado e zero NPCs. Usou `BLACK_PVP_AIM_BONE=11` com o takeover de câmera existente, sem alterar regras ou volumes.
- O primeiro ensaio final (`textured-combat`, 707/268, zero divergências) confirmou os modelos, mas foi recusado pelo gate de equipamento após respawn: o host não eliminou o convidado. Os logs registram miss/wall com a mira automática em altura fixa; esse ensaio não conta como combate bilateral aprovado.
- Regressão co-op de 40 s (`coop-regression`, `/tmp/coop-run-L0LLU8`): 230 snapshots/11 eventos, zero divergências. Todos os processos de teste encerrados.
- Controles negativos do gate recusaram logs sem os seis modelos e um attachment com endereço diferente do esperado.

A matriz completa de pegada, movimento e recarga por arma, além de recarregamento integral da missão/device reset, ainda não foi homologada.
