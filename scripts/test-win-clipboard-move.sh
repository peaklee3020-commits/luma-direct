#!/bin/bash
# Private local drive only. The Win32 clipboard API is replaced in the fixture.
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/env.sh
: "${WINE:?Supply the path to a test Wine binary}"
base="$PWD/.tools/windows-clipboard-move"
export WINEPREFIX="$base/prefix" WINEARCH=win64 WINEDEBUG=-all
export WINEDLLOVERRIDES='winemenubuilder.exe=d;mscoree,mshtml=' MVK_CONFIG_LOG_LEVEL=0
ulimit -c 0
mkdir -p "$WINEPREFIX/drive_c" "$base/tmp"
[[ "$(cd "$WINEPREFIX/drive_c" && pwd -P)" == "$base/prefix/drive_c" ]] || exit 1
export TMPDIR="$base/tmp/"

exercise_move_witness() (
    local binary="$base/test-move-$1.exe"
    echo "Testing clipboard move with $1 headers"
    shift
    x86_64-w64-mingw32-clang++ -std=c++20 -O2 -Wall -Wextra -Werror -static -municode \
        "$@" -D_UNICODE -DUNICODE -DNOMINMAX tests/windows-clipboard-move.cpp -o "$binary"
    imports=$(llvm-readobj --coff-imports "$binary")
    for name in Clipboard SHFileOperation DeleteFile RemoveDirectory SetFileInformationByHandle; do
        [[ "$imports" != *"$name"* ]] || { echo "Unexpected test import $name" >&2; exit 1; }
    done
    run=$(mktemp -d "$WINEPREFIX/drive_c/luma-move-fixture-XXXXXXXX")
    trap '[[ "$run" == "$WINEPREFIX/drive_c/luma-move-fixture-"???????? ]] && rm -rf -- "$run"' EXIT
    cd "$run"
    "$WINE" "$binary" "C:\\${run##*/}"
)

exercise_move_witness default
exercise_move_witness win10 -D_WIN32_WINNT=0x0A00
