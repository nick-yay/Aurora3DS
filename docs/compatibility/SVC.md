# Matriz de SVC

Números, registradores e códigos de erro conferidos no 3dbrew e no libctru. "Validado" quer dizer testado com programas próprios (testes do kernel ou `threads_demo.c`), não em jogo nem comparado com um 3DS real.

| Nº | Chamada | Estado | Limitações |
|---|---|---|---|
| 0x03 | ExitProcess | Validado | |
| 0x08 | CreateThread | Validado | Núcleos -2, -1 e 0; um só núcleo emulado; entrada Thumb não suportada |
| 0x09 | ExitThread | Validado | A saída da última thread encerra o processo |
| 0x0A | SleepThread | Validado | 0 cede a vez; negativo não suportado |
| 0x17 | CreateEvent | Validado | Oneshot e sticky; pulse não suportado |
| 0x18 | SignalEvent | Validado | |
| 0x19 | ClearEvent | Validado | |
| 0x23 | CloseHandle | Validado | Pseudo-handles não suportados |
| 0x24 | WaitSynchronization1 | Validado | Threads e eventos; timeout negativo só -1 (infinito) |
| 0x28 | GetSystemTick | Validado | Uma instrução = um tick (aproximação) |
| 0x3C | Break | Validado | Para a sessão com `guest_break` |
| 0x3D | OutputDebugString | Validado | Guarda até 4096 bytes por execução |

Qualquer outro número, ou variante não suportada, para a sessão com `unsupported_supervisor_call` e informa número e endereço. Nenhuma chamada ausente devolve sucesso.

Os limites de 32 threads e 256 handles param a sessão com `kernel_failure`, porque os códigos de erro reais não foram confirmados.
