# Luma Direct 文档

[项目网站](https://peaklee3020-commits.github.io/luma-direct/) · [快速开始](QUICKSTART.md) · [应用内升级](UPDATES.md) · [未来计划](ROADMAP.md) · [中文主页](../README.md) · [English quick start](../README.en.md) · [0.4.16 发行记录](releases/v0.4.16.md) · [GitHub 下载](https://github.com/peaklee3020-commits/luma-direct/releases/tag/v0.4.16)

## 我想使用 Luma Direct

| 任务 | 文档 |
| --- | --- |
| 安装、校验或升级 | [安装指南](INSTALL.md) · [签名与权限](INSTALL.md#安装和首次授权) |
| Windows 和 Mac 互控 | [第一次连接](GUIDE.zh-CN.md#从-windows-控制-mac) · [切换屏幕](GUIDE.zh-CN.md#2k-与-4k-多屏切换) · [同时共享和控制](GUIDE.zh-CN.md#共享本机时连接其他设备) |
| 无人值守 | [密码、设备信任、登录后自启](GUIDE.zh-CN.md#让自己的电脑随时可连) · [撤销访问](../SECURITY.md#撤销访问) |
| 从手机临时访问 | [创建网页链接](GUIDE.zh-CN.md#生成和管理浏览器访问链接) · [触屏、鼠标与虚拟键盘](GUIDE.zh-CN.md#在浏览器里操作桌面) |
| 设置网络 | [选路模式](GUIDE.zh-CN.md#由控制端选择线路) · [网卡与端口](GUIDE.zh-CN.md#端口和发现) · [设备应答](GUIDE.zh-CN.md#怎样看设备是否在线) |
| 办公和开发 | [剪贴板与音频](GUIDE.zh-CN.md#原生客户端的声音剪贴板和文件) · [文件和文件夹](GUIDE.zh-CN.md#直接粘贴文件和文件夹) · [快捷键映射](GUIDE.zh-CN.md#快捷键和鼠标) |
| 排查连接或画面问题 | [按现象排查](TROUBLESHOOTING.md) · [Windows 显示自检](DISPLAY-CHECK.md) · [画质设置](GUIDE.zh-CN.md#画质和稳定性) |

## 我想验证、修改或分发

- [阅读测试结果](VERIFICATION.md)了解合成桌面、模拟网络、Wine 和实机之间的区别。页面顶部可以回溯旧版本记录。
- [构建文档网站](../website/README.md)或[按构建说明](BUILD.md)准备 Rust 和原生工具链。[模块表](BUILD.md#模块及数据流)可进入源码，[测试清单](BUILD.md#验收命令)给出复测命令。
- [参与开发](../CONTRIBUTING.md) · [打包发布](RELEASING.md) · [许可范围](LICENSING.md) · [第三方声明](THIRD_PARTY.txt) · [安全与隐私](../SECURITY.md)

## 离线样片

[0.4.16 画质对照页](https://github.com/peaklee3020-commits/luma-direct/releases/download/v0.4.16/Luma-Direct-0.4.16-Quality.html)把三档合成桌面、接收结果和误差表嵌入同一个 HTML 中。下载后用浏览器打开，可拖动对比分界线。仓库中的 [4K 滚动](4K-Scroll-0.4.14.html)、[缩放](4K-Scale-0.4.14.html)和[网络切换](Routes-0.4.14.html)为旧版对照实验，也需下载后打开。
