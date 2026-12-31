#!/bin/bash
# Synthetic Windows host and a fresh Chrome viewer. Owns loopback port 49329
# until both sessions finish, so run separately from the macOS browser test.
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/env.sh
ulimit -c 0
binary="$PWD/target/browser-win.exe"
if [[ "${1:-}" != --run ]]; then
    scripts/prepare-h264.sh
    cargo build --locked --release --target x86_64-pc-windows-gnullvm
    x86_64-w64-mingw32-clang++ -I"$OPENH264/codec/api" -std=c++20 -Wall -Wextra -Werror -O2 \
        -ffunction-sections -Wl,--gc-sections -D_WIN32_WINNT=0x0A00 -static -s \
        tests/browser-win.cpp native/windows/{gpu,soft}.cpp "$OPENH264/libopenh264.a" \
        target/x86_64-pc-windows-gnullvm/release/libluma_direct.a -ld3d11 -ldxgi -ldxguid -lmfplat -lmfuuid -lmf \
        -lwinmm -lole32 -loleaut32 -luuid -lgdi32 -lws2_32 -luserenv -lbcrypt -lntdll \
        -ladvapi32 -lcrypt32 -liphlpapi -lsecur32 -lkernel32 -lshell32 -o "$binary"
fi
# Unused desktop capture routines in the shared frame-buffer utility must
# have been stripped by the linker, and no OS input module is linked.
imports=$(llvm-readobj --coff-imports "$binary")
[[ "$imports" != *SendInput* && "$imports" != *BitBlt* && "$imports" != *D3D11CreateDevice* ]] || {
    echo 'Unexpected desktop input or capture import' >&2
    exit 1
}
[[ "${1:-}" != --build ]] || exit 0
: "${WINE:?Supply the path to a test Wine binary}"
export WINEPREFIX="$PWD/.tools/browser-win-prefix" WINEARCH=win64 WINEDEBUG=-all
export WINEDLLOVERRIDES='winemenubuilder.exe=d;mscoree,mshtml=' MVK_CONFIG_LOG_LEVEL=0
node tests/browser.mjs "$WINE" "$binary"
