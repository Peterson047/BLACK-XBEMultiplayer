# Teste multiplayer — build experimental TDM

Primeira build para testes com outras pessoas: Team Deathmatch Black Ops × Seventh Wave em Veblensk, até oito jogadores, via host/guest (um jogador hospeda, os outros conectam). O servidor dedicado (`src/net/tdm`) não faz parte desta build de teste.

## Gerar o pacote (desenvolvedor)

```bash
bash tools/check.sh
```

```bash
tools/package_mp_test.sh
```

O script compila Release em `out/build/mptest` com `-DBLACK_DEV_HOOKS=OFF` e monta `out/mp-test/BLACK-MP-TEST-<commit>/` e o `.zip`. O nome leva `-dirty` quando há alterações não commitadas, e um pacote assim não deve ser distribuído.

Conteúdo do pacote: `BLACK`, `config/tdm/voice_catalog.csv`, os três scripts Python que derivam os arquivos multiplayer, `setup.sh`, `host.sh`, `join.sh` e `LEIA-ME.txt`. Nenhum arquivo do jogo vai junto. A exceção é `assets/anim/body.bca`, a biblioteca de animação dos corpos remotos (gerada por `tools/anim`), que pode ser excluída com `--no-anim`. Antes de distribuir, confira a licença das animações usadas.

## Rodar (tester)

1. Copiar `default.xbe` e `Black.iso` da própria cópia do jogo para `assets/`.
2. Rodar `./setup.sh` uma vez. Ele gera `assets/levels/level_mp00`, o arsenal e `assets/pvp_audio`.
3. O host roda `./host.sh [porta] [nome]` (UDP 1509 por padrão; 1508 para a descoberta na LAN).
4. Os outros jogadores rodam `./join.sh <ip[:porta]> [nome]`.
5. Como alternativa, F10 › MULTIPLAYER: navegador LAN, IP direto e "Start Server & Play".

Os times alternam por ordem de entrada (ID par = Black Ops). Regras padrão: 10 min ou 50 eliminações, fogo amigo desligado, respawn em 3 s.

Do Windows: compile com `build.bat` e use `tools\windows\setup.bat`, `host.bat` e `join.bat` ([Build no Windows](BUILD-WINDOWS.md)). As duas pontas precisam estar no mesmo commit.

Na máquina de desenvolvimento, `tools/tdm_play.sh` (2 janelas) e `tools/tdm_debug_4p.sh` (4 janelas) sobem a sessão local.

## O que testar

- Conexão: entrar, sair e reentrar; host com 2, 4 e 8 jogadores; LAN e internet.
- Combate: dano, headshot, morte, respawn, kill feed e placar por time (TAB).
- Armas: menu B, troca, munição, granadas e corpo a corpo.
- Movimento: pulo, agachar e animação dos corpos remotos.
- Áudio: tiros 3D dos outros jogadores e vozes das facções.
- Fim de partida e revanche (F6).

## Reportar

O que aconteceu, quantos jogadores, quem era host, rede (LAN/internet) e o log da pasta `logs/` de **cada** jogador envolvido. Os logs do `host.sh` e do `join.sh` saem com data e hora no nome.

## Limites conhecidos

- O host também é jogador: se ele cair, a partida cai junto.
- Não há compensação de latência nem reconexão à mesma vida.
- `tests/test_coop_session.cpp` (teste ponta a ponta do transporte host/guest) compila, mas falha no cenário 1: o guest não conecta. Está fora do gate até ser investigado.
