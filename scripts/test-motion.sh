#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/env.sh
mkdir -p target
/usr/bin/clang++ -std=c++20 -O3 -Wall -Wextra tests/motion.cpp -o target/motion
target/motion
/usr/bin/clang++ -std=c++20 -O2 -Wall -Wextra tests/viewport.cpp -o target/viewport
target/viewport
if [[ -n "${WINE:-}" ]];then
    : "${WINEPREFIX:?Provide a separate Wine test prefix}"
    [[ "$WINEPREFIX" == "$PWD/.tools/"* ]] || { echo "Use a test prefix under .tools" >&2; exit 1; }
    export WINEDLLOVERRIDES="winemenubuilder.exe=d;mscoree,mshtml=" WINEDEBUG=-all
    x86_64-w64-mingw32-clang++ -std=c++20 -O3 -static -Wall -Wextra tests/motion.cpp -o target/motion.exe
    "$WINE" target/motion.exe
    x86_64-w64-mingw32-clang++ -std=c++20 -O2 -Wall -Wextra -static tests/viewport.cpp -o target/viewport.exe
    "$WINE" target/viewport.exe
fi
