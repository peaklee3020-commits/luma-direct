#!/bin/bash
# Hidden viewer/EDIT fixtures. No desktop, input or clipboard worker is linked.
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/env.sh
: "${WINE:?Supply the path to a test Wine binary}"
export WINEPREFIX="$PWD/.tools/viewer-input-prefix" WINEARCH=win64 WINEDEBUG=-all
export WINEDLLOVERRIDES='winemenubuilder.exe=d;mscoree,mshtml=' MVK_CONFIG_LOG_LEVEL=0
ulimit -c 0
if [[ "${1:-}" != --prebuilt ]]; then
    cargo build --locked --release --target x86_64-pc-windows-gnullvm
fi
binary="$PWD/target/windows-viewer-input.exe"
x86_64-w64-mingw32-clang++ -std=c++20 -O1 -Wall -Wextra -Werror -static -s -DLUMA_VAULT_TEST \
    -D_WIN32_WINNT=0x0A00 -ffunction-sections -Wl,--gc-sections \
    tests/windows-viewer-input.cpp target/x86_64-pc-windows-gnullvm/release/libluma_direct.a \
    -lws2_32 -luserenv -lbcrypt -lntdll -ladvapi32 -lcrypt32 -liphlpapi -lsecur32 -lkernel32 -lshell32 \
    -lole32 -luuid -lgdi32 -lcomctl32 -limm32 -o "$binary"
imports=$(llvm-readobj --coff-imports "$binary")
for name in SendInput SetWindowsHookEx OpenClipboard SetClipboardData ImmDisableIME ImmSetOpenStatus; do
    [[ "$imports" != *"$name"* ]] || { echo "Unexpected test import $name" >&2; exit 1; }
done
"$WINE" "$binary"
