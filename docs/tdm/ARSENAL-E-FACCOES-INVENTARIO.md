# Arsenal e facções: inventário verificável

Inspeção de fontes, diretório e estruturas da ISO local em 29/10/2026. Este documento não homologa equipamento, animação, áudio ou dano no TDM. Não houve execução nativa nem nova descompilação nesta inspeção. A seção final corrige os IDs do helper legado a partir do catálogo original.

## Contrato obrigatório

O [plano](TDM-PLANO-DE-EXECUCAO.md) exige Remington, SPAS12, M240, granadas e coronhada na primeira versão de teste; exige também modelos nativos distintos Black Ops/Seventh Wave. Os nomes no plano não devem ser substituídos silenciosamente por recursos parecidos.

| Recurso | Evidência nas fontes atuais | Falta concreta |
|---|---|---|
| Remington | `coop_killfeed_pure.h::LookupWeaponName(2)` retorna `Remington 870` | Catálogo de equipamento, modelo remoto, primeira pessoa, som, pellets/dano e replicação TDM |
| SPAS12 | Mesmo helper, ID 7, retorna `SPAS 12` | Mesmos requisitos; um rótulo de killfeed não comprova disponibilidade de recurso |
| M240 | Nenhuma ocorrência de recurso/catálogo M240 encontrada nas fontes inspecionadas | Identificar recurso real ou esclarecer nome de produto; não atribuir ID arbitrário |
| Metralhadora ID 8 | Helper atual retorna **M249** | Não há evidência de equivalência com M240; também está ausente do menu de equipamento |
| Granada | Helper atual chama ID 14 de `Grenade`; documentação histórica descreve pools e eventos nativos | Intenção autenticada, estoque, autoria por vida, projétil autoritativo, trajetória/oclusão, explosão, auto-dano, fogo amigo e apresentação |
| Coronhada | Hook existente `coop_combat.cpp::sub_001DFA90` bloqueia/conta melee de IA no pawn co-op | Ação de jogador TDM, alcance, cadência, oclusão, vida/alvo atual, autoria e confirmação de morte |
| Black Ops/Seventh Wave | `combat::Team` distingue equipes lógicas | Recursos visuais identificados e validados por facção, sem dependência de IA de campanha |

Os IDs acima são os do **helper de nomes legado**, ainda não um catálogo homologado de arma TDM.

## Caminhos reutilizáveis e seus limites

