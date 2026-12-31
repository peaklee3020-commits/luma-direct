#!/bin/bash
# Optional standalone diagnostic. The production executables are not rebuilt.
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/env.sh
scripts/prepare-h264.sh
python3 scripts/notices.py
ulimit -c 0
out=target/display-check
mkdir -p "$out/target" dist
/usr/bin/clang++ -std=c++20 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined \
    tests/stripe-inspection.cpp -o "$out/inspect"
"$out/inspect"
/usr/bin/clang++ -std=c++20 -O2 -Wall -Wextra -Werror -fobjc-arc -x objective-c++ \
    tests/stripe-replay.cpp native/mac/codec.mm -framework Foundation -framework VideoToolbox \
    -framework CoreMedia -framework CoreVideo -o "$out/source"
(cd "$out" && ./source && ./source --hevc)
(cd tests && x86_64-w64-mingw32-windres --codepage=65001 -i display-check.rc -o "../$out/res.o")
cc=x86_64-w64-mingw32-clang++
flags=(-std=c++20 -O2 -ffunction-sections -fdata-sections -Wall -Wextra -Werror
       -D_WIN32_WINNT=0x0A00 -I"$OPENH264/codec/api")
# Only test files can inspect private renderer state.
"$cc" "${flags[@]}" -fno-access-control -c tests/display-check.cpp -o "$out/probe.o"
for unit in gpu codec soft; do
    "$cc" "${flags[@]}" -c "native/windows/$unit.cpp" -o "$out/$unit.o"
done
link=(-static -s -Wl,--gc-sections,--dynamicbase,--nxcompat,--high-entropy-va -municode
      "$out/"{res,gpu,codec,soft}.o "$OPENH264/libopenh264.a" -ld3d11 -ldxgi -ldxguid
      -lmfplat -lmfuuid -lmf -lwmcodecdspuuid -lwinmm -lole32 -loleaut32 -luuid -lgdi32)
exe=Luma-Display-Check.exe
"$cc" -mwindows "$out/probe.o" "${link[@]}" -o "$out/$exe"
llvm-readobj --coff-imports "$out/$exe" >"$out/imports.txt"
python3 - <<'PY'
from pathlib import Path
import re
out = Path('target/display-check')
imports = (out/'imports.txt').read_text().lower()
libraries = set(re.findall(r'\bname: (\S+\.dll)', imports))
assert {'user32.dll','d3d11.dll','mfplat.dll'} <= libraries, libraries
for lib in libraries:
    assert lib in {'kernel32.dll','gdi32.dll','user32.dll','ole32.dll','oleaut32.dll',
                   'd3d11.dll','dxgi.dll','mfplat.dll','mf.dll','winmm.dll','msvcrt.dll',
                   'ucrtbase.dll'} or lib.startswith('api-ms-win-crt-'), lib
for name in ('SendInput','OpenClipboard','GetClipboardData','SetClipboardData','SetWindowsHookEx',
             'GetAsyncKeyState','GetCursorInfo','GetWindowDC','GetDesktopWindow','CreateProcess',
             'GetKeyboardState','GetKeyState','RegisterRawInputDevices'):
    assert 'symbol: '+name.lower() not in imports, name
binary = (out/'Luma-Display-Check.exe').read_bytes()
for path in (Path.cwd(), Path.home()):
    for encoding in ('utf-8','utf-16le'):
        assert str(path).encode(encoding) not in binary
print('PASS restricted PE imports and local path audit')
PY
if [[ -n "${WINE:-}" ]]; then
    [[ "${WINEPREFIX:-}" == "$PWD/.tools/"* ]] || { echo "Expected private Wine prefix"; exit 1; }
    "$WINE" "$out/$exe" --verify
    "$cc" "${flags[@]}" -fno-access-control -c tests/display-check-ui.cpp -o "$out/smoke.o"
    "$cc" "$out/smoke.o" "${link[@]}" -o "$out/ui-test.exe"
    "$WINE" "$out/ui-test.exe"
    for f in "$out/"{done,start,color}.bmp; do
        /usr/bin/sips -s format png "$f" --out "${f%.bmp}.png" >/dev/null
    done
fi
python3 - <<'PY'
from pathlib import Path
from zipfile import ZipFile, ZIP_DEFLATED
import os, hashlib
out = Path('target/display-check')
exe = 'Luma-Display-Check.exe'
binary = (out/exe).read_bytes()
files = {
    exe: binary,
    'LICENSE.txt': Path('LICENSE').read_bytes(),
    'THIRD_PARTY.txt': Path('target/THIRD_PARTY.txt').read_bytes(),
    'README.txt': Path('docs/DISPLAY-CHECK.md').read_text().replace('\n','\r\n').encode('utf-8-sig'),
    'OPENH264-LICENSE.txt': (Path(os.environ['OPENH264'])/'LICENSE').read_bytes(),
    'SHA256SUMS.txt': (hashlib.sha256(binary).hexdigest()+'  '+exe+'\n').encode()
}
archive = Path('dist/Luma-Direct-0.4.15-Display-Check-Windows-x64.zip')
tmp = archive.with_suffix('.zip.part')
with ZipFile(tmp, 'w', compression=ZIP_DEFLATED, compresslevel=9) as z:
    for name, data in files.items():
        z.writestr(name, data)
with ZipFile(tmp) as z:
    assert set(z.namelist()) == set(files) and z.testzip() is None
    for name, data in files.items():
        assert z.read(name) == data
tmp.replace(archive)
print('PASS verified standalone archive', archive)
PY
scripts/checksums.sh
