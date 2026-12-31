#!/bin/bash
# No application startup or access to the actual desktop.
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/env.sh
: "${WINE:?Supply Wine with a private test prefix}"
[[ "${WINEPREFIX:-}" == "$PWD/.tools/"* ]] || { echo 'Use a private Wine test prefix under .tools';exit 1; }
export WINEDEBUG=-all MVK_CONFIG_LOG_LEVEL=0 WINEDLLOVERRIDES="winemenubuilder.exe=d;mscoree,mshtml="
mkdir -p target
tmp=$(mktemp -d "$PWD/target/heartbeat.XXXXXXXX")
trap 'rm -f "$tmp/mac.jsonl" "$tmp/win.jsonl"; rmdir "$tmp"' EXIT
args=(test --lib --locked --no-run --message-format=json-render-diagnostics)
cargo "${args[@]}" >"$tmp/mac.jsonl"
cargo "${args[@]}" --release --target x86_64-pc-windows-gnullvm >"$tmp/win.jsonl"
python3 tests/heartbeat-pair.py "$tmp/mac.jsonl" "$tmp/win.jsonl"
