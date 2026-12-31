#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/env.sh
mkdir -p dist target/native
mode=${1:-all}
if [[ "$mode" != all && "$mode" != mac && "$mode" != win ]];then echo 'usage: package.sh [all|mac|win]' >&2;exit 2;fi
if [[ "$mode" != mac ]];then scripts/prepare-h264.sh;fi
scripts/prepare-opus.sh "$mode"
python3 scripts/notices.py
if [[ "$mode" != win ]]; then
    cargo build --release --locked
    if [[ "$(uname -m)" == arm64 ]];then
        cargo build --release --target x86_64-apple-darwin --locked
    else
        cargo build --release --target aarch64-apple-darwin --locked
    fi
    for a in arm64 x86_64;do scripts/link-mac.sh "$a" "target/native/mac-$a";done
    root="target/dmg"
    contents="$root/Luma Direct.app/Contents"
    mkdir -p "$contents"/{MacOS,Resources}
    cp packaging/Info.plist "$contents/"
    cp assets/Luma.icns LICENSE target/THIRD_PARTY.txt "$contents/Resources/"
    lipo -create target/native/mac-{arm64,x86_64} -output "$contents/MacOS/LumaDirect"
    /usr/bin/strip -x "$contents/MacOS/LumaDirect"
    ln -sfn /Applications "$root/Applications"
    plutil -lint "$contents/Info.plist"
    codesign --force --sign "${MAC_IDENTITY:--}" --options runtime "$root/Luma Direct.app"
    codesign --verify --deep --strict --verbose=2 "$root/Luma Direct.app"
    lipo "$contents/MacOS/LumaDirect" -verify_arch arm64 x86_64
    dmg="dist/Luma-Direct-0.4.16-macOS-Universal.dmg"
    hdiutil create -ov -volname "Luma Direct" -fs HFS+ -format UDZO -srcfolder "$root" "$dmg"
    hdiutil verify "$dmg"
fi
if [[ "$mode" != mac ]]; then
    cargo build --release --target x86_64-pc-windows-gnullvm --locked
    scripts/link-win.sh
    scripts/build-display-driver.sh
    makensis -V2 packaging/windows.nsi
fi
scripts/checksums.sh
ls -lh dist
