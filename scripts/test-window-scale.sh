#!/bin/bash
# Optional real DXGI test for an isolated environment with a D3D11 BGRA device.
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/env.sh
: "${WINE:?Provide Wine with a private test prefix}"
[[ "${WINEPREFIX:-}" == "$PWD/.tools/"* ]] || { echo 'Use a private Wine prefix inside .tools'; exit 1; }
for edge in 2560 3840; do
    [[ -s "target/quality-$edge/target/quality-page.bgra" ]] || { scripts/test-quality.sh; break; }
done
cargo build --release --locked --target x86_64-pc-windows-gnullvm
flags=(-std=c++20 -O2 -Wall -Wextra -Werror -D_WIN32_WINNT=0x0A00)
x86_64-w64-mingw32-clang++ "${flags[@]}" -fno-access-control -c tests/windows-scale.cpp \
    -o target/windows-scale.o
x86_64-w64-mingw32-clang++ "${flags[@]}" -static -s target/windows-scale.o native/windows/gpu.cpp \
    target/x86_64-pc-windows-gnullvm/release/libluma_direct.a -ld3d11 -ldxgi -ldxguid -lmfplat -lmfuuid \
    -lmf -lwmcodecdspuuid -lwinmm -lole32 -loleaut32 -luuid -lgdi32 -lws2_32 -luserenv -lbcrypt -lntdll \
    -ladvapi32 -lcrypt32 -liphlpapi -lsecur32 -lkernel32 -lshell32 -o target/windows-scale.exe
"$WINE" target/windows-scale.exe
# Optionally exercise an additional FL10+ implementation on test machines
# with a legacy Wine device. The app and installer never load this DLL.
if [[ -n "${LUMA_TEST_D3D11:-}" ]]; then
    [[ -f "$LUMA_TEST_D3D11" ]] || exit 1
    dir=$(mktemp -d "$PWD/.tools/window-scale.XXXXXXXX")
    trap 'rm -rf "$dir"' EXIT
    cp "$LUMA_TEST_D3D11" "$dir/d3d11.dll"
    cp target/windows-scale.exe "$dir/"
    WINEDLLOVERRIDES="d3d11=n;${WINEDLLOVERRIDES:-}" DXVK_LOG_LEVEL=none DXVK_STATE_CACHE=0 \
      LUMA_REQUIRE_SCALER=1 "$WINE" "$dir/windows-scale.exe"
fi
