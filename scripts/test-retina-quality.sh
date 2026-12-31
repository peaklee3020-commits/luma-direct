#!/bin/bash
# Synthetic CoreText and grayscale vector art only. No AppKit or screen capture.
set -euo pipefail
cd "$(dirname "$0")/.."
ulimit -c 0
dir="$PWD/target/retina-quality"
export HOME="$dir/home" CFFIXED_USER_HOME="$dir/home" TMPDIR="$dir/tmp"
mkdir -p "$HOME" "$TMPDIR"
/usr/bin/clang++ -std=c++20 -fobjc-arc -O2 -Wall -Wextra -Werror tests/mac-retina-quality.mm \
    -framework Foundation -framework CoreText -framework CoreGraphics -framework Accelerate \
    -o "$dir/retina-quality"
"$dir/retina-quality"
