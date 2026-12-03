# Objetivos pessoais e a barreira da saída de Veblensk

A camada de missão (`src/game/coop_mission.cpp`) mantém a tabela de objetivos
nativa de cada jogador separada. Os dois publicam `MissionProgress` — o host
como evento confiável, o convidado como comando: `extra` é a contagem de
registros, `value` é a quantidade concluída, os primeiros 64 bytes de `text[0]`
são os estados nativos, os primeiros 64 bytes de `text[1]` são as flags de
descritor, e o bit 0 de `object_type` diz que a saída nativa foi pedida. Esses
campos binários são copiados pelo codec empacotado de evento, e não tratados
como texto.

Contagens de conclusão diferentes entre os dois lados são o resultado esperado,
não uma divergência: cada jogador avança a sua própria tabela, e o resumo do
parceiro é só informação de HUD.

`FE_*` e `HUD_*` são notificações locais, emitidas depois do casamento nativo
do objetivo. A missão não as publica e não as reproduz: reproduzir uma
notificação local daria a um jogador o crédito da ação do outro. As
notificações de mundo compartilhado — a destruição, por exemplo — continuam
cruzando pelo mecanismo de evento nomeado e pelo teste do gêmeo; o tipo
`Destruction` do protocolo existe, mas nada o publica hoje.

Matar um NPC compartilhado muda as duas cópias pelo combate nativo
autoritativo, e nenhuma cota pessoal de abates é inventada: isso evita exigir
um segundo abate de um NPC que já está morto. A atribuição do abate continua
sendo metadado da camada de combate, não um requisito de objetivo fabricado.

## O layout nativo verificado

O `LevelDat.bin` de Veblensk (`assets/levels/level_mp00/LevelDat.bin`) tem
contagem 11 no offset 4, e o dword do ponteiro no offset 8 vale `0x4e20c`. Os
registros que o motor consome começam em `0x4e210`, quatro bytes depois: os
bytes de `+0x14` (contagem de alvos) e de `+0x15` (flags de categoria) só
batem com o que o motor lê a partir de `0x4e210`, e é de lá que saem as
contagens e as flags abaixo. A nota antiga que tratava `0x4e20c` como registro
zero está errada por quatro.

O ponto de chamada em `0x001D6FDA` (dentro de `sub_001D6D40`, não é uma
rotina à parte) passa o cabeçalho que começa em `level + 4` para
`sub_001C2420`. A rotina lê a contagem no cabeçalho+0 e o ponteiro dos
registros no cabeçalho+4, e copia as referências dos registros em passos de
`0x18` (`001C2467..001C2487`).

Os registros vivos no mundo são `world+0x930`, passo 12, com o estado em +8 e
o descritor em +0; a contagem está em `world+0x934`. O byte +0x14 do
descritor é a contagem de alvos, e o byte +0x15 são as flags de categoria.

As flags de Veblensk são `00 00 00 00 00 01 10 20 04 08 02`, com contagens de
alvo `1 1 1 1 1 1 1 1 3 3 11` (lidas do arquivo). Portanto os 11 registros
não são todos obrigatórios para sair: as categorias de coletáveis e de
destruição são opcionais. `MissionFinished` olha só as categorias primárias —
os registros cuja flag não tem nenhum dos bits de `0x3E` — e não dirige
transição nenhuma; no código em uso ele é só um predicado com teste.

## A barreira nativa da saída

`sub_001BA430` conclui um objetivo nativo: ESI é o registro vivo e EAX é o
texto. No recompilado, a rotina ignora o registro dormente ou já concluído
(estado 0 ou 3), escreve o estado 3 quando a contagem de alvos do descritor
(+0x14) é 1, faz a contabilidade de counters e de save no ramo em que o bit 0
da flag (+0x15) está limpo, e chama o vtable +0x18 do modo de jogo ativo
(`001BA55A..001BA578`) quando o registro tem o bit 0 da flag ligado. É essa
transição que está adiada.

Durante uma missão co-op ativa, o hook retém essa chamada exata para um
registro válido e ativo da tabela do mundo atual: o registro não muda e o modo
de jogo não é chamado. Cada jogador precisa disparar essa saída nativa por
conta própria. Depois que os dois relatórios chegam, o host publica
`MissionEnded` como liberação da saída. Na thread do motor, os dois processos
reproduzem a sua própria chamada nativa retida, com o contexto da engine salvo
e restaurado. Só depois dessa chamada `Ended()` fica verdadeiro e o adaptador
pode encerrar a rodada.

O single-player e o carregamento antes da missão não entram na barreira.

Isso não fabrica objetivo concluído, não move inimigo e não invoca transição
só porque os totais de objetivo coincidem. Os helpers separados
`sub_001BA6D0`/`sub_001BA670`, que completam tudo, não têm ponto de chamada
de campanha no código gerado atual e continuam intocados.

## O que a validação cobre

O teste standalone da missão (`tests/test_coop_mission.cpp`) cobre o layout de
flags de Veblensk, o objetivo primário faltando, a contagem inválida e a
decisão de roteamento do `MissionProgress` na inbox. A verificação de sintaxe
do `tools/dev_check.sh` compila as unidades de tradução do jogo, inclusive as
da missão.

Essas verificações não provam uma missão jogada de ponta a ponta, nem a
interação nativa da saída: isso exige uma partida de dois jogadores chegando
à saída pelo jogo normal. A captura de duas instâncias de 21/10 mostra cada
lado publicando o seu próprio progresso (`count=11`, `done=0`, `exit=0`), o
que prova o caminho do resumo pessoal, e nada além disso. A barreira da saída
continua sem prova de execução.
