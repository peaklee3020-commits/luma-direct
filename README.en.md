<img src="assets/Luma.png" width="76" height="76" align="right" alt="Luma Direct">

# Luma Direct

**Use a Mac and a Windows PC as a single workstation.** Run the same application on each computer to share a desktop, control another machine or do both at once. A desktop or mobile browser can connect through a link issued by the host.

[Website](https://peaklee3020-commits.github.io/luma-direct/) · [English guide](https://peaklee3020-commits.github.io/luma-direct/english.html) · [中文](README.md) · [Release 0.4.16](https://github.com/peaklee3020-commits/luma-direct/releases/tag/v0.4.16) · [Documentation](docs/README.md) · [Security](SECURITY.md#english) · [License](LICENSE)

**[Roadmap](docs/ROADMAP.md)** · Native Android and iOS / iPadOS controllers and an optional self-hosted relay are planned. Mobile browser access is available today.

[Changelog](CHANGELOG.md) · [Report a bug](https://github.com/peaklee3020-commits/luma-direct/issues/new?template=bug_report.yml) · [Suggest a feature](https://github.com/peaklee3020-commits/luma-direct/issues/new?template=feature_request.yml) · [Contributing](CONTRIBUTING.md#english)

![The 0.4.16 dashboard with synthetic devices. One incoming session is active while other devices remain selectable.](docs/v416/mac-sharing.png)

## Where it helps

- **Read code across platforms.** On a Mac host, the 1440p and 4K profiles try to preserve the current desktop layout and text size using high-density rendering. Native clients can reuse unchanged pixels and send suitable updates as lossless RGB. Video and complex motion can use H.264 or HEVC.
- **Move between networks.** Start from a reachable LAN or VPN address. After authentication the peers can test alternative UDP paths and switch using measured latency and loss. The native client supports automatic fallback, UDP-only and TCP-only modes. No Luma account or central device directory is required.
- **Keep familiar shortcuts.** Windows Ctrl+C/V maps to Command+C/V on Mac. Press F7 to switch the remote input source. With permission on both devices, paste text, images, files and folders between Finder and Explorer. The two native endpoints support one incoming and one outgoing session at the same time.
- **Connect without installing a viewer.** Issue a revocable HTTPS link for WebRTC access from a phone or computer. The browser supports display switching, system audio, mouse, touch gestures and a virtual keyboard matching the host OS.
- **Stay connected during a display interruption.** The host retries capture and pauses input to the unavailable desktop. A Mac can request a temporary virtual primary display when no monitor is online. Windows needs an active physical or virtual desktop. A session can wake a monitor. OS sign-in, secure desktops and full system sleep still limit access.

## Download and connect

| Device | Download |
| --- | --- |
| Windows 10 / 11 x64 | [Setup, per user](https://github.com/peaklee3020-commits/luma-direct/releases/download/v0.4.16/Luma-Direct-0.4.16-Windows-x64-Setup.exe) |
| macOS 13 or newer on Apple Silicon or Intel | [Universal DMG](https://github.com/peaklee3020-commits/luma-direct/releases/download/v0.4.16/Luma-Direct-0.4.16-macOS-Universal.dmg) |
| Source and integrity | [Full source](https://github.com/peaklee3020-commits/luma-direct/releases/download/v0.4.16/Luma-Direct-0.4.16-Source.tar.gz) · [SHA-256 manifest](https://github.com/peaklee3020-commits/luma-direct/releases/download/v0.4.16/SHA256SUMS-0.4.16.txt) |

Since 0.4.17, macOS builds use a consistent local signing identity. The app has not been notarized by Apple. The Windows app and installers lack Authenticode signatures. Verify the source and checksum and follow your device policy. Use `shasum -a 256 <file>` on macOS or `Get-FileHash -Algorithm SHA256 <file>` in PowerShell. Compare the result with the entry for that exact filename.

1. Install the application on the host. On macOS drag it into Applications, launch it from there and grant Screen Recording and Accessibility for remote control. On Windows select a dedicated installation directory. The optional Windows display driver is only relevant when sharing a Windows desktop that lacks the requested display mode.
2. Select a sharing interface and click **开始共享** (Start sharing). The app UI is primarily Chinese. For an off-site connection, join a mutually reachable LAN or VPN first. An online indication is based on responses from the sharing service.
3. On the controller choose an online device or enter its IP, select **临时配对码** (temporary code), then **直连** (Connect). For your own host, configure **访问管理** (Access) for unattended use and optional startup at user login. It cannot unlock FileVault or sign into the OS for you.
4. For text, try 2K60 and **桌面原色增强** (desktop color enhancement) in **性能与键鼠** (Performance and input). F11 toggles full screen, F6 switches between fit and original pixels. The connection panel shows the received image size and the actual viewport.
5. Use **断开连接** (Disconnect) to end a session. Closing the main window keeps the app in the menu bar or tray. Quit from there before upgrading. macOS may request permissions again after a signature change.

### Browser and mobile

Create a link under **浏览器访问** (Browser access). View-only is the default. Enable mouse and keyboard access only for trusted users. Verify the self-signed HTTPS certificate fingerprint through a trusted channel. The full URL is a long-lived credential. Reopen the original link to reconnect. Disable, delete or regenerate it to revoke access.

In a control session, slide one finger to move the pointer, tap to left-click, double tap to right-click or hold to drag. Pinch to zoom and slide two fingers to scroll. Native apps are required for clipboard and file transfers. When enabled on both endpoints, newly copied content can be sent before paste. See [security guidance](SECURITY.md#english).

### Network boundaries

The default ingress preference is NetBird, then Tailscale, then LAN. Native sharing uses UDP and TCP 49327. Discovery uses UDP 49328. Browser access uses HTTPS 49329 and WebRTC over UDP 49330–49337. See the [complete port table](docs/GUIDE.zh-CN.md#端口和发现). Direct path checks can use Cloudflare STUN for public address mapping. It sees the source IP and port. A VPN relay may still carry traffic if direct connectivity fails. Luma does not add a third-party TURN service. WebRTC requires UDP. NAT, policy and browser privacy restrictions can prevent a direct path.

## Client updates

Version 0.4.17 introduces daily checks for stable GitHub releases. Open **检查更新** on the dashboard, in the macOS menu bar or from the Windows tray. Turn off the daily check here if you prefer manual checks. Checking sends no desktop content or credentials. Select **升级并重启** to download the matching package and restart. The client verifies the release signature and package digest. Active sessions defer installation. Your settings and trusted devices stay in the existing user profile.

For 0.4.16 and older, quit the app from the tray or menu bar and install over the existing copy once. Keep the same account and path. Do not uninstall first. On macOS, changing from an ad-hoc signature may require one more local grant for Keychain, screen recording and accessibility. See the [upgrade guide](docs/UPDATES.md).

## Performance evidence

The [0.4.16 performance report](docs/VERIFICATION-0.4.16.md) documents the environment, measurements and limitations. An offline [image comparison](https://github.com/peaklee3020-commits/luma-direct/releases/download/v0.4.16/Luma-Direct-0.4.16-Quality.html) lets you compare synthetic text rendered through the Windows pipeline with and without enhancement. At 1440p and 4K, the enhanced path reproduced all 180 RGB frames of that specific fixture exactly.

With a synthetic 4K host on macOS, a Windows receiver running under Wine, 24 ms simulated RTT, 100 Mbps and a 1080p viewport, 32 clicks had a median response of **52.03 ms** and p90 of **57.53 ms**. Timing ends at submission for display and excludes panel scanout. The result is specific to the fixture. Real systems depend on hardware, network conditions and workload.

## Build

The tested build host is an Apple Silicon Mac with Xcode Command Line Tools and Python 3. The bootstrap script downloads a local Rust toolchain, cross-compiler and build dependencies. Allow at least 20 GB for a full build and tests.

```bash
git clone --branch v0.4.16 https://github.com/peaklee3020-commits/luma-direct.git
cd luma-direct
scripts/bootstrap-mac.sh
scripts/package.sh
(cd dist && shasum -a 256 -c SHA256SUMS.txt)
```

Use `scripts/package.sh mac` or `scripts/package.sh win` for one target. For Rust tests run `source scripts/env.sh` followed by `cargo test --locked`. The full suite additionally uses Node 22+, Chrome or Chromium and an isolated Wine prefix for Windows tests. See [build notes](docs/BUILD.md), [contributing](CONTRIBUTING.md) and [release checks](docs/RELEASING.md).

## License

The original work uses the [Luma Direct No Capture License 1.0](LICENSE), `LicenseRef-Luma-Direct-NC-1.0`. This custom license adapts the general and patent terms of Apache 2.0, retains the No Capture conditions and expressly excludes Anthropic, its parents, subsidiaries and affiliates, and use by, through or for Claude, including Claude Code. Eligible users can use, modify and redistribute the work commercially under the full terms.

These restrictions make the project source-available. It is neither standard Apache 2.0 nor [OSI open source](https://opensource.org/osd). Third-party components retain their own licenses. See [licensing and distribution](docs/LICENSING.md#english-summary).
