# 安装、升级及删除

[文档](README.md) · [0.4.16 发布页](https://github.com/peaklee3020-commits/luma-direct/releases/tag/v0.4.16) · [使用手册](GUIDE.zh-CN.md) · [排错](TROUBLESHOOTING.md)

## 应该下载哪个文件

控制端和共享端使用同一个应用。两台电脑各装与自身系统匹配的版本。手机上只需浏览器。以下文件来自同一次公开打包。

| 下载 | 用途 |
| --- | --- |
| [Windows x64 安装包](https://github.com/peaklee3020-commits/luma-direct/releases/download/v0.4.16/Luma-Direct-0.4.16-Windows-x64-Setup.exe) | Windows 10 / 11，按用户安装，可选路径 |
| [macOS 通用版](https://github.com/peaklee3020-commits/luma-direct/releases/download/v0.4.16/Luma-Direct-0.4.16-macOS-Universal.dmg) | macOS 13 或更高，含 Apple Silicon 和 Intel |
| [Windows 虚拟显示驱动工具](https://github.com/peaklee3020-commits/luma-direct/releases/download/v0.4.16/Luma-Direct-0.4.16-Windows-x64-Display-Setup.exe) | **可选**。仅当共享端是 Windows 且需要额外显示模式时考虑。Windows 控制 Mac 无需安装。需要管理员权限 |
| [Windows 离线显示检测包](https://github.com/peaklee3020-commits/luma-direct/releases/download/v0.4.16/Luma-Direct-0.4.16-Display-Check-Windows-x64.zip) | **可选**。用内置测试图排查彩条或转色异常，见[结果说明](DISPLAY-CHECK.md) |
| [画质对照页](https://github.com/peaklee3020-commits/luma-direct/releases/download/v0.4.16/Luma-Direct-0.4.16-Quality.html) | 下载到本地打开。选择分辨率并拖动分割线，比较合成文字的原图、H.264 和原色增强 |
| [完整源码归档](https://github.com/peaklee3020-commits/luma-direct/releases/download/v0.4.16/Luma-Direct-0.4.16-Source.tar.gz) | 含测试、构建脚本、资源、许可和文档。构建依赖按[说明](BUILD.md)获取 |
| [SHA-256 清单](https://github.com/peaklee3020-commits/luma-direct/releases/download/v0.4.16/SHA256SUMS-0.4.16.txt) | 校验上面六个附件，自动生成的 GitHub 源码压缩包使用其他压缩格式 |

## 先校验下载

将需要的文件和清单放在同一目录，在该目录打开终端。下列命令会在找不到唯一记录或校验失败时停止。清单可以检查文件完整性，同一来源的哈希值无法独立证明发布者身份。

### macOS

```bash
set -o pipefail
file=Luma-Direct-0.4.16-macOS-Universal.dmg
awk -v f="$file" '$2 == f { print; n++ } END { if (n != 1) exit 1 }' SHA256SUMS-0.4.16.txt |
  shasum -a 256 -c -
```

### Windows PowerShell

```powershell
$file = "Luma-Direct-0.4.16-Windows-x64-Setup.exe"
$manifest = Get-Content -LiteralPath ".\SHA256SUMS-0.4.16.txt"
$line = @($manifest | Where-Object { ($_ -split '\s+', 2)[1] -ceq $file })
if ($line.Count -ne 1) { throw "找不到唯一的校验记录" }
$actual = (Get-FileHash -Algorithm SHA256 -LiteralPath $file).Hash
if ($actual -ne ($line[0] -split '\s+', 2)[0]) { throw "SHA-256 不一致" }
Write-Output "SHA-256 OK"
```

只校验驱动、检测包或源码时将变量替换成对应文件名。下载了所有六个附件时，也可在 macOS 上直接运行 `shasum -a 256 -c SHA256SUMS-0.4.16.txt`。

## 安装和首次授权

### macOS 13 及以上

1. 打开 DMG，把 **Luma Direct.app** 拖到「应用程序」，弹出镜像，从安装目录打开应用。
2. 共享本机时，按引导打开系统设置。允许「屏幕与系统录音」，需要远程操作时再允许「辅助功能」。仅作控制端时无需为了连接别的电脑授予本机被控权限。
3. 核实钥匙串提示中的应用名和路径。若升级后权限条目失效，在本机系统设置中移除失效条目并重新添加当前安装的应用。系统要求重启时从菜单栏退出后重新打开。

从 0.4.17 起，官方构建采用固定的本地证书签名，未做 Apple 公证。下载后的系统策略可能阻止启动。请勿为了运行应用关闭系统安全防护。可按本机管理要求安装，或按[构建说明](BUILD.md)从已核实的源码构建。

### Windows 10 / 11 x64

1. 运行安装向导。为当前用户选择专用的可写目录。旧版升级默认沿用已登记的位置。
2. 仅控制其他电脑时保留虚拟显示驱动选项未勾选。普通安装可独立完成。安装显示驱动的步骤会单独请求管理员授权。
3. 从「开始」菜单启动应用，按需要在可信网络上允许共享访问。有关端口见[网络表](GUIDE.zh-CN.md#端口和发现)。

主程序与安装程序未使用 Authenticode 签名。若设备要求已签名软件，请按组织策略处理。系统层驱动和应用的来源、许可与权限要求分别见[分发说明](LICENSING.md)。

## 建立第一条连接

在被控端点「开始共享」，在另一台电脑确认目标设备有共享应答。也可以输入被控端当前监听的 IP。选择临时配对码并连接。如启用了来访确认，在被控端核对发起请求的设备。先完成一次有人在场的操作测试，再决定是否启用[无人值守](GUIDE.zh-CN.md#让自己的电脑随时可连)。只分享给浏览器时，参见[链接管理](GUIDE.zh-CN.md#生成和管理浏览器访问链接)。

## 升级、停止与删除

- **应用内升级** 在 0.4.17 或更新版本的主页点「检查更新」，查到新版后点「升级并重启」。正在远控时，等会话与文件传输结束再安装。见[更新指南](UPDATES.md)。
- **手动升级** 若使用 0.4.16 或更早版本，在原账户内从菜单栏或托盘选择「退出 Luma Direct」，再覆盖原来的安装路径。Windows 不要先卸载。
- **升级后** 核对应用版本、授权、共享地址和是否再次进入等待。若两端版本不同，按双方都支持的功能连接。更换本地签名后可能需要有人在 Mac 前完成一次授权。内部测试版与公开包的校验值可能不同。
- **暂时停止** 点「停止共享」。不再需要长期访问时，撤销信任、删除网页链接并关闭登录后自启。需要彻底结束来访及主动连接时退出应用。
- **移除** Windows 从「设置 → 应用」卸载。macOS 退出后移除应用并在隐私设置中撤回已授予的权限。按需单独管理选装的显示驱动。卸载前检查[未完成收件和剪切备份](GUIDE.zh-CN.md#直接粘贴文件和文件夹)，请保留仍需使用的文件。
