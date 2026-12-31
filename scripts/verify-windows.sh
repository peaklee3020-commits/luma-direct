#!/bin/bash
# For an isolated, disposable Wine test prefix only.
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/env.sh
: "${WINE:?Set WINE to the Wine executable}"
: "${WINEPREFIX:?Provide a separate Wine test prefix}"
[[ "$WINEPREFIX" == "$PWD/.tools/"* ]] || { echo "Use a test prefix under .tools" >&2;exit 1; }
export WINEDLLOVERRIDES="winemenubuilder.exe=d;mscoree,mshtml="
export WINEDEBUG=-all MVK_CONFIG_LOG_LEVEL=0
hdSeconds=12
if [[ "${1:-}" == --stream ]];then
    # An outdated desktop fixture could still probe the application's
    # default listener. Check before installing anything in the test prefix.
    if [[ ! -x target/bridge || ! -s target/mac-h264.bin || tests/bridge.cpp -nt target/bridge ]];then
        echo 'Run scripts/test-bridge.sh to build the current loopback fixture' >&2
        exit 1
    fi
elif [[ "${1:-}" == --hd ]];then
    hdSeconds=${2-12}
    if [[ $# -gt 2 || ! "$hdSeconds" =~ ^[1-9][0-9]{1,3}$ || "$hdSeconds" -lt 12 || "$hdSeconds" -gt 3600 ]];then
        echo "Usage: scripts/verify-windows.sh --hd [seconds from 12 to 3600]" >&2
        exit 2
    fi
    /usr/bin/clang++ -std=c++20 -O3 -Wall -Wextra -fobjc-arc -I"$OPUS_INCLUDE" \
        -DLUMA_TEST_HD_SECONDS="$hdSeconds" tests/hd-host.mm native/mac/codec.mm \
        "$OPUS_ROOT/opus-build-$(uname -m)/.libs/libopus.a" target/release/libluma_direct.a -framework Foundation -framework CoreMedia \
        -framework CoreVideo -framework VideoToolbox -framework Security -framework SystemConfiguration -o target/hd-host
fi
user=$("$WINE" cmd /c echo %USERNAME% |tr -d '\r\n')
[[ "$user" =~ ^[[:alnum:]_-]+$ ]] || { echo "Unexpected test account"; exit 1; }
home="$WINEPREFIX/drive_c/users/$user"
dest="$home/AppData/Local/Programs/Luma Direct"
[[ ! -L "$home/Desktop" && ! -e "$dest" ]] || { echo 'Expected a clean, private test user';exit 1; }
key='HKCU\Software\Microsoft\Windows\CurrentVersion\Uninstall\LumaDirect'
if [[ "${1:-}" == --setup ]];then
    # The root rejection case is permitted only on Wine's isolated C drive.
    [[ "$(readlink "$WINEPREFIX/dosdevices/c:")" == ../drive_c && ! -L "$WINEPREFIX/drive_c" ]] ||
        { echo 'Expected Wine C: mapped to a private drive_c';exit 1; }
    [[ -z "$(find "$home" -type l -print -quit)" ]] || { echo 'Unexpected profile link';exit 1; }
    package=${2:-dist/Luma-Direct-0.4.17-Windows-x64-Setup.exe}
    test -s "$package"
    mkdir -p target
    x86_64-w64-mingw32-clang++ -std=c++20 -O2 -Wall -Wextra -Werror -static -s -municode \
        tests/windows-install.cpp -lshell32 -lole32 -luuid -ladvapi32 -o target/test-install.exe
    tmp=$(mktemp -d "$home/AppData/Local/Temp/luma-setup-XXXXXXXX")
    trap 'rm -f -- "$tmp/setup.exe"; rmdir "$tmp"' EXIT
    cp "$package" "$tmp/setup.exe"
    LUMA_INSTALLER_FIXTURE=1 "$WINE" target/test-install.exe \
        "C:\\users\\$user\\AppData\\Local\\Temp\\${tmp##*/}\\setup.exe"
    for path in 'C:\' 'C:\test\..' 'C:' 'C:\\'; do
        code=0
        "$WINE" "$tmp/setup.exe" /S "/D=$path" || code=$?
        if [[ $code != 2 || -e "$dest" || -e "$home/Desktop/Luma Direct.lnk" ]] ||
            "$WINE" reg query "$key" >/dev/null 2>&1; then
            printf 'Invalid directory %s returned %s or changed the registered installation\n' "$path" "$code" >&2
            exit 1
        fi
        for file in LumaDirect.exe Uninstall.exe THIRD_PARTY.txt; do
            [[ ! -e "$WINEPREFIX/drive_c/$file" ]] || { echo 'Root write detected' >&2;exit 1; }
        done
    done
    echo 'PASS drive roots and parent traversal to drive root rejected'
    exit 0
fi
x86_64-w64-mingw32-clang++ -std=c++20 -O2 -static -s -municode -DLUMA_TEST_HD_SECONDS="$hdSeconds" \
    tests/windows-ui.cpp -lgdi32 -o target/test-ui.exe
"$WINE" dist/Luma-Direct-0.4.17-Windows-x64-Setup.exe /S
cmp target/native/LumaDirect.exe "$dest/LumaDirect.exe"
test -e "$home/Desktop/Luma Direct.lnk"
cmp target/THIRD_PARTY.txt "$dest/THIRD_PARTY.txt"
"$WINE" reg query "$key" >/dev/null
ui_code=0
if [[ "${1:-}" == --stream ]];then
    params=("$(python3 scripts/loopback-port.py)" "$((10000000+RANDOM*1000+RANDOM))")
    appkit="${CARGO_TARGET_DIR:-$PWD/target}/mac-appkit-shortcuts"
    mkdir -p "$appkit/home" "$appkit/tmp"
    HOME="$appkit/home" CFFIXED_USER_HOME="$appkit/home" TMPDIR="$appkit/tmp" \
        target/bridge desktop "${params[0]}" udp "${params[1]}" &
    hostpid=$!
    set -- "${params[@]}"
elif [[ "${1:-}" == --hd ]];then
    params=("$(python3 scripts/loopback-port.py)" "$((10000000+RANDOM*1000+RANDOM))")
    target/hd-host "${params[@]}" &
    hostpid=$!
    set -- "${params[@]}" --hd
else
    set --
fi
"$WINE" target/test-ui.exe "C:\\users\\$user\\AppData\\Local\\Programs\\Luma Direct\\LumaDirect.exe" "$@" || ui_code=$?
if [[ -n "${hostpid:-}" ]];then wait "$hostpid" || ui_code=$?;fi
"$WINE" "$dest/Uninstall.exe" /S
for i in {1..100}; do
    [[ ! -e "$dest" && ! -e "$home/Desktop/Luma Direct.lnk" ]] && break
    sleep .1
done
test ! -e "$dest"
test ! -e "$home/Desktop/Luma Direct.lnk"
if "$WINE" reg query "$key" >/dev/null 2>&1;then echo "Registry cleanup failed";exit 1;fi
[[ $ui_code == 0 ]] || { echo "Viewer failure $ui_code";exit 1; }
echo 'PASS installed bytes, shortcut and uninstall registry cleanup'
