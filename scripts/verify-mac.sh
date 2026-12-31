#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
base=$(mktemp -d "$PWD/target/smoke.XXXXXXXX")
image=dist/Luma-Direct-0.4.16-macOS-Universal.dmg
mkdir -p "$base/Applications"
hdiutil attach -readonly -noautoopen -nobrowse -plist "$image" > "$base/volume.plist"
volume=$(python3 -c 'import plistlib,sys;print(next(d["mount-point"] for d in plistlib.load(open(sys.argv[1],"rb"))["system-entities"] if "mount-point" in d))' "$base/volume.plist")
trap 'hdiutil detach -quiet "$volume" || true' EXIT
test "$(readlink "$volume/Applications")" = /Applications
ditto "$volume/Luma Direct.app" "$base/Applications/Luma Direct.app"
hdiutil detach -quiet "$volume"
trap - EXIT
app="$base/Applications/Luma Direct.app"
exe="$app/Contents/MacOS/LumaDirect"
cmp LICENSE "$app/Contents/Resources/LICENSE"
cmp target/THIRD_PARTY.txt "$app/Contents/Resources/THIRD_PARTY.txt"
codesign --verify --strict --deep --verbose=2 "$app"
lipo "$exe" -verify_arch arm64 x86_64
lipo "$exe" -archs
for arch in "${@:-$(uname -m)}"; do
    echo "Testing $arch"
    imports=$(/usr/bin/nm -arch "$arch" -u "$exe")
    if [[ "$imports" == *_CGRequestScreenCaptureAccess* || "$imports" == *_AXIsProcessTrustedWithOptions* ]];then
        echo "Unexpected system permission prompt in the explicit Settings flow" >&2
        exit 1
    fi
    [[ "$imports" == *_CGPreflightScreenCaptureAccess* && "$imports" == *_AXIsProcessTrusted* ]] || exit 1
    echo 'PASS screen and accessibility preflight only'
    /usr/bin/arch "-$arch" "$exe" --check-install
    if [[ "${LUMA_TEST_OFFLINE:-1}" == 1 ]] || pgrep -x LumaDirect >/dev/null;then
        echo "Skipped live launch to leave the local session and settings untouched"
        continue
    fi
    /usr/bin/arch "-$arch" "$exe" >"$base/$arch.log" 2>&1 &
    pid=$!
    sleep 2
    if ! kill -0 "$pid" 2>/dev/null;then cat "$base/$arch.log";exit 1;fi
    echo "$arch"; ps -p "$pid" -o pid,rss,%cpu,etime,comm
    if lsof -nP -a -p "$pid" -i;then echo 'Unexpected network activity before sharing';kill -TERM "$pid";exit 1;fi
    /usr/bin/arch "-$arch" "$exe" >"$base/second-$arch.log" 2>&1 &
    other=$!
    for i in {1..30};do
        if ! kill -0 "$other" 2>/dev/null;then break;fi
        sleep .1
    done
    if kill -0 "$other" 2>/dev/null;then
        echo 'A second instance remained active'
        kill -TERM "$other" "$pid"
        exit 1
    fi
    wait "$other"
    kill -0 "$pid"
    echo "PASS $arch duplicate launch left original instance running"
    if [[ "$arch" == "$(uname -m)" ]];then
        vmmap -summary "$pid" 2>/dev/null | sed -n '/Physical footprint:/p' || true
    fi
    kill -TERM "$pid"
    wait "$pid" || true
done
echo "Smoke tests completed in $base"
