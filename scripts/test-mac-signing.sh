#!/bin/bash
# No changes to TCC, trust settings, or the installed app. Use two synthetic builds.
set -euo pipefail
cd "$(dirname "$0")/.."
umask 077
work=$(mktemp -d)
kc="$work/mock.keychain-db"
cleanup() {
    if [[ -f "$kc" ]];then security delete-keychain "$kc" || true;fi
    rm -rf "$work"
}
trap cleanup EXIT
export LUMA_PUBLISHER="$work/publisher"
unset MAC_IDENTITY
security list-keychains -d user > "$work/list"
security default-keychain > "$work/default"
scripts/mac-sign.sh init
if scripts/mac-sign.sh init >/dev/null 2>&1; then echo "Overwrote existing identity" >&2; exit 1; fi
for build in 1 2; do
    app="$work/$build/Luma Direct.app"
    mkdir -p "$app/Contents/MacOS"
    cp packaging/Info.plist "$app/Contents/"
    /usr/bin/plutil -replace CFBundleVersion -string "$build" "$app/Contents/Info.plist"
    /usr/bin/plutil -replace CFBundleShortVersionString -string "1.2.$((build + 1))" "$app/Contents/Info.plist"
    /usr/bin/clang++ -std=c++20 -Wno-deprecated-declarations -Wall -Wextra -DBUILD="$build" \
        -fobjc-arc tests/mac-update-identity.mm -framework Security -framework Foundation \
        -o "$app/Contents/MacOS/LumaDirect"
    scripts/mac-sign.sh sign "$app"
    codesign --verify --strict --all-architectures "$app"
    codesign -dr - "$app" 2>&1 | sed -n 's/^designated => //p' > "$work/req$build"
    codesign -dv --verbose=4 "$app" 2>&1 | sed -n 's/^CDHash=//p' > "$work/hash$build"
done
cmp "$work/req1" "$work/req2"
grep -q 'identifier "direct.luma.desktop"' "$work/req1"
grep -q 'certificate .* = H"' "$work/req1"
if cmp -s "$work/hash1" "$work/hash2"; then exit 1; fi
codesign --verify --strict "-R=$(cat "$work/req1")" "$app"
cp -R "$app" "$work/other.app"
export LUMA_PUBLISHER="$work/other"
scripts/mac-sign.sh init
scripts/mac-sign.sh sign "$work/other.app"
if codesign --verify --strict "-R=$(cat "$work/req1")" "$work/other.app" 2>/dev/null; then
    echo "Wrong signer accepted" >&2; exit 1
fi
hdiutil create -quiet -volname "Luma Update Test" -fs HFS+ -format UDZO -srcfolder "$work/2" "$work/test.dmg"
/usr/bin/clang++ -std=c++20 -Wall -Wextra -Werror -fobjc-arc tests/mac-update.mm \
    -framework Foundation -framework Security -o "$work/test"
old="$work/1/Luma Direct.app/Contents/MacOS/LumaDirect"
"$old" --fixture "$kc"
"$work/test" "$work/1/Luma Direct.app" "$app" "$work/other.app" "$work/test.dmg"
"$old" --fixture "$kc"
security delete-keychain "$kc"
echo 'The updated binary read a synthetic credential in the temporary keychain without an authorization prompt.'
printf 'changed' >> "$app/Contents/MacOS/LumaDirect"
if codesign --verify --strict "$app" 2>/dev/null; then echo "Tampering not rejected" >&2; exit 1; fi
security list-keychains -d user | cmp "$work/list" -
security default-keychain | cmp "$work/default" -
echo 'Two different builds share a designated requirement. A different signer and tampered bytes failed.'
