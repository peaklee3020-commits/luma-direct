# 安全与隐私 · Security

[使用手册](docs/GUIDE.zh-CN.md) · [安装与校验](docs/INSTALL.md) · [协议说明](docs/BUILD.md) · [报告问题](#报告安全问题)

Luma Direct 可以显示整个共享桌面、注入键鼠输入，并在双方允许时传送剪贴板和文件。请仅连接自己拥有或获明确授权操作的设备。0.4.17 的验证范围见[测试记录](docs/VERIFICATION.md)，没有经过独立安全审计。

## 选择访问范围

| 场景 | 建议 |
| --- | --- |
| 临时演示 | 使用仅查看权限，结束后断开并停止共享。网页链接用完后停用或删除 |
| 远程协助 | 使用当前临时配对码，按需授予控制权限。临时码自动更新只影响新连接 |
| 自有设备无人值守 | 在本机启用无人值守和个人电脑模式，配置独立长密码，谨慎保存设备信任。首次系统授权和登录需在本机完成 |
| 指定 VPN 或内网 | 限制首次接入网卡及允许的来源，检查本地防火墙和组网规则。应用不要求把共享端口映射到公网 |

**共享入口与媒体路径分别选择。** 用 VPN 地址登录成功后，自动和仅 UDP 模式可尝试独立的局域网或公网路径。组织要求流量始终在 VPN 内时，应先在网络层限制出站和入站路径。原生控制端可选择仅 TCP 并使用组网地址。仅 UDP 会排除已识别的组网中继，无法识别的底层转发仍取决于 VPN。

## 锁屏和现场可见性

已验证的连接可能跨越显示器熄屏或系统锁屏。共享期间，应用可请求保持显示器唤醒，现场屏幕可能亮起。**要结束访问，请在本机停止共享或退出应用。** 屏幕锁定不等同于撤销设备信任或网页链接。系统拒绝采集时，应用不能提供受保护的画面。请在本机处理登录和系统授权。

## 数据去向

- **版本检查**　默认每天通过 HTTPS 查询 GitHub 最新稳定版。可以在「检查更新」关闭自动检查。GitHub 可看到请求来源的网络地址，检查不附带访问密码、设备列表、远程画面、剪贴板或 GitHub 登录凭据。安装由本机用户发起，程序核对随应用发布的 Ed25519 公钥、清单签名、目标版本、平台和文件 SHA-256。Mac 还会核对原有应用身份。详见[更新指南](docs/UPDATES.md)。

- **发现与连接**　局域网可见时，附近节点可看到设备标识、地址和共享可用状态等发现信息。发现结果不能替代身份验证。读取本机 NetBird / Tailscale 状态用于生成候选。Luma 无需云端账号或公共设备目录。
- **外部服务**　进行独立 UDP 尝试时可能查询 `stun.cloudflare.com:3478`。STUN 能看到公网源地址与端口，查询不携带屏幕、剪贴板、密码或访问密钥。由本机操作系统和 VPN 管理的 DNS、网络策略及中继另行适用。详见[完整端口表](docs/GUIDE.zh-CN.md#端口和发现)。
- **原生授权**　原生连接采用 QUIC 或 TLS/TCP。凭据验证涉及会话绑定与双向确认。固定密码使用 Argon2id 派生，设备信任使用独立凭据。应用调用 macOS 钥匙串或 Windows DPAPI 保护本机访问设置。相关实现见[认证](core/src/auth.rs)、[凭据](core/src/access.rs)、[Mac](native/mac/access.mm)和 [Windows](native/windows/access.cpp)。
- **网页访问**　使用本机签发的 HTTPS 证书和 WebRTC。首次使用请通过可信渠道核对证书的 SHA-256 指纹。网络或浏览器无法核实时，改用已验证的原生连接。完整链接中的片段包含长期访问密钥，页面隐藏片段后，最初复制的链接依旧有效。请按密码对待，不要发到 Issue、短链接、在线二维码网站或公共聊天。
- **声音与输入**　系统声音可能包括其他应用的播放内容。授权操作时，对端可以操作已登录用户的桌面。敏感提示、系统凭据和首次授权请在本机处理。
- **剪贴板与文件**　跨设备同步默认关闭。双方打开后，新复制的内容可在按粘贴前发往对方。复制密码、令牌或私人材料前请断开同步会话。暂存目录不会代替备份，已改动、未成功写入剪贴板的收件和剪切备份可能保留。[文件保留与清理规则](docs/GUIDE.zh-CN.md#直接粘贴文件和文件夹)列出了位置、保护期和恢复条件。

## 撤销访问

1. 若存在可疑访问，先在本机停止共享或从菜单栏、托盘退出。系统允许时可按 Ctrl + Shift + F9 紧急停止共享。关闭窗口会收起程序，已有连接可能继续。
2. 在「访问管理」删除不再信任的设备，必要时更改固定密码。检查无人值守和登录后自启。主动断开当前来访，不要只等待临时码轮换。
3. 在「浏览器访问」停用、删除或重新生成受影响的链接。上述操作会结束使用该链接的网页会话。更换原生密码不会自动撤销网页链接。
4. 检查共享期间可能复制过的凭据和文件，必要时在各自服务撤销或轮换。只对仍需要的设备恢复访问。

## 报告安全问题

请以 [Releases](https://github.com/peaklee3020-commits/luma-direct/releases) 上的最新公开版本为复现基准。旧版本的历史记录用于对照，未承诺单独维护分支。

若仓库的 [Security 页面](https://github.com/peaklee3020-commits/luma-direct/security)提供 **Report a vulnerability**，请通过该入口私下报告。若入口不可用，请先发仅含「需要私密联系渠道」的普通 Issue，收到安全联系渠道后再发送细节。请勿公开可能导致未授权访问的复现细节或真实凭据。可提供受影响版本、平台、权限模式、合成场景下的现象和已知影响。

## English

Use only on devices you own or are authorized to manage. Treat the full browser URL as a long-lived credential. Verify its HTTPS certificate fingerprint over a trusted channel. Closing the window can leave sharing active. Stop sharing or quit explicitly. Revoke browser links separately from passwords and trusted devices. Clipboard sync can transfer newly copied content before paste. UDP path discovery may expose your network address and port to a public STUN service.

No independent security audit has been completed. Use GitHub private vulnerability reporting under [Security](https://github.com/peaklee3020-commits/luma-direct/security) when available. If it is unavailable, request a private contact channel in an issue without posting sensitive details. Include the affected release and platform. Keep links, pairing codes, IP addresses, personal files and unredacted logs out of public reports.
