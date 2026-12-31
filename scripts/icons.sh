#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p target/icons/Luma.iconset assets
/usr/bin/clang++ -std=c++20 -fobjc-arc scripts/icon.mm -framework AppKit -o target/icons/gen
target/icons/gen
for i in 16 32 128 256 512; do
    cp target/icons/$i.png "target/icons/Luma.iconset/icon_${i}x${i}.png"
    cp target/icons/$((2*i)).png "target/icons/Luma.iconset/icon_${i}x${i}@2x.png"
done
iconutil -c icns target/icons/Luma.iconset -o assets/Luma.icns
python3 - <<'PY'
from pathlib import Path
import struct
sizes=[16,32,64,128,256]
payload=b''
hdr=struct.pack('<HHH',0,1,len(sizes))
for size in sizes:
    data=Path('target/icons/%d.png'%size).read_bytes()
    hdr+=struct.pack('<BBBBHHII',size%256,size%256,0,0,1,32,len(data),6+16*len(sizes)+len(payload))
    payload+=data
Path('assets/Luma.ico').write_bytes(hdr+payload)
PY
