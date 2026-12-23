# Núcleo Aurora3DS

Biblioteca C++17 sem dependências externas, alvo CMake `aurora_core`.

`Memory` é o vetor little-endian limitado mantido para o diagnóstico JNI legado. O caminho de programas ELF usa `<aurora/address_space.hpp>`: `AddressSpace` fornece regiões esparsas de 4 KiB, limite de 64 MiB de backing e permissões R/W/X. Mapeamentos, remoções e alterações de permissões atuam sobre regiões inteiras. A CPU usa o espaço passado pelo chamador; a sessão é dona única do seu espaço.

`Cpu::step(AddressSpace&)` busca somente em regiões executáveis via `fetch32`; LDR/LDRB verificam leitura e STR/STRB verificam escrita. O overload `Memory&` continua disponível para o exercício JNI antigo. O subconjunto de instruções continua ARM state: condições/NZCV, operações imediatas, B/BL e transferências byte/palavra com offset imediato. Thumb, VFP e várias formas de registrador ainda faltam.

O carregador estático ELF32 ARM mapeia segmentos pelos endereços virtuais. Alinha mapeamentos a páginas, carrega os bytes e aplica as permissões ELF depois da carga. Segmentos que compartilham página usam a união das permissões dessa página. A sessão executa por orçamento e pausa/retoma, mas ainda não modela tempo, threads, chamadas de sistema ou dispositivos 3DS.

O APK foi compilado para arm64-v8a e x86_64 com essa integração e reinstalado no Redmi 13C. As quatro suítes da etapa anterior passaram no telefone; elas ainda precisam ser executadas novamente contra esta versão ligada ao espaço de endereços.

Para compilar o aplicativo, use o SDK/NDK indicado em `android/app/build.gradle.kts`. Para executar os testes nativos via CTest ou no telefone autorizado, veja `../README.md` e `../scripts/check-native.ps1`.