- [`src/game/mp/combat/mp_weapon.h`](../../src/game/mp/combat/mp_weapon.h): `WeaponEntryFromWire` resolve catálogo por índice + 1; `WeaponWireId` confere chaves do catálogo. Endereços nativos não atravessam a rede.
- [`src/game/mp/match/mp_loadout_pure.h`](../../src/game/mp/match/mp_loadout_pure.h): menu legado contém 11 armas, IDs `1,12,15,4,9,10,16,6,5,13,3`. Exclui `2,7,8,14`. Não basta alterar o nome exibido para disponibilizá-las.
- [`src/game/mp/match/mp_match.cpp`](../../src/game/mp/match/mp_match.cpp): `LoadoutAvailable` verifica as duas chaves e definição. `BeginNativeLoadout` usa concessão/troca assíncrona nativa e retira o slot inativo evitando drop no mundo. `NativeLoadoutReady` confere arma ativa e abastece pente/reserva. Essa implementação opera o protagonista local e o fluxo legado de dois jogadores; precisa de integração específica ao cliente TDM e autoridade de inventário no servidor.
- [`src/game/mp/combat/mp_weapon.cpp`](../../src/game/mp/combat/mp_weapon.cpp): `EnsureRemoteWeaponBanks` registra `guns.bin` de `Level_03`, `Level_04` e `Level_06`, com memória persistente e registro por mundo/epoch. Atualmente sai imediatamente quando `pvp::Enabled()` é falso. `RemoteWeaponModel` consulta modelo pela chave do catálogo. Não é um carregador de facções.
- [`src/game/mp/player/mp_puppet.cpp`](../../src/game/mp/player/mp_puppet.cpp): anexos usam `WeaponEntryFromWire`/`RemoteWeaponModel`. Seleção exata de arma e certos sons estão condicionados ao PvP legado; corpos de diagnóstico mantêm `actor+0x29C` vazio. Tornar o corpo visual armado não concede uma arma funcional nem autoridade de munição.
- [`tools/prepare_pvp_audio.py`](../../tools/prepare_pvp_audio.py) e [`assets/pvp_audio/manifest.json`](../../assets/pvp_audio/manifest.json): banco preparado contém as mesmas 11 armas. Não inclui Remington, SPAS12, metralhadora ID 8 ou granada. O gerador possui parser de variantes `EnemyWeapon` e amostras AWD; a Glock tem caminho próprio. A extensão deve resolver variantes reais e preservar identidade/quantidade de eventos, sem usar som genérico como homologação.
- [`src/game/mp/match/mp_match.cpp`](../../src/game/mp/match/mp_match.cpp), `ResolveShot`: lê alcance/dano/mínimo da definição e calcula dano por distância/região, porém tem exatamente um adversário, duas vidas e cadência fixa de 90 ms. É referência de leitura do catálogo, não implementação reaproveitável integralmente para 4×4.
- [`src/net/tdm/shot_pipeline.h`](../../src/net/tdm/shot_pipeline.h): perfil/munição fornecidos pela autoridade; intenção atual contém vida + sequência, sem alvo ou dano declarados pelo cliente. Pipeline é de um acerto hitscan; pellets, granadas e coronhada exigem contratos próprios.
- [`src/net/tdm/combat_authority.h`](../../src/net/tdm/combat_authority.h): dano atual recusa `SelfHit` e bloqueia fogo amigo. Granadas precisam de caminho explícito de dano próprio com autoria preservada. Não contornar essa regra fingindo que o autor é outro participante.

## Recursos de primeira pessoa encontrados no diretório da ISO

O parser existente `tools/extract_mp_map.py::XboxIso` foi usado somente para listar entradas, sem extrair ou modificar a ISO. Nomes de arquivo são candidatos de recurso, não confirmação de arma/modelo/compatibilidade.

| Diretório verificado | Entradas relevantes existentes |
|---|---|
| `levels/level_00/fpguns` | `bg1_shg.db/.wdd`, `bg1_sh5.db/.wdd`, `bg1_hvy.db/.wdd`, `bg1_hv5.db/.wdd`, `bg1_bns.db/.wdd` |
| `levels/level_06/fpguns` | `bg1_rm1.db/.wdd`, `bg1_rm5.db/.wdd`, `bg1_hvy.db/.wdd`, `bg1_hv5.db/.wdd` |
| `levels/level_07/fpguns` | `bg1_rm1.db/.wdd`, `bg1_rm5.db/.wdd`, `bg1_hvy.db/.wdd`, `bg1_hv5.db/.wdd` |
| `levels/level_08/fpguns` | `bg1_rm1.db/.wdd`, `bg1_rm5.db/.wdd`, `bg1_hvy.db/.wdd`, `bg1_hv5.db/.wdd` |

Não atribuir `shg`, `rm1`, `hvy` ou `bns` a uma arma/facção apenas pelo prefixo. `tools/extract_mp_map.py` já copia bancos de estágio e bancos de primeira pessoa do mapa inicial, mas isso não prova que equipamento externo esteja ligado ao catálogo desse mapa.

## Modelos de facção

`Body::FindBodyResources` usa **o mesmo** descritor residente `30`, tipo `6`, slot de animação `2` e máscara de mesh `4` para PvP/probe. O código valida recurso, quantidade de meshes, clips e slots. A seleção foi medida para um soldado de Veblensk; a fonte não identifica esse soldado como Black Ops nem Seventh Wave.

Próximo contrato de apresentação: descritor, tipo de animset, slot e máscara devem formar uma seleção validada por facção. A seleção precisa manter rig/mesh/animação compatíveis e continuar válida após reload, morte e respawn. Compartilhar descritor de recurso é possível, mas controlador/pose mutable/bones precisam permanecer por corpo, como nas provas existentes. Cor/título de equipe sobre o mesmo boneco não atende ao requisito de modelos nativos distintos.

