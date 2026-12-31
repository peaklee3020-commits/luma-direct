#!/bin/bash
# Synthetic BGRA/NV12 desktop through VideoToolbox and the Windows colour conversion.
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/env.sh
ulimit -c 0
scratch="$(mktemp -d "${TMPDIR:-/tmp}/luma-mac-transfer.XXXXXXXX")"
trap 'rm -rf -- "$scratch"' EXIT
export TMPDIR="$scratch" CLANG_MODULE_CACHE_PATH="$scratch/modules"
/usr/bin/clang++ -std=c++20 -fobjc-arc -O2 -Wall -Wextra -Werror tests/mac-transfer.mm native/mac/codec.mm \
    -framework Foundation -framework CoreGraphics -framework VideoToolbox -framework CoreMedia \
    -framework CoreVideo -o "$scratch/mac-transfer"
"$scratch/mac-transfer"
