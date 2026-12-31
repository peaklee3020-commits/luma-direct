#!/bin/bash
# Mac uses a mock service. The Windows fixture substitutes a test directory
# and simulated policy, and NSIS only sees shortcuts under that directory.
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/env.sh
mkdir -p target
tmp=$(mktemp -d "$PWD/target/login-test-XXXXXXXX")
trap 'rm -rf -- "$tmp"' EXIT
cxx=(/usr/bin/clang++ -mmacosx-version-min=13.0 -std=c++20 -Wall -Wextra -Werror -fobjc-arc)
"${cxx[@]}" tests/login-mac.mm -framework Foundation -o "$tmp/mock"
imports=$(/usr/bin/nm -u "$tmp/mock")
[[ "$imports" != *SMAppService* ]] || { echo 'Unexpected service management call in mock'; exit 1; }
"$tmp/mock"
# Compile and link the real symbols on both supported architectures. Never run.
for arch in arm64 x86_64; do
    "${cxx[@]}" -arch "$arch" -x objective-c++ - -framework Foundation -framework ServiceManagement \
        -o "$tmp/check-$arch" <<'CHECK'
#include "native/mac/login.hpp"
auto readLogin = &luma::loginState;
auto writeLogin = &luma::setLogin;
int main(){return readLogin && writeLogin ? 0 : 1;}
CHECK
done
[[ -n "${WINE:-}" ]] || exit 0
[[ "${WINEPREFIX:-}" == "$PWD/.tools/"* ]] || { echo 'Use a private Wine prefix inside .tools'; exit 1; }
export WINEDEBUG=-all WINEDLLOVERRIDES="winemenubuilder.exe=d;mscoree,mshtml="
x86_64-w64-mingw32-clang++ -std=c++20 -Wall -Wextra -Werror -static -x c++ - \
    -lshell32 -lole32 -luuid -ladvapi32 -o "$tmp/check-windows.exe" <<'CHECK'
#include "native/windows/login.hpp"
auto readLogin = &luma::loginState;
auto writeLogin = &luma::setLogin;
int main(){return readLogin && writeLogin ? 0 : 1;}
CHECK
fixture="$tmp/中文 目录"
mkdir "$fixture"
x86_64-w64-mingw32-clang++ -std=c++20 -O2 -Wall -Wextra -Werror -static -s tests/login-win.cpp \
    -lshell32 -lole32 -luuid -o "$fixture/LumaDirect.exe"
imports=$(llvm-readobj --coff-imports "$fixture/LumaDirect.exe")
[[ "$imports" != *SHGetKnownFolderPath* && "$imports" != *RegGetValueW* ]] || {
    echo 'Unexpected real profile lookup in mock'; exit 1;
}
"$WINE" "$fixture/LumaDirect.exe"
makensis -V2 "-DTEST_OUTPUT=$fixture/cleanup.exe" tests/login-cleanup.nsi
"$WINE" "$fixture/cleanup.exe"
[[ ! -e "$fixture/Startup/Luma Direct.lnk" && -s "$fixture/Foreign/Luma Direct.lnk" &&
    -s "$fixture/Other/Luma Direct.lnk" ]] || { echo 'Unexpected shortcut cleanup result' >&2;exit 1; }
echo 'PASS Windows cleanup removes only the original app shortcut'
