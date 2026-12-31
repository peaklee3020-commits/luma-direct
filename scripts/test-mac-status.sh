#!/bin/bash
# The test binary must not contain any system status bar registration path.
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/env.sh
mkdir -p target
work=$(mktemp -d "$PWD/target/.mac-status.XXXXXXXX")
trap 'rm -rf "$work"' EXIT
mkdir -p "$work/home" "$work/temp"
export HOME="$work/home" CFFIXED_USER_HOME="$work/home" TMPDIR="$work/temp" LUMA_TEST_OFFLINE=1
flags=(-std=c++20 -fobjc-arc -Wall -Wextra -Werror)
for arch in arm64 x86_64; do
    echo '#include "native/mac/status-item.hpp"' | /usr/bin/clang++ "${flags[@]}" -arch "$arch" \
        -I. -x objective-c++ -fsyntax-only -
done
/usr/bin/clang++ "${flags[@]}" -O1 tests/mac-status.mm -framework AppKit -o "$work/test"
imports=$(/usr/bin/nm -u "$work/test")
if [[ "$imports" == *_NSStatusBar* || "$imports" == *_SecItem* || "$imports" == *_CGEventPost* ]]; then
    echo "Unexpected system menu, keychain or input dependency in the offscreen test." >&2
    exit 1
fi
"$work/test"
