# Revisão estática do marco de diagnóstico

Foram revisados o interpretador ARM e os acessos à memória, as estruturas de plataforma e a integração entre a Activity Android, JNI, Gradle e CMake.

## Correções verificadas no código

- **Núcleo ARM.** A busca de instruções rejeita endereços desalinhados e preserva o PC ao relatar a falha. Os acessos a dados continuam aceitando palavras desalinhadas. Há um caso de regressão em `core/tests/core_tests.cpp`.
- **Framebuffer e fila de áudio.** As classes usam cópia explícita para preservar a coerência entre os metadados e o armazenamento quando chamadas com um rvalue. Os testes verificam o acesso à origem e ao destino após a operação.
- **Diagnóstico JNI.** O resultado só indica sucesso após conferir duas instruções executadas, R0 igual a 12 e PC igual a 8. Resultados divergentes aparecem na interface.
- **Interface Android.** A configuração do `ScrollView` usa `setFillViewport` e `FrameLayout.LayoutParams`. O contêiner aplica os recuos do sistema uma vez e os botões de diagnóstico podem crescer na vertical.
- **Inicialização JNI.** A interface marca a ponte como disponível depois que a biblioteca carrega e a primeira chamada de reinicialização retorna. Se a chamada falhar com `UnsatisfiedLinkError`, os botões exibem a mensagem de indisponibilidade.
- **CTest.** O README chama `ctest` dentro da pasta de build, em conformidade com o requisito de CMake 3.16. A opção `--test-dir` foi adicionada no CMake 3.20. [Manual do CTest](https://cmake.org/cmake/help/latest/manual/ctest.1.html#cmdoption-ctest-test-dir)

## Validação de build

- **APK de diagnóstico.** `:app:assembleDebug` concluiu com código de saída zero e 40 tarefas executadas. Versões verificadas: JDK 21.0.13.1, Gradle 9.9.3, Android Gradle Plugin 9.2.0, Android SDK Platform 36, Build Tools 36.0.0, NDK 28.2.13676358 e CMake 3.31.6. O artefato `android/app/build/outputs/apk/debug/app-debug.apk` tem 2.687.107 bytes; SHA-256: `CE2329595E2C169EC239CFF460E836B79F323653F9EFE038927E698A1E26DE53`. A inspeção confirmou `minSdk` 23, `targetSdk` 36 e as bibliotecas `arm64-v8a` e `x86_64`.
- **Testes nativos.** Permanecem pendentes. O Controle de Aplicativos do Windows bloqueou a execução do GCC instalado para a validação.
- **Execução em aparelho.** `adb devices -l` não listou dispositivos em 23/12/2026. O APK não foi instalado nem executado no Redmi 13C; essa validação permanece pendente.

## Primeira implementação após o diagnóstico

CPU ampliada com flags/condições, operações imediatas, branch com link e transferências byte/palavra. Carregador ELF e sessão adicionados. O plano vigente e os limites estão em PERSONA_Q_IMPLEMENTATION.md.

A revisão Sol low identificou validação de campos fixos MOV/MVN, sobreposição do cabeçalho ELF com tabela de program headers e documentação da memória em stop/start. As correções têm testes; as duas falhas de aceitação foram reproduzidas antes da correção.

As três suítes foram compiladas com NDK e executadas por ADB no modelo 23106RN0DA, Android 14, arm64-v8a: CPU, ELF/sessão e plataforma aprovadas. Isso substitui o estado anterior de testes nativos pendentes; a execução do GCC no Windows continua bloqueada e não foi contornada.

O APK atualizado compilou para arm64-v8a/x86_64. Instalação por ADB recusada pelo telefone (INSTALL_FAILED_USER_RESTRICTED); teste da interface permanece pendente de liberação. Não há validação de Persona Q.

### Instalação posterior bem-sucedida

Após nova autorização do usuário, o APK foi instalado (`adb install -r`: Success) e a Activity abriu no aparelho. A hierarquia da interface confirmou o aplicativo em primeiro plano. O dispositivo bloqueou toques injetados por ADB; os diagnósticos pela interface aguardam toque manual do usuário. Essa evidência substitui o bloqueio de instalação registrado acima.

### Diagnóstico ELF confirmado na tela

O usuário informou executar ambos os diagnósticos. A hierarquia da interface confirmou diretamente o resultado ELF: duas instruções, R0 = 0x0000000C, PC = 0x00001008, pausa/retomada/encerramento aprovados. O resultado anterior do diagnóstico original não foi capturado separadamente. Nenhum jogo comercial foi executado.
