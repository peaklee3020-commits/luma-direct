#!/bin/bash
# A dedicated Chrome profile and a temporary loopback-only WebRTC peer.
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/env.sh
ulimit -c 0
if [[ "${1:-}" != --run ]]; then
    cargo build --release --locked
    /usr/bin/clang++ -std=c++20 -O3 -fobjc-arc -Wall -Wextra tests/browser-host.mm native/mac/codec.mm \
        target/release/libluma_direct.a -framework Foundation -framework CoreText -framework CoreGraphics \
        -framework CoreMedia -framework CoreVideo -framework Security -framework VideoToolbox -framework SystemConfiguration \
        -o target/browser-host
fi
[[ "${1:-}" != --build ]] || exit 0
node tests/browser.mjs target/browser-host
