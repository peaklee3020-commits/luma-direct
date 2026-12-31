#!/bin/bash
# Exercise capture scheduling and buffer ownership with synthetic pixels only.
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/env.sh
ulimit -c 0
mkdir -p target
/usr/bin/clang++ -std=c++20 -fobjc-arc -O2 -Wall -Wextra -Werror tests/mac-capture.mm \
    -framework CoreFoundation -framework CoreVideo -o target/test-mac-capture
target/test-mac-capture
