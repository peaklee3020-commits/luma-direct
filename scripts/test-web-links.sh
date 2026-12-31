#!/bin/bash
# Link credentials use only synthetic storage. Test builds have no direct
# Keychain calls or registry writes. Windows DPAPI runs in a disposable prefix.
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/env.sh
cargo test --locked --lib -- browser::links
cargo build --locked --release
/usr/bin/clang++ -std=c++20 -Wall -Wextra -Werror -fobjc-arc -x objective-c++ tests/web-vault.cpp \
    -x none target/release/libluma_direct.a -framework Foundation -framework Security \
    -framework SystemConfiguration -o target/web-vault
imports=$(/usr/bin/nm -u target/web-vault)
[[ "$imports" != *_SecItem* ]] || { echo 'Unexpected Keychain import';exit 1; }
target/web-vault
[[ -n "${WINE:-}" ]] || exit 0
[[ "${WINEPREFIX:-}" == "$PWD/.tools/"* ]] || { echo 'Use a private Wine prefix';exit 1; }
cargo build --locked --release --target x86_64-pc-windows-gnullvm
x86_64-w64-mingw32-clang++ -std=c++20 -Wall -Wextra -Werror -static -s tests/web-vault.cpp \
    target/x86_64-pc-windows-gnullvm/release/libluma_direct.a -lws2_32 -luserenv -lbcrypt -lntdll \
    -ladvapi32 -lcrypt32 -liphlpapi -lsecur32 -lkernel32 -lshell32 -lole32 -luuid -o target/web-vault.exe
imports=$(llvm-readobj --coff-imports target/web-vault.exe)
[[ "$imports" != *RegSetKeyValueW* && "$imports" != *RegDeleteKeyValueW* ]] || {
    echo 'Unexpected registry write import';exit 1;
}
"$WINE" target/web-vault.exe
