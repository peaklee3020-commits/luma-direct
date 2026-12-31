#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/env.sh
if [[ -f "$OPENH264/libopenh264.a" && -f "$OPENH264/LICENSE" ]];then exit 0;fi
mkdir -p .tools "$OPENH264"
artifact=.tools/openh264.tar.gz
if [[ ! -s "$artifact" ]];then
    curl -fsSL --retry 3 'https://codeload.github.com/cisco/openh264/tar.gz/refs/tags/v2.7.0' -o "$artifact.part"
    mv "$artifact.part" "$artifact"
fi
echo "5178775c8b440073e70920e97d195efff721c0e56d0a78cc82c919e95d54924d  $artifact" | shasum -a 256 -c -
tar xf "$artifact" -C "$OPENH264" --strip-components 1 --exclude '*/res/*'
make -C "$OPENH264" -j6 OS=mingw_nt ARCH=x86_64 ASM=nasm CXX=x86_64-w64-mingw32-clang++ \
    CC=x86_64-w64-mingw32-clang AR=x86_64-w64-mingw32-ar libopenh264.a
