#!/bin/sh
# tests/run.sh <dossier ffmpeg compilé>  (nécessite docker et qemu-arm)
set -e
cd "$(dirname "$0")/.."
docker run --rm -v "$PWD":/src -v "$1":/ff -w /src devkitpro/devkitarm sh -c '
  F="-O2 -march=armv6k -mtune=mpcore -mfloat-abi=hard -mtp=soft"
  mkdir -p build
  $DEVKITARM/bin/arm-none-eabi-gcc $F -DHEAP_MB=20 -c tests/syscalls.c -o build/syscalls.o
  $DEVKITARM/bin/arm-none-eabi-g++ $F -std=gnu++17 -I/ff/include tests/decode.cpp build/syscalls.o -o build/decode.elf \
    --specs=rdimon.specs -Wl,--allow-multiple-definition -L/ff/lib -lavformat -lavcodec -lavutil -lm' 2>&1 | grep -v GNU-stack
qemu-arm -cpu arm11mpcore build/decode.elf
