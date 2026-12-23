# Núcleo Aurora3DS

Biblioteca C++17 sem dependências externas, alvo CMake `aurora_core`.

`Memory` é o vetor little-endian limitado mantido para o diagnóstico JNI legado. O caminho de programas ELF usa `<aurora/address_space.hpp>`: `AddressSpace` fornece regiões esparsas de 4 KiB, limite de 64 MiB de backing e permissões R/W/X. Mapeamentos, remoções e alterações de permissões atuam sobre regiões inteiras. A CPU usa o espaço passado pelo chamador; a sessão é dona única do seu espaço.

`Cpu::step(AddressSpace&)` busca somente em regiões executáveis via `fetch32`; LDR/LDRB verificam leitura e STR/STRB verificam escrita. O overload `Memory&` continua disponível para o exercício JNI antigo. O subconjunto de instruções é só ARM state: condições/NZCV, operações de dados com imediatos rotacionados e Operand2 com shifts LSL/LSR/ASR/ROR/RRX, MUL, B/BL/BX/BLX, transferências byte/palavra com offset imediato ou em registrador, LDM/STM e SVC. `SVC` devolve `supervisor_call` a quem chamou; a CPU não conhece o kernel. Faltam Thumb, VFP, LDREX/STREX, halfword, multiplicação longa, NOP e outras formas. Instrução não suportada para a execução com o endereço.

O carregador estático ELF32 ARM mapeia segmentos pelos endereços virtuais. Alinha mapeamentos a páginas, carrega os bytes e aplica as permissões ELF depois da carga. Segmentos que compartilham página usam a união das permissões dessa página. A sessão mapeia também a pilha principal (32 KiB terminando em `0x10000000`), executa por orçamento por meio do `Kernel` e pausa/retoma. Stop/start recria kernel e threads, mas mantém a memória do programa.

`Kernel` é dono das threads, dos handles, do relógio virtual e do laço de execução. Usa `Scheduler` (prioridade estrita e prazos) e `KernelObjectTable` (threads e eventos com contagem de referências). Uma instrução vale um tick de 268.111.856 Hz, o que é uma aproximação. A matriz de chamadas está em `../docs/compatibility/SVC.md`. `GuestMemoryManager` aloca páginas first-fit em uma arena escolhida pelo chamador e ainda não está ligado ao kernel. Não há IPC nem serviços.

`fixtures/` guarda o programa em C, o script que o compila com o clang do NDK e o header gerado com os bytes do ELF. Depois de editar `threads_demo.c`, rode `fixtures/build-fixtures.ps1`.

Para compilar o aplicativo, use o SDK/NDK indicado em `android/app/build.gradle.kts`. Para executar os testes nativos via CTest ou no telefone autorizado, veja `../README.md` e `../scripts/check-native.ps1`.

