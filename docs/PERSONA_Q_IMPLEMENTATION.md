# Persona Q — plano de implementação em três níveis

Data: 2026-12-23. Estado inicial: APK diagnóstico compila; três instruções ARM; nenhum jogo executado. Decisão do usuário: CPU/GPU próprias e serviços HLE, priorizando Persona Q no Redmi 13C. Sem arquivos do sistema ou jogo disponíveis.

## Nível 1 — tarefas e contratos executáveis

Arquitetura: C++17 determinístico no núcleo, adaptadores Android Kotlin/JNI. Sessão possui CPU, memória e programas; interface envia comandos. Sem dependências externas novas nesta primeira entrega. Interfaces concretas da primeira entrega ficam em core.hpp e program.hpp; as interfaces futuras abaixo são contratos de projeto, não APIs já implementadas.

### Lote A — base executada nesta rodada

- CPU: ampliar instruções ARM imediatas com flags NZCV e condições, SUB/CMP/lógicas, BL e cargas/armazenamentos byte/palavra com offset imediato. step/run recebem Memory&. Atualizar PC/registradores somente após validar a instrução e os acessos. Falha preserva estado antes da instrução. Flags aritméticas usam resultados sem overflow C++ assinado.
- Carregador: ELF32 LE ARM ET_EXEC, segmentos PT_LOAD, zero de BSS, limites de alocação e validação antes de substituir programa. Aceitar somente o subconjunto explicitamente implementado; nenhuma relocação ou vinculador dinâmico. Validar soma de endereço/tamanho em inteiro largo, overlaps, arquivos truncados, entrypoint executável/alinhado. Fixtures próprias, sem arquivos comerciais.
- Sessão: estados vazio/carregado/executando/pausado/parado/falha. API síncrona de execução por orçamento; uma única thread é proprietária. Falha de carregamento preserva programa anterior. Pause/resume não reinicia CPU. Stop tem comportamento documentado e testado. Android é responsável por serializar acesso.
- Integração: executar fixture ELF própria no aplicativo, exibindo resultado de carga e registradores. Manter diagnóstico antigo como regressão. Build arm64-v8a e x86_64.
- Testes: todos os testes anteriores, condições verdadeiras/falsas, carry/overflow/borrow, branch/link, acesso válido/inválido e carregamento transacional. Runner deve distinguir compilação de execução; teste bloqueado nunca vira aprovado.

### Lote B — CPU e memória de aplicação

- Introduzir AddressSpace com páginas de 4 KiB, RAM compartilhada, permissões R/W/X e mapeamentos esparsos; separar fetch de leitura. A memória linear do lote A é temporária e não representa mapa do 3DS.
- Trocar entradas da CPU para AddressSpace e preservar testes legados com adaptador de RAM. Definir MemoryFault {address, access_kind, size, reason}; operações inválidas não escrevem parcialmente.
- Completar operandos de registrador e barrel shifter, LDM/STM, halfword/signed loads, BX/BLX e Thumb, multiplicação, LDREX/STREX, barreiras e VFPv2. Usar ARMv6K como perfil, sem presumir Thumb-2/NEON.
- Adicionar CpuState serializável para contexto de threads e testes; incluir CPSR, registradores e VFP/FPSCR. Operações exclusivas usam monitor invalidado por escrita concorrente e troca apropriada de contexto.
- Validar cada família contra vetores independentes e programas próprios. Exceções de aplicação e SVC devem produzir eventos ao kernel; não emular sucesso para instrução ausente.

### Lote C — kernel e serviços HLE

- Kernel owns handle table, threads, wait queues e relógio virtual de 64 bits. Interface executeUntil(deadline) retorna motivo de parada e próximo evento. CPU consome orçamento; threads em espera não fazem busy wait. Ordem de empate por prioridade, instante e sequência estável.
- Implementar create/exit thread, prioridade, sleep, alloc/map/protect, shared memory, close handle, eventos, mutexes, semáforos e wait com timeout. Handles tipados e inválidos retornam erro; fechar handle acorda/falha esperas conforme contrato documentado.
- IPC valida cabeçalho, comprimentos, buffers convidados e handles antes de executar efeito. Interface dispatch(service, command, request) retorna resposta ou UnsupportedCommand estruturado.
- Serviços iniciais: srv registro; APT ciclo de vida; HID estado compartilhado; GSP transferências/comandos/eventos; FS conteúdo e saves; DSP áudio; CFG idioma/região; PTM estado básico. Cobertura de cada comando registrada em docs/compatibility, separando implementado/testado/ausente.
- FS usa diretório por título; conteúdo somente leitura, saves graváveis, caminhos normalizados confinados à raiz. Confirmar escrita com mecanismo de recuperação após interrupção. Sem save states nesta versão.
- Integração usa programa próprio: criar duas threads, trocar evento, ler controle, desenhar e salvar contador. Testar timeout, corrida, erro de handle, mensagens truncadas e reinício.

