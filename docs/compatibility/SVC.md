# Matriz de SVC

Números, registradores e códigos de erro conferidos no 3dbrew e no libctru. "Validado" quer dizer testado com programas próprios (testes do kernel, `threads_demo.c` ou `ctru_demo`), não em jogo nem comparado com um 3DS real.

| Nº | Chamada | Estado | Limitações |
|---|---|---|---|
| 0x01 | ControlMemory | Validado | Só ALLOC, ALLOC linear e FREE; FREE exige a região inteira de uma alocação; até 64 regiões |
| 0x02 | QueryMemory | Implementado | Retorna região livre, privada ou mapeada pelo HID via registradores; flags de página são zero |
| 0x03 | ExitProcess | Validado | |
| 0x08 | CreateThread | Validado | Núcleos -2, -1 e 0; um só núcleo emulado; entrada Thumb não suportada |
| 0x09 | ExitThread | Validado | A saída da última thread encerra o processo |
| 0x0A | SleepThread | Validado | 0 cede a vez; negativo não suportado |
| 0x0B | GetThreadPriority | Validado | Thread já encerrada não suportada |
| 0x17 | CreateEvent | Validado | Oneshot e sticky; pulse não suportado |
| 0x18 | SignalEvent | Validado | |
| 0x19 | ClearEvent | Validado | |
| 0x1F | MapMemoryBlock | Implementado | Bloco HID de uma página, em modo leitura |
| 0x20 | UnmapMemoryBlock | Implementado | Remove o mapa HID no endereço informado |
| 0x21 | CreateAddressArbiter | Validado | |
| 0x22 | ArbitrateAddress | Validado | Tipos 0, 1 e 3; os que decrementam (2 e 4) não são suportados porque as fontes divergem |
| 0x23 | CloseHandle | Validado | Pseudo-handles não suportados |
| 0x24 | WaitSynchronization1 | Validado | Threads e eventos; timeout negativo só -1 (infinito) |
| 0x28 | GetSystemTick | Validado | Uma instrução = um tick (aproximação) |
| 0x2D | ConnectToPort | Implementado, pendente validação | Só abre `srv:` |
| 0x32 | SendSyncRequest | Implementado | Envelope IPC e comandos documentados de `srv:`, APT e HID. Consulte [IPC.md](IPC.md) |
| 0x38 | GetResourceLimit | Validado | Só o processo atual |
| 0x39 | GetResourceLimitLimitValues | Validado | Só COMMIT. Dos 64 MiB do emulador, 32 KiB ficam reservados aos mapas HID |
| 0x3A | GetResourceLimitCurrentValues | Validado | Só COMMIT, igual à memória mapeada |
| 0x3C | Break | Validado | Para a sessão com `guest_break` |
| 0x3D | OutputDebugString | Validado | Guarda até 4096 bytes por execução |

Qualquer outro número, ou variante não suportada, para a sessão com `unsupported_supervisor_call` e informa número e endereço. Nenhuma chamada ausente devolve sucesso.

Os limites de 32 threads, 256 handles e 64 regiões de heap param a sessão com `kernel_failure`, porque os códigos de erro reais não foram confirmados.
