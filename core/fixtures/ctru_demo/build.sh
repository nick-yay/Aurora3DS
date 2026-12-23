#!/bin/sh
# Runs inside the official devkitpro/devkitarm image. Usage: build.sh OUTPUT_DIR
set -eu
source_dir=$(dirname "$0")
mkdir -p "$1"
"$DEVKITARM/bin/arm-none-eabi-gcc" -std=gnu11 -O2 -Wall -Werror \
    -march=armv6k -mtune=mpcore -mfloat-abi=hard -mtp=soft -D__3DS__ \
    -I"$DEVKITPRO/libctru/include" "$source_dir/main.c" \
    -specs=3dsx.specs -L"$DEVKITPRO/libctru/lib" -lctru -lm \
    -Wl,-Map,"$1/ctru_demo.map" -o "$1/ctru_demo.elf"
"$DEVKITPRO/tools/bin/3dsxtool" "$1/ctru_demo.elf" "$1/ctru_demo.3dsx"
"$DEVKITARM/bin/arm-none-eabi-objdump" -d "$1/ctru_demo.elf" > "$1/ctru_demo.asm"
sha256sum "$1/ctru_demo.3dsx"
