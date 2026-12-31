#!/bin/bash
# Stream a synthetic scrolling Mac desktop to an in-memory Windows viewer.
# Check frame delivery, gap prediction, reconnection and click counts without capturing the desktop.
# With WINE / WINEPREFIX set, run one of:
#   scripts/test-sustain.sh 35                         # legacy reconnect
#   LUMA_SUSTAIN_STRICT=1 scripts/test-sustain.sh 35   # preferred UDP only
#   LUMA_SUSTAIN_ROUTED=1 scripts/test-sustain.sh 35   # automatic, 4K by default
# --run before the duration reuses binaries for the same LUMA_SUSTAIN_EDGE.
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/env.sh
: "${WINE:?Supply a private Wine test runner}"
[[ "$WINEPREFIX" == "$PWD/.tools/"* ]] || { echo "Use a private test prefix";exit 1; }
export OPENH264=${OPENH264:-"$PWD/.tools/openh264"}
default_edge=1920
if [[ "${1:-}" != --response && "${LUMA_SUSTAIN_ROUTED:-}" == 1 ]]; then
    default_edge=3840
fi
export LUMA_SUSTAIN_EDGE=${LUMA_SUSTAIN_EDGE:-$default_edge}
case "$LUMA_SUSTAIN_EDGE" in
    1920) suffix="" ;;
    2560|3840) suffix="-$LUMA_SUSTAIN_EDGE" ;;
    *) echo 'Use 1920, 2560 or 3840 for LUMA_SUSTAIN_EDGE' >&2; exit 2 ;;
esac
suite=sustain
video_sources=(native/windows/{codec,gpu,soft}.cpp)
if [[ "${1:-}" == --response ]]; then
    shift
    # The timing probe wraps the unmodified worker in its test translation unit.
    suite=response
else
    video_sources+=(native/windows/stream.cpp)
fi
if [[ "${1:-}" == --run ]];then shift; else
    cargo build --release --locked
    cargo build --release --locked --target x86_64-pc-windows-gnullvm
    scripts/prepare-h264.sh
    /usr/bin/clang++ -std=c++20 -O3 -fobjc-arc -Wall -Wextra -DLUMA_TEST_DENSITY -DLUMA_TEST_EDGE="$LUMA_SUSTAIN_EDGE" "tests/$suite-host.mm" native/mac/codec.mm \
        target/release/libluma_direct.a -framework Foundation -framework CoreText -framework CoreGraphics -framework Accelerate \
        -framework CoreMedia -framework CoreVideo -framework Security -framework VideoToolbox -framework SystemConfiguration \
        -o "target/$suite-host$suffix"
    x86_64-w64-mingw32-clang++ -std=c++20 -O3 -Wall -Wextra -I"$OPENH264/codec/api" -static -s -D_WIN32_WINNT=0x0A00 \
        -DLUMA_TEST_DENSITY -DLUMA_TEST_EDGE="$LUMA_SUSTAIN_EDGE" "tests/$suite-win.cpp" "${video_sources[@]}" "$OPENH264/libopenh264.a" \
        target/x86_64-pc-windows-gnullvm/release/libluma_direct.a -ld3d11 -ldxgi -ldxguid -lmfplat -lmfuuid -lmf \
        -lwmcodecdspuuid -lwinmm -lole32 -loleaut32 -luuid -lgdi32 -lws2_32 -luserenv -lbcrypt -lntdll \
        -ladvapi32 -lcrypt32 -liphlpapi -lsecur32 -lkernel32 -lshell32 -o "target/$suite-win$suffix.exe"
fi

if [[ "$suite" == response ]]; then
    port=${LUMA_RESPONSE_SHAPED:-$(python3 scripts/loopback-port.py)}
    code=$((10000000+RANDOM*1000+RANDOM))
    samples=32
    "target/response-host$suffix" "$port" "$code" "$samples" &
    pid=$!
    trap 'kill "$pid" 2>/dev/null || true' EXIT
    sleep .35
    if [[ -n "${LUMA_RESPONSE_SHAPED:-}" && -n "${LUMA_TEST_D3D11:-}" ]]; then
        dir=$(mktemp -d "$PWD/.tools/response.XXXXXXXX")
        trap 'kill "$pid" 2>/dev/null || true; rm -rf "$dir"' EXIT
        cp "$LUMA_TEST_D3D11" "$dir/d3d11.dll"
        cp "target/response-win$suffix.exe" "$dir/viewer.exe"
        WINEDLLOVERRIDES="d3d11=n;${WINEDLLOVERRIDES:-}" DXVK_LOG_LEVEL=none DXVK_STATE_CACHE=0 \
            LUMA_REQUIRE_SCALER=1 "$WINE" "$dir/viewer.exe" "$port" "$code" "$samples"
        rm -rf "$dir"
    else
        "$WINE" "target/response-win$suffix.exe" "$port" "$code" "$samples"
    fi
    wait "$pid"
    trap - EXIT
else
    python3 tests/sustain.py "$@"
fi
