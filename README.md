# Aurora3DS

Alvo de compatibilidade: Persona Q: Shadow of the Labyrinth (Nintendo 3DS), no Redmi 13C. Este é um objetivo futuro; o protótipo atual não executa o jogo nem tem desempenho validado no aparelho.

Projeto experimental para uma futura implementação Android de Nintendo 3DS. O que existe hoje é apenas um diagnóstico: ainda não é um emulador funcional e **não executa jogos de 3DS**.

## Estado atual

- `core/`: biblioteca C++17 com memória mapeada esparsa R/W/X e interpretador de um subconjunto ARM: condições/NZCV, operações de dados, multiplicações, desvios, leituras e escritas simples, múltiplas e exclusivas, parte do VFPv2 e SVC. Um kernel HLE pequeno oferece threads com prioridade e TLS, eventos, address arbiter, heaps, esperas com timeout e relógio virtual. Ele executa dois programas próprios em C: um ELF com duas threads (`core/fixtures/threads_demo.c`) e um `.3dsx` com libctru (`core/fixtures/ctru_demo/`). Isso não quer dizer que outros homebrews funcionem: srv:, APT e HID têm suporte inicial. Um leitor independente abre RomFS Level 3 em claro e há um diagnóstico Android de entrada. Gráficos continuam pendentes. As chamadas suportadas estão em [`docs/compatibility/SVC.md`](docs/compatibility/SVC.md).
- `platform/`: armazenamento de pixels para telas de 400 × 240 e 320 × 240, estado de botões/toque e uma fila limitada de amostras de áudio. Essas estruturas não renderizam gráficos nem produzem áudio.
- `android/`: aplicativo de diagnóstico com dois painéis vazios, controles táteis demonstrativos e chamadas JNI para executar os diagnósticos e os dois programas em C no núcleo C++.
- Os testes nativos cobrem os comportamentos implementados e seus limites. O carregador ELF32 ARM mapeia segmentos pelos endereços virtuais e a CPU respeita permissões de execução, leitura e escrita. Uma versão anterior do APK e das cinco suítes nativas passou no Redmi 13C; a versão com `.3dsx` só foi executada no CI (x86-64). Não há carregador de jogos 3DS, firmware, implementação completa dos serviços do sistema, GPU PICA200, DSP ou compatibilidade com jogos comerciais.

## Compilar e executar testes nativos

Requisitos: CMake 3.16 ou mais recente e um compilador C++17 (por exemplo, Visual Studio 2022 com a carga de trabalho de C++, GCC ou Clang).

Na raiz do projeto:

```powershell
cmake -S . -B build -DAURORA_BUILD_TESTS=ON
cmake --build build --config Release
Push-Location build
ctest -C Release --output-on-failure
Pop-Location
```

Para compilar as bibliotecas sem os executáveis de teste, configure com `-DAURORA_BUILD_TESTS=OFF` (padrão). Os testes usam apenas a biblioteca padrão do C++.

## Compilar o aplicativo Android

Requisitos: JDK 17 ou mais recente, Gradle `9.4.1` instalado e disponível no `PATH`, Android SDK com a plataforma 36, NDK `28.2.13676358` e CMake `3.31.6`. O projeto usa Android Gradle Plugin `9.2.0` e não inclui Gradle Wrapper. No SDK Manager, instale a plataforma, o NDK e o CMake nessas versões. Configure o caminho do SDK localmente em `android/local.properties` com `sdk.dir`; esse arquivo fica fora do Git.

No PowerShell, a partir da raiz do repositório:

```powershell
Push-Location android
gradle :app:assembleDebug
Pop-Location
```

Com um aparelho conectado e autorizado no `adb`, use `gradle :app:installDebug` para compilar e instalar. Se Gradle e todas as dependências do projeto já estiverem no cache local, acrescente `--offline` ao comando. O APK de diagnóstico é gerado em `android/app/build/outputs/apk/debug/app-debug.apk`. O build nativo Android inclui `arm64-v8a` e `x86_64`.

O aplicativo mostra as proporções das telas e executa pelo JNI o diagnóstico `MOV r0, #7` seguido de `ADD r0, r0, #5`. Os botões "Executar programa em C (threads)" e "Executar .3dsx (libctru)" mostram as mensagens do programa, as instruções executadas e o motivo da parada. Os botões digitais e a área de toque inferior enviam entrada a um ELF de diagnóstico. O app mostra os botões e as coordenadas que o programa emulado leu da memória HID. Os painéis ainda não têm framebuffer ativo.

## Validação pendente

- [x] Executar as quatro suítes do incremento anterior no aparelho 23106RN0DA, Android 14, arm64-v8a. Elas antecedem a ligação da CPU ao `AddressSpace`.
- [x] Executar no aparelho as cinco suítes atuais, incluindo `aurora_kernel_tests`, após integrar permissões ao carregador e à CPU.
- [x] Gerar o APK de diagnóstico com `assembleDebug`; versões e evidências estão em [`docs/REVIEW.md`](docs/REVIEW.md).
- [x] Instalar e abrir o APK no aparelho; conferir na tela o diagnóstico ELF com R0 = 12, PC = 0x1008 e pausa/retomada/encerramento aprovados. O usuário também informou executar o diagnóstico original.
- [ ] Executar no aparelho as suítes e o botão "Executar .3dsx (libctru)" após a ampliação da CPU e do kernel.

## Estrutura

```text
core/       núcleo ARM, memória, kernel HLE e programas de teste
platform/   estruturas de framebuffer, entrada e fila de áudio
android/    aplicativo Android de diagnóstico e ponte JNI
PLAN.md     marcos e limites de escopo
```

Consulte `PLAN.md` para os próximos marcos; o diagnóstico Android não implica compatibilidade com software de 3DS.


## Plano detalhado e execução

O plano de três níveis está em [docs/PERSONA_Q_IMPLEMENTATION.md](docs/PERSONA_Q_IMPLEMENTATION.md): contratos e lotes de implementação, critérios reais de Persona Q e protocolo de desempenho no Redmi 13C. O progresso e as limitações verificadas ficam em [docs/EXECUTION.md](docs/EXECUTION.md). A matriz do jogo fica em [docs/compatibility/PERSONA_Q.md](docs/compatibility/PERSONA_Q.md).




