# 版本记录 · Changelog

[安装与升级](docs/INSTALL.md) · [全部发布](https://github.com/peaklee3020-commits/luma-direct/releases) · [验证环境](docs/VERIFICATION.md)

## 0.4.17

[发行说明](docs/releases/v0.4.17.md) · [升级指南](docs/UPDATES.md) · [验证记录](docs/VERIFICATION.md)

- Windows 和 Mac 默认每天检查 GitHub 最新稳定版，可以关闭自动检查或手动检查。点击「升级并重启」后安装，保留设置和信任设备。
- 升级前检查远控会话、清单签名和安装包摘要。安装时运行离线自检，覆盖失败时尝试恢复旧版。
- Mac 发布包使用固定证书，保持应用身份。首次从临时签名迁移时可能仍需手动授权。

## 0.4.16

[发行说明](docs/releases/v0.4.16.md) · [测试记录](docs/VERIFICATION-0.4.16.md) · [完整改动](https://github.com/peaklee3020-commits/luma-direct/compare/v0.4.15...v0.4.16)

- **共享端恢复。** Mac 在屏幕待机后尝试唤醒和重建采集。没有在线显示器时尝试虚拟主屏。Windows 在安全桌面或显示输出不可用时暂停转发操作，等待桌面恢复。
- **控制端重绘。** Windows 保留完整图像，在原色、视频和预测帧之间切换时检查局部更新的底图。直连启动失败后可回到主页查看原因。
- **诊断。** Windows 离线显示检测新增三档 RGB 重绘。使用指南补充锁屏、熄屏、无显示器和账号登录状态的区别。

Windows now retains a full picture across repaints. An authenticated session can wait for capture to resume when the desktop becomes unavailable. See the release notes for platform limits.

## 0.4.15

[发行说明](docs/releases/v0.4.15.md) · [测试记录](docs/VERIFICATION-0.4.15.md) · [源代码](https://github.com/peaklee3020-commits/luma-direct/tree/v0.4.15)

- **浏览器接入。** 处理一类 WebKit 在画质选择前返回 HTTP 400 的问题，允许经授权的网页控制操作 Mac 主页。
- **网络。** 网页可以通过已有连接交换候选地址，再独立尝试 UDP 路径。切换时验证新画面。
- **双向文件。** 临时文件改存应用数据目录，避免目标目录多出一份。保留当前剪贴板，按保护期清理旧缓存。
- **公开发布。** 提供完整源码、构建脚本、安装包、可离线查看的画质样片和第三方许可声明。

The first public source package covers desktop and browser access, direct path checks, file transfers, build instructions and offline quality comparisons.

[更早的开发验证记录](docs/VERIFICATION-0.4.14.md)保留各版本的测试条件和限制。
