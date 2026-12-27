#!/bin/sh
# PocketBrut in the browser, without Emscripten: ZIG=path/to/zig web/emu/build_zig.sh -> build/emu/x0x.wasm
set -e
cd "$(dirname "$0")/../.."
"${ZIG:-zig}" cc -target wasm32-wasi -mexec-model=reactor -O2 -s -ffp-contract=off -std=gnu99 -w -DX0X_HOST -DX0X_WEB '-DX0X_VERSION="0.9.22"' \
  -Ifirmware/src -Ifirmware/src/dsp -Ibuild/gen -Wl,-z,stack-size=1048576 -Wl,--export-dynamic -o build/emu/x0x.wasm web/emu/x0x_web.c \
  firmware/src/dsp/*.c firmware/src/seq/*.c firmware/src/app/engine.c
