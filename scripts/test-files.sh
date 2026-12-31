#!/bin/bash
# Test-only loopback processes own synthetic pasteboards and temporary files.
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/env.sh
cargo build --locked --release
/usr/bin/clang++ -std=c++20 -O2 -Wall -Wextra -Werror tests/shell-files.cpp -o target/test-shell-files
target/test-shell-files
/usr/bin/clang++ -std=c++20 -O2 -fobjc-arc -Wall -Wextra -x objective-c++ tests/files.cpp native/mac/clipboard.mm \
  -x none target/release/libluma_direct.a -framework AppKit -framework ImageIO -framework Security \
  -framework SystemConfiguration -o target/test-files
if [[ -n "${WINE:-}" ]];then
    [[ "$WINEPREFIX" == "$PWD/.tools/"* ]] || { echo 'Use a private Wine prefix inside .tools'; exit 1; }
    cargo build --locked --release --target x86_64-pc-windows-gnullvm
    x86_64-w64-mingw32-clang++ -std=c++20 -O2 -Wall -Wextra -Werror -static -s tests/shell-files.cpp -o target/test-shell-files.exe
    "$WINE" target/test-shell-files.exe
    x86_64-w64-mingw32-clang++ -std=c++20 -O2 -Wall -Wextra -static -s tests/files.cpp \
        target/x86_64-pc-windows-gnullvm/release/libluma_direct.a -lwindowscodecs -lws2_32 -luserenv -lbcrypt -lntdll \
        -ladvapi32 -lcrypt32 -liphlpapi -lsecur32 -lkernel32 -lshell32 -lole32 -luuid -o target/test-files.exe
    imports=$(llvm-readobj --coff-imports target/test-files.exe)
    [[ "$imports" != *Clipboard* ]] || { echo 'Unexpected Windows system clipboard import'; exit 1; }
fi
exercise() {
    local port=$((52000 + RANDOM % 3600))
    local code=$((10000000 + RANDOM * 1300 + RANDOM))
    local a=(target/test-files) b=(target/test-files)
    if [[ $1 == win ]];then a=("$WINE" target/test-files.exe);fi
    if [[ $2 == win ]];then b=("$WINE" target/test-files.exe);fi
    echo "FILES $1 host, $2 viewer, $3 ${4:-copy}"
    "${a[@]}" host "$port" "$3" "$code" "${@:4}" &
    local pid=$!
    if [[ $1 == win ]];then sleep 1;else sleep .22;fi
    local status=0
    "${b[@]}" client "$port" "$3" "$code" "${@:4}" || status=$?
    wait "$pid" || status=$?
    return "$status"
}
if [[ "${LUMA_TEST_FILE_CACHE:-}" == 1 ]]; then
    if [[ -n "${WINE:-}" ]]; then
        exercise mac win udp
        exercise win mac tcp
    else
        exercise mac mac udp
    fi
    exit 0
fi
for net in udp tcp;do
    exercise mac mac "$net"
    exercise mac mac "$net" cut-host
    if [[ -n "${WINE:-}" ]];then
        exercise win mac "$net"
        exercise mac win "$net"
        if [[ -z "${LUMA_TEST_BULK_FILES:-}" ]]; then
            exercise mac win "$net" shell
        fi
        for direction in cut-host cut-client;do
            exercise win mac "$net" "$direction"
            exercise mac win "$net" "$direction"
        done
        exercise win mac "$net" move-late
    fi
done