## Sequência de implementação e aceite

1. Introduzir catálogo TDM explícito, carregado/validado pela autoridade a partir de definições nativas identificadas. Separar ID estável de protocolo das referências nativas locais. Conservar rótulo M240 como pendência até existir identificação confiável.
2. Extrair a concessão de equipamento local para API de cliente reutilizável, preservando estados assíncronos e descarte sem drops. Servidor confirma seleção por participante/vida/sequência e administra pente, reserva, recarga e estoque.
3. Estender bancos reais de modelo e som para todas as obrigatórias. Verificar equipamento e pose em primeira/terceira pessoa de ambos os times; conferir o som ouvido por observadores e contagem de eventos.
4. Resolver pellets no servidor com munição/cadência consumidas uma vez por disparo; validar autoria, múltiplos corpos e oclusão por pellet sem confiar em dano/alvo enviados pelo cliente.
5. Implementar coronhada como ação separada, com geometria de curto alcance, cadência e autoria; implementar granada com vida de projétil independente da vida atual do dono, estoque e dano radial autoritativos. Desconexão/respawn do dono não pode transferir autoria para ocupante novo do slot.
6. Homologar cada arma/ação em clientes nativos: tiro/arremesso, animação/som/modelo, munição/recarga, morte e respawn, fogo amigo, auto-dano aplicável, oclusão, duplicata, pacote atrasado e reinício de mapa. Oito clientes de protocolo e fixtures não substituem esse aceite.

[`docs/re-weapons-combat.md`](../archive/reverse-engineering/re-weapons-combat.md) descreve eventos de arremesso e pools de projéteis identificados anteriormente. Esses endereços e fórmulas são pistas históricas; esta inspeção não revalidou suas assinaturas nem unidades no jogo atual. Chamadas nativas devem ocorrer somente na thread do motor após validação e prova controlada.

## Evidência estática do catálogo original — atualização de 29/10

Foi aplicada a skill `reverse-engineer-anything`. O REA recebeu o caminho explícito `assets/default.xbe`; `open_binary` recusou o formato com `target_unavailable`, categoria `unsupported_target`, detalhe `file_format_rejected`. Não houve alvo aberto, Evidence ID de análise ou necessidade de fechar sessão. Não foi instalado provedor nem simulado mapeamento raw. Uma tentativa anterior foi interrompida pela revisão automática por limite de uso e só foi repetida após a janela indicada; a recusa de formato acima é o resultado posterior.

O fallback usa o leitor XDVDFS já existente e leitura estruturada versionada de `GlobData.bin`/`MainUK.bin`, reproduzida por:

```bash
python3 tools/tdm_asset_inventory.py
```

O [inspetor](../../tools/tdm_asset_inventory.py) não executa o jogo nem extrai recursos. Recusa revisões cujos hashes não sejam os abaixo. Seu JSON mantém offsets da ISO, dos registros, das definições, das strings e caminhos candidatos de primeira pessoa.

| Evidência local | Identidade e cobertura |
|---|---|
| `assets/default.xbe` | SHA256 `df2739c372d254a90aeeccf5971d12097f22d89fbb90db021fda96dd4deb68f6`; assinatura XBEH, 13 seções. Tabela lida a partir dos campos do cabeçalho; nenhuma inferência de VA por soma arbitrária |
| ISO `GlobData.bin` | 1.844.680 bytes; SHA256 `3de792bc989fd179821315d3329f9f5a49870b09f1149f5c82e917c5edfcd219`; tabela de 17 armas em `0x1BF110`, stride `0x20`; todas as 11 chaves do menu existente correspondem aos mesmos índices |
| ISO `language/strings/MainUK.bin` | 52.986 bytes; SHA256 `5b639425579ef3363798e827f9cc3b612945a353a094ba9b66edbddd24b6eff9`; 1.724 entradas indexadas, chaves de 32 bits e textos terminados em zero |

