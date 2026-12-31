#!/bin/bash
# Runs only synthetic media tests. No system-wide input or desktop capture.
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/env.sh
for module in tests/*.mjs; do node --check "$module"; done
cargo fmt --check
cargo clippy --locked --all-targets -- -D warnings
cargo clippy --locked --target x86_64-pc-windows-gnullvm -- -D warnings
cargo test --locked -- --nocapture
scripts/test-updates.sh
if [[ -x "${RCODESIGN:-.tools/rcodesign/rcodesign}" ]] || command -v rcodesign >/dev/null; then
    scripts/test-mac-signing.sh
fi
scripts/package.sh
scripts/test-mac.sh
scripts/test-mac-status.sh
scripts/test-mac-capture.sh
scripts/test-displays.sh
scripts/test-desktop-switch.sh
scripts/test-mac-copy-keys.sh
scripts/test-mac-clipboard-move.sh
scripts/test-retina-quality.sh
LUMA_TEST_EDGE=3840 LUMA_REQUIRE_EXACT=1 scripts/test-detail-link.sh --duration 12 --uplink 8 --cap 2
LUMA_TEST_EDGE=3840 LUMA_REQUIRE_SCROLL=1 scripts/test-detail-link.sh --run --article --border --duration 12 --cap 6 --uplink 120
LUMA_TEST_EDGE=3840 LUMA_REQUIRE_OPENING=1 scripts/test-detail-link.sh --run --article --border --duration 12 --uplink 4
LUMA_TEST_EDGE=3840 LUMA_REQUIRE_OPENING=1 scripts/test-detail-link.sh --run --article --border --duration 12 --uplink 4 --tcp
LUMA_TEST_EDGE=3840 LUMA_REQUIRE_OPENING=1 scripts/test-detail-link.sh --run --article --border --lead 164 --duration 24 --uplink 4
LUMA_TEST_EDGE=3840 LUMA_REQUIRE_OPENING=1 scripts/test-detail-link.sh --run --article --duration 24 --uplink 2
LUMA_TEST_EDGE=3840 LUMA_REQUIRE_OPENING=1 scripts/test-detail-link.sh --run --article --border --duration 24 --uplink 2
LUMA_TEST_EDGE=3840 LUMA_REQUIRE_SCROLL=1 scripts/test-detail-link.sh --run --article --border --duration 12 --rtt 24 --uplink 100 --rgb-hold 22
LUMA_TEST_EDGE=2560 LUMA_REQUIRE_EXACT=1 scripts/test-detail-link.sh --duration 12 --uplink 8 --tcp
scripts/test-appkit-shortcuts.sh
for edge in 2560 3840; do
    LUMA_BROWSER_EDGE=$edge scripts/test-desktop-switch.sh --webrtc
done
LUMA_TEST_DISPLAY_SLEEP=1 LUMA_BROWSER_EDGE=3840 scripts/test-desktop-switch.sh --webrtc
scripts/test-mac-references.sh
scripts/test-mac-transfer.sh
scripts/test-motion.sh
scripts/test-dashboard.sh
scripts/test-login.sh
scripts/test-keyboard.sh
scripts/test-text.sh
scripts/test-interop.sh
scripts/test-presence.sh
scripts/test-web-links.sh
node tests/browser-pixels.mjs
node tests/browser-gestures.mjs
node tests/browser.mjs --displays-only
swift tests/browser-webkit.swift
LUMA_BROWSER_REFRESH=1 LUMA_BROWSER_ROUTE=1 LUMA_BROWSER_CONTROLS=1 LUMA_BROWSER_DETAIL=1 LUMA_BROWSER_RECOVER=1 scripts/test-browser.sh
LUMA_BROWSER_PATHS=1 LUMA_BROWSER_PATHS_RETRY=1 LUMA_BROWSER_CONTROLS=1 scripts/test-browser.sh --run
LUMA_BROWSER_PATHS=1 LUMA_BROWSER_PATHS_LOSS=1 scripts/test-browser.sh --run
LUMA_BROWSER_SHAPED=1 LUMA_BROWSER_SOAK_SECONDS=10 scripts/test-browser.sh --run
for edge in 2560 3840; do
    LUMA_BROWSER_LATENCY=1 LUMA_BROWSER_EDGE=$edge scripts/test-browser.sh --run
done
scripts/test-features.sh
scripts/test-files.sh
scripts/test-host-ui.sh
scripts/verify-mac.sh
if [[ -n "${WINE:-}" ]];then
    : "${WINEPREFIX:?Set an isolated Wine test prefix}"
    scripts/test-win-core.sh
    scripts/test-win-clipboard-move.sh
    scripts/test-heartbeat-pair.sh
    scripts/test-win-viewer-input.sh --prebuilt
    scripts/test-bridge.sh
    scripts/test-display-bridge.sh
    scripts/test-win-display-recovery.sh
    LUMA_BROWSER_REFRESH=1 LUMA_BROWSER_ROUTE=1 LUMA_BROWSER_CONTROLS=1 LUMA_BROWSER_DETAIL=1 LUMA_BROWSER_RECOVER=1 scripts/test-browser-win.sh
    LUMA_BROWSER_PATHS=1 LUMA_BROWSER_PATHS_RETRY=1 scripts/test-browser-win.sh --run
    scripts/test-quality.sh
    scripts/test-win-swapchain.sh
    scripts/test-window-scale.sh
    scripts/test-software-decoder.sh
    node tests/quality-page.mjs
    scripts/test-stripe-replay.sh
    scripts/build-display-check.sh
    scripts/test-sustain.sh 35
    LUMA_SUSTAIN_EXPIRE=1 scripts/test-sustain.sh --run 35
    LUMA_SUSTAIN_ROUTED=1 LUMA_SUSTAIN_EDGE=3840 scripts/test-sustain.sh 35
    LUMA_SUSTAIN_STRICT=1 LUMA_SUSTAIN_EDGE=3840 scripts/test-sustain.sh --run 35
    for edge in 2560 3840; do
        LUMA_SUSTAIN_EDGE=$edge scripts/test-sustain.sh --response
    done
    LUMA_SUSTAIN_EDGE=3840 python3 tests/detail-link.py scripts/test-sustain.sh --response --uplink 8
    LUMA_SUSTAIN_EDGE=3840 python3 tests/detail-link.py scripts/test-sustain.sh --response --uplink 8 --tcp
    LUMA_SUSTAIN_EDGE=3840 python3 tests/detail-link.py scripts/test-sustain.sh --response --border --uplink 4
    LUMA_SUSTAIN_EDGE=3840 python3 tests/detail-link.py scripts/test-sustain.sh --response --border --uplink 4 --tcp
    for view in 1234x694 1920x1080; do
        LUMA_TEST_VIEW=$view LUMA_SUSTAIN_EDGE=3840 python3 tests/detail-link.py scripts/test-sustain.sh --response --rtt 24 --uplink 100
    done
    scripts/test-windows-update.sh
    scripts/verify-windows.sh --setup
    scripts/verify-windows.sh --stream
    scripts/verify-windows.sh --hd
    LUMA_TEST_PARK_VIEWER=1 scripts/verify-windows.sh --hd
else
    echo 'Wine not set. Windows execution and cross-platform media tests were skipped.'
fi
scripts/source-archive.sh
(cd dist && shasum -a 256 -c SHA256SUMS.txt)
