#!/bin/bash
# In-memory VideoToolbox regression. Never open a desktop or a network session.
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/env.sh
ulimit -c 0
scratch="$(mktemp -d "${TMPDIR:-/tmp}/luma-mac-references.XXXXXXXX")"
trap 'rm -rf -- "$scratch"' EXIT
export TMPDIR="$scratch" CLANG_MODULE_CACHE_PATH="$scratch/modules"
/usr/bin/clang++ -std=c++20 -fobjc-arc -O2 -Wall -Wextra -Werror tests/mac-references.mm \
    -framework Foundation -framework VideoToolbox -framework CoreMedia -framework CoreVideo \
    -o "$scratch/mac-references"
"$scratch/mac-references"
