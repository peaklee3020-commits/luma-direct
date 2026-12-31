#!/bin/bash
# Synthetic monitor topology and lock state, real capture loop and codecs.
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/env.sh
: "${WINE:?Use Wine with a private test prefix}"
[[ "${WINEPREFIX:-}" == "$PWD/.tools/"* ]] || { echo "Expected a private prefix"; exit 1; }
ulimit -c 0
scripts/prepare-h264.sh
cargo build --locked --release --target x86_64-pc-windows-gnullvm
x86_64-w64-mingw32-clang++ -I"$OPENH264/codec/api" -std=c++20 -Wall -Wextra -Werror -O2 \
    -D_WIN32_WINNT=0x0A00 -static -s -ffunction-sections -fdata-sections -Wl,--gc-sections \
    tests/windows-display-recovery.cpp native/windows/{gpu,codec,soft}.cpp "$OPENH264/libopenh264.a" \
    target/x86_64-pc-windows-gnullvm/release/libluma_direct.a -ld3d11 -ldxgi -ldxguid -lmfplat -lmfuuid \
    -lmf -lwmcodecdspuuid -lwinmm -lole32 -loleaut32 -luuid -lgdi32 -lws2_32 -luserenv -lbcrypt -lntdll \
    -ladvapi32 -lcrypt32 -liphlpapi -lsecur32 -lkernel32 -lshell32 -o target/win-display-recovery.exe
imports=$(llvm-readobj --coff-imports target/win-display-recovery.exe)
for name in SendInput SetThreadExecutionState OpenInputDesktop SetThreadDesktop BitBlt GetPixel \
        EnumDisplayDevices ChangeDisplaySettings; do
    [[ "$imports" != *"Symbol: $name"* ]] || { echo "Unexpected test import $name" >&2; exit 1; }
done
"$WINE" target/win-display-recovery.exe
