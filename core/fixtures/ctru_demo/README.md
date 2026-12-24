# ctru_demo.3dsx

Programa próprio (`main.c`) ligado à libctru sem modificações. Só `__appInit` e `__appExit`, que são símbolos fracos, foram trocados, porque iniciam serviços por IPC.

O binário foi gerado por `.github/workflows/fixtures.yml` com a imagem oficial `devkitpro/devkitarm` e é embutido nos testes e no app pelo CMake.

- Tamanho: 65588 bytes
- SHA-256: `ae13b44f2112a45556c61391139536bcb5de6709dc32ca43ca0893d7eb0fb26f`
- Pacotes: devkitARM r68-1, gcc 16.1.0-1, newlib 4.6.0.20260123-5, devkitarm-crtls 1.2.6-1, libctru 2.7.0-1, 3dstools 1.3.1-3

Para atualizar, mude `main.c`, baixe o artefato `ctru-demo` do workflow, substitua o `.3dsx` e corrija os dados acima.

## Licenças do código ligado

| Componente | Licença | Fonte |
|---|---|---|
| libctru | zlib | https://github.com/devkitPro/libctru |
| newlib | BSD e outras permissivas | https://sourceware.org/newlib/ |
| devkitarm-crtls (`3dsx_crt0`) | MPL 2.0 | https://github.com/devkitPro/devkitarm-crtls |
| libgcc | GPL 3 com a GCC Runtime Library Exception | https://gcc.gnu.org/ |