### Lote D — gráficos e áudio

- Gpu owns registradores PICA e fila de comandos. Validar tamanho, alinhamento e limites de todo comando antes de ler memória convidada; opcode ausente gera relatório com posição.
- Ordem GPU: fill/transfer e telas; busca de vértices; shader interpreter; primitivas/clipping; texturas; depth/stencil; TEV/blend; recursos adicionais exigidos pelas evidências. Rasterizador de referência por software para cenas pequenas; backend OpenGL ES 3.0 acelerado.
- Backend recebe estado gráfico e recursos com versões; nenhuma ponte direta entre ponteiros convidados e recursos GL. Cache invalida em escrita, remapeamento ou destruição. Precisão PICA tratada explicitamente.
- SurfaceView/EGL: proprietário do contexto na thread de apresentação; perda/recriação da superfície mantém sessão; snapshot ou recursos versionados evitam leitura concorrente de buffer mutável.
- Áudio: comandos DSP suportados produzem amostras PCM em relógio virtual; mixing e resampling antes da saída. Fila SPSC pré-alocada; callback de saída não bloqueia nem aloca e emite silêncio em underrun. Integrar Oboe somente após fixar versão e consultar documentação/licença.
- Testes GPU com imagens de referência por recurso; áudio com sinais conhecidos, resampling e limites. Nenhum sinal sintético será apresentado como áudio do jogo.

### Lote E — Android utilizável

- Seleção de arquivo via Storage Access Framework; carregar fora da UI com limite de tamanho; persistir permissão somente quando necessário. Sessão nativa exclusiva, comandos serializados, cancelamento e join ao encerrar.
- Controles simultâneos: A/B/X/Y/L/R/Start/Select, direcional, circle pad e toque inferior 320x240. Soltar tudo em ACTION_CANCEL/perda de foco. Mapear posições pela área real da tela, excluindo barras.
- Pausa/retomada e rotação preservam estado da sessão; superfície e áudio são recursos independentes. Exibir falha e diagnóstico exportável sem conteúdo do jogo.
- Testar ciclo de vida, multitouch, arquivos inválidos e repetição start/stop. Validar em aparelho quando conectado.

## Nível 2 — requisitos específicos e validação de Persona Q

Não há evidência local dos comandos/recursos usados pelo jogo. Não inventar lista exata ou equivaler fixture a compatibilidade. Cada descoberta é uma tarefa com reprodução, resultado esperado e teste de regressão antes da correção.

### Identificação do caso

Quando conteúdo adequado estiver disponível, registrar título, região, versão/update, idioma, formato, identificação local do arquivo, versão do emulador e dispositivo. Um importador só aceita representações já suportadas. Arquivos protegidos ou formatos ausentes são reportados, sem contorno de proteções.

### Sequência de aceitação

1. Carga: entrypoint e segmentos válidos; nenhuma leitura fora de memória.
2. Inicialização/menu: alcançar menu sem instrução, SVC, IPC ou comando GPU ausente.
3. Nova partida: começar, exibir diálogos e áudio, aceitar comandos e avançar cenas.
4. Exploração: percorrer área reproduzível, testar toque/mapa e transições.
5. Combate: entrar, escolher ações, concluir e retornar à exploração.
6. Persistência: salvar pelo próprio jogo, fechar processo, abrir e carregar; confirmar estado persistente.
7. Sustentação: sessão de 30 minutos com alternância entre exploração/combate/transições, incluindo pausa Android.

Para cada cenário registrar passos, esperado/observado, captura quando possível, logs de recursos ausentes, CPU/GPU/áudio e status Pass/Fail/Blocked. Só marcar compatível para a identificação exata testada. Nunca resolver comando desconhecido com sucesso fictício. Idioma, nomes de cenas e percurso serão fixados no caso de teste quando acessíveis, sem fingir conhecimento agora.

