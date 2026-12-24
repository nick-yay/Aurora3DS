# IPC, srv: e APT

A camada atual implementa a forma da mensagem IPC e a descoberta inicial de
serviços. O buffer é lido em TLS + 0x80, com limite de 96 palavras (o restante
do bloco TLS). O cabeçalho separa ID, palavras normais e quantidade total de
palavras traduzidas; campos reservados, mensagens truncadas e mensagens acima
do limite são recusadas antes de qualquer resposta.

## Cobertura atual

| Operação | Estado | Limite |
|---|---|---|
| SVC 0x2D ConnectToPort | Implementado, pendente validação | Só a porta `srv:`; handle retorna em r1 conforme wrapper libctru |
| SVC 0x32 SendSyncRequest | Implementado, pendente validação | Sessões locais de `srv:`/APT; traduções genéricas de handles e buffers não são implementadas |
| srv:RegisterClient (0x00010002) | Implementado, pendente validação | Confere o descritor de PID e ignora seu placeholder; PID não é modelado |
| srv:GetServiceHandle (0x00050100) | Implementado, pendente validação | Só retorna sessões para `APT:U` e `APT:A`; outros nomes retornam erro SRV de acesso negado; resposta válida usa descritor move-handle `0x10`; não modela política de acesso ou espera por porta |
| APT:GetLockHandle (0x00010040) | Implementado, pendente validação | Retorna handles separados para o mutex compartilhado pelo processo, usado para serializar pedidos; campos de estado APT retornam zero |
| APT:Initialize (0x00020080) | Implementado, pendente validação | Retorna eventos de sinal e retomada; a retomada inicial fica sinalizada e publica um `WAKEUP` inicial |
| APT:Enable (0x00030040), APT:Finalize (0x00040040) | Implementados, pendentes validação | Só reconhecem a forma e confirmam sucesso |
| APT:GlanceParameter (0x000E0080) | Implementado, pendente validação | Expõe o `WAKEUP` sintético sem consumi-lo; resposta segue os descritores de cópia de handle e buffer estático |
| APT:ReceiveParameter (0x000D0080), APT:NotifyToWait (0x00430040) | Implementados, pendentes validação | `ReceiveParameter` consome uma única resposta inicial sintética `WAKEUP`, sem parâmetro; não implementa fila de applets |
| APT:AppletUtility (0x004B00C2) | Implementado, pendente validação | Só SleepIfShellClosed (4) e UnlockTransition (7); escreve byte zero no buffer estático de saída e retorna resultado do applet no word 2 |
| APT:PrepareToCloseApplication (0x00220040), APT:CloseApplication (0x00270044) | Implementados, pendentes validação | Só fechamento sem parâmetros/handles |
| Demais comandos APT:U / APT:A | Não suportados | Chamadas fora do subconjunto param explicitamente como sem suporte |

Mensagens não reconhecidas ou traduções fora do subconjunto param a sessão com
`unsupported_supervisor_call`. Serviços APT indisponíveis retornam o erro SRV de
acesso negado para permitir a seleção de `APT:A`/`APT:U` feita pelo libctru.

A cobertura APT de startup deve usar um fixture próprio que inicialize srv/APT
e encerre sem HID/FS. O `ReceiveParameter` cobre somente a retomada inicial
necessária à sequência de `aptInit`; troca real de parâmetros, notificações,
HOME/sleep e transições entre applets continuam fora do escopo. Esta etapa não
valida compatibilidade com jogos.
