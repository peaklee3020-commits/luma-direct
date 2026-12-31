#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/env.sh
edge=${LUMA_TEST_EDGE:-3840}
case "$edge" in 2560|3840) ;; *) exit 2;; esac
if [[ "${1:-}" == --run ]]; then
    shift
else
    cargo build --locked --release
    /usr/bin/clang++ -std=c++20 -O3 -fobjc-arc -Wall -Wextra -Werror -DLUMA_TEST_DENSITY -DLUMA_TEST_EDGE="$edge" tests/detail-link.mm native/mac/codec.mm \
      target/release/libluma_direct.a -framework Foundation -framework CoreText -framework CoreGraphics -framework Accelerate \
      -framework CoreMedia -framework CoreVideo -framework Security -framework VideoToolbox -framework SystemConfiguration \
      -o "target/detail-link-$edge"
    if [[ "${1:-}" == --build ]];then exit 0;fi
fi
python3 tests/detail-link.py "target/detail-link-$edge" "$@"
