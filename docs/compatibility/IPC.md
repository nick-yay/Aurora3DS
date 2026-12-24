# IPC, srv: e APT

A camada atual implementa a forma da mensagem IPC e a descoberta inicial de
serviços. O buffer é lido em TLS + 0x80, com limite de 96 palavras (o restante
do bloco TLS). O cabeçalho separa ID, palavras normais e quantidade total de
palavras traduzidas; campos reservados, mensagens truncadas e mensagens acima
do limite são recusadas antes de qualquer resposta.

## Cobertura atual

| Operação | Estado | Limite |
|---|---|---|
| SVC 0x2D ConnectToPort | Implementado, pendente validação | Só a porta `srv:` |
| SVC 0x32 SendSyncRequest | Implementado, pendente validação | Somente sessão local de `srv:`; nenhuma transferência de handles ou buffers genérica |
| srv:RegisterClient (0x00010002) | Implementado, pendente validação | Confere o descritor de PID e ignora seu placeholder; PID não é modelado |
| srv:GetServiceHandle (0x00050100) | Implementado, pendente validação | Só retorna sessões para `APT:U` e `APT:A`; resposta usa descritor move-handle `0x10`; não modela política de acesso ou espera por porta |
| APT:U / APT:A | Descoberta apenas | Comandos APT param explicitamente como sem suporte; nenhum sucesso fictício |

Mensagens não reconhecidas ou traduções fora do subconjunto param a sessão com
`unsupported_supervisor_call`. Serviços e comandos ausentes não retornam sucesso.

A validação futura deve usar um fixture próprio que inicialize srv, obtenha a
sessão APT, confira cada resposta e confirme que uma chamada APT ainda ausente
é reportada como não suportada. Esta etapa ainda não valida libctru nem jogo.
