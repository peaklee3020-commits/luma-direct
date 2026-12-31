#!/bin/bash
# Requires locally built macOS and Win64 release archives, OpenH264 and Wine.
# Does not build Rust, fetch dependencies or use the desktop application's vault.
set -euo pipefail
cd "$(dirname "$0")/.."
if [[ -z "${WINE:-}" && -f .tools/wine-env ]]; then
    source .tools/wine-env
fi
source scripts/env.sh
: "${WINE:?Supply the path to a local Wine binary}"
work="$PWD/.tools/display-bridge"
export WINEPREFIX="$work/prefix" WINEARCH=win64 WINEDEBUG=-all MVK_CONFIG_LOG_LEVEL=0
export TMPDIR="$work/tmp"
mkdir -p "$WINEPREFIX" "$TMPDIR"
[[ "$(cd "$WINEPREFIX" && pwd -P)" = "$work/prefix" ]] || exit 3
ulimit -c 0
if [[ "${1:-}" != --run ]]; then
    /usr/bin/clang++ -std=c++20 -Wall -Wextra -Werror -O2 -fobjc-arc \
        tests/display-bridge-host.mm native/mac/codec.mm target/release/libluma_direct.a \
        -framework Foundation -framework CoreMedia -framework CoreVideo -framework VideoToolbox \
        -framework CoreGraphics -framework CoreText \
        -framework Security -framework SystemConfiguration -o "$work/host"
    # The viewer includes gpu.cpp with a memory-only presentation sink.
    x86_64-w64-mingw32-clang++ -I"$OPENH264/codec/api" -std=c++20 -Wall -Wextra -Werror -O2 \
        -D_WIN32_WINNT=0x0A00 -static -s -ffunction-sections -Wl,--gc-sections \
        tests/display-bridge-win.cpp native/windows/{codec,soft,stream}.cpp "$OPENH264/libopenh264.a" \
        target/x86_64-pc-windows-gnullvm/release/libluma_direct.a -ld3d11 -ldxgi -ldxguid -lmfplat -lmfuuid -lmf \
        -lwmcodecdspuuid -lwinmm -lole32 -loleaut32 -luuid -lgdi32 -lws2_32 -luserenv -lbcrypt -lntdll \
        -ladvapi32 -lcrypt32 -liphlpapi -lsecur32 -lkernel32 -lshell32 -o "$work/viewer.exe"
fi
imports=$(llvm-readobj --coff-imports "$work/viewer.exe")
for name in SendInput SetWindowsHookEx OpenClipboard SetClipboardData BitBlt GetPixel CreateDXGIFactory1 \
            D3D11CreateDevice EnumDisplayDevices ChangeDisplaySettings; do
    [[ "$imports" != *"Symbol: $name"* ]] || { echo "Unexpected viewer import $name" >&2; exit 1; }
done
python3 -u - "$WINE" "$work" <<'PY'
import pathlib, secrets, select, subprocess, sys, time

wine, work = sys.argv[1], pathlib.Path(sys.argv[2])
for edge in ('2560', '3840'):
    for transport in ('quic', 'tcp'):
        port = subprocess.check_output([sys.executable, 'scripts/loopback-port.py'], text=True).strip()
        pin = str(10000000 + secrets.randbelow(90000000))
        args = [port, transport, edge, pin]
        print(f'Bridge started, {transport} / {edge}')
        host = subprocess.Popen(['./host', *args], cwd=work, stdout=subprocess.PIPE, text=True)
        viewer = None
        try:
            if not select.select([host.stdout], [], [], 10)[0] or host.stdout.readline().strip() != 'READY':
                raise SystemExit('Synthetic loopback listener did not become ready')
            viewer = subprocess.Popen([wine, 'viewer.exe', *args], cwd=work)
            deadline = time.monotonic() + 65
            while host.poll() is None or viewer.poll() is None:
                if host.poll() or viewer.poll() or time.monotonic() > deadline:
                    raise SystemExit(f'Bridge failed (host={host.poll()}, viewer={viewer.poll()})')
                time.sleep(.03)
            if host.returncode or viewer.returncode:
                raise SystemExit(f'Bridge failed (host={host.returncode}, viewer={viewer.returncode})')
        finally:
            for process in (viewer, host):
                if process and process.poll() is None:
                    process.kill()
                    process.wait()
            print(host.stdout.read(), end='')
PY
