#!/bin/bash
# All default test paths here are synthetic. The optional, explicitly requested
# monitor test in tests/mac-display.mm is never passed arguments by this script.
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/env.sh
ulimit -c 0
mkdir -p target/displays
flags=(-std=c++20 -O1 -Wall -Wextra -Werror -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=all)
for test in display-profile windows-displays windows-virtual-display windows-driver; do
    /usr/bin/clang++ "${flags[@]}" "tests/$test.cpp" -o "target/displays/$test"
    "target/displays/$test"
done
/usr/bin/clang++ "${flags[@]}" -fobjc-arc -mmacosx-version-min=13.0 tests/mac-display.mm \
    -framework AppKit -framework CoreGraphics -o target/displays/mac-display
target/displays/mac-display
# Compile only. Running this binary requires an explicit opt-in on an idle Mac.
# No production display settings should change in the unattended test suite.
/usr/bin/clang++ "${flags[@]}" -fobjc-arc -mmacosx-version-min=13.0 tests/mac-primary-mode.mm \
    -framework AppKit -framework CoreGraphics -o target/displays/mac-primary-mode

if [[ -n "${WINE:-}" ]]; then
    [[ "${WINEPREFIX:-}" == "$PWD/.tools/"* ]] || { echo 'Use an isolated Wine test prefix'; exit 1; }
    x86_64-w64-mingw32-clang++ -std=c++20 -O2 -Wall -Wextra -Werror -static -s \
        -ffunction-sections -Wl,--gc-sections -D_WIN32_WINNT=0x0A00 tests/windows-ccd.cpp \
        -o target/displays/windows-ccd.exe
    imports=$(llvm-readobj --coff-imports target/displays/windows-ccd.exe)
    if grep -Eq 'Symbol: .*([dD]isplay|[mM]onitor)' <<<"$imports"; then
        echo 'Unexpected OS display API in the Windows CCD fixture' >&2
        exit 1
    fi
    "$WINE" target/displays/windows-ccd.exe
fi
