#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/../dist"
# Only release artifacts belong in the manifest, even if Finder has made
# another copy of an installer in this directory.
name=Luma-Direct-0.4.16
files=()
for suffix in macOS-Universal.dmg Windows-x64-Setup.exe Windows-x64-Display-Setup.exe Source.tar.gz Quality.html Display-Check-Windows-x64.zip; do
    if [[ -f "$name-$suffix" ]]; then
        files+=("$name-$suffix")
    fi
done
[[ ${#files[@]} -gt 0 ]]
shasum -a 256 "${files[@]}" > SHA256SUMS.txt
shasum -a 256 -c SHA256SUMS.txt
cp SHA256SUMS.txt SHA256SUMS-0.4.16.txt