Matriz mínima: CPU/instruções, SVC, IPC por serviço/comando, GPU por estado/formato, áudio por comando/formato, FS por operação. Estados: desconhecido, solicitado, implementado, validado em fixture, validado no jogo. Regressão automatizada usa repro mínimo próprio; conteúdo comercial permanece fora do repositório.

## Nível 3 — desempenho no Redmi 13C

### Protocolo reprodutível

- Registrar modelo exato, SoC, RAM, versão Android/driver, ABI, espaço livre, temperatura inicial, alimentação e modo de energia. Não deduzir especificações a partir apenas do nome comercial.
- Build release arm64-v8a com identificador da revisão. Perfil inicial 1x, estereoscopia off, sem filtros ou frameskip; fixar áudio/latência e todas as opções no relatório.
- Medir cenário de menu, exploração e combate. Executar aquecimento de 5 minutos, três amostras de 5 minutos por cenário e sustentação de 30 minutos. Mesma rota e ações em todas as comparações; separar cache frio/quente.
- Coletar tempo emulado/tempo real, frame time p50/p95/p99, CPU e GPU quando suportado, RSS/PSS, underruns de áudio, espera/sincronização e temperatura/estado térmico disponível. GPU indisponível é campo ausente, nunca tempo zero.
- Velocidade = segundos convidados / segundos reais; FPS é cadência original observada do jogo, não presumir 60. Sucesso: manter 100% de velocidade no percurso sustentado, sem erros funcionais ou perda de saves. Reportar distribuição e quedas, sem esconder médias ruins por frameskip.

### Ordem de otimização

1. Perfilar interpretador, serviços, renderização e cópias com marcações por subsistema.
2. Remover alocações por instrução/comando/frame e esperas evitáveis.
3. Criar IR e recompilador ARM/Thumb para AArch64 com fallback por bloco; comparar estados e memória contra interpretador para cada família. Não traduzir instrução não suportada silenciosamente.
4. Cache de blocos inclui PC, modo/estado relevante e geração de páginas; invalidar em escrita de código, remapeamento e troca de contexto pertinente. Respeitar política de memória executável da plataforma, sem páginas RWX permanentes.
5. Cache de shaders/pipelines por estado e capacidades do driver; eliminar cópias redundantes de textura; compilar com diagnóstico e limite de cache.
6. Repetir o mesmo percurso, validar correção e comparar métricas antes/depois; reverter otimização sem ganho ou com regressão.

Não usar overclock ou alteração de proteções do aparelho. Se o alvo não sustentar velocidade, registrar resultado e gargalo real; só alterar qualidade com comparação explícita, sem declarar sucesso antecipado.

## Execução, revisão e bloqueios

Quatro Luna max em rodadas: CPU; sistema/carregador/sessão; validação; Android. Sol low revisa após integração. Limite de três subagentes ativos além do coordenador. Trabalho confinado ao projeto; repositório pai contém outros projetos e não será incluído em commits amplos.

Estado e evidências em docs/EXECUTION.md. Sem aparelho conectado e sem conteúdo do jogo: validação em aparelho e compatibilidade permanecem bloqueadas, mas implementação e fixtures continuam. Não instalar ou executar binário que o Controle de Aplicativos bloqueou; usar toolchain autorizado disponível ou reportar teste pendente.

### Incremento atual — CPU e fundações do kernel

Depois de ligar a CPU ao AddressSpace, o próximo incremento amplia o Operand2 ARM para shifts imediatos e por registrador e cria duas primitivas independentes de kernel: escalonamento determinístico por relógio virtual e objetos tipados de evento/handle. `GuestMemoryManager` fornece alocação first-fit por páginas dentro de uma arena explicitamente escolhida pelo host. A arena não afirma ser o mapa real do 3DS; `svcControlMemory` só poderá usar um perfil quando houver evidência suficiente.

Essas primitivas ainda não constituem execução de jogos: faltam estado completo da CPU, exceções/SVC, despacho IPC, serviços, GPU, áudio e sistema de arquivos. A integração só será considerada pronta depois de revisão estática e build; a validação de Persona Q exige conteúdo e percurso identificados, ausentes nesta etapa.

### Incremento seguinte — kernel ligado à CPU

A sessão agora executa um programa próprio em C com duas threads, eventos e SVC, cobrindo partes dos lotes B e C. As chamadas implementadas estão em `docs/compatibility/SVC.md`. O próximo alvo natural é um `.3dsx` mínimo com libctru, que exige TLS, LDREX/STREX, VFP, `ControlMemory`, address arbiter e limites de recurso.
