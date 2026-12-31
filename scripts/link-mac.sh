#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/env.sh
arch=${1:-arm64}
output=${2:-target/luma-macos}
rust=target/release/libluma_direct.a
if [[ "$arch" != "$(uname -m)" ]];then
    triple=$arch
    if [[ $arch == arm64 ]];then triple=aarch64;fi
    rust="target/$triple-apple-darwin/release/libluma_direct.a"
fi
shift 2 || true
/usr/bin/clang++ -mmacosx-version-min=13.0 -arch "$arch" -std=c++20 -Wall -Wextra -fobjc-arc -fvisibility=hidden \
  -O3 -Wl,-dead_strip -Wl,-x -I"$OPUS_INCLUDE" native/mac/*.mm "$OPUS_ROOT/opus-build-$arch/.libs/libopus.a" "$rust" -framework AudioToolbox -framework CoreAudio -framework ImageIO -framework Carbon -framework AppKit -framework CoreMedia -framework QuartzCore \
  -framework ScreenCaptureKit -framework AVFoundation -framework CoreVideo -framework VideoToolbox \
  -framework CoreGraphics -framework ApplicationServices -framework SystemConfiguration -framework Security \
  -framework Foundation -framework ServiceManagement -framework IOKit -framework CoreText "$@" -o "$output"
