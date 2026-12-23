# Persona Q — matriz de compatibilidade

Status global: **não testado**. Nenhum arquivo do jogo disponível. Nenhum cenário comercial aprovado.

## Identificação obrigatória antes do teste

Título: Persona Q: Shadow of the Labyrinth
Região / versão / atualização / idioma: pendentes
Identificação local do conteúdo / representação suportada: pendentes
Revisão do emulador / APK / dispositivo / Android / driver: pendentes

## Cenários

| ID | Cenário | Evidência necessária | Estado |
|---|---|---|---|
| PQ-01 | Carregar conteúdo | segmentos/entrypoint válidos, sem falha de acesso | Bloqueado: conteúdo |
| PQ-02 | Menu | imagem, controles, nenhum recurso solicitado ausente | Bloqueado: conteúdo e subsistemas |
| PQ-03 | Nova partida/diálogo | avanço de cenas, texto e áudio | Bloqueado |
| PQ-04 | Exploração/mapa | rota reproduzível, entrada e transição corretas | Bloqueado |
| PQ-05 | Combate | escolher ações, concluir e retornar | Bloqueado |
| PQ-06 | Salvar/reabrir | persistência depois de encerrar processo | Bloqueado |
| PQ-07 | 30 minutos | correção e métricas no Redmi 13C | Bloqueado: aparelho e compatibilidade |

## Registro de recurso ausente

Para cada ocorrência: cenário e passos; instrução/SVC/serviço/comando/estado GPU; endereço convidado e último erro; esperado/observado; reprodução própria mínima; teste adicionado; revisão da correção; resultado no jogo.

Estados permitidos por recurso: desconhecido; solicitado; implementado; validado em fixture; validado no jogo. Não promover de fixture para jogo sem execução real.

## Modelo de medição

Copiar uma linha por amostra, usando ponto decimal no CSV:

```csv
revision,apk_sha256,device,soc,ram_mb,android,driver,scenario,cache_state,resolution,stereo,warmup_s,duration_s,guest_s,wall_s,speed_ratio,frame_p50_ms,frame_p95_ms,frame_p99_ms,pss_peak_mb,audio_underruns,thermal_start,thermal_end,result
```

Sem dados coletados. Campos indisponíveis ficam vazios, não recebem zero. O protocolo completo está em ../PERSONA_Q_IMPLEMENTATION.md.
