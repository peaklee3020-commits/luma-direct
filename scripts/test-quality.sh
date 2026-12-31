#!/bin/bash
# Uses the Mac to draw text and the Windows renderer to verify every output
# pixel on an in-memory test surface. No access to the actual user desktop.
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/env.sh
: "${WINE:?Supply a private Wine test runner}"
[[ "$WINEPREFIX" == "$PWD/.tools/"* ]] || { echo "Use a private test prefix";exit 1; }
export OPENH264=${OPENH264:-"$PWD/.tools/openh264"}
if [[ "${1:-}" != --run ]];then
    cargo build --release --locked
    cargo build --release --locked --target x86_64-pc-windows-gnullvm
    scripts/prepare-h264.sh
fi
for edge in 1920 2560 3840; do
    dir="target/quality-$edge"
    mkdir -p "$dir/target"
    if [[ "${1:-}" != --run ]]; then
        /usr/bin/clang++ -std=c++20 -DLUMA_TEST_DENSITY -DLUMA_TEST_EDGE="$edge" -O3 -fobjc-arc -Wall -Wextra tests/quality-host.mm native/mac/codec.mm \
            target/release/libluma_direct.a -framework Foundation -framework CoreText -framework CoreGraphics \
            -framework Accelerate -framework CoreMedia -framework CoreVideo -framework Security -framework VideoToolbox -framework SystemConfiguration \
            -o "$dir"/quality-host
        x86_64-w64-mingw32-clang++ -std=c++20 -DLUMA_TEST_DENSITY -DLUMA_TEST_EDGE="$edge" -O3 -Wall -Wextra -I"$OPENH264/codec/api" -static -s -D_WIN32_WINNT=0x0A00 \
            tests/quality-win.cpp native/windows/{codec,gpu,soft}.cpp "$OPENH264/libopenh264.a" \
            target/x86_64-pc-windows-gnullvm/release/libluma_direct.a -ld3d11 -ldxgi -ldxguid -lmfplat -lmfuuid -lmf \
            -lwmcodecdspuuid -lwinmm -lole32 -loleaut32 -luuid -lgdi32 -lws2_32 -luserenv -lbcrypt -lntdll \
            -ladvapi32 -lcrypt32 -liphlpapi -lsecur32 -lkernel32 -lshell32 -o "$dir"/quality-win.exe
        /usr/bin/clang++ -O2 -std=c++20 -DLUMA_TEST_EDGE="$edge" -fobjc-arc tests/quality-png.mm \
            -framework CoreGraphics -framework ImageIO -framework Foundation -o "$dir/quality-png"
    fi
    (
        cd "$dir"
        for profile in 0 1; do
            port=$((50000+RANDOM%5000))
            code=$((10000000+RANDOM*1000+RANDOM))
            ./quality-host "$port" "$code" "$profile" &
            pid=$!
            sleep .2
            rc=0
            "$WINE" ./quality-win.exe "$port" "$code" "$profile" || rc=$?
            wait "$pid" || rc=$?
            [[ "$rc" == 0 ]] || exit "$rc"
        done
        ./quality-png
    )
done
python3 scripts/quality-report.py
