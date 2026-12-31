#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/env.sh
export OPENH264=${OPENH264:-"$PWD/.tools/openh264"}
scripts/prepare-h264.sh
cargo build --locked --release --target x86_64-pc-windows-gnullvm
x86_64-w64-mingw32-clang++ -I"$OPENH264/codec/api" -std=c++20 -Wall -Wextra -O2 -D_WIN32_WINNT=0x0A00 -static -s \
    tests/windows-video.cpp native/windows/codec.cpp native/windows/soft.cpp native/windows/gpu.cpp \
    "$OPENH264/libopenh264.a" target/x86_64-pc-windows-gnullvm/release/libluma_direct.a -ld3d11 -ldxgi -ldxguid -lmfplat -lmfuuid -lmf -lwmcodecdspuuid -lwinmm -lole32 \
    -loleaut32 -luuid -lgdi32 -lws2_32 -luserenv -lbcrypt -lntdll -ladvapi32 -lcrypt32 -liphlpapi -lsecur32 -lkernel32 -lshell32 -o target/test-video.exe
if [[ -n "${WINE:-}" ]];then
    [[ "${WINEPREFIX:-}" == "$PWD/.tools/"* ]] || { echo 'Use a private Wine prefix inside .tools';exit 1; }
    x86_64-w64-mingw32-clang++ -std=c++20 -O3 -static -Wall -Wextra tests/yuv.cpp -o target/yuv.exe
    "$WINE" target/yuv.exe
    "$WINE" target/test-video.exe "$@"
fi
