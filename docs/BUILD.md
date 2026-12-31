# 构建 Luma Direct 0.4.17

本项目用同一个 Rust 静态库连接两套原生 UI。使用本机浏览器打开共享链接，无需捆绑浏览器或独立配对服务器。macOS 和 Windows 各自只需一个应用程序，安装包中还包含图标、许可声明和系统元数据。

[文档索引](README.md) · [使用手册](GUIDE.zh-CN.md) · [发布验收](RELEASING.md) · [本版验证结果](VERIFICATION.md)

## 从源码生成两个安装包

已验证的构建机是 Apple Silicon Mac，安装了 Xcode Command Line Tools、macOS 26.5 SDK 和 Python 3。以下命令使用 Bash，在源码根目录执行。首次运行需要联网获取工具和依赖，建议为多目标构建和集成测试预留至少 20 GB 开发空间。最终安装包不含开发工具。

```bash
scripts/bootstrap-mac.sh
scripts/package.sh
(cd dist && shasum -a 256 -c SHA256SUMS.txt)
```

- `bootstrap-mac.sh` 在项目内的 `.tools/` 准备 Rust 1.101.0、Intel Mac 与 Windows x64 目标、LLVM-MinGW UCRT 20261215、NASM 3.02 和 NSIS 3.13。对脚本直接下载的工具包、[OpenH264 2.7.0](https://github.com/cisco/openh264/releases/tag/v2.7.0) 和 [Opus 1.6.1](https://opus-codec.org/downloads/) 的源码包检查固定 SHA-256。使用已安装的项目内工具时会复用它们。Rust 依赖由 `Cargo.lock` 锁定。
- `scripts/package.sh mac` 只构建通用 DMG，`scripts/package.sh win` 只交叉编译 Windows 安装包。Windows 链接静态 OpenH264，在受支持的设备上仍然优先尝试原生硬件路径。中间程序位于 `target/native/`，分发产物位于 `dist/`。
- `scripts/icons.sh` 重新生成源代码里已经附带的应用图标。`scripts/source-archive.sh` 仅归档源码、测试、文档及打包资源，并刷新校验文件。
- `scripts/prepare-opus.sh` 为 arm64 Mac、Intel Mac 和 Windows x64 构建静态 Opus。默认将源码和构建结果放在 `.tools/`，可用 `OPUS_ROOT` 指定绝对目录。生成的应用无需单独安装音频编解码器。编译时用相对路径引用上游源码，旧的绝对路径缓存首次使用时会重编。
- 日常直接调用 Cargo 前执行 `source scripts/env.sh`。脚本只修改当前 Shell 的环境。自动引导只提供 Apple Silicon 构建机的软件包。其他 macOS 构建机可自行提供两种 Apple 目标、`x86_64-pc-windows-gnullvm`、LLVM-MinGW、NASM 和 NSIS，在环境中设置 `LLVM_MINGW`、`NSISDIR` 及相关工具的 PATH。没有对其他构建机做完整验收。

### 签名和分发

官方构建保持同一个应用标识与固定发布证书。普通开发者未配置签名身份时，脚本生成 ad-hoc 开发包，无法享受跨版本身份延续。签名身份不同的构建需要手动迁移。打包时会检查两个架构与镜像。有开发者签名证书时，可以通过 `MAC_IDENTITY` 指定本机钥匙串里的签名身份。Apple 公证和 Windows Authenticode 签名均未包含在本次交付中。需要正式签名或公证时请按各平台要求另行办理。打包脚本根据实际依赖汇总 `THIRD_PARTY.txt`，文件首部附有应用许可。修改依赖后需复核[第三方许可和编解码条款](LICENSING.md)。详见[公开包验收步骤](RELEASING.md)。

#### 固定签名和更新验证

- Rust 将 `packaging/update-key.txt` 的 Ed25519 公钥编进客户端。正常开发不需要发布私钥。软件检查只使用本仓库的正式发布。更新是否可用以 GitHub 返回的稳定版本以及整套签名附件为准。
- Mac 打包优先使用 `MAC_IDENTITY` 指定的代码签名身份。否则，若存在本机维护者的固定证书，脚本使用 [rcodesign 0.29.0](https://github.com/indygreg/apple-platform-rs/releases/tag/apple-codesign%2F0.29.0) 离线签名，再用系统 `codesign` 验证。通过 `RCODESIGN` 指向已核对上游摘要的可执行文件。证书不写入系统信任列表。
- 复核更新功能可运行 `scripts/test-updates.sh`，使用临时密钥和模拟安装包。安装 rcodesign 后，`scripts/test-mac-signing.sh` 会生成隔离的双版本应用、临时钥匙串和 DMG，验证身份、凭据、原位替换与回滚。Windows 用空的 Wine 测试环境执行 `scripts/test-windows-update.sh`。两者均不操作已安装的正式应用。正式发布前另见[签名流程](RELEASING.md)。

### 可选的 Windows 离线显示检测工具

运行 `scripts/build-display-check.sh` 生成 [Windows x64 检测包](https://github.com/peaklee3020-commits/luma-direct/releases/download/v0.4.17/Luma-Direct-0.4.17-Display-Check-Windows-x64.zip)。这一步使用 Mac VideoToolbox 生成合成图案，分别编码为 H.264 和 HEVC 后嵌入 exe。Windows 的三个视频源文件沿用主程序实现，检测工具不链接 Rust 会话库。构建脚本会运行 ASan 和 UBSan 像素判定测试，检查 PE 直接导入表，并核对压缩包。主程序和安装器不会被重新构建。

若已提供 `WINE` 并指定项目 `.tools/` 下的隔离 `WINEPREFIX`，脚本还会执行 `--verify` 和隐藏测试窗口的交互测试。测试图输出在 `target/display-check/`。命令行检查要求 H.264 软件解码和 RGB 重绘全部通过，未启用的硬件视频项目标为不可用，已启动但未完成或发现异常的项目会使检查失败。

[隐藏窗口测试](../tests/display-check-ui.cpp)需要能创建 D3D11 BGRA 设备。即使测试适配器无法提供硬件视频解码，也会单独在 DXGI 上运行三档 RGB 原色重绘。每 8 帧更换一次基准图，其余帧移动一块 23 × 17 像素的图案，期间插入 NV12 帧。逐像素读取应用保留的图像，核对旧图案已消失、新图案位置正确。参见[结果说明](DISPLAY-CHECK.md)。

## 模块及数据流

| 入口 | 主要职责 |
| --- | --- |
| [ffi.rs](../core/src/ffi.rs) 和 [luma.h](../native/shared/luma.h) | 稳定的项目内 C 接口，列举地址、创建会话、消费事件和媒体帧、统计与停止 |
| [lan.rs](../core/src/lan.rs) 和 [nearby.hpp](../native/shared/nearby.hpp) | 同网段设备通告、地址过滤、过期和界面列表。与会话认证独立 |
| [motion.hpp](../native/shared/motion.hpp) | 控制端 NV12 块运动估计、中间帧生成、场景切换判断与显示调度 |
| [net.rs](../core/src/net.rs) 和 [udp.rs](../core/src/udp.rs) | 数字 IP 解析、双栈监听、QUIC 连接、可选双向探测和 TCP 回退。普通 UDP 套接字兼容不支持高级选项的设备 |
| [auth.rs](../core/src/auth.rs) | 临时 TLS 1.3 证书、会话绑定、SPAKE2 验证和双向密钥确认 |
| [access.rs](../core/src/access.rs)、[Mac 钥匙串](../native/mac/access.mm) 和 [Windows 用户凭据](../native/windows/access.cpp) | 密码派生、设备授权、撤销、序列化和本地加密保管 |
| [exchange.rs](../core/src/exchange.rs) 和 [sound.hpp](../native/shared/sound.hpp) | 音频队列、采样率转换、低延迟 Opus、剪贴板分块、流量限制和写入回执 |
| [session.rs](../core/src/session.rs) 和 [protocol.rs](../core/src/protocol.rs) | 连接状态、授权、平台协商、输入转换、数据包边界、关键帧恢复和拥塞反馈 |
| [still.rs](../core/src/still.rs)、[分块](../core/src/still/tiles.rs) 和 [调色板](../core/src/palette.rs) | 低优先级原色参考图、分块和超时，v6 起高分辨率会话也支持 TCP |
| [native/mac](../native/mac) | AppKit、ScreenCaptureKit、AudioQueue、VideoToolbox、ImageIO 和 AVSampleBufferDisplayLayer。只有用户授权控制时才通过 CGEvent 发送输入 |
| [native/windows](../native/windows) | Win32、DXGI Desktop Duplication、D3D11、Media Foundation、OpenH264、WASAPI、WIC 和 GDI 回退。远端键鼠使用 SendInput |
| [yuv.hpp](../native/windows/yuv.hpp) | Windows 软件显示回退，SSE2 分组转换 NV12 至 BGRX，保留 BT.709 整数运算和标量尾部 |
| [keyboard.hpp](../native/shared/keyboard.hpp) | macOS 虚拟键码、USB HID 和 Windows 扫描码对应关系。保留左右修饰键和扩展扫描码 |
| [binding.hpp](../native/shared/binding.hpp)、[overlay.rs](../core/src/overlay.rs) 和 [nearby.hpp](../native/shared/nearby.hpp) | 网卡选择、VPN 目录和候选合并 |
| [heartbeat.rs](../core/src/lan/heartbeat.rs)、[responder.rs](../core/src/lan/responder.rs) 和 [presence.rs](../core/src/presence.rs) | 共享应答、心跳超时、已信任设备认证 |
| [desktop.rs](../core/src/desktop.rs) 和 [predict.rs](../core/src/desktop/predict.rs) | 变化区域、滚动引用、无损数据和短时预测 |
| [resume.rs](../core/src/session/resume.rs) 和 [input_queue.rs](../core/src/input_queue.rs) | 重新拨号、输入序号和有界重发 |
| [keyboard.rs](../core/src/keyboard.rs) | 键鼠和输入法双向转换 |
| [files.rs](../core/src/files.rs) 和 [文件工作线程](../core/src/files/worker.rs) | 双向文件剪贴板、剪切回执、可恢复备份、路径校验和落盘 |
| [浏览器](../core/src/browser) 和 [会话桥接](../core/src/session/browser.rs) | 链接授权、HTTPS、WebRTC、输入与浏览器播放反馈 |

## 会话与网络

### 原生会话中的路径验证

- 原生程序通过 `ld_connect_preferred` 建立会话。仅控制端使用保存的连接模式。被控端忽略本地连接偏好，仍遵守本机共享网卡、来源和授权范围。控制端的 `LD_UDP_ONLY` 是本机标志，通过已认证的选路流告知对端。它和 `LD_TCP_ONLY` 互斥。原有 `ld_start` 和 `ld_connect_bound` 保留固定路径兼容性。
- [选路控制](../core/src/paths.rs)在凭据通过、取得访问权后才开始。双方通过现有 QUIC 流交换 IPv4 端口，使用与媒体相同的 UDP 套接字双向发包。每一对候选都要通过与本次会话绑定的[随机挑战和应答](../core/src/paths/probe.rs)，确认方向、来源、序列、双向测量及 1200 字节可达性。只验证地址或只收到单向数据时不启用媒体。浏览器协议独立。
- 完成首次验证后，每条路径按上次成功的 1200 字节应答计时。经过 16 秒就尝试复测。应答丢失时最短隔一秒再试，超过 24 秒仍无大包应答即失效。小包继续往返也不能代替这项验证。遇到持续静默则按心跳状态提前切换。
- [地址映射](../core/src/paths/stun.rs)按 [RFC 8489](https://www.rfc-editor.org/rfc/rfc8489.html)向 [Cloudflare](https://developers.cloudflare.com/realtime/turn/) 的 `stun.cloudflare.com:3478` 发出 20 字节 UDP Binding 请求。它只携带协议头和本次查询的随机事务号。映射用于构造候选地址，不能证明对端身份。设置进程环境变量 `LUMA_STUN_SERVER=off` 可关闭查询，或指定公网数字 IPv4 和端口。未接入 TURN，无法通过 STUN 单独发现陌生设备。
- [候选预算](../core/src/paths/offer.rs)限制每会话每端最多四个额外 UDP 套接字、八对探测路径。物理网卡按索引去重，局域网和该网卡的公网映射复用套接字。额外端口在 49338–49345 中取空闲值，向系统请求 1 MiB 接收和 512 KiB 发送缓冲。换表时旧端口也占预算。约每 24 秒重新检查网卡，已通过验证且地址与套接字都未变的线路保留历史。完成首轮探测后，未响应的备用 UDP 候选每两秒重试一次。正在用 TCP 或已识别的中继时，改为每半秒一次。收到对方的有效探测后立即恢复双向验证。
- [决策](../core/src/paths/quality.rs)使用最近七次采样中的有效中位数、抖动与丢包惩罚。至少三次有效响应才可入选。控制端决定可用协议，共享端在许可范围内选路，控制端验证回程后跟随。稳定时有四秒切换保护，失效或恢复到直连可立即切换。切线保留 QUIC 会话和有序流，重学延迟基线。NetBird 及 Tailscale 中继依据双方本机客户端报告，未知网络不能证明底层是点对点。
- 自动模式下只有一条可用线路时，允许预先建立[一条备用 TCP 通道](../core/src/paths/standby.rs)。复用原入口 49327，采用 TLS 并绑定已有会话证明。仅在没有已验证的直连 UDP 时使用 TCP 或已识别的组网中继。初始 UDP 不通时，两端可通过 `luma-carrier/8` 协商[有界数据报通道](../core/src/paths/carrier.rs)，后续继续尝试 UDP。收发各缓存最多 32 包，单个分帧不超过 1500 字节。仅 TCP 和旧版使用原有 TLS 流。
- [选路回归](../core/src/paths/tests.rs)使用本机回环、内存映射及模拟丢包。执行 `cargo test --locked --lib -- paths:: session::tests::routes`。配置好下文的隔离 Wine 环境后，用 `LUMA_SUSTAIN_ROUTED=1 scripts/test-sustain.sh 35` 测试 4K 双次切线，用 `LUMA_SUSTAIN_STRICT=1 LUMA_SUSTAIN_EDGE=3840 scripts/test-sustain.sh --run 35` 复用同一组二进制验证仅 UDP 恢复。两种模式均使用合成媒体、临时凭据和本机网关。
- 备用 TCP 复用探测应答检查活性，每三秒检查一次是否收到过完整报文。连续一个完整检查周期没有收到报文时，关闭失效的备用连接。仍需要备用连接时，重新认证后再尝试。这个检查不增加网络包，初次接入的 TCP 会话沿用原来的超时处理。参见[断网和备用路径测试](../core/src/paths/tests.rs)。

### 网卡和设备发现

`shareNetwork` 与 Windows 对应偏好保存网卡选择。`auto` 依次尝试 NetBird、Tailscale 和局域网。空键表示明确选择全部网卡，`netbird` 与 `tailscale` 跟踪其本机组网地址。单一 IPv4 地址的稳定接口可按名称保存，临时隧道、同名多地址和 IPv6 可固定地址。组网信息查询中和指定地址不可用均返回未就绪，禁止误用通配地址。等待连接时会复查地址，无人值守可以等待网络恢复。

应用会向同网段 UDP 49328 发送 Luma 查询，等待共享通告或应答。使用 IPv4 广播与 `239.255.49.127`，过滤来源、接口和过期条目。共享端约每 900 毫秒通告，4 秒未更新会从当前局域网发现结果过期。VPN 目录来自本机客户端状态。目录、最近使用和局域网通告均只产生候选，默认没有在线标记。

公开查询只针对已知的私网、组网和本地专用地址。跳过本机和广播目标。发送端从临时端口向 UDP 49328 发送 32 字节的随机挑战，按来源 IP、端口、格式、一次性随机值及两秒时限接收等长回复。应答端需已就绪、未占用、允许公开发现，遵守指定接口。查询约每 3 秒更新，收到应答后保持至 7 秒。大目录分批轮询，首轮超时从实际发出开始计算。已信任地址使用设备凭据验证独立的状态回复，认证服务不可用时不会降级成公开查询。心跳不发起登录，也不授予控制权。

[目录联测](../tests/heartbeat.cpp)注入候选和定时应答，检查来源合并、过期、恢复、地址隔离和信任。Rust 测试使用本机临时端口检查收发，验证错误端口、失效应答、限流和指定网卡。运行 `scripts/test-dashboard.sh` 和 `cargo test --locked lan::` 复测。

### 同时共享和控制

- 桌面端分别保存接入、主动控制的连接、采集器、播放窗口、退避和停止状态。验证菜单按主动控制状态更新。AppKit 的弹出菜单通过程序显式设置可用性，避开播放窗口菜单的自动校验。窄屏和宽屏的验证方式使用相同状态。显示中的选中卡片在布局变化时作为分页锚点。
- [发现套接字](../core/src/lan/shared.rs)分发来自 49328 的通告、查询和在线状态应答。目录按端点合并局域网、VPN 和历史记录，过滤本机。主动连接默认交给系统分配源端口。显式配置匹配的打洞目标才预留 49326，避免与接入侧的 49327 冲突。本机回环目标的反向监听仅绑定回环。
- 两路分别校验权限。剪贴板和文件通道由先启用同步的一方持有。结束会话时不把已有剪贴板自动转发给另一台电脑。注入事件保留来源标记，控制窗口不会再次转发此类键鼠输入。桌面画面仍以整个主显示器为范围。
- [设备目录](../native/shared/dashboard.hpp)的 `Directory::setConnections` 按端点合并实际来访与主动控制，用会话状态覆盖发现状态。仅在有活动会话时加入临时卡片，不写入设备信任。隐藏主页可暂停发现列表的刷新，本机共享应答仍在运行。
- 两路控制器分开持有连接和计时器。进入已连接状态时自动收起管理主页，保留远程桌面和未完成的对话框。主页连接按钮变为取消或断开之前会释放其键盘焦点。[Mac 菜单栏](../native/mac/status-item.hpp)和 [Windows 通知区域](../native/windows/tray-ui.hpp)提供恢复、停止单路和明确退出。菜单按方向更新收发帧率、显示帧率和 RTT。
- 远程用户操作被控端主页时，[Mac](../native/mac/home-input.hpp) 和 [Windows](../native/windows/home-input.hpp) 分别检查控制授权、窗口和命中目标。允许切换四个侧栏页面、调整指定的性能与键鼠设置及取消入站会话内的文件传输。凭据、审批、授权修改、接力控制与进程退出要由本机操作。查看器的浮动工具栏见 [AppKit](../native/mac/viewer-bar.hpp) 和 [Win32](../native/windows/viewer-bar.hpp)，用于全屏下收起或还原远程窗口。
- 查看、复制、取消、保存未修改项目和修改控制端画质不重启共享。控制端的网络偏好只影响下一次发起的连接。修改网卡、来源地址或共享能力时，`ld_prepare_rebind` 在空闲时预留旧监听。原生握手、待确认、浏览器协商、活动连接和恢复期间拒绝预留。界面在空闲后重试，手动停止清除恢复请求。

### 访问设置与恢复

- 原生链路优先 QUIC，必要时 TLS/TCP 直连。默认在 49327 监听。两端使用原生自动或仅 UDP 时，ALPN `luma-direct/8` 增加选路控制流。它继承 `luma-direct/7` 的原色索引、分块和大帧进度。保留 `/6` 紧凑原色、`/5` 多屏以及 `/4` 和 `/2` 单屏兼容路径。TLS 绑定数据、凭据类型、设备 ID 和盐参与 SPAKE2 验证及双向确认。输入、采集和剪贴板工作线程在认证及适用的本地批准流程完成后启动。固定密码经 Argon2id 派生，设备使用独立随机凭据。Mac 使用钥匙串，Windows 使用 DPAPI。凭据本身也需要作为敏感数据保护。实现尚未经过独立安全审计。
- 保存成功后通过 `ld_refresh_access` 发布新的[访问策略](../core/src/access/live.rs)，分开更新原生和网页凭据。新请求使用最新策略。认证完成前复查凭据，有关凭据刚被撤销时丢弃旧请求。开启个人电脑模式后有效凭据免确认，原先的手动策略在升级后保留。
- 临时码每 300 秒轮换，已建立会话的凭据独立于临时码。主动停止共享不会自动恢复。对方结束后，手动开启的共享也会回到等待状态。未开启无人值守时再次启动应用仍需手动共享。
- [会话恢复](../core/src/session/resume.rs)只使用内存中的恢复凭据。常规心跳静默超过约 3.2 秒可触发恢复。已收到过有效心跳的 QUIC 连接在传输层和应用层同时静默超过 1.65 秒加三倍实测 QUIC RTT 后，可提前重连。重拨窗口约 30 秒，自动模式在 UDP 恢复验证卡住后允许 TCP 接替。仅 UDP 直连、仅 TCP 均沿用控制端的选择。主动断开不重拨。
- 输入有顺序号、回执及有界队列。短时断开会合并鼠标移动，去掉已确认事件并过滤过期和不完整操作。恢复时先恢复键鼠状态，再送还有效的未确认操作。需要保留输入的时间窗约 2 秒，长时间断线不进行盲目补送。

### 媒体和文件

- 动态画面为 H.264 或 HEVC。Mac 优先 VideoToolbox，Windows 优先系统设备，保留 OpenH264 和 GDI 软件回退。发送前检查编码与网络可用位置，根据反馈调节码率。
- [采集与编码](../native/mac/desktop.mm)在硬件编码位置释放后唤醒等待的采集线程，受阻期间只保留最新的源画面。[原生接收队列](../core/src/session/inbox.rs)在 2K 和 4K 合并连续积压、同尺寸且已经完整还原的 RGB 画面，按顺序归还对应的传输额度。切屏、关键帧和压缩视频构成边界，保留解码依赖。原色滚动按实际变化边界切分，接收端由上一张完整画面直接构造新图，各段只写一次。
- Windows 通过 [CODECAPI_AVLowLatencyMode](https://learn.microsoft.com/en-us/windows/win32/medfound/codecapi-avlowlatencymode) 请求低延迟解码。H.264 解码器先试 `VT_UI4`，不支持时再试布尔值。连续 8 次有效输出都落后至少 4 帧且相隔至少 95 ms，会将该解码路径判为积压。2K、4K 的 H.264 在两条 D3D 路径不可用时，先短暂尝试可输出至系统内存的硬件 MFT，再回退到软件。额外尝试超时为 650 毫秒。软件解码仅复用已归还的缓冲区，使用 SSE2 交错色度平面。切换路径时等待关键帧。原生端移动指针后 65 ms、点击、滚轮和按键后 135 ms 内优先呈现真实画面，暂停预测帧并保留用户的补帧设置。
- [原色增量](../core/src/desktop.rs)在桌面增强开启时逐字节核对滚动和复用区域。两端原生客户端使用 2K 或 4K、最高 60 FPS 时，Mac 可以用独立无损图开始。仅首帧可使用此格式。压缩后的大小在 v6 中最多为 512 KiB 或目标码率一秒的数据量，取较小值。v7 中最多为 3 MiB 或目标码率三秒的数据量，取较小值。原色切回视频时先发独立关键帧。过大的图像可以在视频启动后作为参考图限速传送。UDP 使用低优先级流，TCP 每 8 KiB 让出发送位置。换连接后重新建立参考。
- [大帧进度](../core/src/protocol.rs)适用于 v7 原生会话。超过 256 KiB 的画面按至少 64 KiB 一次上报已读量。发送端检查帧号、是否仍在传输、增量以及字节上限。只有传输确有进展时才可延长该笔读写，最长 28 秒。连续静默 3.2 秒的断线检测仍在运行。进度不会归还视频帧额度。首帧进度会显示在连接窗口。
- [分块编码](../core/src/still/tiles.rs)每行最多取 128 像素，将最多 64 条相邻的非纯色行按列排列，方便压缩重复笔画。灰阶、颜色索引、可逆颜色分量差值均保留完整像素，索引不匹配时写入完整颜色。背景刷新只借用已确认且尺寸相同的参考图。接收端核对编号、长度、尺寸与源行边界，丢弃过期更新。
- [压缩字典](../core/src/desktop/dictionary.rs)由双方各自根据相同的无损参考图建立。普通滚动按行取样，整块刷新按列取样，每份样本上限为 3 MiB。换参考、切屏或重连后清除旧字典。字典仅在内存中使用。
- [页面刷新](../core/src/desktop/repair.rs)处理参考图仍在传输时屏幕已经变化的情况。普通增量放不下时，逐行核对静止和滚动位置。大刷新单次上限 640 KiB，追赶期间最多再尝试七次，后续大刷新限制为上次大小的 15/16。经核对的滚动可继续传最多 96 KiB 的小块。尝试间隔至少 120 毫秒。失败或运动过于复杂时回退到视频。
- [参考图](../core/src/still/compact.rs)按 128 像素宽的条带排列，以 Zstandard 压缩。还原时检查帧边界、解压窗口、目标尺寸和实际长度。紧凑传输在首个视频后可用的采集周期就开始准备参考图。增量可编码相对行号与两个不同的滚动区域，比较 LZ4 和 Zstandard 的大小。滚动时先用相邻行估计可复制的横向范围，只有两侧固定区域和中间移动区域逐字节核对成功，才合并文字间的空白。各区域复制前必须相同，未匹配的像素直接传送。增量过大时保留视频路径。旧协议继续使用原有格式。
- [2K 和 4K 流量控制](../core/src/session/flow.rs)同时限制未确认帧数和字节量。启用自适应后，首帧累计传输量和耗时足够时可用于校准起始码率。之后根据接收端处理时间、QUIC 往返与丢包，或 TCP 心跳间的发送量与返回间隔判断拥堵。普通增量按实际大小扣减预算，最多积累 96 毫秒或 128 KiB，取较小值。v7 给紧接大图的小更新保留 24 KiB 的空间。超过 96 KiB 的原色增量和超过 256 KiB 的关键帧等对端确认后再采集。码率上限、协商分辨率和本地缩放设置不变。
- [Windows 显示缩放](../native/windows/window-scale.hpp)在自动显示、2K 以上、功能级别 10 或更高且缩放比例约 1/8 到 92% 时启用高质量缩放。两次分离采样使用按输出像素中心预计算的 Lanczos-3 权重。原色增量可沿用未变化的 GPU 纹理，按受影响区域重绘。调整窗口和 F6 切换先重用保留的源帧，没有源帧才请求刷新。编译器或 GPU 功能不足时保留兼容显示。复测参考[三种尺寸的图像对照](4K-Scale-0.4.14.html)。
- Mac 通过 [采集调度器](../native/mac/capture-pacing.hpp) 在采集和编码之间只留一帧最新画面。刷新率高于目标时按时间戳控制提交，编码受阻时避免排队积压。静止后的末帧有界重试。[编码器](../native/mac/codec.mm)收到失败回调、丢帧标志或传输队列拒绝后，跳过仍在途的依赖帧。只有有效的独立帧成功入队后才恢复输出。
- Windows 的 [D3D11 呈现](../native/windows/gpu.cpp) 让 NV12 视频和 BGRA 原色帧共用一个交换链。[解码队列](../native/windows/decode-order.hpp)按[样本时间戳](https://learn.microsoft.com/en-us/windows/win32/medfound/time-stamps-and-durations)匹配输出，跳过缺少参考的画面，等新关键帧后再恢复。内存帧的有效字节数须与 NV12 行距和编码高度一致。DXGI 解码纹理按实际设备、格式、数组切片和尺寸校验，正常播放在 GPU 中复制单个切片再转色。[视频处理器](https://learn.microsoft.com/en-us/windows/win32/api/d3d11/nf-d3d11-id3d11videocontext-videoprocessorblt)按顺序递增输入和输出帧号，逐行一进一出的[周期索引](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dumddi/ns-d3dumddi-_dxvahdddi_stream_data)保持为 0。补帧直接读取已知尺寸的内存画面。兼容显示会读回显存并按映射行距在 CPU 转色。相关接口见微软的[非压缩视频缓冲区](https://learn.microsoft.com/en-us/windows/win32/medfound/uncompressed-video-buffers)、[纹理行距](https://learn.microsoft.com/en-us/windows/win32/api/d3d11/ns-d3d11-d3d11_mapped_subresource)、[视频处理器输入](https://learn.microsoft.com/en-us/windows/win32/api/d3d11/nf-d3d11-id3d11videodevice-createvideoprocessorinputview)和[交换链调整尺寸](https://learn.microsoft.com/en-us/windows/win32/api/dxgi/nf-dxgi-idxgiswapchain-resizebuffers)。[远程输入窗口](../native/windows/viewer-input.hpp) 单独断开本机输入法上下文，不影响普通编辑框。
- [视频补帧](../native/shared/motion.hpp)和[原色滚动预测](../core/src/desktop/predict.rs)支持横竖屏，最多处理 3840 × 2160 个像素，单边不超过 4096。视频只在匹配的区域生成中间帧或向前估计一步。显存读回和估计超出耗时预算时暂停尝试。原色预测只移动已验证的矩形内的行，生成期间允许真帧替换参考，提交前重新验证引用和截止时间。估计不会进入传输参考。游戏鼠标模式和最小化时暂停。解码、提交、补帧和耗时分别统计。
- 实现参考了 [Apple 的采集最小间隔](https://developer.apple.com/documentation/screencapturekit/scstreamconfiguration/minimumframeinterval)、[Windows 交换链呈现](https://learn.microsoft.com/en-us/windows/win32/direct3ddxgi/dxgi-flip-model)、[二维缓冲区行距](https://learn.microsoft.com/en-us/windows/win32/api/mfobjects/nf-mfobjects-imf2dbuffer-lock2d)、[解码帧损坏标记](https://learn.microsoft.com/en-us/windows/win32/medfound/mfsampleextension-framecorruption)与 [Windows 输入上下文](https://learn.microsoft.com/en-us/windows/win32/api/imm/nf-imm-immassociatecontext)。
- 系统回环音频使用 48 kHz 双声道 Opus。新复制的文字、富文本和图片分块传送，等待写入回执。只读策略同时禁用剪贴板、文件和远端键鼠。
- [文件剪贴板](../core/src/files.rs)要求两端已启用剪贴板与文件权限。系统新复制的文件会自动传送，使用接收端新建的独立目录，完成后写入文件 URL 或 CF_HDROP。只有兼容旧版的邀请需要手动领取。文件尚未写入时，远程窗口内的粘贴键最多等 8 秒。系统中其他应用的粘贴按键不会被拦截。
- [暂存文件清理](../core/src/files/storage/cache.rs)使用应用数据目录，剪切备份继续使用下载目录。系统剪贴板成功写入并取得稳定序号后，在本批 `Files` 目录之外写入清理记录。记录包含序号、总大小、目录与项目的校验值，不保存可供删除的路径列表。清理只枚举本机生成的批次，逐项核对身份、大小和修改时间。接收失败后留下的可恢复收件、后来加入或更改的项目、旧版下载和剪切备份都不属于清理范围。
- 剪贴板换成新内容后，后台工作线程通常等待 30 秒，整批达到 64 MiB 时再等 270 秒。每个存储目录共用一个有上限的任务队列，连续复制时保留先前的到期时间。退出后再启动时重新检查清理记录。没有连接时，程序只在存在待核对记录时检查剪贴板变化序号，不读取剪贴板内容。
- Windows 在有剪贴板权限的会话内监听 `WM_CLIPBOARDUPDATE`，保留轮询。文件列表延迟生成时关闭剪贴板再做有限重试。优先读取 `CF_HDROP`，只在确认单项、路径有效且来源符合要求时接受 [Explorer 辅助格式](../native/windows/shell-files.hpp)。仅有辅助格式时按复制处理。传输前重新核对本次序号和本地剪贴板变化，防止发送已被替换的文件。
- [文件线程](../core/src/files/worker.rs)把剪切意图和针对本批次的移动确认分开发送。写入剪贴板的回执不代表文件已移动。[Mac](../native/mac/clipboard-move.hpp) 或 [Windows](../native/windows/clipboard-move.hpp) 需核实接收端暂存文件在同一卷内移动且已离开缓存，再通知发件端。对端的确认属于已授权会话内的消息，无法证明对端最终保存了内容。发件端只对本次在本地选定的源路径执行[复核和可恢复备份](../core/src/files/storage/retention.rs)，不使用对端指定的路径。5 分钟超时、断线、剪贴板覆盖、原件已变更或不支持移动时优先保留原件。
- [快捷键](../core/src/keyboard.rs)与[剪贴板回执](../core/src/exchange.rs)分开处理。Windows 控制端在粘贴按下时仅记录本机[剪贴板序号](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-getclipboardsequencenumber)，内容由剪贴板线程处理。新复制尚未传完时延迟一次粘贴，收到对端写入回执再执行。来自对端的一次写入可包含多种格式，按工作线程持锁时的序号范围识别。旧回执、更新的复制、失焦、切屏与断线不能触发多余粘贴。序号和收发计数均保留在本机。
- macOS 程序支持 `--check-install` 进行离线安装自检，`--check-permissions` 只输出两项权限预检结果。显式使用 `--local-metrics` 时，活跃会话最多向标准输出写 3600 行数字统计。未写入凭据、剪贴板、按键、IP 或画面。`transport` 取 1、2、3 分别代表 QUIC、TCP 和 WebRTC。日志位置由启动者指定，不会自动上传。 `path_ms` 是 QUIC 层 RTT，`rtt` 是应用心跳 RTT，`rgb_fps` 是无损原色流的每秒帧数，`window` 是在途帧上限。仅对活跃且能匹配的 NetBird 对端给出 `netbird=1`（直连）或 `2`（中继），`0` 表示未知。

### 主屏渲染和多屏切换

- [画质档位](../native/shared/common.hpp)只把 2560 和 3840 两种长边对应到 2560 × 1440 和 3840 × 2160。通过验证且协商了多屏能力的会话才请求更改主屏。视频和屏幕目录均以系统回读结果为准。匹配失败时保留原主屏，显示未达到目标的提示。旧版共享端的独立虚拟屏标志仍可识别。
- [Mac 主屏逻辑](../native/mac/primary-mode.hpp)优先沿用现有像素，或只选择保持原逻辑尺寸的高像素模式。必要时尝试 [HiDPI 临时显示器](../native/mac/displays.hpp)。其接口为非公开 API，运行时检查可用性。把点尺寸维持在原主屏大小，像素宽高各加倍。[主屏镜像关系](https://developer.apple.com/documentation/coregraphics/cgconfiguredisplaymirrorofdisplay%28_%3A_%3A_%3A%29)、模式和原点以一次[仅对应用有效的配置](https://developer.apple.com/documentation/coregraphics/cgconfigureoption/forapponly)提交，实体屏跟随渲染源。复核主屏点尺寸、像素和副屏后才交给 [ScreenCaptureKit](https://developer.apple.com/documentation/screencapturekit/scdisplay) 按协商长边等比缩采样。断开直接释放临时渲染源，避免先解除镜像时出现多余桌面。新会话等待上一块屏幕从系统列表消失。
- [Windows 主屏逻辑](../native/windows/primary-desktop.hpp)对源、目标、尺寸、刷新率和独立副屏布局建立快照。[Windows 显示配置适配器](../native/windows/primary-desktop-win.hpp)使用 [SetDisplayConfig](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-setdisplayconfig) 先验证再临时应用，不写入显示配置数据库。优先精确的原生模式，再尝试由 Luma 管理、未被占用的虚拟输出，和实体主屏共用高分辨率桌面。要求驱动支持该布局。失败时回退并重新枚举，若用户已更改布局，不覆盖用户的新配置。
- [屏幕协议](../core/src/session/displays.rs)使用会话内的数字标识。目录和控制消息带有版本号，源切换时停止旧采集与编码，重置输入和画面参考链，在新屏关键帧和确认到达前抑制输入。媒体队列中的输入保留原始版本号，原生注入线程持有目标锁时复核。只读会话也能选屏。支持该能力的网页通过 WebRTC 数据通道交互，老页面保留单屏。
- [驱动打包](../scripts/build-display-driver.sh)固定 [Virtual Display Driver 26.12.3 的 x64 Driver Only](https://github.com/VirtualDrivers/Virtual-Display-Driver/releases/tag/26.12.3)。首次编译下载到 `.tools/display-driver/26.12.3-x64.zip`。压缩包 SHA-256 为 `9238068c6288e05445381e7bfb111d71e1a554d44f5f9293d5156d181c83c066`。三个原厂文件逐项核对后随 [MIT 声明](../packaging/windows-display/LICENSE-MttVDD.txt) 嵌入辅助程序。构建不安装驱动。
- 普通安装器以当前用户运行。交互完成页的驱动入口默认未选中，静默安装跳过。独立的[管理工具](../packaging/windows-display/setup.cpp)通过系统 UAC 运行，经本机点击后执行[驱动包暂存](https://learn.microsoft.com/en-us/windows-hardware/drivers/install/preinstalling-driver-packages)和[单个设备安装](https://learn.microsoft.com/en-us/windows/win32/api/newdev/nf-newdev-diinstalldevice)。它不会导入自签根证书或修改系统签名策略。移除设备时核对登记的实例和归属标记，只[卸载专用设备](https://learn.microsoft.com/en-us/windows/win32/api/newdev/nf-newdev-diuninstalldevice)，保留 Windows 驱动仓库中的包。

### 显示器暂不可用时

- [Mac 采集](../native/mac/desktop.mm)在共享会话中申请临时的显示电源断言。遇到休眠、空白帧或中止时，停用旧输入目标并释放旧采集链，按退避间隔重试。只有系统明确报告没有在线显示器时才尝试[独立虚拟主屏](../native/mac/primary-mode.hpp)。录屏权限被拒绝时结束采集。见 [Apple IOKit](https://developer.apple.com/documentation/iokit/1557127-iopmassertiondeclareuseractivity)。
- [Windows 采集](../native/windows/stream.cpp)只在会话采集线程使用 [SetThreadExecutionState](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-setthreadexecutionstate)。[当前桌面检查](../native/windows/desktop-active.hpp)查询 [UOI_IO](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-getuserobjectinformationw)，不会切换到安全桌面。恢复后，只有新源发出首个可解码画面才绑定输入。
- [Mac 等待画面](../native/mac/display-wait.hpp)和 [Windows 等待画面](../native/windows/display-wait.hpp)在应用内生成。等待期间缓存一张压缩关键帧，按需重发。原生客户端和 WebRTC 共用这一机制。网络中断仍由会话层处理。
- [Windows 显示](../native/windows/gpu.cpp)把原色、转色和预测画面提交到独立的 BGRA 纹理。原尺寸播放复用一张完整纹理，缩放时沿用滤镜的输入纹理。每次向翻转缓冲区提交完整结果，避免重绘时依赖此前已提交的缓冲区。参考 [DXGI 交换效果](https://learn.microsoft.com/en-us/windows/win32/api/dxgi/ne-dxgi-dxgi_swap_effect)。

### Mac 的系统权限

启动时先创建[菜单栏项目](../native/mac/status-item.hpp)，再在后台读取钥匙串。主线程在结果返回后继续初始化。等待期间保留退出入口，禁止开始共享。用 `scripts/test-mac-status.sh` 和 `scripts/test-host-ui.sh` 可模拟授权未完成、主动退出和授权返回。

[共享界面](../native/mac/main.mm)通过[桌面服务](../native/mac/desktop.mm)检查录屏和辅助功能。用户选择「打开系统设置」时，应用再确认该项权限是否仍缺失，只打开对应设置页。Apple 对[辅助功能检查](https://developer.apple.com/documentation/applicationservices/1459186-axisprocesstrustedwithoptions?language=objc)的说明指出，开启提示后，系统异步弹窗，返回值不会体现这次弹窗的结果。录屏使用[预检接口](https://developer.apple.com/documentation/coregraphics/cgpreflightscreencaptureaccess%28%29)。

单独运行 `scripts/test-host-ui.sh --permissions` 可复测手动共享、保存、登录启动、取消、授权状态变化及面板打开失败。测试替换系统调用，不打开真实设置页。安装包检查还会核对每个架构的导入符号。

### 会话页面和输入法

- [AppKit 会话页面](../native/mac/session-pane.hpp)将设备列表与会话页面分组。远程事件由应用显式分发，匹配当前连接、按下与抬起的控件和时间。重连或结束时移除草稿。本机打开的面板使用原有处理逻辑。浏览器状态只取内存中的公开元数据。
- [Windows 会话面板](../native/windows/shared-panel.hpp)复用性能设置的布局，限制可保存字段。共享来源的下拉列表只接受当前性能面板持有的画质和编码列表。文件页仅绑定入站会话。此面板与本机的访问凭据、网页管理和授权确认分开。
- [Windows 按键路由](../native/shared/keyboard.hpp)识别普通 F7，以及输入法发出的带物理 F7 扫描码的 VK_PROCESSKEY。普通重复消息不会再次切换。映射后的输入法请求经现有 LD_IME 通道传输。
- [Mac 输入源选择](../native/mac/input-source.hpp)在主线程读取已启用且可选择的输入源。系统保留默认输入源切换键时发送一次完整组合键，否则直接选择。约 180 毫秒后检查实际输入源。若系统快捷键未生效且焦点与会话仍有效，只向原定目标补选一次，随后复核。输入重置、后续请求与断开会使待执行的操作失效。结果提示不抢焦点，诊断信息只含状态类别。
- [调度测试](../tests/keyboard-mac.mm)使用合成输入源和手动队列。[主页输入测试](../tests/mac-home-input.hpp)直接分发内存中的标记事件，校验同名本机弹窗、紧凑尺寸、断线重连和旧操作失效。[跨平台按键](../tests/keyboard-interop.hpp)通过回环会话核对正常和经过输入法处理的 F7 次数。以上用例均不向实际系统发按键。

### 浏览器访问

- 前端 HTML、CSS、JavaScript 用 `include_bytes!` 打包进 Rust 库，无外部字体、脚本、分析 SDK 或独立 Node 服务。网页使用 [RTCPeerConnection](https://developer.mozilla.org/en-US/docs/Web/API/RTCPeerConnection)，共享端使用 [str0m](https://docs.rs/str0m/latest/str0m/)。只有在存在启用的浏览器授权、开始共享、允许 UDP 时才打开 HTTPS 监听。
- TCP 49329 提供固定静态资源及两个同源 POST 接口。要求请求主机为实际目的 IP 和端口。访问密钥为独立的 32 字节随机值。浏览器从 URL 的片段读取密钥后立刻移除片段，在授权请求头携带密钥。页面禁止第三方内容、外部嵌入、缓存以及摄像头和麦克风请求。把整个链接视为等同于密码的凭据。
- HTTPS 在授权管理、已有会话及重连时保留。第一条链接启用时启动监听，最后一条停用时释放 HTTPS 端口。占用状态可通过有效的 `/v1/info` 请求获得。占用期间新会话请求返回 409，失效授权返回 403。只撤销使用中的链接才会终止对应的浏览器会话，其他授权和凭据变更不触发重连。
- macOS 通过 `--local-metrics` 启动可在标准输出查看本次运行的汇总计数。`web` 行按 HTTPS 监听周期累计 TCP 接入、TLS 握手、页面、验证通过或拒绝、连接请求和忙碌次数。`verified` 指有效信息查询，`busy` 指因占用而被拒的新连接请求。`perf` 行显示帧率、网络、排队和恢复。日志不包含密钥、IP、屏幕、键盘或剪贴板内容。单个页面可能产生多个连接。仅凭一次本机自测不能判断另一台电脑是否可达。
- TLS 1.3 使用保存在本机系统凭据存储中的自签证书。应在首次访问前通过可信渠道核对证书 SHA-256 指纹。重新签发会改变指纹，保留授权密钥。没有分发私有 CA 或自动更改系统信任。浏览器面板中的每个授权可单独暂停、换新或删除。
- WebKit 在旧版网页的 `no-referrer` POST 中可能发送 `Origin: null`，导致密钥验证前返回 400。[网页请求](../core/src/browser/client/app.js)在移除密钥片段后显式使用同源根地址和 `same-origin`。服务端仍然匹配 Host、Origin 及存在时的 Sec-Fetch-Site。仅接受 JSON 和可选 UTF-8 参数。验证失败不会返回占用信息。
- [初始协商](../core/src/session/browser.rs)支持同一授权的两份独立 SDP。原地址保留 ICE-lite，限制在 HTTPS 的本机地址和来源 IP。第二条使用 [完整 ICE](../core/src/browser/rtc/direct.rs)，通过 [网卡选择](../core/src/paths/web.rs)在至多两张其他物理 IPv4 网卡上绑定 UDP 49330–49337。仅在浏览器和共享端都支持时启用。旧版可按单通道工作。
- 共享端用传输套接字查询 STUN，浏览器只可使用内置 STUN 地址。回环测试不向公网发送请求。重新协商仅使用当前已验证的有序数据通道。共享端限制地址、端口、候选、检查次数和数据包大小，交由 str0m 验证 ICE 和 DTLS 指纹。浏览器自行决定可用网卡，参见 [ICE 连通性检查](https://www.rfc-editor.org/rfc/rfc8445.html#section-7)和[浏览器的地址处理策略](https://www.rfc-editor.org/rfc/rfc8828.html)。不添加 TURN。
- [线路管理](../core/src/session/browser/routes.rs)比较最近 5 次往返的中位数。至少 3 个样本后，独立路径在 2 毫秒误差内优先。正常切换时先经备用通道发送一张关键帧，浏览器确认可解码，再沿旧通道按序交接输入。不会持续复制视频。原通道意外中断时释放按键并等新图像。画面不变或网页在后台时不按零帧判定故障。备用通道失效后按 12、24、48、96、120 秒退避，至多保留两条 WebRTC 连接。停用链接会结束整个会话。
- 两条路径共用一份 H.264 编码和可选 Opus。键鼠使用有序可靠数据通道，长度、坐标、键值和角色均由共享端校验。Mac 主页通过同一个输入队列处理网页与原生左键，要求同一活动会话在最上层可用控件上成对按下和松开。系统授权、访问密钥与本机独有操作继续受限。
- 网页按设备像素提供适应窗口和原始像素模式。JS 读取 `getStats()` 和视频帧呈现回调回传实时数据。Mac 端对 1080p60 高码率使用更细量化，4K60 WebRTC 保留三个编码位置，低分辨率保持两个。浏览器使用单独协商的静止画面增强。原生端的局部更新协议、文件和剪贴板通道仍由原生客户端使用。
- [媒体节奏控制](../core/src/browser/rtc/pace.rs)对 RTP 包按时钟限速，保留音视频和重传数据的传输顺序。允许 24 至 48 KiB 的短突发。当前视频分片未送完时暂缓读取下一帧，RTCP、STUN、输入和心跳仍可处理。套接字写入失败不扣减额度。第一帧的发包速率上限为 38 Mbps，此后的上限按目标码率的 1.4 倍计算。起始容量估计为 42 Mbps。媒体活跃时用 8 字节的回显测量排队时间，同一会话至多等待一条回显。链路繁忙且连续两次高出近期最低往返时间至少 4 ms 时减缓发包，稳定后逐步恢复。该机制仅控制发包间隔。WebRTC 的正常等待不参与原生发送阻塞降码判断。自适应模式继续跟踪 RTT、有效流量区间的丢包和缓慢恢复。Mac 的 VideoToolbox 同时尝试使用 [DataRateLimits](https://developer.apple.com/documentation/videotoolbox/kvtcompressionpropertykey_dataratelimits) 约束 150 ms 时间窗内的视频数据量。
- [浏览器接收端](../core/src/browser/client/app.js)请求较短的播放与抖动缓冲。双方协商 [WebRTC 播放延迟扩展](https://webrtc.googlesource.com/src/+/refs/heads/main/docs/native-code/rtp-hdrext/playout-delay/)时也在视频中携带最小与最大值均为零的提示。实际等待时间由浏览器决定。工具栏用相邻采样的 [totalProcessingDelay](https://www.w3.org/TR/webrtc-stats/#dom-rtcinboundrtpstreamstats-totalprocessingdelay) 差值除以新解码帧数，其中已经包含解码时间。网络 RTT 单独显示。
- 实体鼠标按下、释放时仅在坐标变化时补发位置。输入通道积压时可以合并移动，按键和滚轮保持顺序，发送按钮前先送最新位置。触摸、捕获失败、失焦和只读界面各有回归用例。
- [网页增强](../core/src/browser/detail.rs)在双方开启增强且画面停稳约 120 ms 后尝试复制 BGRA。后台压缩一张 LZ4 图片，限制为目标码率半秒的字节数和 4 MiB 两者中的较小值，按不超过 12 KiB 的消息分批发送。新视频会取消剩余数据。浏览器用 [requestVideoFrameCallback](https://developer.mozilla.org/en-US/docs/Web/API/HTMLVideoElement/requestVideoFrameCallback) 得到实际显示帧的 RTP 时间戳，对齐尺寸、偏移和时间戳后才交给 Worker 解压。贴图前再次校验画面，切换帧、重连或关闭后清除覆盖层。
- [手势](../core/src/browser/client/gestures.js)按同一次触摸序列区分单指与双指。两指进入后取消尚未发送的单击与长按。指距变化用于本地缩放，同向移动向当前指针位置发送滚轮。两指先后抬起时会等到所有手指离开才接受新的单击。分帧上报用首个有效移动的时间判定。
- [虚拟鼠标](../core/src/browser/client/mouse.js)让屏幕上的左右键、滚轮、远程画面和实体鼠标共用归一化指针。按钮与触摸同步拖动时只释放各自按下的键。只读、失焦、断开、暂停时清理拖动和待决动作。
- [屏幕键盘](../core/src/browser/client/controls.js)以共享端的系统选择键位。横屏键盘和画面共享一个网格区域，只有浮层实体接收触摸。把手在浏览器派发点击后才换边，防止落到移动后的按键。拖动位置使用可移动范围的比例，横竖屏切换、安全区和全屏变化后仍在屏内。
- [浏览器输入](../core/src/session/browser.rs)保留实体键盘的跨系统映射。虚拟按键使用 `LDK1` 单次组合键消息，按共享端布局解析。修饰掩码的低四位依次是 Control、Shift、Alt 或 Option、Windows 或 Command。只允许有效的非修饰目标键，仍受会话控制权限约束。[组合键测试](../core/src/keyboard.rs)覆盖两种目标系统和已按下修饰键的组合。
- Windows 使用[局部缓冲绘制](../native/windows/paint.hpp)。[重绘测试](../tests/windows-redraw.hpp)对比连续切换页签之后与整页重绘后的像素，并统计重复刷新、悬停、菜单和弹窗的重绘范围。

## 原生 2K 和 4K 专项测试

回环测试使用合成桌面、独立测试窗口和本地队列。默认模拟往返 100 毫秒，视频接收线程按指定服务时间工作。下面的 `--response` 使用 Windows 播放线程和模拟按钮，测量真实程序的提交时间。运行前需配置下节所述的隔离 Wine 前缀。

```bash
LUMA_TEST_EDGE=3840 LUMA_REQUIRE_EXACT=1 scripts/test-detail-link.sh --uplink 8
LUMA_TEST_EDGE=2560 LUMA_REQUIRE_EXACT=1 scripts/test-detail-link.sh --uplink 8 --tcp
LUMA_TEST_EDGE=3840 LUMA_REQUIRE_SCROLL=1 scripts/test-detail-link.sh --run --article --border --duration 12 --cap 6 --uplink 120
LUMA_TEST_EDGE=3840 LUMA_REQUIRE_OPENING=1 scripts/test-detail-link.sh --run --article --border --duration 12 --uplink 4
LUMA_TEST_EDGE=3840 LUMA_REQUIRE_OPENING=1 scripts/test-detail-link.sh --run --article --border --duration 12 --uplink 4 --tcp
LUMA_TEST_EDGE=3840 LUMA_REQUIRE_OPENING=1 scripts/test-detail-link.sh --run --article --border --lead 164 --duration 24 --uplink 4
LUMA_TEST_EDGE=3840 LUMA_REQUIRE_OPENING=1 scripts/test-detail-link.sh --run --article --duration 24 --uplink 2
LUMA_TEST_EDGE=3840 LUMA_REQUIRE_OPENING=1 scripts/test-detail-link.sh --run --article --border --duration 24 --uplink 2
LUMA_TEST_EDGE=3840 scripts/test-detail-link.sh --run --article --border --duration 24 --uplink 4 --rtt 200
LUMA_TEST_EDGE=3840 scripts/test-detail-link.sh --run --article --border --uplink 8 --tcp
LUMA_TEST_EDGE=3840 scripts/test-detail-link.sh --run --mixed --uplink 8
scripts/test-software-decoder.sh
scripts/test-window-scale.sh
LUMA_SUSTAIN_EDGE=3840 scripts/test-sustain.sh --response
LUMA_SUSTAIN_EDGE=3840 python3 tests/detail-link.py scripts/test-sustain.sh --response --uplink 8
LUMA_SUSTAIN_EDGE=3840 python3 tests/detail-link.py scripts/test-sustain.sh --response --uplink 8 --tcp
LUMA_SUSTAIN_EDGE=3840 python3 tests/detail-link.py scripts/test-sustain.sh --response --border --uplink 4
LUMA_SUSTAIN_EDGE=3840 python3 tests/detail-link.py scripts/test-sustain.sh --response --border --uplink 4 --tcp
```

`--article` 每行生成不同的中文，滚动时逐行露出新内容，`--border` 添加固定纹理边框，`--lead 164` 将测试文章的滚动提前 164 个采集周期，`--mixed` 在原色和视频之间切换，`--video` 关闭原色增强。普通文字页上的 `LUMA_REQUIRE_EXACT` 要求首帧无损，光标阶段至少 90% 帧无损，且通过滚动检查。`LUMA_REQUIRE_SCROLL` 只验证滚动阶段，要求至少 90% 帧无损，且每秒平均超过 30 张无损真帧。`LUMA_REQUIRE_OPENING` 检查慢速首帧的传输进度、逐字节一致性和滚动时平均每秒至少 40 张无损真帧。窗口缩放用独立的标量 Lanczos-3 参考比较 GPU 回读结果。旧 Wine 设备测试回退。需要额外验证功能级别 10 以上的路径时，可将 `LUMA_TEST_D3D11` 指向已核验的测试用 x64 D3D11 实现。测试脚本只在隔离的临时目录载入它，应用与安装包中没有这个测试组件。

采用 `--local-metrics` 启动的 Mac 仅输出受限的数值统计。原生通道中的 `detail_version` 表示协商出的原色协议版本。两端为 0.4.17 时应为 7，一端为 0.4.13 时应为 6。用 `rgb_fps` 确认实际的原色帧率，`first_percent` 记录大首帧正在传输时的百分比。新增的 `route` 值 0–5 依次表示入口 UDP、局域网、其他组网、映射公网、TCP 兜底与已知组网中继。`routes` 是已验证路径数，`switches` 是本次通道切换次数。`origin_us` 和 `selected_us` 是入口与当前路径的探测往返微秒数，零表示尚无有效样本。

## 验收命令

准备同一工具链并提供 Node 22 以上和 Chrome 或 Chromium。可设置 `CHROME` 为实际可执行文件路径。浏览器测试会创建和清理临时配置目录，使用回环地址和临时授权。测试为本机临时证书开启 localhost 例外，不会更改用户的浏览器配置或系统证书。测试浏览器占用本机回环地址 TCP 49329，请串行运行。设置 `LUMA_BROWSER_ROUTE=1` 时，[路由测试](../tests/browser-route.mjs)用两个独立的临时 Chrome 上下文对照直连和拒绝连接的本机代理。只请求无密钥首页，测试代理不转发流量。参考 [Chromium 代理选择说明](https://chromium.googlesource.com/chromium/src/+/HEAD/net/docs/proxy.md)。

```bash
source scripts/env.sh
cargo fmt --check
cargo clippy --locked --all-targets -- -D warnings
cargo test --locked
scripts/check.sh
scripts/verify-mac.sh arm64 x86_64
```

`scripts/check.sh` 会重新打包。指定 `WINE` 为 Wine 可执行文件路径、`WINEPREFIX` 为项目 `.tools/` 内专用的、一次性测试前缀，才运行 Windows 安装和跨平台测试。前缀只能包含隔离测试用户，不可通过符号链接映射实际桌面或个人目录。Windows 安装测试会安装、迁移及卸载测试版。Mac 安装测试默认离线，不启动真实桌面共享。

`scripts/test-mac-status.sh` 离屏检查菜单栏图标、文字、角标、性能提示和操作。`scripts/test-dashboard.sh` 检查真实连接的双向卡片、合并去重、断开与发现状态恢复。`scripts/test-mac-ui.sh` 用测试地址和内存凭据渲染界面。`scripts/test-host-ui.sh` 在内存或隔离凭据存储中覆盖权限引导、会话并存、连接后自动收起、恢复与手动断开、远程操作主页、访问热更新和网卡切换。用 `LUMA_BROWSER_REFRESH=1` 运行两个浏览器测试入口，Chrome 会验证在已启动的共享上增加第一条授权、流中修改其他授权，以及撤销当前链接。

多屏回归在 `scripts/check.sh` 中。也可单独执行以下命令。Mac 合成屏幕通过编译期替身拦截桌面与输入接口，脚本检查导入符号。WebRTC 用独立 Chrome 配置和本机临时凭据。Windows 多屏回环依赖前面生成的两个 release 静态库、OpenH264 和隔离的 Wine 环境。

```bash
scripts/test-displays.sh
scripts/test-desktop-switch.sh
scripts/test-mac-copy-keys.sh
scripts/test-appkit-shortcuts.sh
LUMA_BROWSER_EDGE=2560 scripts/test-desktop-switch.sh --webrtc
LUMA_BROWSER_EDGE=3840 scripts/test-desktop-switch.sh --webrtc
scripts/test-display-bridge.sh
scripts/test-win-display-recovery.sh
LUMA_TEST_DISPLAY_SLEEP=1 LUMA_BROWSER_EDGE=3840 scripts/test-desktop-switch.sh --webrtc
```

**手动运行的本机显示器测试**。下列命令会临时改变当前 Mac 的主屏模式，可能短暂闪屏或重新排列窗口。仅在单屏、没有活跃远控且可以临时切换显示的测试机上手动运行。先运行 `scripts/test-displays.sh` 编译。`--temporary-main-and-side` 会额外创建独立的 1080p 测试副屏。验收只检查系统报告的模式和自建测试窗口，不采集桌面、不注入输入。常规脚本仅编译这项测试。

```bash
target/displays/mac-primary-mode --temporary-main 2560 120
target/displays/mac-primary-mode --temporary-main 3840 60
target/displays/mac-primary-mode --temporary-main-and-side 2560 60
target/displays/mac-primary-mode --temporary-main-and-side 3840 60
```

可独立运行以下附加用例。`local_directory_count_only` 仅读取本机组网状态并输出汇总数量。其余跨平台测试使用合成媒体、回环网络与专用测试设置。

```bash
cargo test --locked local_directory_count_only -- --ignored --nocapture
scripts/test-mac-copy-keys.sh
scripts/test-files.sh
LUMA_TEST_BULK_FILES=1 scripts/test-files.sh
LUMA_TEST_FILE_CACHE=1 scripts/test-files.sh
LUMA_TEST_FILE_CACHE=1 LUMA_TEST_BULK_FILES=1 scripts/test-files.sh
scripts/test-mac-clipboard-move.sh
scripts/test-win-clipboard-move.sh
scripts/test-retina-quality.sh
scripts/test-mac-capture.sh
scripts/test-mac-references.sh
scripts/test-dashboard.sh
scripts/test-heartbeat-pair.sh
scripts/test-win-viewer-input.sh
scripts/test-win-swapchain.sh
# 可选，额外运行 5 分钟的 1080p 隐藏窗口重绘检查
scripts/test-win-swapchain.sh --soak
scripts/test-stripe-replay.sh
scripts/test-mac.sh 6 extended
scripts/test-mac.sh 8 displays
scripts/test-mac.sh 420 mixed
scripts/test-shaped.sh 15 retry scroll
scripts/test-interop.sh
scripts/test-sustain.sh 420
LUMA_SUSTAIN_EDGE=2560 scripts/test-sustain.sh 350
LUMA_SUSTAIN_EDGE=3840 scripts/test-sustain.sh 350
LUMA_SUSTAIN_EDGE=2560 scripts/test-sustain.sh --response
LUMA_SUSTAIN_EDGE=3840 scripts/test-sustain.sh --response
scripts/test-quality.sh
node tests/quality-page.mjs --preview
scripts/test-mac-ui.sh
node tests/browser-pixels.mjs
node tests/browser-gestures.mjs
swift tests/browser-webkit.swift --sweep
LUMA_BROWSER_ROUTE=1 LUMA_BROWSER_RECOVER=1 LUMA_BROWSER_CONTROLS=1 LUMA_BROWSER_DETAIL=1 scripts/test-browser.sh
LUMA_BROWSER_SHAPED=1 LUMA_BROWSER_SOAK_SECONDS=15 scripts/test-browser.sh --run
LUMA_BROWSER_SOAK_SECONDS=420 LUMA_BROWSER_RECOVER=1 LUMA_BROWSER_PROFILE=1 scripts/test-browser.sh --run
LUMA_BROWSER_SOAK_SECONDS=420 LUMA_BROWSER_RECOVER=1 scripts/test-browser.sh --run
LUMA_BROWSER_EDGE=2560 scripts/test-browser.sh --run
for edge in 2560 3840; do
    LUMA_BROWSER_LATENCY=1 LUMA_BROWSER_EDGE=$edge scripts/test-browser.sh --run
    LUMA_BROWSER_LATENCY=1 LUMA_BROWSER_EDGE=$edge LUMA_BROWSER_PROFILE=1 \
        LUMA_BROWSER_SHAPED=1 LUMA_WEB_UPLINK_MBPS=96 LUMA_WEB_QUEUE_KIB=192 \
        LUMA_WEB_ONE_WAY_MS=5 scripts/test-browser.sh --run
done
LUMA_BROWSER_EDGE=3840 LUMA_BROWSER_DETAIL=1 LUMA_TEST_BROWSER_MS=11800 scripts/test-browser.sh --run
LUMA_BROWSER_PATHS=1 LUMA_BROWSER_PATHS_RETRY=1 LUMA_BROWSER_CONTROLS=1 scripts/test-browser.sh --run
LUMA_BROWSER_PATHS=1 LUMA_BROWSER_PATHS_LOSS=1 scripts/test-browser.sh --run
LUMA_BROWSER_SAMPLE=1 scripts/test-browser.sh --run
LUMA_BROWSER_SAMPLE=1 LUMA_BROWSER_BASELINE=1 scripts/test-browser.sh --run
LUMA_BROWSER_ROUTE=1 LUMA_BROWSER_CONTROLS=1 LUMA_BROWSER_DETAIL=1 LUMA_BROWSER_RECOVER=1 scripts/test-browser-win.sh
scripts/source-archive.sh
(cd dist && shasum -a 256 -c SHA256SUMS-0.4.17.txt)
```

[双路径测试](../tests/browser-paths.mjs)用 `LUMA_BROWSER_PATHS=1` 在隔离的 Chrome 环境中启用两条回环 UDP 连接，只调整临时会话的协商信息。测试不查询外部 STUN。叠加 `LUMA_BROWSER_PATHS_RETRY=1` 检查主路丢失后的重试，另一次单独叠加 `LUMA_BROWSER_PATHS_LOSS=1` 检查保留小包心跳、丢弃大视频包的情形。

`LUMA_BROWSER_SOAK_SECONDS` 开启网页控制端长时间测试。设为 5 的整数倍，最多 3600 秒。每五秒检查同一会话视频解码、播放、音频和控制通道，等待结束后再操作测试鼠标和键盘。两种合成发送端均可加 `LUMA_BROWSER_RECOVER=1` 检查断流后的自动恢复。

[点击测试](../tests/browser-latency.mjs)用 `LUMA_BROWSER_LATENCY=1` 启动。独立 Chrome 目标声明 Win32，Chrome 通过 WebRTC 向合成的 Mac 桌面发送 16 次实体鼠标按下、停留和释放。Mac 接到释放才改变测试色块。每次记录释放到浏览器提交对应画面的时间，取值包含下一次绘制的预计显示时刻。输出毫秒样本、中位数、P90 和最大值。该方法未测真实 Windows 显卡和显示器发光时刻。按住期间的额外拖动、重复按键、漏掉反馈或收发分辨率不符都会使检查失败。[实体鼠标测试](../tests/browser-mouse.mjs)还覆盖 1:1、缩放、拖动、边缘释放、捕获失败、拥堵、失焦和仅查看。

`LUMA_BROWSER_SHAPED=1` 在控制测试中插入[回环 UDP 队列](../tests/browser-shaped.mjs)。它只将合成测试的 127.0.0.1 端口映射到本机临时端口，真正的 WebRTC 握手和加密媒体仍由应用和 Chrome 处理。默认带宽 72 Mbps、缓存 96 KiB、单程附加 5 ms。可用 `LUMA_WEB_UPLINK_MBPS`、`LUMA_WEB_QUEUE_KIB`、`LUMA_WEB_ONE_WAY_MS` 改变条件。此测试只处理单次对等连接，和自动重连用例分开运行。队列丢包、浏览器渲染丢帧和冻结是三个不同指标。

`LUMA_BROWSER_DETAIL=1` 会用合成文字或色块停顿 3.5 秒，检查视频与增强层像素、时间戳、布局和恢复运动后清除。`LUMA_BROWSER_CONTROLS=1` 注入合成触控，检查单指左右键、双指滚动与缩放、键鼠联动、系统布局和只读模式。横屏用 806 × 372 及多种尺寸核对开合、换边、拖动前后的远程视口、视频、指针和增强层。另测 3 倍像素密度及安全区和全屏。用 `node tests/browser-gestures.mjs` 可单测手势时序。指定 `LUMA_SCREENSHOTS` 目录可保存合成网页图。另可运行 [WebKit 离线测试](../tests/browser-webkit.swift)，它使用系统框架、合成的视频尺寸和内存输入接收器复测双端布局与屏幕旋转，无需连接设备。

[安装版快捷键验收](../scripts/verify-windows.sh)可在上述隔离环境中依次执行 `scripts/test-bridge.sh` 和 `scripts/verify-windows.sh --stream`。Windows 安装版在三次连接中发送左右 Ctrl 配合空格、C 和 V，再按 F7。Mac 检查传输的事件序列，将其中的复制、粘贴事件交给[无窗口 AppKit 测试](../tests/mac-appkit-shortcuts.mm)的两个标准文本视图。测试使用专用粘贴板，编译时替换系统事件投递入口，并核对链接符号。

`--response` 用[测试版 Windows 播放器](../tests/response-win.cpp)在同一单调时钟上记录 32 次按钮释放到原色画面提交的耗时。[Mac 测试端](../tests/response-host.mm)生成滚动文字，仅在收到释放消息时改变页头的 8 个标记像素。播放器调用正常的显示函数后才读标记，检查所有像素和事件顺序。结果包含输入、合成桌面的下一次刷新、传输、重建和窗口提交。若变化首次走压缩视频，以后续首张确认的原色画面计时，主机另报首张即为原色的次数。此测试不含实机桌面采集和屏幕扫描显示。已编译后可以加 `--run` 重复运行。

[桌面持续性验收](../scripts/test-sustain.sh)在回环上用 Mac 生成滚动文字，Windows 在隐藏的测试窗口中解码、提交。两次短时丢包外，额外切断网络两次，每次 4.32 秒。在连续静默约 3.7 秒时向测试会话加入一次鼠标移动和一次按下、抬起，检查恢复次数、关键帧、重复操作和补帧。另用 `LUMA_SUSTAIN_EXPIRE=1 scripts/test-sustain.sh --run 35` 将两次断网分别延长至 6 秒，重连开始就发出模拟操作。恢复时只应保留指针位置，超过 2 秒的按下与抬起必须同时过期。设为 350 秒时第二次断开安排在第 310 秒。

[双向心跳验收](../scripts/test-heartbeat-pair.sh)用 Mac 和 Windows 两个 Rust 测试进程轮流担任应答端。需要专用 Wine 前缀。测试使用回环地址的临时 UDP 端口，不启动屏幕共享，也不接触真实组网设备。常规单元测试跳过这一项，由配套脚本单独执行。观察器采用与应用相同的 700 毫秒刷新周期，检查首次应答、再次续期、超时以及同一地址恢复后的模式更新。

`LUMA_TEST_PARK_VIEWER=1 scripts/verify-windows.sh --hd` 在 1080p 接收过程中收起、恢复 Windows 远程窗口，检查后台解码、停止绘制和恢复后静止帧重绘。安装版测试会区分系统接受通知区域图标后隐藏窗口与图标不可用时最小化到任务栏两条路径。前者还要向测试进程模拟一次托盘单击回调，检查能否还原主页。可在 `--hd` 后指定 12–3600 秒，默认 12 秒。例如 `LUMA_TEST_PARK_VIEWER=1 scripts/verify-windows.sh --hd 360` 可验证收起超过 5 分钟后的恢复。测试使用合成滚动桌面，发送端检查会话状态，接收端在解码连续 5 秒没有进展时记为失败。Mac 端的 `scripts/test-mac.sh` 用合成画面观察 AVSampleBufferDisplayLayer 的实际提交次数和最后一帧像素。

[Mac 编码恢复测试](../scripts/test-mac-references.sh)在内存中模拟编码回调失败、关键帧提交失败和在途的依赖帧。[Windows 显示测试](../scripts/test-win-swapchain.sh)需要 D3D11 BGRA 设备。测试会逐像素核对 1716 × 966、1080p 和 4K 的行填充，向隐藏窗口交替提交原色帧和视频帧，并切换采集分辨率。测试不采集桌面。测试适配器声明支持 DXGI NV12 纹理时，额外测试实际的数组切片读取。Wine 的 BGRA 设备不涵盖实体 Windows 显卡的硬件视频解码和驱动转色。

[跨系统条纹回放](../scripts/test-stripe-replay.sh)把 Mac VideoToolbox 生成的四组本地合成画面传给 Windows 版 OpenH264，检查解码、补帧与逐行取色。它不会连接其他设备，测试结束后清理临时视频文件。

给 [文件剪贴板测试](../scripts/test-files.sh) 设置 `LUMA_TEST_BULK_FILES=1` 会启用 [101 项批次](../tests/file-batch.hpp)。每批含一个 32 MiB 加 173 字节的二进制文件和 96 个独立的小文件。测试会降低传输速率，让首个粘贴请求过期，然后重新发出一次快捷键，检查目标端收到的粘贴次数和剪切备份。默认测试仍使用 5 项小批次。

`LUMA_TEST_FILE_CACHE=1` 单独测试缓存回收。开启隔离的 Wine 后，Mac 和 Windows 分别作为共享端，覆盖 UDP 和 TCP。先将同一批次粘贴到两个测试目录，确认当前剪贴板可以复用，再把剪贴板换成文字。测试按正式计时等待回收，并重新核对两处目标的目录和文件内容。另加 `LUMA_TEST_BULK_FILES=1` 时最大文件改为 65 MiB 加 173 字节，以验证大文件的保护期。每个方向需等待约六分钟，另计文件传输时间。

`scripts/test-quality.sh` 需要隔离的 Wine 环境，分别用 1080p、2K 和 4K 渲染、传输、解码，核对 GDI 像素并生成可离线查看的[画质对照页](https://github.com/peaklee3020-commits/luma-direct/releases/download/v0.4.17/Luma-Direct-0.4.17-Quality.html)。同一档内固定码率上限，开启和关闭原色增强各测 180 帧。逻辑布局固定为 1920 × 1080 点，2K 样片用 vImage 把双倍像素的源画面缩至 2560 × 1440。`scripts/test-sustain.sh` 使用同一布局，在滚动中插入短丢包和两次 4.32 秒中断。`node tests/quality-page.mjs --preview` 在网络关闭的临时浏览器中核对各档位、原图、滑块、同字号像素差异和页面宽度，输出测试截图到 `target/quality-report`。`scripts/source-archive.sh` 检查归档内容并生成校验文件。请保留 `Cargo.lock`、前端资源和 NSIS 的附加脚本文件。
