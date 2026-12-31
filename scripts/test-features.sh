#!/bin/bash
# Auth + clipboard + sound test. No desktop or actual audio devices.
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/env.sh
cargo build --release --locked
scripts/prepare-opus.sh mac
/usr/bin/clang++ -std=c++20 -O2 -fobjc-arc -Wall -Wextra -I"$OPUS_INCLUDE" -x objective-c++ tests/features.cpp \
    native/mac/{clipboard,audio}.mm -x none "$OPUS_ROOT/opus-build-$(uname -m)/.libs/libopus.a" target/release/libluma_direct.a \
    -framework AppKit -framework ImageIO -framework CoreMedia -framework AudioToolbox -framework CoreAudio -framework Security \
    -framework SystemConfiguration -o target/features
if [[ -n "${WINE:-}" ]];then
    [[ "${WINEPREFIX:-}" == "$PWD/.tools/"* ]] || { echo 'Use a private Wine prefix inside .tools'; exit 1; }
    cargo build --release --locked --target x86_64-pc-windows-gnullvm
    scripts/prepare-opus.sh win
    x86_64-w64-mingw32-clang++ -std=c++20 -O2 -Wall -Wextra -static -s -DLUMA_VAULT_TEST -I"$OPUS_INCLUDE" \
        tests/features.cpp native/windows/access.cpp "$OPUS_ROOT/opus-build-win/.libs/libopus.a" \
        target/x86_64-pc-windows-gnullvm/release/libluma_direct.a -lwindowscodecs -lksuser -lws2_32 -luserenv -lbcrypt -lntdll \
        -ladvapi32 -lcrypt32 -liphlpapi -lsecur32 -lkernel32 -lshell32 -lole32 -luuid -o target/features.exe
    # Do not run a Wine build if the test clipboard is not fully isolated.
    imports=$(llvm-readobj --coff-imports target/features.exe)
    if [[ "$imports" == *Clipboard* ]];then
        echo 'Unexpected Windows system clipboard import in the feature harness'
        exit 1
    fi
fi
exercise() {
    local port=$((51500 + RANDOM % 3900))
    local code=$((10000000 + RANDOM * 1300 + RANDOM))
    local hostcmd=(target/features) guestcmd=(target/features)
    if [[ $1 == win ]];then hostcmd=("$WINE" target/features.exe);fi
    if [[ $2 == win ]];then guestcmd=("$WINE" target/features.exe);fi
    echo "FEATURES $1 host, $2 viewer, $3"
    "${hostcmd[@]}" host "$port" "$3" "$code" &
    local pid=$!
    if [[ $1 == win ]];then sleep 1;else sleep .22;fi
    local status=0
    "${guestcmd[@]}" client "$port" "$3" "$code" || status=$?
    wait "$pid" || status=$?
    return "$status"
}
for net in udp tcp;do
    exercise mac mac "$net"
    if [[ -n "${WINE:-}" ]];then
        exercise win mac "$net"
        exercise mac win "$net"
    fi
done
