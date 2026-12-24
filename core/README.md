# Núcleo Aurora3DS

Biblioteca C++17 sem dependências externas, alvo CMake `aurora_core`.

`Memory` é o vetor little-endian limitado mantido para o diagnóstico JNI legado. O caminho de programas ELF usa `<aurora/address_space.hpp>`: `AddressSpace` fornece regiões esparsas de 4 KiB, limite de 64 MiB de backing e permissões R/W/X. Mapeamentos, remoções e alterações de permissões atuam sobre regiões inteiras. A CPU usa o espaço passado pelo chamador; a sessão é dona única do seu espaço.

`Cpu::step(AddressSpace&)` busca somente em regiões executáveis via `fetch32`; LDR/LDRB verificam leitura e STR/STRB verificam escrita. O overload `Memory&` continua disponível para o exercício JNI antigo. O subconjunto de instruções é só ARM state: condições/NZCV, operações de dados com imediatos rotacionados e Operand2 com shifts LSL/LSR/ASR/ROR/RRX, MUL, B/BL/BX/BLX, multiplicação longa, transferências de byte, halfword, palavra e dupla, LDM/STM, LDREX/STREX, leitura da TLS por CP15, parte do VFPv2 e SVC. `SVC` devolve `supervisor_call` a quem chamou; a CPU não conhece o kernel. O VFP só opera com o FPSCR em `0x03000000` (flush-to-zero e NaN padrão, como a libctru configura) e não modela as flags cumulativas de exceção. Faltam Thumb, MRS/MSR, SWP, UMAAL e outras formas. Instrução não suportada para a execução com o endereço.

O carregador estático ELF32 ARM mapeia segmentos pelos endereços virtuais. Alinha mapeamentos a páginas, carrega os bytes e aplica as permissões ELF depois da carga. Segmentos que compartilham página usam a união das permissões dessa página. O carregador 3DSX põe o programa em `0x00100000`, com código R/X, rodata R e dados R/W, e aplica relocações absolutas e relativas; relocação inválida recusa a carga.

A sessão mapeia também a pilha principal (32 KiB terminando em `0x10000000`) e a TLS das threads, executa por orçamento por meio do `Kernel` e pausa/retoma. Stop/start recria kernel e threads e libera os heaps. Um ELF mantém a memória do programa; um 3DSX tem os dados restaurados, porque a libctru guarda neles o estado da execução anterior.

`Kernel` é dono das threads, dos handles, do relógio virtual e do laço de execução. Usa `Scheduler` (prioridade estrita e prazos) e `KernelObjectTable` (threads, eventos, address arbiters e limites de recurso, com contagem de referências). Uma instrução vale um tick de 268.111.856 Hz, o que é uma aproximação. A matriz de chamadas está em `../docs/compatibility/SVC.md`. `GuestMemoryManager` aloca páginas first-fit em uma arena escolhida pelo chamador e ainda não está ligado ao kernel. A camada IPC valida cabeçalhos e dá acesso a `srv:` e aos handles de sessão de `APT:U`/`APT:A`. O subconjunto APT inicial está documentado em `../docs/compatibility/IPC.md`; ele cobre o caminho de startup e fechamento sem troca de applets.

`fixtures/` guarda o programa em C, o script que o compila com o clang do NDK e o header gerado com os bytes do ELF. Depois de editar `threads_demo.c`, rode `fixtures/build-fixtures.ps1`. `fixtures/ctru_demo/` guarda o programa com libctru e o `.3dsx` compilado; veja o README dessa pasta.

Para compilar o aplicativo, use o SDK/NDK indicado em `android/app/build.gradle.kts`. Para executar os testes nativos via CTest ou no telefone autorizado, veja `../README.md` e `../scripts/check-native.ps1`.

