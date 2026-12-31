#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/env.sh
mkdir -p target
/usr/bin/clang++ -std=c++20 -O2 -Wall -Wextra -Werror tests/binding.cpp -o target/test-binding
target/test-binding
/usr/bin/clang++ -std=c++20 -O2 -Wall -Wextra -Werror tests/dashboard.cpp -o target/test-dashboard
target/test-dashboard
/usr/bin/clang++ -std=c++20 -O2 -Wall -Wextra -Werror tests/heartbeat.cpp -o target/test-heartbeat
target/test-heartbeat
if [[ -n "$(command -v x86_64-w64-mingw32-clang++)" ]]; then
    x86_64-w64-mingw32-clang++ -std=c++20 -O2 -Wall -Wextra -Werror -static -s tests/binding.cpp -o target/test-binding.exe
    x86_64-w64-mingw32-clang++ -std=c++20 -O2 -Wall -Wextra -Werror -static -s tests/dashboard.cpp -o target/test-dashboard.exe
    x86_64-w64-mingw32-clang++ -std=c++20 -O2 -Wall -Wextra -Werror -static -s tests/heartbeat.cpp -o target/test-heartbeat.exe
    if [[ -n "${WINE:-}" ]]; then
        [[ "$WINEPREFIX" == "$PWD/.tools/"* ]] || { echo 'Use a private Wine prefix inside .tools'; exit 1; }
        "$WINE" target/test-binding.exe
        "$WINE" target/test-dashboard.exe
        "$WINE" target/test-heartbeat.exe
    fi
fi
