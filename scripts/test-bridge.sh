#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/env.sh
: "${WINE:?Supply the path to a test Wine binary}"
[[ "${WINEPREFIX:-}" == "$PWD/.tools/"* ]] || { echo 'Use a private Wine prefix inside .tools'; exit 1; }
export OPENH264=${OPENH264:-"$PWD/.tools/openh264"}
cargo build --locked --release
cargo build --locked --release --target x86_64-pc-windows-gnullvm
/usr/bin/clang++ -std=c++20 -O2 -Wall -Wextra -fobjc-arc tests/mac-video.mm native/mac/codec.mm \
    -framework Foundation -framework CoreMedia -framework CoreVideo -framework VideoToolbox -o target/test-codec
target/test-codec
scripts/test-win-video.sh
target/test-codec target/win-h264.bin
LUMA_TEST_RENDERER=1 "$WINE" target/test-video.exe target/mac-h264.bin
scripts/test-appkit-shortcuts.sh --bridge
/usr/bin/clang++ -std=c++20 -O2 -Wall -Wextra -fobjc-arc -DLUMA_TEST_APPKIT_BRIDGE \
    -x objective-c++ tests/bridge.cpp native/mac/codec.mm \
    -x none "${CARGO_TARGET_DIR:-$PWD/target}/mac-appkit-shortcuts/wire.o" -framework AppKit -framework CoreGraphics \
    target/release/libluma_direct.a -framework Foundation -framework CoreMedia -framework CoreVideo \
    -framework VideoToolbox -framework Security -framework SystemConfiguration -o target/bridge
x86_64-w64-mingw32-clang++ -I"$OPENH264/codec/api" -std=c++20 -Wall -Wextra -O2 -D_WIN32_WINNT=0x0A00 -static -s \
    tests/bridge.cpp native/windows/{codec,gpu,soft}.cpp "$OPENH264/libopenh264.a" \
    target/x86_64-pc-windows-gnullvm/release/libluma_direct.a -ld3d11 -ldxgi -ldxguid -lmfplat -lmfuuid -lmf \
    -lwmcodecdspuuid -lwinmm -lole32 -loleaut32 -luuid -lgdi32 -lws2_32 -luserenv -lbcrypt -lntdll \
    -ladvapi32 -lcrypt32 -liphlpapi -lsecur32 -lkernel32 -lshell32 -o target/bridge.exe
exercise() {
    local server=$1 proto=$2 port pid result=0 delay=.2
    local host=(target/bridge) viewer=("$WINE" target/bridge.exe)
    if [[ "$server" == win ]];then
        host=("$WINE" target/bridge.exe)
        viewer=(target/bridge)
        delay=1
    fi
    port=$(python3 scripts/loopback-port.py)
    local code=$((10000000+RANDOM*1000+RANDOM))
    "${host[@]}" host "$port" "$proto" "$code" "${@:3}" &
    pid=$!
    sleep "$delay"
    "${viewer[@]}" viewer "$port" "$proto" "$code" "${@:3}" || result=$?
    wait "$pid" || result=$?
    return "$result"
}
for proto in udp tcp;do
    for server in mac win;do
        exercise "$server" "$proto"
        exercise "$server" "$proto" punch
    done
done
