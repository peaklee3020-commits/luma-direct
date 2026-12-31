#!/bin/bash
# Install the same project-local toolchain used for the Apple Silicon build.
# No sudo, system installer, changes to the login shell, or global packages.
set -euo pipefail
cd "$(dirname "$0")/.."
if [[ $(uname -m) != arm64 || $(uname -s) != Darwin ]];then
    echo 'The bootstrap packages are for macOS on Apple Silicon. See docs/BUILD.md for other hosts.' >&2
    exit 1
fi
xcrun --show-sdk-path >/dev/null
mkdir -p .tools
download() {
    local name=$1 url=$2 sha=$3
    if [[ ! -f ".tools/$name" ]];then
        curl --fail --silent --show-error --location --retry 3 "$url" -o ".tools/$name.part"
        mv ".tools/$name.part" ".tools/$name"
    fi
    echo "$sha  .tools/$name" | shasum -a 256 -c -
}
if [[ ! -x .tools/cargo/bin/rustc ]];then
    download rustup-init https://static.rust-lang.org/rustup/archive/1.29.4/aarch64-apple-darwin/rustup-init \
        217d1f3386b158fa54c14e234bf59b060abfb955d511e2603e94ace0467796f8
    chmod +x .tools/rustup-init
    CARGO_HOME="$PWD/.tools/cargo" RUSTUP_HOME="$PWD/.tools/rustup" .tools/rustup-init -y --no-modify-path \
        --default-toolchain 1.101.0 --profile minimal --component rustfmt,clippy --target x86_64-apple-darwin,x86_64-pc-windows-gnullvm
fi
if [[ ! -x .tools/llvm/bin/x86_64-w64-mingw32-clang ]];then
    download llvm.tar.xz https://github.com/mstorsjo/llvm-mingw/releases/download/20261215/llvm-mingw-20261215-ucrt-macos-universal.tar.xz \
        b4351e7d29b9b0a706802a29e9006b0c617e06608d8d781d521d463c783bf46c
    mkdir -p .tools/llvm
    tar -xf .tools/llvm.tar.xz -C .tools/llvm --strip-components 1
fi
bottle(){
    local dest=$1 formula=$2 sha=$3
    [[ -x ".tools/$dest/bin/$formula" ]] && return 0
    curl --fail --silent --show-error --location --retry 3 -H 'Authorization: Bearer QQ==' \
        "https://ghcr.io/v2/homebrew/core/$formula/blobs/sha256:$sha" -o ".tools/$dest.tar.gz"
    echo "$sha  .tools/$dest.tar.gz"|shasum -a 256 -c -
    mkdir -p ".tools/$dest"
    tar -xf ".tools/$dest.tar.gz" --strip-components 2 -C ".tools/$dest"
}
bottle nsis makensis e7c507dc02c50a630db44948fc68ff4dea7c2bae64592d96d134952c2624ddc1
bottle nasm nasm 23bc78cddac86f63a7b19cb0766614a868e0d356dc2091d0f789027c4809a75a
source scripts/env.sh
rustc --version
makensis -VERSION
echo
nasm -v
scripts/prepare-h264.sh
scripts/prepare-opus.sh
