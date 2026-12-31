#!/bin/bash
# Package the pinned, unmodified vendor payload. Building does not run it.
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/env.sh
version=26.12.3
archive_sha=9238068c6288e05445381e7bfb111d71e1a554d44f5f9293d5156d181c83c066
base="https://github.com/VirtualDrivers/Virtual-Display-Driver/releases/download/$version"
archive=".tools/display-driver/$version-x64.zip"
out=dist/Luma-Direct-0.4.16-Windows-x64-Display-Setup.exe
mkdir -p .tools/display-driver target/display-driver dist
if [[ ! -s "$archive" ]]; then
    partial=$(mktemp "$archive.XXXXXX")
    trap 'rm -f "$partial"' EXIT
    curl -fsSL --proto '=https' --proto-redir '=https' --retry 3 \
        "$base/VirtualDisplayDriver-x64.Driver.Only.zip" -o "$partial"
    echo "$archive_sha  $partial" | shasum -a 256 -c -
    mv "$partial" "$archive"
fi
echo "$archive_sha  $archive" | shasum -a 256 -c -
python3 - "$archive" <<'PY'
from pathlib import Path
from hashlib import sha256
from zipfile import ZipFile
import re, sys
inputs = re.findall(r'\{(20[123]), L"(MttVDD\.\w+)", (\d+), L"([a-f0-9]{64})"',
                    Path('packaging/windows-display/payload.hpp').read_text())
assert [x[1] for x in inputs] == ['MttVDD.inf','MttVDD.dll','MttVDD.cat']
with ZipFile(sys.argv[1]) as z:
    for key,name,length,digest in inputs:
        data = z.read(name)
        if len(data) != int(length) or sha256(data).hexdigest() != digest:
            raise SystemExit('Unexpected virtual display payload: ' + name)
        Path('target/display-driver', name).write_bytes(data)
PY
rc=${WIN_RC:-x86_64-w64-mingw32-windres}
cxx=${WIN_CXX:-x86_64-w64-mingw32-clang++}
(cd packaging/windows-display && "$rc" --codepage=65001 -i setup.rc -o ../../target/display-driver/setup.o)
"$cxx" -std=c++20 -D_WIN32_WINNT=0x0A00 -municode -mwindows -static -s -O2 \
    -Wall -Wextra -Werror -ffunction-sections -fdata-sections \
    -Wl,--gc-sections,--dynamicbase,--nxcompat,--high-entropy-va,--dependent-load-flag=0x800 \
    packaging/windows-display/setup.cpp target/display-driver/setup.o \
    -lsetupapi -lnewdev -ladvapi32 -lbcrypt -luser32 -lgdi32 -lkernel32 -o "$out"
python3 - "$out" <<'PY'
from pathlib import Path
import sys
exe = Path(sys.argv[1]).read_bytes()
for data in [*Path('target/display-driver').glob('MttVDD.*'),
             Path('packaging/windows-display/LICENSE-MttVDD.txt'), Path('LICENSE')]:
    assert data.read_bytes() in exe, data
assert b'level="requireAdministrator"' in exe
print('PASS embedded display installer payload, license and administrator manifest')
PY
