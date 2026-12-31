#!/bin/bash
# Exercise vnode notifications with generated files only, without Finder or a pasteboard.
set -euo pipefail
cd "$(dirname "$0")/.."
ulimit -c 0
scratch="$(mktemp -d "${TMPDIR:-/tmp}/luma-clipboard-move.XXXXXXXX")"
trap 'rm -rf -- "$scratch"' EXIT
export TMPDIR="$scratch" CLANG_MODULE_CACHE_PATH="$scratch/modules" MACOSX_DEPLOYMENT_TARGET=13.0
/usr/bin/clang++ -std=c++20 -fobjc-arc -O2 -Wall -Wextra -Werror tests/mac-clipboard-move.mm \
    -framework Foundation -o "$scratch/move"
mkdir "$scratch/fixture"
HOME="$scratch/fixture" CFFIXED_USER_HOME="$scratch/fixture" "$scratch/move" "$scratch/fixture"
