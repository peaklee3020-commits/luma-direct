#!/bin/bash
# Render AppKit views offscreen using fixture addresses and a memory vault.
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/env.sh
out=${1:-target/mac-ui-preview}
mkdir -p "$out/target"
out=$(cd "$out" && pwd)
work=$(mktemp -d "$out/.preview.XXXXXXXX")
trap 'rm -rf "$work"' EXIT
mkdir -p "$work/home" "$work/temp"
archive=target/release/libluma_direct.a
opus="$OPUS_ROOT/opus-build-$(uname -m)/.libs/libopus.a"
# Keep the C interface in sync when switching tags in the same checkout.
cargo build --locked --release
if [[ ! -f "$opus" ]]; then scripts/prepare-opus.sh mac; fi
/usr/bin/clang++ -std=c++20 -O1 -fobjc-arc -Wall -Wextra -I"$OPUS_INCLUDE" tests/mac-ui.mm \
  native/mac/{audio,clipboard,canvas,codec}.mm "$opus" "$archive" -framework AppKit \
  -framework AVFoundation -framework QuartzCore -framework Carbon -framework ImageIO \
  -framework CoreMedia -framework AudioToolbox -framework CoreAudio -framework Security \
  -framework ApplicationServices -framework CoreVideo -framework VideoToolbox \
  -framework SystemConfiguration -o "$work/preview"
imports=$(/usr/bin/nm -u "$work/preview")
if [[ "$imports" == *_SecItem* || "$imports" == *_CGEventPost* ]]; then
    echo "Unexpected keychain or input injection call in preview."
    exit 1
fi
cd "$out"
HOME="$work/home" CFFIXED_USER_HOME="$work/home" TMPDIR="$work/temp" LUMA_TEST_OFFLINE=1 "$work/preview"
for name in files files-ready files-empty settings ui update narrow nearby vpn vpn-narrow vault-unavailable sharing duplex duplex-narrow web web-sharing \
            session-settings session-settings-narrow session-web session-files session-access session-return display-tabs; do
    test -s "target/mac-$name.png"
done
echo "PASS macOS offscreen dashboard previews in $out/target"
