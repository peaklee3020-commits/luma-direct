#!/bin/bash
# The test apps link synthetic desktop sources only.
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/env.sh
cargo build --release --locked
scripts/prepare-opus.sh mac
/usr/bin/clang++ -std=c++20 -O2 -fobjc-arc -Wall -Wextra -I"$OPUS_INCLUDE" tests/mac-host.mm \
  native/mac/{audio,clipboard,canvas,codec}.mm "$OPUS_ROOT/opus-build-$(uname -m)/.libs/libopus.a" \
  target/release/libluma_direct.a -framework AppKit -framework AVFoundation -framework QuartzCore \
  -framework Carbon -framework ImageIO -framework CoreMedia -framework AudioToolbox -framework CoreAudio -framework Security \
  -framework ApplicationServices -framework CoreVideo -framework VideoToolbox -framework SystemConfiguration \
  -o target/mac-host-test
imports=$(/usr/bin/nm -u target/mac-host-test)
if [[ "$imports" == *_SecItem* || "$imports" == *_CGRequestScreenCaptureAccess* || "$imports" == *_AXIsProcessTrustedWithOptions* ]];then
    echo 'Unexpected system keychain or privacy prompt call in the test application'
    exit 1
fi
if [[ "${1:-}" == --permissions ]];then
    target/mac-host-test "$((50000+RANDOM%7000))" permissions
    exit 0
fi
target/mac-host-test "$((50000+RANDOM%7000))"
if [[ -n "${WINE:-}" ]];then
    [[ "${WINEPREFIX:-}" == "$PWD/.tools/"* ]] || { echo 'Use a private Wine prefix inside .tools'; exit 1; }
    cargo build --release --locked --target x86_64-pc-windows-gnullvm
    (cd native/windows && x86_64-w64-mingw32-windres --codepage=65001 -i app.rc -o ../../target/host-rc.o)
    x86_64-w64-mingw32-clang++ -std=c++20 -O2 -Wall -Wextra -static -s -DLUMA_VAULT_TEST \
        tests/windows-host.cpp native/windows/access.cpp target/host-rc.o \
        target/x86_64-pc-windows-gnullvm/release/libluma_direct.a -lws2_32 -luserenv -lbcrypt -lntdll \
        -ladvapi32 -lcrypt32 -liphlpapi -lsecur32 -lkernel32 -lshell32 -lole32 -luuid -lgdi32 -lcomctl32 -limm32 \
        -o target/win-host-test.exe
    port=$((50000+RANDOM%7000))
    code=$((10000000+RANDOM*1000+RANDOM))
    "$WINE" target/win-host-test.exe first "$port" "$code"
    "$WINE" target/win-host-test.exe restart "$port" "$code"
fi