Cada entrada de arma aponta para registros relativos à própria entrada. O registro de primeira pessoa repete a chave de 64 bits do catálogo. A chave coincide com `key_of()` aplicado ao nome real do DB. O registro de interface contém, em `+0x0C`, a chave de texto resolvida na tabela MainUK. Essa correlação estática é mais forte que um rótulo inserido no código do mod; não comprova carregamento/funcionamento da arma.

| ID wire do catálogo | Recurso de primeira pessoa | Nome resolvido de MainUK | Chave do catálogo A/B |
|---|---|---|---|
| 1 | `BG1_PST` | dc3 elite | `182C0000 / 544614B7` |
| 2 | `BG1_SHG` | **spas 12** | `BC278000 / 5446151E` |
| 3 | `BG1_SNR` | walther 2000 | `B8230000 / 54461524` |
| 4 | `BG1_SMG` | uzi | `80DB8000 / 54461523` |
| 5 | `BG1_ASR` | g36c | `D7970000 / 5446127A` |
| 6 | `BG1_AK1` | ak 47 | `97C60000 / 54461272` |
| 7 | `BG1_RPG` | **rpg** | `37A78000 / 54461500` |
| 8 | `BG1_GRL` | **M203** | `A0940000 / 5446135E` |
| 9 | `BG1_SM3` | mac10 elite | `31830000 / 54461523` |
| 10 | `BG1_P90` | p90 | `487F8000 / 544614A4` |
| 11 | `BG1_HVY` | **m249** | `E61C8000 / 54461388` |
| 12 | `BG1_MGN` | magnum | `10FD0000 / 54461439` |
| 13 | `BG1_M16` | m16 | `5B1E8000 / 5446142A` |
| 14 | `BG1_RM1` | **remington 870** | `FFAE0000 / 544614FC` |
| 15 | `BG1_GK1` | glock | `79860000 / 54461357` |
| 16 | `BG1_MP1` | mp5 | `1FFA0000 / 54461441` |
| 17 | `BG1_BNS` | m16 a2 | `3E9D8000 / 5446129C` |

**Correção necessária:** a tabela inicial deste documento reproduz rótulos do helper legado, que estão incorretos para os IDs `2,7,8,11,14`. O catálogo original identifica SPAS12 como **2**, Remington como **14** e M249 como **11**. ID 14 não é uma granada de mão; a granada não deve ser implementada pela seleção dessa entrada. O nome M16 A2 da entrada 13 no menu também não coincide com seu texto original; a entrada 17 é que resolve `m16 a2`. Não renomear/reclassificar a arma obrigatória M240 para M249 sem decisão do usuário.

As localizações exatas das correlações obrigatórias são:

| Arma | Entrada GlobData | Registro de interface | Chave MainUK | Índice/offset MainUK |
|---|---|---|---|---|
| SPAS12 | `0x1BF130` | `0x1BF6D0` | `0347B3A9` | 865 / `0x73B0` |
| M249 | `0x1BF250` | `0x1C07B0` | `C285FD84` | 435 / `0x46A8` |
| Remington | `0x1BF2B0` | `0x1C0D50` | `C694F9D2` | 473 / `0x4A30` |

### Facções: pergunta ainda aberta

Buscas de textos ASCII em `chars/trans_ch.bin` (SHA256 `c30d2e908fa9a33781e18496254103489f534f0ff064aeb1de9c6b1a63392509`) e `levels/level_00/stg_0001/StUnit01.bin` (SHA256 `4f57d7dd8e5a834b8e658436263e48082754e03a57a103fda45c1840abe77c08`) não localizaram nomes explícitos de facções. Isso **não prova ausência de modelos**: os recursos podem ser identificados por chaves, meshes e descritores. Textos de objetivos citam Black Ops, Black Cell e Seventh Wave, mas não ligam essas strings a um mesh.

O mapeamento Black Ops/Seventh Wave permanece desconhecido. Próxima prova necessária: enumerar descritores e máscaras compatíveis no motor, capturar visualmente cada candidato sem IA e relacioná-lo aos recursos de origem, mantendo a identificação humana/visual separada da compatibilidade técnica do rig. Não atribuir equipe ao descritor 30 apenas porque ele já aparece corretamente no mapa.
