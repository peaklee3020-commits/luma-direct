#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/env.sh
export MACOSX_DEPLOYMENT_TARGET=13.0
cargo build --release --locked
scripts/prepare-opus.sh mac
/usr/bin/clang++ -std=c++20 -Wall -Wextra -Werror tests/metrics.cpp -o target/test-metrics
target/test-metrics
/usr/bin/clang++ -std=c++20 -O3 -Wall -Wextra -fobjc-arc -I"$OPUS_INCLUDE" tests/stream.mm native/mac/codec.mm \
    "$OPUS_ROOT/opus-build-$(uname -m)/.libs/libopus.a" target/release/libluma_direct.a -framework Foundation -framework CoreMedia -framework CoreVideo \
    -framework VideoToolbox -framework Security -framework SystemConfiguration -o target/test-stream
target/test-stream "$@"
/usr/bin/clang++ -std=c++20 -fobjc-arc -O2 -Wall -Wextra tests/viewer.mm native/mac/codec.mm native/mac/canvas.mm \
    target/release/libluma_direct.a -framework AppKit -framework Foundation -framework CoreMedia -framework CoreVideo \
    -framework VideoToolbox -framework AVFoundation -framework Security -framework SystemConfiguration \
    -framework ApplicationServices -framework QuartzCore -o target/test-viewer
target/test-viewer
