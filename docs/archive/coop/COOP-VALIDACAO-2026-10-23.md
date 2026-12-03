# Correção dos destrutíveis e apresentação do parceiro — 23/10/2026

Trabalho sobre `coop-zcode`, a partir de `04bc548`, sem commit automático.
O debug local `dbg_stand` / `BLACK_COOP_DBG_B4` foi preservado. As mudanças
de arma e efeitos estão descritas em [COOP-PROXIMO-ARMA.md](COOP-PROXIMO-ARMA.md).

## Falha reproduzida

A sessão jogada `out/coop-sessions/20261023-133501` tinha 130 danos de
objetos no host e 126 reproduzidos no convidado. Havia recusas `stage` em
partes do objeto `66CA2E00/90CD810C`, e `object` num objeto sem chave.

Uma fixture nativa reproduziu as mesmas duas recusas de estágio: tiros
seguidos de uma explosão. Os logs foram preservados em
`out/coop-validation/20261023-fixes/chain-before/` (18 eventos no host,
16 aplicados no convidado). Não é uma simulação Python: são duas instâncias
do jogo, chamando as rotinas nativas de dano e processando a rede real.

## Mudanças

- Publicar também mudanças de estágio com a mesma vida antes/depois. Uma
  peça pode passar de 1 HP para uma nova peça de 1 HP; ignorar essa chamada
  perde uma transição real do objeto.
- Identificar a parte pelo estágio anterior à chamada. O motor reorganiza
  as partes depois de remover uma peça; o índice do host pode apontar para
  outra peça no convidado enquanto uma fila está sendo reproduzida. O caso
  medido remapeia partes 10 → 11 e 13 → 14 no convidado. Uma busca ambígua
  é recusada. O mesmo contrato vale para pedidos de dano do convidado.
- Preservar um tick nativo entre grupos de dano de frames diferentes do
  host. A fila da rede não deve eliminar trabalho adiado do motor.
- Se o endereço do objeto não corresponder, buscar uma identidade única na
  lista de objetos do mundo. Para objetos sem chave, continuam obrigatórias
  a classe e a posição compatíveis; não se usa um endereço sem validação.

O formato do pacote mantém o tamanho: em `Destruction`, `generation` leva o
frame do host; `activation.arg7` leva o estágio anterior, marcado por
`activation.arg8 == 1`. Use a mesma versão do executável nos dois lados.

## Validação realizada

| Execução | Resultado |
|---|---|
| Build release integrado | passou |
| Checagem de sintaxe dos módulos | passou |
| Cinco testes C++ existentes, incluindo sessão UDP local | passaram |
| Casos do verificador de logs | passaram |
| Combate de 90 s, com fixture de quebra | 26 soldados nos dois lados, 31 tiros do convidado aplicados, 5/5 eventos de objetos, zero divergência |
| Regressão de tiros/explosão de 35 s | 22/22 eventos de objetos, zero recusa e divergência |
| Morte do convidado e reinício pelo host, 70 s | rodada 2 nos dois lados; 45/45 eventos de objetos, 19/19 soldados, 17/17 sinais, zero divergência |
| Combate integrado de 60 s, com pedidos de quebra do convidado | 12/12 eventos de objetos, 19/19 soldados, 10/10 sinais; 22 tiros do convidado aplicados e 2 recusados pelo raio do host; zero divergência |

Os logs e resultados ficam em `out/coop-validation/20261023-fixes/`, ignorado
pelo Git. O teste de frames também cobre reinicialização e volta do contador.

Reproduzir a regressão e conferir o diretório impresso pelo harness:

```bash
BLACK_COOP_TEST_BREAK_CHAIN=66CA2E00,90CD810C \
BLACK_COOP_PROBE_IMPACT=1 tools/coop_run.sh 35 15434
python3 tools/coop_report.py /tmp/coop-run-<diretorio-impresso>
python3 tests/coop/assert_coop_log.py /tmp/coop-run-<diretorio-impresso>/host.out \
    /tmp/coop-run-<diretorio-impresso>/guest.out
```

Para repetir através do reinício, acrescente `BLACK_COOP_TEST_DIE=guest`
e `BLACK_COOP_TEST_RESTART=host` e aumente a duração para 70 s.
A fixture `BLACK_COOP_TEST_BREAK_CHAIN` só atua se a variável for definida;
as duas palavras hexadecimais selecionam um objeto multipartes de Veblensk.

## Limites

Estes testes não comprovam uma campanha completa com duas pessoas. O caso
direcionado cobre peças que mudam de índice e estágio; não reproduz a
realocação específica do objeto sem chave da sessão antiga. O novo caminho
de busca mantém validação e recusa explícita se não encontrar um único par.
A IA do host mirar no convidado, granadas e reconexão continuam fora desta
correção.
