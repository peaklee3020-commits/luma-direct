#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/env.sh
cargo build --release --locked
/usr/bin/clang++ -Wall -Wextra -std=c++20 -O2 tests/presence.cpp target/release/libluma_direct.a \
    -framework Foundation -framework Security -framework SystemConfiguration -o target/presence
target/presence "$((51000+RANDOM%6000))"
if [[ -n "${WINE:-}" ]]; then
    [[ "$WINEPREFIX" == "$PWD/.tools/"* ]] || { echo "Use a private test prefix";exit 1; }
    cargo build --release --locked --target x86_64-pc-windows-gnullvm
    x86_64-w64-mingw32-clang++ -std=c++20 -O2 -static -s tests/presence.cpp \
        target/x86_64-pc-windows-gnullvm/release/libluma_direct.a -lws2_32 -luserenv -lbcrypt -lntdll \
        -ladvapi32 -lcrypt32 -liphlpapi -lsecur32 -lkernel32 -lshell32 -lole32 -o target/presence.exe
    "$WINE" target/presence.exe "$((51000+RANDOM%6000))"
fi
