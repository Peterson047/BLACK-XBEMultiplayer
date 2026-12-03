# Negociação, autenticação e configuração — incremento isolado

29/10/2026, `codex/tdm`, base `c4be97f`, alterações ainda sem commit. Este incremento não substitui transporte, F8 ou gameplay do duelo. Gate da fase 0 permanece aberto.

## Código entregue

| Tarefa | Arquivos | Entrega e limites |
| --- | --- | --- |
| ID02 parcial | `src/net/tdm/handshake.h`, `tests/test_tdm_handshake.cpp` | Hello exclusivo TDM1, versão1, capacidade8/4, capabilities estritas e reservados zero; recusa antes de alocar identidade. Referência de25bytes codificada explicitamente little-endian. Framing completo/associação ao UDP/handlers ainda pendentes |
| AUTH01 parcial | `tools/tdm_auth_probe.cpp`, `tools/tdm_auth_check.py` | Prova Linux/OpenSSL com servidor e clientes C++ separados em loopback, TLS1.3, certificado cliente obrigatório, CA, nome esperado e pin SPKI do servidor; PrincipalId derivado da chave verificada. Ainda não é transporte de produção, não testa UDP/replay de aplicação nem Windows |
| CFG01 parcial | `src/net/tdm/server_config.h`, `config/tdm/server.example.toml`, `tests/test_tdm_config.cpp` | Parser TOML estrito para endpoint/identidade/Admin; tamanho limitado64KiB, tipos e campos desconhecidos recusados; reload de estado parseado só troca config inteira válida. Não lê/valida arquivos de credencial, não persiste e não está ligado a serviço |
| AUTH02 parcial | `src/net/tdm/admin_policy.h`, `tests/test_tdm_config.cpp` | Negação padrão; decisão por PrincipalId resolvido da conexão ativa; lista substituída integralmente, inválida preserva anterior, revogação imediata na próxima consulta. Handlers F8/remotos, idempotência de Reset e aplicação atômica de config/policy no serviço ainda pendentes |

O modo/mapa/capacidade no parser são restritos ao produto aprovado. Este schema inicial **não contém** regras editáveis, senha, logs ou controlador de teste; esses campos ainda são recusados. Não foram inventadas faixas de tempo/pontos. Caminhos de credencial apenas são analisados como texto; validade e confiança só serão verificadas pelo bootstrap real.

### Contrato do Hello v1

| Offset | Conteúdo |
| --- | --- |
| 0–3 | assinatura ASCII TDM1 |
| 4–5 | versão little-endian1 |
| 6 | tipo1 (Hello) |
| 7 | reservado0 |
| 8–11 | capabilities little-endian1 (ParticipantRef com escopo) |
| 12–13 | capacidade8 e por equipe4 |
| 14–15 | reservados0 |

Tipo/assinatura/tamanho/reservados inválidos são malformação; versão/capacidades/regras de capacidade divergentes são incompatibilidade. Nenhuma recusa consome ConnectionId/vaga. Autoria é argumento fornecido pelo canal já autenticado, nunca um campo livre do Hello.

Referência: RunId16bytes, ConnectionId8bytes little-endian, slot1byte. Não inclui chave privada, nome ou permissão Admin. Codec não autentica bytes por si; uso previsto é dentro de transporte verificado.

## Validação executada

- Gate TDM: três executáveis com warnings como erros, ASan e UBSan. Participantes, handshake/codec, configuração e política Admin aprovados. LeakSanitizer desativado pela restrição ptrace já documentada em ID01.
- Hello: todos os prefixos truncados, tamanho excedente, assinatura/tipo/reservados inválidos, versão/capacidades/capacidade divergentes; registro permanece vazio até negociação válida. Codec verifica endian e rejeita referência sem execução/conexão/slot válido.
- Configuração: exemplo válido; tipos incorretos, porta fora de faixa, endereço inválido, versão/mapa/capacidade não suportados, chaves desconhecidas, sintaxe inválida, arquivo grande, fingerprint inválido/nulo/duplicado inclusive caixa diferente. Configuração anterior preservada em cada recusa.
- Política: lista vazia nega; identidade permitida recebe direito; cliente comum não; lista inválida não altera direitos; remover chave revoga imediatamente; slot reutilizado não herda Admin e referência antiga não autoriza.
- TLS real: sete tentativas em processos próprios. Cliente confiável admitido; versão antiga recusada; CA cliente desconhecida recusada; certificado cliente ausente recusado; hostname servidor incorreto recusado; pin incorreto recusado; cliente confiável readmitido ao final. Recusas mantiveram participantes=0; admissões tiveram conexões1/2, mesmo slot0, principal correspondente ao SPKI verificado e limpeza ao encerrar a troca.
- Relatório gerado: `out/tdm-validation/auth01.json`, ignorado pelo Git, com provedor, casos, saídas e hashes dos fontes/base. Certificados/chaves e binários de teste são temporários; apenas processos próprios são encerrados.

O sandbox não permite sockets; a prova foi executada com a permissão de loopback necessária. Primeiras tentativas no sandbox falharam ao criar socket e não contam como aprovação de cenário. A compilação inicial do teste TOML expôs warning de um literal do fornecedor; o gate trata o include externo como sistema, mantendo warnings como erros no código do projeto.

## Como reproduzir

```bash
# Núcleo de identidade/codec, sem toml++
ASAN_OPTIONS=detect_leaks=0 bash tools/tdm_dev_check.sh core

# Três executáveis; toml++ é a dependência já usada pelo build do port
TOML_INCLUDE_DIR=/caminho/tomlplusplus/include \
  ASAN_OPTIONS=detect_leaks=0 bash tools/tdm_dev_check.sh

# Linux, compilador C++20, headers/libs OpenSSL, CLI openssl e Python3
python3 tools/tdm_auth_check.py
```

O gate procura toml++ em out/build/release, debug ou /usr/include; se ausente exige TOML_INCLUDE_DIR e falha explicitamente. Na execução desta branch os headers existentes do checkout principal foram apenas lidos. Nenhum download/instalação ou escrita naquela árvore foi feito.

## Próximas dependências

1. Definir framing/limites do transporte de controle e associação autenticada ao gameplay UDP, com replay/idempotência por conexão. A prova TLS não resolve esse contrato.
2. Bootstrap Server: carregar/validar credenciais e configuração antes de abrir acesso; associar reload a política com transação na thread de autoridade e bloquear mudança de campos que exigem reinício.
3. Prova nativa de mapa/tick sem jogador, múltiplos proxies e recursos das facções; o trabalho com cores puros não a substitui.
4. Integrar Admin somente após comandos tipados, revisão de config/partida e recibos idempotentes. F8 antigo continua com a regra do duelo até migração explícita.
