# Núcleo Aurora3DS

Biblioteca C++17 sem dependências externas, alvo CMake `aurora_core`. Implementação experimental: não executa jogos 3DS.

## CPU e memória

`<aurora/core.hpp>` fornece `Memory`, `Cpu`, resultados de passo e execução.

A memória é um vetor de bytes little-endian, com acessos limitados. Não representa ainda o mapa virtual do 3DS. Leituras inválidas preservam a saída; escritas inválidas preservam a memória. Fetch ARM exige alinhamento de quatro bytes.

CPU: r0–r14, PC separado e flags NZCV consultáveis por `cpsr()`. `reset()` limpa registradores e flags. `step(Memory&)` e `run(Memory&, orçamento)` permitem escritas do programa e retornam erro no primeiro opcode ou acesso sem suporte.

Subconjunto desta entrega: condições ARM, MOV/ADD/SUB/CMP/AND/ORR/EOR/BIC/MVN imediatos, flags, B/BL e LDR/STR/LDRB/STRB com offset imediato no subconjunto documentado pelo código. Instruções que falham na condição avançam sem executar seu efeito. PC como operando/destino, formas traduzidas e combinações imprevisíveis ficam explicitamente sem suporte. Thumb, VFP, kernel e dispositivos ainda não implementados.

## Programas e sessão

`<aurora/program.hpp>` acrescenta carregamento ELF32 ARM estático e sessão síncrona por orçamento. O carregador se destina a fixtures próprias: não aceita um arquivo de jogo 3DS como ELF.

Os limites exatos e estados ficam declarados no header. A memória linear limitada é temporária; suporte a endereços virtuais altos e permissões de execução em tempo de execução exige o `AddressSpace` planejado no lote B.

Sessão possui um único proprietário; os métodos não são seguros para chamadas concorrentes. Interface Android deve serializar acesso. Orçamento de instruções não é tempo emulado do 3DS nem métrica de desempenho de jogos.

## Testes

Configurar raiz com `-DAURORA_BUILD_TESTS=ON`, compilar e executar CTest. Os testes cobrem CPU, plataforma, ELF e sessão. O build do APK confirma compilação cruzada, mas não substitui execução desses testes.

Plano completo: `docs/PERSONA_Q_IMPLEMENTATION.md`. Evidências: `docs/EXECUTION.md`.
