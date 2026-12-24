# Registro de execução

Plano: docs/PERSONA_Q_IMPLEMENTATION.md

## 2026-12-23 — execução inicial

- Plano detalhado registrado nos três níveis: implementação, compatibilidade real e desempenho.
- CPU: primeira expansão implementada e testada no aparelho.
- ELF/sessão: implementados e testados no aparelho.
- Validação: runner NDK/ADB e CI adicionados; três suítes executadas no Android com sucesso.
- Android: teste ELF integrado; APK compilado para arm64-v8a e x86_64.
- Revisão Sol low: realizada e achados corrigidos/testados.

Decisão: iniciar com memória linear limitada para fixtures ELF estáticas; mapa esparso e permissões ficam no lote B. Isso não representa o mapa final do 3DS.
Decisão: não criar worktree nem commits no repositório pai, pois Aurora3DS é diretório não rastreado em árvore com projetos alheios; alterações confinadas ao diretório Aurora3DS.

Pendente externo: conteúdo adequado para teste de Persona Q e autorização de instalação do APK no telefone. O telefone já está conectado e executou os testes nativos. Nenhum desses itens será marcado como aprovado por build do APK.

## Validação real no Android

- Pareamento Wi-Fi autorizado pelo usuário concluído; nenhum código de pareamento é salvo no repositório.
- Aparelho identificado via ADB: modelo 23106RN0DA, produto gale_global, Android 14, ABI arm64-v8a.
- `powershell.exe -NoProfile -File scripts/check-native.ps1` compilou e executou aurora_core_tests, aurora_program_tests e aurora_platform_tests. As três suítes passaram.
- Primeira execução: teste CPU falhou ao verificar flags de uma instrução depois de executar outra que as sobrescreve. Corrigido o teste para executar/verificar cada trecho em sequência; repetição completa aprovada.
- Revisão inicial corrigiu seleção P/W em transferência ARM pós-indexada e trocou verificação quadrática de overlaps ELF por ordenação e passagem linear.
- Testes cobrem o subconjunto implementado e as fixtures ELF; não demonstram compatibilidade com Persona Q.
- GitHub: repositório vazio autorizado pelo usuário, histórico Git local isolado criado; plano inicial já salvo no remoto. Publicação integrada após revisão.

## Revisão e testes da primeira implementação

- Quatro Luna max concluíram: CPU; ELF/sessão; runner/CI; integração Android. Sol low fez revisão estática de núcleo, carregador, sessão, runner e interface JNI.
- Revisão corrigida com testes que falharam antes da correção: MOV/MVN rejeitam campo Rn fixo não zero; tabela de program headers ELF não pode começar dentro do cabeçalho ELF. Contagem estendida PN_XNUM é explicitamente recusada.
- Stop/start da sessão documentado: reinicia CPU e resultado, preserva memória gravada. Reload restaura imagem/BSS. Teste próprio com STR na BSS verifica o contrato.
- Suíte final repetida no telefone: CPU, programa/sessão e plataforma aprovadas.
- Observação menor da revisão: teste agregado de condições poderia verificar cada predicado isoladamente; casos específicos já cobrem parte do comportamento. Melhoria será registrada antes da publicação ou mantida explicitamente pendente.

## Build Android atualizado

- assembleDebug aprovado, 40 tarefas, arm64-v8a e x86_64.
- Build inicial encontrou função hex privada fora de escopo na nova função ELF; helper movido para namespace compartilhado, recompilação aprovada.
- Instalação tentada por ADB, recusada pelo telefone com INSTALL_FAILED_USER_RESTRICTED. Interface ainda não validada; aguardando liberação no aparelho.


## Instalação no aparelho concluída

- Nova tentativa autorizada pelo usuário: `adb install -r` retornou Success.
- MainActivity iniciada com sucesso; hierarquia da interface confirmou pacote com.aurora3ds.diagnostic e tela inicial do Aurora3DS.
- O Android recusou injeção de toque via ADB (INJECT_EVENTS). Nenhuma configuração de segurança foi alterada; solicitado ao usuário executar os dois botões manualmente para conferir o resultado pela hierarquia da interface.
- Isto resolve o bloqueio de instalação anterior. A verificação dos resultados visuais ainda está pendente.

## Diagnóstico ELF confirmado pela interface

- Usuário informou ter executado os dois botões.
- Hierarquia da interface após o toque confirmou: ELF32 ARM carregado e iniciado; limite de duas instruções; R0 = 0x0000000C; PC = 0x00001008; pausa, retomada e encerramento aprovados.
- O texto do diagnóstico original foi substituído pelo resultado ELF; sua execução foi informada pelo usuário, sem captura separada do resultado anterior.
- Instalação, abertura e caminho ELF pela interface estão validados no aparelho. Telas continuam sem renderização de jogo; Persona Q não foi executado.

