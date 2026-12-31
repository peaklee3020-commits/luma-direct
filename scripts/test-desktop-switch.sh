#!/bin/bash
# Default test is entirely in memory. --webrtc adds the real encoder and
# transport on a private loopback session with a disposable Chrome profile.
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/env.sh
ulimit -c 0
dir="$PWD/target/desktop-switch"
export CARGO_HOME="${CARGO_HOME:-$HOME/.cargo}" RUSTUP_HOME="${RUSTUP_HOME:-$HOME/.rustup}"
export HOME="$dir/home" TMPDIR="$dir/tmp" CARGO_TARGET_DIR="$PWD/target"
mkdir -p "$HOME" "$TMPDIR"
mode=${1:-}
case "$mode" in
    '') name=desktop-switch; source_file=tests/mac-desktop-switch.mm ;;
    --webrtc|--build-webrtc) name=desktop-wire; source_file=tests/desktop-fixture-wire.mm ;;
    *) echo "usage: $0 [--webrtc|--build-webrtc]" >&2; exit 2 ;;
esac
bin="$dir/$name"
compiler=(/usr/bin/clang++ -std=c++20 -fobjc-arc -O2 -Wall -Wextra -Werror -I"$OPUS_INCLUDE")
frameworks=(-framework Foundation -framework CoreGraphics -framework CoreVideo -framework CoreMedia -framework CoreText)
"${compiler[@]}" -c "$source_file" -o "$bin.o"

# Check the translation unit containing the production desktop implementation
# before linking. The optional Rust static library itself uses dynamic loading.
forbidden='CG(Display[A-Z]|Event|GetActiveDisplay|GetOnlineDisplay|MainDisplay|Preflight|Request|VirtualDisplay|Configure|BeginDisplay|CompleteDisplay|CancelDisplay)|AXIsProcess'
forbidden+='|IOPM|NSClassFromString|TIS[A-Z]|objc_getClass|objc_lookUpClass|dlopen|dlsym|OBJC_CLASS_\$_(SC|NSEvent|NSApplication)'
if [[ -z "$mode" ]]; then forbidden+='|ld_'; fi
/usr/bin/nm -u "$bin.o" >"$bin.imports"
if grep -E "_($forbidden)" "$bin.imports"; then
    echo 'Refusing to run with an unmocked display, input or permission API' >&2
    exit 1
fi
if [[ -z "$mode" ]]; then
    /usr/bin/clang++ "$bin.o" "${frameworks[@]}" -o "$bin"
    "$bin"
else
    cargo build --offline --locked --release --lib
    "${compiler[@]}" "$bin.o" native/mac/codec.mm "$CARGO_TARGET_DIR/release/libluma_direct.a" \
        "${frameworks[@]}" -framework VideoToolbox -framework Security -framework SystemConfiguration -o "$bin"
    if [[ "$mode" == --webrtc ]]; then node tests/desktop-fixture-wire.mjs "$bin"; fi
fi
