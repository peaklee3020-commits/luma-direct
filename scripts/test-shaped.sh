#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/env.sh
cargo build --release --locked
scripts/prepare-opus.sh mac
/usr/bin/clang++ -std=c++20 -O3 -Wall -Wextra -fobjc-arc -I"$OPUS_INCLUDE" tests/shaped.mm native/mac/codec.mm \
    "$OPUS_ROOT/opus-build-$(uname -m)/.libs/libopus.a" target/release/libluma_direct.a -framework Foundation -framework CoreMedia -framework CoreVideo \
    -framework VideoToolbox -framework Security -framework SystemConfiguration -o target/shaped
python3 tests/shaped.py "${1:-15}" "${2:-retry}" "${@:3}"
