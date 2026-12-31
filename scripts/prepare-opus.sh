#!/bin/bash
# Build the pinned upstream Opus library without installing to the host.
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/env.sh
root="$OPUS_ROOT"
mkdir -p "$root"
src="$root/opus-1.6.1"
if [[ ! -x "$src/configure" ]];then
    file="$src.tar.gz"
    if [[ ! -s "$file" ]];then
        curl -fsSL --retry 3 https://downloads.xiph.org/releases/opus/opus-1.6.1.tar.gz -o "$file.part"
        mv "$file.part" "$file"
    fi
    echo "6ffcb593207be92584df15b32466ed64bbec99109f007c82205f0194572411a1  $file"|shasum -a 256 -c -
    tar -xzf "$file" -C "$root"
fi
build() {
    local arch=$1 dir="$root/opus-build-$1"
    [[ -s "$dir/.libs/libopus.a" && -f "$dir/.relative-source" ]] && return 0
    mkdir -p "$dir"
    echo "Building Opus $arch"
    (
        cd "$dir"
        local host
        export CFLAGS="-O3 -DNDEBUG -fvisibility=hidden -ffunction-sections -fdata-sections"
        if [[ "$arch" == win ]];then
            host=x86_64-w64-mingw32
            export CC="$host-clang" AR="$host-ar" RANLIB="$host-ranlib" NM="$host-nm" STRIP="$host-strip"
        else
            host="$arch-apple-darwin"
            [[ "$arch" == arm64 ]] && host=aarch64-apple-darwin
            export PATH=/usr/bin:/bin:/usr/sbin:/sbin
            export CC=/usr/bin/clang AR=/usr/bin/ar RANLIB=/usr/bin/ranlib
            export CFLAGS="$CFLAGS -arch $arch -mmacosx-version-min=13.0"
            export LDFLAGS="-arch $arch"
        fi
        # Opus embeds __FILE__ in diagnostics. Configure with a relative
        # source tree to keep the builder's paths out of both installers.
        ../opus-1.6.1/configure --host="$host" --disable-shared --enable-static --disable-doc --disable-extra-programs
        # Invalidate objects in caches produced with an absolute srcdir.
        make -j5 -W config.h libopus.la
    ) > "$dir/build.log" 2>&1 || { tail -n25 "$dir/build.log" >&2;exit 1; }
    test -s "$dir/.libs/libopus.a"
    touch "$dir/.relative-source"
}
if [[ "${1:-all}" != win ]];then build arm64;build x86_64;fi
if [[ "${1:-all}" != mac ]];then build win;fi
