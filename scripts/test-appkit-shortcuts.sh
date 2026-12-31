#!/bin/bash
# Windowless AppKit check. Run only the maintained production input emitter,
# with its system posting boundary replaced before compilation.
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/env.sh
ulimit -c 0
dir="${CARGO_TARGET_DIR:-$PWD/target}/mac-appkit-shortcuts"
export HOME="$dir/home" CFFIXED_USER_HOME="$dir/home" TMPDIR="$dir/tmp"
mkdir -p "$HOME" "$TMPDIR"
awk '
    /^CGEventFlags keyFlags\(/ {active=1; start++}
    /^std::atomic<uint64_t> inputSourceGeneration/ {active=0; stop++}
    active {print}
    active && /CGEventPost\(/ {posting++}
    END {if(start != 1 || stop != 1 || posting != 1) exit 1}
' native/mac/desktop.mm > "$dir/input-emitter.inc"
mode="${1:-menu}"
case "$mode" in
    menu) output="$dir/menu"; flags=(-framework AppKit -framework CoreGraphics) ;;
    --bridge) output="$dir/wire.o"; flags=(-DLUMA_TEST_APPKIT_BRIDGE -c) ;;
    *) echo 'Usage: test-appkit-shortcuts.sh [--bridge]' >&2; exit 1 ;;
esac
/usr/bin/clang++ -std=c++20 -O2 -fobjc-arc -Wall -Wextra -Werror -I"$dir" \
    tests/mac-appkit-shortcuts.mm "${flags[@]}" -o "$output"
/usr/bin/nm -u "$output" >"$dir/imports"
for expected in CGEventSourceCreate CGEventCreateKeyboardEvent CGEventSetFlags; do
    grep -q "_$expected$" "$dir/imports"
done
if grep -E '_CGEventPost|_CGPost|_CGWarp|_AXIsProcess|_TISSelect|_CG(Request|Preflight)|_ld_' "$dir/imports"; then
    echo 'Refusing to run with system input, authorization or session APIs' >&2
    exit 1
fi
if [[ "$mode" == menu ]]; then "$output"; fi
