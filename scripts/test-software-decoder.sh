#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/env.sh
: "${WINE:?Use a private test runner}"
[[ "${WINEPREFIX:-}" == "$PWD/.tools/"* ]] || { echo 'Use an isolated test prefix';exit 1; }
ulimit -c 0
scripts/prepare-h264.sh
cargo build --locked --release --target x86_64-pc-windows-gnullvm
mkdir -p target
work=$(mktemp -d "$PWD/target/sw-decode.XXXXXX")
trap 'rm -rf -- "$work"' EXIT
flags=(-std=c++20 -O3 -Wall -Wextra -Werror)
/usr/bin/clang++ "${flags[@]}" -fobjc-arc -x objective-c++ tests/windows-software-decoder.cpp native/mac/codec.mm \
    -framework Foundation -framework VideoToolbox -framework CoreMedia -framework CoreVideo -o "$work/source"
x86_64-w64-mingw32-clang++ "${flags[@]}" -D_WIN32_WINNT=0x0A00 -I"$OPENH264/codec/api" \
    -ffunction-sections -fdata-sections -Wl,--gc-sections -static -s tests/windows-software-decoder.cpp \
    native/windows/{codec,gpu,soft}.cpp "$OPENH264/libopenh264.a" \
    target/x86_64-pc-windows-gnullvm/release/libluma_direct.a -ld3d11 -ldxgi -ldxguid -lmfplat -lmfuuid \
    -lmf -lwmcodecdspuuid -lwinmm -lole32 -loleaut32 -luuid -lgdi32 -lws2_32 -luserenv -lbcrypt -lntdll \
    -ladvapi32 -lcrypt32 -liphlpapi -lsecur32 -lkernel32 -lshell32 -o "$work/decoder.exe"
for scene in desktop motion; do
    echo "Replay $scene"
    (cd "$work" && ./source "$scene" && "$WINE" ./decoder.exe)
done
