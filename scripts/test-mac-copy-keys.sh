#!/bin/bash
# Loopback Rust sessions and in-memory event/pasteboard fixtures only.
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/env.sh
ulimit -c 0
export CARGO_HOME="${CARGO_HOME:-$HOME/.cargo}" RUSTUP_HOME="${RUSTUP_HOME:-$HOME/.rustup}"
export CARGO_TARGET_DIR="${CARGO_TARGET_DIR:-$PWD/target}"
dir="$CARGO_TARGET_DIR/mac-copy-keys"
export HOME="$dir/home" TMPDIR="$dir/tmp"
mkdir -p "$HOME" "$TMPDIR"
compiler=(/usr/bin/clang++ -std=c++20 -fobjc-arc -O2 -Wall -Wextra -Werror -I"$OPUS_INCLUDE")
"${compiler[@]}" -c tests/mac-copy-keys.mm -o "$dir/keys.o"
# Audit the production input and pasteboard translation unit before linking.
forbidden='CG(Display[A-Z]|Event|GetActiveDisplay|MainDisplay|Preflight|Request|VirtualDisplay|Configure|BeginDisplay|CompleteDisplay|CancelDisplay)|AXIsProcess'
forbidden+='|NSClassFromString|TIS[A-Z]|objc_getClass|objc_lookUpClass|dlopen|dlsym'
forbidden+='|OBJC_CLASS_\$_(SC|NSEvent|NSPasteboard|NSApplication)'
/usr/bin/nm -u "$dir/keys.o" >"$dir/imports"
if grep -E "_($forbidden)" "$dir/imports"; then
    echo 'Refusing to run with unmocked input, display, clipboard or permission APIs' >&2
    exit 1
fi
cargo build --offline --locked --release --lib
"${compiler[@]}" "$dir/keys.o" native/mac/codec.mm "$CARGO_TARGET_DIR/release/libluma_direct.a" \
    -framework Foundation -framework CoreGraphics -framework CoreText -framework ImageIO -framework CoreMedia \
    -framework CoreVideo -framework VideoToolbox -framework Security -framework SystemConfiguration \
    -o "$dir/keys"
"$dir/keys"
