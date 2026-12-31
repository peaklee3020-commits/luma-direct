#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/env.sh
export OPENH264=${OPENH264:-"$PWD/.tools/openh264"}
mkdir -p target/native
cxx=${WIN_CXX:-x86_64-w64-mingw32-clang++}
rc=${WIN_RC:-x86_64-w64-mingw32-windres}
(cd native/windows && "$rc" --codepage=65001 -i app.rc -o ../../target/native/app.res.o)
"$cxx" -I"$OPUS_INCLUDE" -I"$OPENH264/codec/api" -std=c++20 -O3 -fvisibility=hidden -ffunction-sections -fdata-sections -Wall -Wextra \
  -static -s -Wl,--gc-sections,--dynamicbase,--nxcompat,--high-entropy-va -D_WIN32_WINNT=0x0A00 \
  -municode -mwindows native/windows/*.cpp target/native/app.res.o \
  "$OPUS_ROOT/opus-build-win/.libs/libopus.a" -lwindowscodecs -lksuser "$OPENH264/libopenh264.a" target/x86_64-pc-windows-gnullvm/release/libluma_direct.a \
  -ld3d11 -ldxgi -ldxguid -lmfplat -lmfuuid -lmf -lwmcodecdspuuid -lwinmm -lole32 -loleaut32 \
  -luuid -lgdi32 -lcomctl32 -limm32 -lws2_32 -luserenv -lbcrypt -lntdll -ladvapi32 -lcrypt32 -liphlpapi \
  -lsecur32 -lkernel32 -lshell32 -lwinhttp "$@" -o target/native/LumaDirect.exe
