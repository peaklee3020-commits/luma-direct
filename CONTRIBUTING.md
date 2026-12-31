# 参与 Luma Direct

欢迎提交可复现的错误、测试、文档和功能改动。建议先阅读[许可](LICENSE)、[安全说明](SECURITY.md)和[模块索引](docs/BUILD.md#模块及数据流)。

## 报告问题

一般问题可通过 [GitHub Issues](https://github.com/peaklee3020-commits/luma-direct/issues) 提交。潜在的未授权访问、凭据泄露或越权问题请使用[安全报告渠道](SECURITY.md#报告安全问题)。

```text
两端版本、系统和处理器架构
控制方向、原生或浏览器、浏览器版本
局域网或 VPN 类型、界面显示的传输方式
共享权限、复现步骤、期望现象和实际现象
画面问题请补充目标档位、接收和显示尺寸、是否全屏
性能问题请补充前台采集 / 发送 / 接收 / 显示 FPS、RTT 和解码方式
```

复现时使用合成画面和测试文件。请删去可识别设备的名称和地址，勿上传真实配对码、密码、浏览器链接、私钥、用户文件或完整诊断转储。

## 设置开发环境

已验证的双端构建机是 Apple Silicon Mac。在自己的 fork 上创建分支，保留 `Cargo.lock`。完整要求、按平台打包和隔离测试说明见 [BUILD.md](docs/BUILD.md)。

```bash
scripts/bootstrap-mac.sh
source scripts/env.sh
cargo fmt --check
cargo clippy --locked --all-targets -- -D warnings
cargo test --locked
```

针对改动运行对应回归测试。命令在仓库根目录执行。

| 改动 | 相关检查 |
| --- | --- |
| 路径选择、断线恢复 | `cargo test --locked --lib -- paths:: session::tests::routes` |
| 按键映射 | `scripts/test-keyboard.sh`、`scripts/test-mac-copy-keys.sh` |
| 浏览器输入和画面 | `node tests/browser-gestures.mjs`、`node tests/browser-pixels.mjs`、`scripts/test-browser.sh` |
| 文件和剪贴板 | `cargo test --locked --lib -- files::`、`scripts/test-files.sh` |
| 界面 | `scripts/test-mac-ui.sh`、`scripts/test-host-ui.sh` |
| 锁屏、显示器恢复、原色重绘 | `scripts/test-desktop-switch.sh`、`scripts/test-win-display-recovery.sh`、`scripts/test-win-swapchain.sh` |
| 安装包或依赖 | `scripts/check.sh`、[发布验收](docs/RELEASING.md) |

浏览器联调需要 Node 22+、Chrome 或 Chromium。集成测试请串行执行。运行 Windows 测试需使用独立的 Wine 前缀，确保测试用户目录和桌面均不映射到个人文件。没有准备 Windows 测试环境时，请在 PR 中标明跳过的项目。请勿用生产设备的系统剪贴板、密码或展示内容制作测试样本。

## 文档和网站

使用指南与 Markdown 源文件位于 docs，静态页面生成器位于 website。请先[本地构建和检查文档站](website/README.md)，再确认手机和桌面宽度下的导航、检索与链接。不要把生成目录提交到主分支。

## 提交改动

1. 说明受影响的使用场景。修复出错路径时附能复现的最小测试，覆盖正常结果、失败和清理。
2. 若修改协议或 Rust / C 边界，请同步更新两端定义，注明旧版本能否互通。涉及网络、剪贴板、输入或存储的改动请说明权限检查的位置。
3. 对性能优化给出相同场景和分辨率的前后数据，区分真实帧、补帧、解码、提交与显示，注明回环、模拟环境或实机。
4. 检查 `git diff --check` 和变更清单。不要提交 `.tools/`、`target/`、`dist/`、系统凭据、私有日志或个人路径。引入新依赖时更新锁文件、许可及声明生成脚本。
5. 提交者应有权按本项目 [Luma Direct NC 1.0](LICENSE) 提供原创改动。已有第三方内容保持原有权利和许可，并明确来源。

## English

Open an issue with both app versions, direction of control, OS, transport, steps and expected behavior. Use synthetic fixtures and redact credentials and addresses. For security issues follow [SECURITY.md](SECURITY.md#english). Include focused regression tests, a summary of any compatibility or privacy changes, and the checks you ran. Contribute only work you have permission to distribute under the applicable terms.
