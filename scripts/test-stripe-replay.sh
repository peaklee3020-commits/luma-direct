#!/bin/bash
# Replay synthetic grayscale patterns across VideoToolbox and OpenH264,
# with no network, input, desktop capture or use of personal application data.
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/env.sh
: "${WINE:?Provide Wine with a private test prefix}"
[[ "${WINEPREFIX:-}" == "$PWD/.tools/"* ]] || { echo "Expected an isolated Wine prefix"; exit 1; }
ulimit -c 0
scripts/prepare-h264.sh
cargo build --locked --release --target x86_64-pc-windows-gnullvm
flags=(-std=c++20 -O2 -Wall -Wextra -Werror -DLUMA_TEST_STRIPE_QHD)
fixture=target/stripe-replay.h264
trap 'rm -f -- "$fixture"' EXIT
/usr/bin/clang++ "${flags[@]}" -fobjc-arc -x objective-c++ tests/stripe-replay.cpp native/mac/codec.mm \
    -framework Foundation -framework VideoToolbox -framework CoreMedia -framework CoreVideo \
    -o target/stripe-source
target/stripe-source
# Only the fixture inspects Renderer::rgb. The application code compiles normally.
x86_64-w64-mingw32-clang++ "${flags[@]}" -D_WIN32_WINNT=0x0A00 -I"$OPENH264/codec/api" \
    -fno-access-control -c tests/stripe-replay.cpp -o target/stripe-replay.o
x86_64-w64-mingw32-clang++ "${flags[@]}" -D_WIN32_WINNT=0x0A00 -I"$OPENH264/codec/api" \
    -static -s target/stripe-replay.o native/windows/{codec,gpu,soft}.cpp "$OPENH264/libopenh264.a" \
    target/x86_64-pc-windows-gnullvm/release/libluma_direct.a -ld3d11 -ldxgi -ldxguid -lmfplat -lmfuuid \
    -lmf -lwmcodecdspuuid -lwinmm -lole32 -loleaut32 -luuid -lgdi32 -lws2_32 -luserenv -lbcrypt -lntdll \
    -ladvapi32 -lcrypt32 -liphlpapi -lsecur32 -lkernel32 -lshell32 -o target/stripe-replay.exe
"$WINE" target/stripe-replay.exe
