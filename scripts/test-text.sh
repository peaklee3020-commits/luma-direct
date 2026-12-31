#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/env.sh
cargo build --locked --release
/usr/bin/clang++ -O3 -fobjc-arc -std=c++20 -Wall -Wextra tests/desktop-text.mm native/mac/codec.mm target/release/libluma_direct.a \
    -framework Foundation -framework CoreText -framework CoreVideo -framework CoreGraphics -framework CoreMedia \
    -framework Security -framework VideoToolbox -framework SystemConfiguration -o target/desktop-text
target/desktop-text video
target/desktop-text

target/desktop-text scroll legacy
target/desktop-text scroll
