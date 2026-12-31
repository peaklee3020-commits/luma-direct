#!/bin/bash
# Optional real DXGI test for an isolated environment with a D3D11 BGRA device.
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/env.sh
: "${WINE:?Provide Wine with a private test prefix}"
[[ "${WINEPREFIX:-}" == "$PWD/.tools/"* ]] || { echo 'Use a private Wine prefix inside .tools'; exit 1; }
cargo build --release --locked --target x86_64-pc-windows-gnullvm
flags=(-std=c++20 -O2 -Wall -Wextra -Werror -D_WIN32_WINNT=0x0A00)
# Only the fixture can initialize the private swap chain. The renderer
# compiles normally, without hooks, test accessors or runtime switches.
x86_64-w64-mingw32-clang++ "${flags[@]}" -fno-access-control -c tests/windows-swapchain.cpp \
    -o target/windows-swapchain.o
x86_64-w64-mingw32-clang++ "${flags[@]}" -static -s target/windows-swapchain.o native/windows/gpu.cpp \
    target/x86_64-pc-windows-gnullvm/release/libluma_direct.a -ld3d11 -ldxgi -ldxguid -lmfplat -lmfuuid \
    -lmf -lwmcodecdspuuid -lwinmm -lole32 -loleaut32 -luuid -lgdi32 -lws2_32 -luserenv -lbcrypt -lntdll \
    -ladvapi32 -lcrypt32 -liphlpapi -lsecur32 -lkernel32 -lshell32 -o target/windows-swapchain.exe
"$WINE" target/windows-swapchain.exe "$@"
