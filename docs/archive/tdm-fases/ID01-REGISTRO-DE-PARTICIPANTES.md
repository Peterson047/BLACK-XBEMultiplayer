# ID01 — registro isolado de participantes

Implementado e validado unitariamente em 29/10/2026, branch `codex/tdm`, sem commit nesta etapa. Não integrado ao transporte ou gameplay; não comprova oito clientes conectados nem servidor independente.

## Entrega

`src/net/tdm/participants.h` define PrincipalId, ServerRunId, ParticipantRef e um registro limitado a oito participantes. Todos os slots 0–7 são de clientes; servidor não possui entrada. Uma identidade só pode manter uma conexão ativa. Admissão recusada não altera o registro.

ParticipantRef contém execução do servidor, conexão monotônica e slot. Remover e readmitir no mesmo slot emite conexão nova. Referência antiga não resolve nem remove a nova ocupação. Nova execução exige RunId novo, fornecido pelo futuro bootstrap. Contador esgotado recusa admissão em vez de voltar a zero.

Registro não pode ser copiado/movido e pertence à thread de autoridade. Snapshots são cópias; não retornam acesso mutável ao armazenamento. Não reconstruir o registro no reset de mapa/partida/vida. O chamador deve serializar operações.

`AdmitVerified` exige identidade previamente verificada pelo transporte autenticado. A API não implementa autenticação e nunca deve receber identidade declarada diretamente por pacote. PrincipalId e RunId são valores opacos não nulos; geração criptográfica e confiança serão responsabilidade do bootstrap/provedor, ainda pendentes.

## Validação executada

```bash
ASAN_OPTIONS=detect_leaks=0 bash tools/tdm_dev_check.sh
```

Gate compila com avisos como erros, AddressSanitizer e UndefinedBehaviorSanitizer. A primeira execução com LeakSanitizer padrão não concluiu devido à restrição do ambiente sob ptrace; a repetição acima passou com ASan/UBSan, sem alegar verificação de leaks.

Cenários em `tests/test_tdm_participants.cpp`: oito admissões e máscara completa; nono recusado sem mutação; duplicata recusada sem mutação; identidades inválidas; reutilização de cada vaga com mesmo PrincipalId; remoção duplicada; referências antigas; isolamento entre execuções com mesmo slot/contador; referência fora do limite/zero; snapshot sem mutação do registro; sala vazia e contador preservado após todos saírem.

Exaustão do contador uint64 não foi exercitada dinamicamente; a guarda foi inspecionada antes do incremento. Testes unitários não exercitam concorrência: o contrato exige único proprietário. Nenhuma suíte de gameplay/missão co-op executada.

## Próximo passo

ID02 deve transportar ParticipantRef/autoria verificada até handlers e negociar versão nova. AUTH01 deve provar autenticação/associação do canal ao tráfego. Não trocar o transporte legado por este registro antes desses contratos e da prova de servidor sem jogador.