## Memória mapeada — próximo incremento

AddressSpace independente adicionado: regiões alinhadas a 4 KiB, mapeamento esparso, permissões R/W/X, acessos 8/16/32 little-endian e fetch32 alinhado. Limite agregado de backing 64 MiB; unmap/protect exigem região inteira. CPU e carregador ainda usam Memory linear: integração é a próxima entrega.

Revisão inicial corrigiu overflow uint64 em pedido de mapeamento e suprimiu movimento implícito com metadados inconsistentes. Runner NDK/ADB executou quatro suítes no aparelho Android: CPU, ELF/sessão, AddressSpace e plataforma, todas aprovadas. Não foi necessária atualização do APK para executar esses testes nativos; o aplicativo instalado mantém os diagnósticos existentes.
Revisão Sol low: cópia por atribuição poderia deixar contabilidade inconsistente se a alocação falhasse. Como o módulo é propriedade da sessão, cópia e movimento estão desabilitados explicitamente. As quatro suítes foram repetidas e aprovadas após a correção.

## CPU ligada ao AddressSpace

`Cpu::step/run(AddressSpace&)` agora buscam instruções em páginas executáveis e aplicam permissão de leitura ou escrita aos acessos LDR/STR. O carregador ELF mapeia páginas em endereços virtuais reais e aplica flags R/W/X depois de copiar os segmentos; regiões usadas por mais de um segmento recebem a união das permissões da página. Isso é uma regra de carregamento experimental, não o mapa de memória do 3DS.

O overload `Memory&` permanece para o diagnóstico JNI original. O APK atualizado compilou para arm64-v8a/x86_64 e foi reinstalado no Redmi 13C. As quatro suítes aprovadas são da etapa anterior; ainda não foram repetidas com a CPU e o carregador ligados ao `AddressSpace`.

## Revisão e compilação da integração

Sol low identificou usos antigos de `Memory::size_bytes()` no teste do carregador; foram substituídos por `AddressSpace::mapped_bytes()`. O caso de endereço alto foi atualizado para confirmar mapeamento esparso. Falhas de alocação do mapa agora são traduzidas ao status ELF correto. A movimentação transfere regiões por swap e deixa a origem vazia.

`scripts/check-native.ps1 -BuildOnly` compilou os quatro executáveis de teste. Não executei as suítes nesta etapa. `assembleDebug` compilou arm64-v8a e x86_64, e `adb install -r` foi concluído com sucesso no Redmi 13C.

## Próxima etapa — CPU e primitivas do kernel

Operand2 ARM foi ampliado para imediato rotacionado, shifts LSL/LSR/ASR/ROR e RRX com quantidades imediatas ou em registrador. Foram adicionados `Scheduler` determinístico por relógio virtual, handles de evento tipados com geração e `GuestMemoryManager` first-fit em uma arena fornecida pelo chamador. Os módulos já estão listados na biblioteca CMake; a arena ainda não corresponde a um mapa 3DS. Eles ainda não conectam SVC ou IPC à sessão Android. Sol low revisará a integração antes de fechar este marco.

Sol low apontou e foram corrigidos carry de LSR por registrador acima de 32, overflow na validação da arena, busca de espaço que ignorava mapeamentos existentes e contagem inconsistente após mover a tabela de handles. A busca agora consulta regiões mapeadas; a tabela de objetos não é copiável nem movível e seus slots esgotados são aposentados.

Validação pendente nesta etapa: ainda não rodei testes nem build. A CPU integrada no marco anterior continua sem repetição de testes após aquela mudança. Não há evidência de execução de Persona Q.

## Correção do CI e testes das primitivas

O CI do commit `4babbab` compilou em Debug e Release, mas `aurora_core_tests` falhou: o teste usava `MOV r0, r0` como exemplo de instrução não suportada, e o Operand2 ampliado passou a aceitá-la. As outras três suítes passaram. O exemplo agora é `LDR r0, [r0, r1]`, que continua fora do subconjunto.

`aurora_core_tests` ganhou casos de resultado e carry para LSL/LSR/ASR/ROR/RRX, com quantidades 0, 32 e acima de 32, e a recusa de MUL e de operandos PC. A nova suíte `aurora_kernel_tests` cobre `Scheduler`, `KernelObjectTable` e `GuestMemoryManager`.

