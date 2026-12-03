# Controle autenticado e configuração transacional

29/10/2026, `codex/tdm`, sem commit desta etapa. Incremento sobre ID02/AUTH01/CFG01; continuam isolados do duelo e do serviço de jogo.

## Alterações

- `src/net/tdm/control_frame.h`: cabeçalho TDC1 de8bytes, tipo, reservado e comprimento little-endian. Tipos iniciais: Hello16bytes, Assigned25bytes, Refused1byte. Nenhum comando Admin ou gameplay foi adicionado por este codec.
- `ControlReader` mantém no máximo33bytes, aceita fragmentação, entrega uma mensagem por chamada e informa quantos bytes consumiu. O chamador conserva bytes restantes. Assinatura/tipo/reservado/comprimento inválidos tornam o leitor recusado até encerrar a conexão; não busca nova assinatura no fluxo malformado.
- `ServerConfigStore`: configuração, lista de autorização e revisão passam a formar um estado único, aplicado pela thread proprietária. Recarregar configuração idêntica não avança revisão. Configuração inválida preserva todo o estado. Mudanças de bind/porta/certificado/chave/CA são recusadas durante reload e exigem reinício. Consultas retornam cópias da configuração.
- O probe C++ lê configuração inicial antes de abrir o listener e verifica que os caminhos de credencial correspondem aos usados pelo contexto TLS. Antes da admissão, a recarga troca configuração/permissão juntas; erro mantém o estado anterior. O probe usa porta efêmera de loopback para teste, não o endpoint de produção do exemplo.
- A identidade recebida por TLS alimenta o registro e a autorização. Não há campo de permissão ou PrincipalId livre declarado pelo cliente.

## Validação

Quatro executáveis no gate TDM com ASan/UBSan: participantes, handshake, enquadramento e configuração/Admin. O teste de enquadramento cobre todos os cortes de uma mensagem, leitura byte a byte, mil mensagens concatenadas sem fila interna, headers inválidos e recusa terminal. EOF com leitor incompleto deve ser tratado pelo transporte como falha, nunca como mensagem válida.

Configuração cobre ainda transação de direitos/revisão, revogação/restauração, reload idêntico, rejeição de campos que exigem reinício e snapshots sem acesso mutável à autoridade.

Probe TLS real expandido para12 cenários:

1. Identidade confiável com Admin configurado.
2. Versão antiga recusada sem vaga.
3. Cliente com CA não confiável recusado.
4. Cliente sem certificado recusado.
5. Nome esperado do servidor incorreto recusado.
6. Pin do servidor incorreto recusado.
7. Hello fragmentado em registros TLS de um byte aceito.
8. Header com comprimento excessivo recusado antes de admissão.
9. Cliente comum autenticado, admitido sem Admin.
10. Reload TOML inválido preserva permissão/revisão anteriores.
11. Reload válido removendo a chave revoga Admin na próxima autorização.
12. Identidade anteriormente Admin continua apta a jogar, sem herdar a permissão revogada.

Resultados:12/12 aprovados; seis admissões, conexões1–6, mesmo slot0 reutilizado; cada principal corresponde ao SPKI de seu certificado verificado. Falhas não ocupam vagas e não avançam contador. Configuração válida inicial em revisão1; revogação avança a2; reload inválido mantém1. Evidência: `out/tdm-validation/auth01.json`, com hashes dos fontes finais.

O teste verifica política sobre conexões autenticadas; não executa comandos Reset/F8 nem demonstra idempotência de comando. TLS sobre TCP não estabelece por si autenticação/replay do gameplay UDP. Windows, provedor/distribuição finais e servidor nativo continuam pendentes.

## Preparação nativa

Foram criadas cópias locais de assets/, generated/ e fontes das dependências sob out/tdm-deps, preservando o checkout principal. ISO/XBE e derivados continuam ignorados pelo Git. CMake release foi configurado com FetchContent direcionado às cópias e modo totalmente desconectado; nenhum pacote baixado/instalado. Build em out/build/release com paralelismo2 e log em out/tdm-validation/native-build.log.

O build prepara uma referência executável desta branch. Não declara o gate de servidor sem jogador aprovado. A inspeção adicional encontrou Body::Frame ligado ao hook do tick do protagonista (`sub_001F0860`); o futuro servidor precisa mover a atualização dos participantes para o tick de mundo antes de remover a dependência do jogador local. Emprestar o slot de animação2 é hoje serial com save/restore, mas ainda não prova múltiplos corpos/modelos simultâneos.
