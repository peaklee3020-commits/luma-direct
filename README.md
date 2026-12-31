<img src="assets/Luma.png" width="76" height="76" align="right" alt="Luma Direct">

# Luma Direct

**在 Windows 和 Mac 之间读代码、操作桌面、搬文件。** 两端安装同一款应用，既能共享本机，也能连接另一台电脑。临时借用浏览器或手机时，可以用共享端签发的 WebRTC 链接接入。

[项目网站](https://peaklee3020-commits.github.io/luma-direct/) · [快速开始](docs/QUICKSTART.md) · [检查更新](docs/UPDATES.md) · [未来计划](docs/ROADMAP.md) · [English](README.en.md) · [下载 0.4.16](https://github.com/peaklee3020-commits/luma-direct/releases/tag/v0.4.16) · [使用手册](docs/GUIDE.zh-CN.md) · [构建](docs/BUILD.md) · [实测数据](docs/VERIFICATION.md) · [安全说明](SECURITY.md) · [Luma Direct NC 1.0](LICENSE)

**[Windows x64 安装包](https://github.com/peaklee3020-commits/luma-direct/releases/download/v0.4.16/Luma-Direct-0.4.16-Windows-x64-Setup.exe)**　·　**[macOS 通用版](https://github.com/peaklee3020-commits/luma-direct/releases/download/v0.4.16/Luma-Direct-0.4.16-macOS-Universal.dmg)**　·　[安装与校验](docs/INSTALL.md)　·　[版本记录](CHANGELOG.md)

![Luma Direct 设备首页。共享本机的同时，可以查看和连接局域网或组网中的设备。画面使用演示数据。](docs/v416/mac-sharing.png)

## 为什么用 Luma Direct

| 使用场景 | 能得到什么 |
| --- | --- |
| 用 Windows 看 Mac 上的小字和代码 | 2K / 4K 模式尽量保留原桌面的字号和布局。原生客户端的「桌面原色增强」能对适合的文字区域进行无损 RGB 更新，滚动时复用已传过的像素。[下载画质对照页](https://github.com/peaklee3020-commits/luma-direct/releases/download/v0.4.16/Luma-Direct-0.4.16-Quality.html) 后可离线拖动比较。 |
| 笔记本在家用局域网，出门用 NetBird 或 Tailscale | 先用能互通的地址验证身份，再测量其他可用路径。自动模式优先低延迟 UDP 直连，必要时使用 TCP 或已有组网中继。可以在[性能面板](docs/v415/mac-details.png)核对当前线路。 |
| 同时使用两台电脑 | Ctrl+C / V 与 ⌘C / V 双向转换，F7 切换远端输入法。双方按需开启同步后，能在访达和资源管理器之间直接粘贴文件和文件夹。[查看剪切保护](docs/GUIDE.zh-CN.md#直接粘贴文件和文件夹)。 |
| 一台电脑既要让人连入，也要操作别的设备 | 一路来访与一路主动控制可并行，收起主页后仍可从托盘或菜单栏管理。可选择无人值守、信任设备，也能单独撤销网页链接。 |
| 显示器休眠后远程接入 | 共享端尝试恢复采集。等候期间保留会话，暂停向不可见的桌面发送操作，桌面恢复后自动切回。[锁屏和无显示器的限制](docs/GUIDE.zh-CN.md#锁屏熄屏和无显示器) |
| 不想另建控制服务器 | 局域网发现或直填 IP 即可起步，无需注册 Luma 账号。Rust 核心配合 AppKit 和 Win32 界面，桌面应用无需内置浏览器。 |

## 下载与首次连接

| 平台 | 0.4.16 安装包 | 要求 |
| --- | --- | --- |
| Windows | [Windows x64 安装程序](https://github.com/peaklee3020-commits/luma-direct/releases/download/v0.4.16/Luma-Direct-0.4.16-Windows-x64-Setup.exe) | Windows 10 / 11，安装时可选目录 |
| macOS | [通用版 DMG](https://github.com/peaklee3020-commits/luma-direct/releases/download/v0.4.16/Luma-Direct-0.4.16-macOS-Universal.dmg) | macOS 13 及以上，Apple Silicon 或 Intel |
| 浏览器 | 由共享端在「浏览器访问」创建专属链接 | 需能访问共享端 HTTPS 地址，且 WebRTC 可使用 UDP |

[SHA-256 清单](https://github.com/peaklee3020-commits/luma-direct/releases/download/v0.4.16/SHA256SUMS-0.4.16.txt) · [完整源码包](https://github.com/peaklee3020-commits/luma-direct/releases/download/v0.4.16/Luma-Direct-0.4.16-Source.tar.gz) · [安装、验签状态与可选工具](docs/INSTALL.md) · [本版变化](docs/releases/v0.4.16.md)

> macOS 版采用本地签名，未经 Apple 公证。Windows 应用和安装程序未做 Authenticode 签名。请核对下载来源和校验值，遵守设备安全策略。从 0.4.16 及更早版本迁移时，在托盘或菜单栏退出旧版后覆盖安装，不要先卸载。

**0.4.17 起可在应用内升级。** 在主页、Mac 菜单栏或 Windows 托盘打开「检查更新」。默认每天检查 GitHub 稳定版，点「升级并重启」后才下载。升级会校验签名与包内容，保留原有设置和信任设备。远控会话进行中暂缓安装。Mac 首次变更签名可能需要重新确认系统权限。[第一次升级和后续使用](docs/UPDATES.md)

1. 在要被控制的电脑上选好共享网卡，点「开始共享」。Mac 上首次控制需在本机授予录屏和辅助功能权限。
2. 在另一台电脑的「设备首页」选择在线设备或输入地址，填写临时配对码，点「直连」。异地连接可先让两端加入能互通的组网。
3. 阅读代码可先选 **2K60 + 桌面原色增强**，再按 F11 全屏。按 F6 切换原始像素。用「更多 → 连接性能」核对实际接收分辨率和显示帧率。

临时使用手机时，按[网页连接与触控说明](docs/GUIDE.zh-CN.md#生成和管理浏览器访问链接)创建链接。链接默认仅查看，完整链接相当于凭据，请勿公开。

## 原生客户端和浏览器如何选

| 能力 | Windows / macOS 原生 | 浏览器 |
| --- | --- | --- |
| 查看画面、多屏切换、系统声音、授权键鼠 | 支持 | 支持 |
| 高清视频 | H.264，按双方能力使用 HEVC，支持桌面原色增强 | WebRTC H.264，支持静止画面文字增强、触屏与虚拟键鼠 |
| 跨设备剪贴板与文件 | 双向、按需开启 | 使用原生客户端传文件 |
| 网络 | UDP / QUIC 优先，支持仅 UDP 或仅 TCP | HTTPS 信令，UDP 媒体，可尝试独立直连 |
| 接受来访 | 支持共享和登录后自启 | 只作为访问端 |

**使用边界**　第一次连接需要一个可达入口。公网映射查询会向 Cloudflare STUN 暴露源 IP 和端口，Luma 没有接入第三方 TURN。防火墙、NAT 和浏览器策略可能限制直连。两端所有可用路径都中断时画面会暂停。详见[选路与端口](docs/GUIDE.zh-CN.md#由控制端选择线路)。

## 清晰度和流畅度如何验证

[在线拖动对比桌面文字](https://peaklee3020-commits.github.io/luma-direct/quality.html) · [阅读完整测试条件与结果](docs/VERIFICATION-0.4.16.md)

在合成文字桌面上，2K 和 4K 的原色增强测试各有 **180 / 180 帧**与测试源 RGB 一致。视频、照片和复杂运动可能走有损编码。档位设定的是目标，实际渲染像素、接收像素与窗口显示像素可以不同。

下表记录 Mac 测试源到 Wine 中 Windows 接收程序的结果。每组 32 次，计时从松开鼠标到程序提交响应画面，不含物理屏幕扫描和面板响应。帧率只计真实帧。

| 测试条件 | 延迟中位数 | P90 | 显示帧率 |
| --- | ---: | ---: | ---: |
| 2K，本机回环 | 16.79 ms | 21.78 ms | 60.11 FPS |
| 4K，本机回环 | 17.99 ms | 26.51 ms | 59.94 FPS |
| 4K，模拟 24 ms RTT / 100 Mbps，显示到 1080p | 52.03 ms | 57.53 ms | 59.77 FPS |

这些数据可用于复测同一条处理链路。真实硬件、异地 VPN 和移动网络的表现受两端负载、带宽及抖动影响。[查看低带宽、浏览器与桌面恢复测试](docs/VERIFICATION-0.4.16.md) · [复测命令](docs/BUILD.md#验收命令)

## 文档与开发

遇到问题可以先查[常见故障](docs/TROUBLESHOOTING.md)，也可以[反馈故障](https://github.com/peaklee3020-commits/luma-direct/issues/new?template=bug_report.yml)或[提出建议](https://github.com/peaklee3020-commits/luma-direct/issues/new?template=feature_request.yml)。安全问题请[私下报告](SECURITY.md#报告安全问题)。提交前请去掉配对码、访问链接和设备地址。

- [文档索引](docs/README.md) · [安装升级](docs/INSTALL.md) · [完整使用手册](docs/GUIDE.zh-CN.md) · [版本记录](CHANGELOG.md)
- [构建、协议与模块](docs/BUILD.md) · [测试报告](docs/VERIFICATION.md) · [发布检查](docs/RELEASING.md) · [参与贡献](CONTRIBUTING.md)
- [隐私、安全与报告问题](SECURITY.md) · [依赖及分发说明](docs/LICENSING.md) · [第三方声明](docs/THIRD_PARTY.txt)

在装有 Xcode Command Line Tools 和 Python 3 的 Apple Silicon Mac 上，从仓库根目录运行以下命令即可构建两个平台的安装包。

```bash
scripts/bootstrap-mac.sh
scripts/package.sh
(cd dist && shasum -a 256 -c SHA256SUMS.txt)
```

## 未来计划

- **Android 与 iOS / iPadOS 原生控制端**。计划优化触控、外接键鼠、硬件解码和网络切换。现在手机和平板可用浏览器连接。
- **可自建的中转服务**。计划在无法直连时使用由你管理的转发节点，并在直连恢复后优先切回。

这两项仍在规划中。查看[路线图与现有能力](docs/ROADMAP.md)，或[提交建议](https://github.com/peaklee3020-commits/luma-direct/issues/new?template=feature_request.yml)。

## 许可

项目自有部分采用 [Luma Direct No Capture 1.0](LICENSE)，标识为 `LicenseRef-Luma-Direct-NC-1.0`。这是一份以 Apache 2.0 为基础修改的独立许可，保留 No Capture 条件。**第 10.3 节明确禁止 Claude、Anthropic 及其母公司、子公司和关联公司使用。** 未被排除的使用者遵守条款后可以商用、修改和分发。

由于这份许可限制特定主体和用途，项目属于源码公开（source-available），不属于标准 Apache 2.0 或 [OSI 定义的开源软件](https://opensource.org/osd)。[查看适用范围、限制与第三方声明](docs/LICENSING.md)。
