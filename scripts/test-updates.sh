#!/bin/bash
# Offline integration across the Node signer, Rust verifier and C++ updater.
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/env.sh
stage=$(mktemp -d)
trap 'rm -rf "$stage"' EXIT
mkdir -p "$stage/app/"{scripts,packaging,core/src} "$stage/assets" target
export LUMA_PUBLISHER="$stage/keys"
cp scripts/update-sign.mjs "$stage/app/scripts/"
cp core/src/update.rs "$stage/app/core/src/"
cp Cargo.lock "$stage/app/"
(
cd "$stage/app"
cat > Cargo.toml <<'CARGO'
[package]
name = "test-updater"
version = "2.0.0"
edition = "2021"
[lib]
path = "core/src/update.rs"
crate-type = ["staticlib"]
[dependencies]
ring = "0.17"
serde_json = "1"
CARGO
node scripts/update-sign.mjs init
cd ../assets
python3 - <<'PY'
import hashlib, json, pathlib
assets = []
def write(name, data):
    pathlib.Path(name).write_bytes(data)
    assets.append(dict(name=name, size=len(data), state='uploaded'))
lines = []
for kind in ('macOS-Universal.dmg','Windows-x64-Setup.exe','Windows-x64-Display-Setup.exe',
             'Source.tar.gz','Quality.html','Display-Check-Windows-x64.zip'):
    name = 'Luma-Direct-2.0.0-' + kind
    write(name, name.encode())
    lines.append(hashlib.sha256(name.encode()).hexdigest() + '  ' + name + '\n')
write('SHA256SUMS-2.0.0.txt', ''.join(lines).encode())
assets.append(dict(name='SHA256SUMS-2.0.0.txt.sig', size=64, state='uploaded'))
pathlib.Path('metadata').write_text(json.dumps(dict(tag_name="v2.0.0",draft=False,prerelease=False,assets=assets)))
PY
node ../app/scripts/update-sign.mjs sign SHA256SUMS-2.0.0.txt
node ../app/scripts/update-sign.mjs verify SHA256SUMS-2.0.0.txt
echo "wrong" >> Luma-Direct-2.0.0-Source.tar.gz
if node ../app/scripts/update-sign.mjs verify SHA256SUMS-2.0.0.txt >/dev/null 2>&1; then exit 1; fi
sed -i '' 's/version = "2.0.0"/version = "1.9.0"/' ../app/Cargo.toml
)
target="$PWD/target/updater-test"
cargo build --quiet --manifest-path "$stage/app/Cargo.toml" --offline --target-dir "$target"
/usr/bin/clang++ -std=c++20 -O1 -Wall -Wextra -Werror tests/updates.cpp "$target/debug/libtest_updater.a" \
    -framework Security -o "$stage/test"
(cd "$stage/assets" && "$stage/test")
