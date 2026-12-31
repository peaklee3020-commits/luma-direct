#!/bin/bash
# Only run against a disposable Wine prefix, with no registered installation.
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/env.sh
: "${WINE:?Set WINE}" "${WINEPREFIX:?Set WINEPREFIX to a clean test prefix}"
[[ $WINEPREFIX = "$PWD/.tools/"* && ! -L "$WINEPREFIX" ]]
key='HKCU\Software\Microsoft\Windows\CurrentVersion\Uninstall\LumaDirect'
prefs='HKCU\Software\Luma Direct'
if "$WINE" reg query "$key" &>/dev/null || "$WINE" reg query "$prefs" &>/dev/null; then
    echo 'Use an empty Wine profile' >&2; exit 1
fi
work=$(mktemp -d "$PWD/target/.win-update.XXXXXXXX")
trap 'rm -rf "$work"' EXIT
user="$("$WINE" cmd /c 'echo %USERNAME%' | tr -d '\r\n')"
[[ "$user" =~ ^[a-zA-Z0-9_.-]+$ ]]
home="$WINEPREFIX/drive_c/users/$user"
[[ -d "$home/Desktop" && ! -L "$home/Desktop" ]]
dir="$home/AppData/Local/Temp/Luma测试安装"
location="C:\\users\\$user\\AppData\\Local\\Temp\\Luma测试安装"
[[ ! -e "$dir" ]]
mkdir -p "$work"/{packaging,assets,dist,target/native}
cp packaging/{windows.nsi,login.nsh} "$work/packaging/"
cp assets/Luma.ico "$work/assets/"
version=$(sed -n 's/^version = "\(.*\)"/\1/p' Cargo.toml)
setup="$work/dist/Luma-Direct-$version-Windows-x64-Setup.exe"
echo test > "$work/dist/Luma-Direct-$version-Windows-x64-Display-Setup.exe"
export LUMA_UPDATE_FIXTURE=1
lib=target/x86_64-pc-windows-gnullvm/release/libluma_direct.a
if [[ ! -f "$lib" ]]; then cargo build --locked --release --target x86_64-pc-windows-gnullvm; fi
package(){
    x86_64-w64-mingw32-clang++ -std=c++20 -D_WIN32_WINNT=0x0A00 -municode -static -s -DBUILD="$1" \
        -O1 -Wall -Wextra -Werror tests/windows-update.cpp native/windows/access.cpp "$lib" \
        -lws2_32 -luserenv -lbcrypt -lntdll -ladvapi32 -lcrypt32 -liphlpapi -lsecur32 -lkernel32 -lshell32 \
        -lole32 -luuid -lgdi32 -lcomctl32 -limm32 -o "$work/target/native/LumaDirect.exe"
    echo "notices $1" > "$work/target/THIRD_PARTY.txt"
    makensis -V2 "$work/packaging/windows.nsi"
}
launched(){
    for n in {1..250};do [[ -s "$dir/launched.txt" ]] && break; sleep .1;done
    test "$(cat "$dir/launched.txt")" = "$1"
    rm "$dir/launched.txt"
}
package 1
"$WINE" "$setup" /S "/D=$location"
cmp "$dir/LumaDirect.exe" "$work/target/native/LumaDirect.exe"
echo 'user' > "$dir/Personal.txt"
"$WINE" reg add "$prefs" /v Profile /t REG_DWORD /d 5 /f >/dev/null
"$WINE" "$dir/LumaDirect.exe" --create
"$WINE" reg add "$prefs" /v ShareNetwork /t REG_SZ /d NetBird /f >/dev/null
"$WINE" reg query "$prefs" > "$work/before"
# If the installer would reject the registered files, never close the running host.
mv "$dir/THIRD_PARTY.txt" "$dir/notice.saved"
echo "changed independently" > "$dir/THIRD_PARTY.txt"
"$WINE" "$dir/LumaDirect.exe" --expect-blocked
mv "$dir/notice.saved" "$dir/THIRD_PARTY.txt"
"$WINE" reg add "$key" /v DisplayIcon /t REG_SZ /d Broken /f >/dev/null
"$WINE" "$dir/LumaDirect.exe" --expect-blocked
"$WINE" reg add "$key" /v DisplayIcon /t REG_SZ /d "$location\LumaDirect.exe" /f >/dev/null
package 2
cp "$setup" "$work/next.exe"
python3 -c 'import sys,hashlib;sys.stdout.buffer.write(hashlib.sha256(open(sys.argv[1],"rb").read()).digest())' "$setup" > "$work/next.sha256"
(cd "$work" && "$WINE" "$dir/LumaDirect.exe" --upgrade)
launched 2
cmp "$dir/LumaDirect.exe" "$work/target/native/LumaDirect.exe"
cmp "$dir/THIRD_PARTY.txt" "$work/target/THIRD_PARTY.txt"
for name in LumaDirect.exe Uninstall.exe THIRD_PARTY.txt;do cp "$dir/$name" "$work/$name";done
package 3
code=0
"$WINE" "$setup" /S /LUMAUPDATE=0 || code=$?
test "$code" = 2
launched 2
for name in LumaDirect.exe Uninstall.exe THIRD_PARTY.txt; do cmp "$work/$name" "$dir/$name";done
# Force a failure after the first two files have actually been replaced.
sed -i '' '/!insertmacro UpdateSlot "Uninstall.exe"/a\
    Goto updateFailed
' "$work/packaging/windows.nsi"
package 4
code=0
"$WINE" "$setup" /S /LUMAUPDATE=0 || code=$?
test "$code" = 2
launched 2
for name in LumaDirect.exe Uninstall.exe THIRD_PARTY.txt; do cmp "$work/$name" "$dir/$name";done
"$WINE" reg query "$prefs" | cmp - "$work/before"
test "$(cat "$dir/Personal.txt")" = user
[[ $(ls -A "$dir" | wc -l) -eq 4 ]]
rm "$dir/Personal.txt"
"$WINE" "$dir/Uninstall.exe" /S
for i in {1..100};do [[ ! -d "$dir" ]] && break;sleep .1;done
test ! -d "$dir"
echo 'PASS Windows in-place update, relaunch, failed self-check, rollback, settings, DPAPI, trusted peer and custom Unicode path'
if [[ ${1:-} == --live-ui ]]; then
    # Opt-in live check against GitHub. Keep discovery disabled in the disposable profile.
    unset LUMA_TEST_OFFLINE
    x86_64-w64-mingw32-clang++ -Wall -Wextra -Werror -std=c++20 -static -s -municode \
        tests/windows-update-ui.cpp -o "$work/exercise.exe"
    "$WINE" "dist/Luma-Direct-$version-Windows-x64-Setup.exe" /S
    "$WINE" reg add "$prefs" /v AutoDiscover /t REG_DWORD /d 0 /f >/dev/null
    "$WINE" "$work/exercise.exe" "C:\\users\\$user\\AppData\\Local\\Programs\\Luma Direct\\LumaDirect.exe"
    "$WINE" "$home/AppData/Local/Programs/Luma Direct/Uninstall.exe" /S
fi
