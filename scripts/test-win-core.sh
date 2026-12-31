#!/bin/bash
# Exercise the Windows build of the Rust core using only local test sockets.
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/env.sh
: "${WINE:?Set WINE to the Wine executable}"
[[ "${WINEPREFIX:-}" == "$PWD/.tools/"* ]] || { echo 'Use a private Wine prefix inside .tools';exit 1; }
export WINEDEBUG=-all MVK_CONFIG_LOG_LEVEL=0 WINEDLLOVERRIDES="winemenubuilder.exe=d;mscoree,mshtml="
mkdir -p target
cargo test --locked --release --target x86_64-pc-windows-gnullvm --no-run \
    --message-format=json-render-diagnostics >target/windows-core-tests.jsonl
exe=$(python3 - <<'PY'
import json
from pathlib import Path
with Path('target/windows-core-tests.jsonl').open() as lines:
    tests = [Path(entry['executable']) for entry in map(json.loads, lines)
             if entry.get('executable') and entry.get('profile', {}).get('test')]
assert len(tests) == 1
print(tests[0].relative_to(Path.cwd()))
PY
)
"$WINE" "$exe" --test-threads=1 --nocapture
