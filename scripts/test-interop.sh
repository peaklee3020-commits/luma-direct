#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/env.sh
cargo build --release --locked
/usr/bin/clang++ -std=c++20 -O2 tests/interop.cpp target/release/libluma_direct.a \
    -framework Foundation -framework Security -framework SystemConfiguration -o target/interop
if [[ -n "${WINE:-}" ]]; then
    [[ "${WINEPREFIX:-}" == "$PWD/.tools/"* ]] || { echo 'Use a private Wine prefix inside .tools'; exit 1; }
    cargo build --release --locked --target x86_64-pc-windows-gnullvm
    x86_64-w64-mingw32-clang++ -std=c++20 -O2 -static -s tests/interop.cpp \
        target/x86_64-pc-windows-gnullvm/release/libluma_direct.a -lws2_32 -luserenv -lbcrypt -lntdll \
        -ladvapi32 -lcrypt32 -liphlpapi -lsecur32 -lkernel32 -lshell32 -lole32 -o target/interop.exe
fi
exercise() {
    local server=$1 client=$2 protocol=$3
    local port result=0
    port=$(python3 scripts/loopback-port.py)
    local code=$((10000000 + RANDOM * 1000 + RANDOM))
    local hostcmd=(target/interop)
    local guestcmd=(target/interop)
    if [[ $server == win ]];then hostcmd=("$WINE" target/interop.exe);fi
    if [[ $client == win ]];then guestcmd=("$WINE" target/interop.exe);fi
    "${hostcmd[@]}" host "$port" "$protocol" "$code" "${@:4}" &
    local pid=$!
    if [[ $server == win ]];then sleep 1;else sleep .2;fi
    "${guestcmd[@]}" client "$port" "$protocol" "$code" "${@:4}" || result=$?
    wait "$pid" || result=$?
    return "$result"
}
for proto in udp tcp;do
    exercise mac mac "$proto"
    if [[ -n "${WINE:-}" ]];then
        exercise mac win "$proto"
        exercise win mac "$proto"
        exercise win mac "$proto" listen
    fi
done

# The desktop entry point negotiates a second stream after authentication.
# Keep the fixed-interface compatibility cases above as separate fixtures.
export LUMA_ROUTED=1 LUMA_EXPECT_ROUTED=1
exercise mac mac udp listen
if [[ -n "${WINE:-}" ]]; then
    exercise mac win udp listen
    exercise win mac udp listen
fi