Em 23/12/2026, as cinco suítes compilaram para arm64-v8a e passaram no Redmi 13C (23106RN0DA) com `scripts/check-native.ps1`, por ADB via Wi-Fi. Isso encerra a repetição pendente dos testes com a CPU e o carregador ligados ao `AddressSpace`. O APK não foi recompilado nem reinstalado nesta etapa.

## Primeiro programa em C com threads e SVC

A CPU passou a executar código C comum compilado para ARMv6K, e `SVC` virou um evento tratado pelo novo `Kernel`. A sessão mapeia a pilha principal e delega a execução ao kernel. O programa próprio `core/fixtures/threads_demo.c` espera um evento com timeout, cria uma thread, dorme 1 ms, troca eventos, espera a thread terminar e encerra.

Em 23/12/2026, as cinco suítes passaram no Redmi 13C. O teste de ponta a ponta confere as mensagens, a ordem das threads, `5! = 120` e a saída limpa, com o mesmo resultado para orçamentos de 1 e de 1000 instruções, e após stop/start e reload com as duas threads vivas. O APK com o botão "Executar programa em C (threads)" compilou e foi instalado no aparelho. A hierarquia da interface, após o toque no botão, confirmou as seis mensagens, 224 instruções e encerramento normal.

Escolhas do projeto, não confirmadas em hardware: uma instrução por tick, tamanho e posição da pilha principal, `SleepThread(0)` como yield e encerramento do processo quando a última thread termina. Isto não é compatibilidade com homebrew nem com Persona Q.

## Primeiro .3dsx com libctru

O programa próprio `core/fixtures/ctru_demo/main.c`, compilado no CI com devkitARM e libctru, executa até o fim: inicialização da libctru, heaps, ponto flutuante, `printf`, uma thread com trava e evento da libctru e saída limpa. Para isso a CPU ganhou VFP parcial, exclusivos, halfword e multiplicação longa; o kernel ganhou `ControlMemory`, TLS, address arbiter e limites de recurso; e a sessão ganhou o carregador 3DSX.

Em 24/12/2026, as cinco suítes passaram no CI (Linux x86-64, Debug e Release). O teste de ponta a ponta confere as mensagens, a saída limpa, a liberação dos heaps e o mesmo número de instruções com orçamentos de 1 e de 1000, após stop/start e após reload com a segunda thread viva.

Pendente: esta etapa compila para arm64-v8a, mas não foi executada em ARM. O ADB deixou de estar disponível, então as suítes e o botão "Executar .3dsx (libctru)" ainda não foram validados no Redmi 13C.

Escolhas do projeto, não confirmadas em hardware: STM grava PC como endereço da instrução mais 8 e o limite de memória informado ao programa é o de 64 MiB do emulador. Isto não é compatibilidade geral com homebrew nem com Persona Q.


## IPC e descoberta srv: — implementação inicial

A biblioteca ganhou parser de cabeçalho IPC limitado ao bloco TLS, SVC
`ConnectToPort` para `srv:`, `srv:RegisterClient` e
`srv:GetServiceHandle` restrito a `APT:U` e `APT:A`. APT ainda é apenas um
endpoint descoberto; nenhum comando APT é tratado como sucesso. Contratos e
limites estão em `docs/compatibility/IPC.md`.

Pendente: build e testes desta mudança; nenhuma validação foi feita no Redmi
nesta etapa. O endpoint APT ainda não permite inicializar libctru.


## Bases isoladas de entrada e arquivos

Foram adicionados um gerador de snapshots HID para botões, circle pad e toque e um arquivo virtual somente leitura em memória. O HID ainda não está mapeado no guest, não sinaliza eventos e exige sincronização externa entre threads. O arquivo é um mapa plano: não valida hierarquia de diretórios, não interpreta RomFS e não implementa FS:USER. Ambos têm testes próprios; sua existência não implica suporte aos serviços ou a jogos. Um teste adicional exercita contenção do mutex APT por duas sessões.

Os novos alvos compilaram para Android arm64; a execução no Redmi depende de reconectar o ADB.


## HID por IPC e diagnóstico de toque

O fixture `.3dsx` inicializa HID pela libctru, lê o estado neutro e encerra liberando o mapeamento. O teste do kernel cobre espera suspensa, publicação de uma amostra e retomada. Dos 64 MiB de backing, 32 KiB ficam reservados aos oito mapas HID para que a alocação dos heaps da libctru deixe espaço para o serviço.

O ELF de diagnóstico do Android lê botões e toque da tela inferior. A compilação e a suíte nativa rodaram no ambiente de desenvolvimento e no CI. A interação física no Redmi continua pendente porque o ADB não listou o aparelho.
