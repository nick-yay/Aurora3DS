# ctru_demo.3dsx

Programa próprio (`main.c`) ligado à libctru sem modificações. Os símbolos fracos `__appInit` e `__appExit` inicializam e encerram `srv:`, APT e HID. O programa chama `hidScanInput` e confere o estado neutro de botões, toque e circle pad. O fixture dispensa IRRST e FS.

O binário foi gerado por `.github/workflows/fixtures.yml` com a imagem oficial `devkitpro/devkitarm` e é embutido nos testes e no app pelo CMake.

- Tamanho: 75440 bytes
- SHA-256: `ac4a40e52f4e6ffa2e805d3f4435edca1cdcf655ea12e392c5c2246c34140e79`
- Pacotes: devkitARM r68-1, gcc 16.1.0-1, newlib 4.6.0.20260123-5, devkitarm-crtls 1.2.6-1, libctru 2.7.0-1, 3dstools 1.3.1-3

Para atualizar, mude `main.c`, baixe o artefato `ctru-demo` do workflow, substitua o `.3dsx` e corrija os dados acima.

## Licenças do código ligado

| Componente | Licença | Fonte |
|---|---|---|
| libctru | zlib | https://github.com/devkitPro/libctru |
| newlib | BSD e outras permissivas | https://sourceware.org/newlib/ |
| devkitarm-crtls (`3dsx_crt0`) | MPL 2.0 | https://github.com/devkitPro/devkitarm-crtls |
| libgcc | GPL 3 com a GCC Runtime Library Exception | https://gcc.gnu.org/ |
