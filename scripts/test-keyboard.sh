#!/bin/bash
# Synthetic keyboard routing only. No system-wide keyboard hooks or input.
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/env.sh
mkdir -p target
/usr/bin/clang++ -std=c++20 -O2 -Wall -Wextra tests/keyboard.cpp -o target/keyboard-keys
target/keyboard-keys
/usr/bin/clang++ -std=c++20 -O2 -Wall -Wextra -Werror -fobjc-arc tests/keyboard-mac.mm \
    -framework Carbon -framework Foundation -o target/keyboard-mac
target/keyboard-mac
if [[ -n "${WINE:-}" ]];then
    : "${WINEPREFIX:?Provide a separate Wine test prefix}"
    [[ "$WINEPREFIX" == "$PWD/.tools/"* ]] || { echo "Use a test prefix under .tools" >&2; exit 1; }
    x86_64-w64-mingw32-clang++ -std=c++20 -O2 -Wall -Wextra -static -s tests/keyboard.cpp -o target/keyboard-keys.exe
    "$WINE" target/keyboard-keys.exe
fi
