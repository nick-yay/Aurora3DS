# Aurora3DS — plano de desenvolvimento

Alvo de compatibilidade: Persona Q: Shadow of the Labyrinth (Nintendo 3DS), no Redmi 13C. Este é um objetivo futuro; o protótipo atual não executa o jogo nem tem desempenho validado no aparelho.

Projeto Android iniciado do zero. Nome provisório. O primeiro marco é uma base de diagnóstico, não um emulador compatível com jogos de Nintendo 3DS.

## Equipe

Quatro tarefas de implementação com gpt-6-luna em esforço max: núcleo, aplicativo Android, estruturas de plataforma e integração. Revisão final com gpt-6.2-sol em esforço low. Execução em rodadas por limite de três subagentes simultâneos.

## Marco 0 — diagnóstico integrado

- Núcleo C++17 com memória limitada e subconjunto explícito de instruções ARM.
- Diagnóstico embutido que exercita execução e registra resultados.
- Interface Android em português com proporções das duas telas e controles.
- Estruturas de framebuffer, entrada e fila de áudio, sem alegar emulação de GPU ou DSP.
- Build nativo e testes de limites e instruções; build Android quando SDK/NDK estiverem disponíveis.

Critério de saída: testes nativos passam, aplicativo compila e diagnóstico funciona em aparelho. Itens não executados devem permanecer registrados como pendentes.

## Marco 1 — execução ARM verificável

Expandir instruções e condições, flags, acessos à memória e comportamento de exceções usando especificações públicas e programas de teste próprios. Definir mapa de memória e interface de dispositivos. Comparar resultados de casos determinísticos com referência independente.

## Marco 2 — programas homebrew simples

Definir formato de entrada não protegido e validação de tamanho e endereços. Implementar serviços mínimos de threads, sincronização e temporização de que os programas escolhidos precisem. Primeiro alvo: programa homebrew de teste com saída e entrada simples.

## Marco 3 — gráficos e áudio

Implementar comandos gráficos e sincronização por etapas, com casos de teste pequenos. O framebuffer atual é apenas armazenamento de pixels. Implementar produção de áudio e consumo sincronizado antes de buscar baixa latência.

## Marco 4 — desempenho e experiência Android

Medir custos de CPU, renderização, memória e bateria em aparelhos definidos. Só então escolher otimizações. Validar suspensão, retomada, rotação, toque e controles externos. Registrar compatibilidade por programa, versão e aparelho.

## Limites de escopo

Nenhuma ROM, firmware, chave ou implementação de contorno de proteção acompanha o projeto. O marco inicial não possui kernel de 3DS, GPU PICA200, DSP, carregador de jogos ou compatibilidade comercial. Não estimar conclusão de um emulador completo a partir deste protótipo.


## Plano vigente

A decisão mais recente é priorizar Persona Q com CPU/GPU próprias e serviços HLE. O detalhamento substitui os marcos genéricos acima e está em [docs/PERSONA_Q_IMPLEMENTATION.md](docs/PERSONA_Q_IMPLEMENTATION.md). Estado de implementação e evidências em [docs/EXECUTION.md](docs/EXECUTION.md).
