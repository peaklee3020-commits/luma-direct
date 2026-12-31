# 发布 0.4.16 与独立复核

[构建](BUILD.md) · [验证记录](VERIFICATION.md) · [分发与许可](LICENSING.md) · [本版说明](releases/v0.4.16.md)

## 如何核对已经下载的发行包

在干净的仓库中检出对应标签，把[发布页面](https://github.com/peaklee3020-commits/luma-direct/releases/tag/v0.4.16)上由维护者上传的六个文件和版本化校验清单放进同一个目录。以下命令需要 Python 3 和 Git，不会启动应用或安装驱动。

```bash
git clone --branch v0.4.16 https://github.com/peaklee3020-commits/luma-direct.git
cd luma-direct
python3 scripts/verify-release.py --dist /path/to/downloads --revision v0.4.16
```

脚本核对清单中的全部文件、离线工具内部摘要和许可、源码归档和对应 Git 树的字节内容及可执行位。文档链接只核对项目内文件、章节及发布附件名称，不会向第三方发送请求。单独下载维护者的源码包后，可解压进入源码目录，省略 `--revision`，此时只对照解压目录中的内容。GitHub 自动生成的 `Source code (zip)` 与 `Source code (tar.gz)` 采用独立打包方式。

校验结果不能替代对仓库、标签与发布账号的信任检查。macOS 使用 ad-hoc 本地签名，未做公证。Windows 应用及安装程序未做 Authenticode 签名。测试与校验通过也不代表完成了独立安全审计。

## 维护者构建

使用干净的工作树，确认版本号、锁文件、依赖许可、界面语言、文档和发布记录一致。不要在用户正在运行远控服务的安装位置做升级或卸载测试。

1. 按[构建说明](BUILD.md)准备 Apple Silicon Mac、工具链、Node 22+、Chrome 和隔离的 Wine。设置 `WINE` 和 `WINEPREFIX`。前缀应位于该工作树的 `.tools/` 中，使用没有连接到私人文件夹的测试用户。
2. 构建并验收。`scripts/check.sh` 包含打包、回环会话、合成画质、剪贴板、网页、安装和卸载。没有 Wine 时 Windows 执行检查会被跳过，也不会生成用于发布的完整样片和检测 ZIP。
3. 核对应用中携带的第三方声明。更换依赖或工具链后，从生成文件的第三方标题行开始，对照 `docs/THIRD_PARTY.txt`。发生变化时检查许可、修订文档，并再次生成源码归档。
4. 只将发布所需源文件与文档提交到 Git。复核截图使用的是测试数据，检查 Git 提交身份、历史、未跟踪文件及生成目录。按发布提交检查完整归档。

```bash
source scripts/env.sh
python3 scripts/verify-release.py --docs-only
scripts/check.sh
scripts/verify-mac.sh arm64 x86_64
scripts/source-archive.sh
python3 scripts/verify-release.py --revision HEAD
```

安装包和镜像包含签名、时间或压缩元数据，自行构建后的二进制摘要可能不同。维护者源码归档会固定文件次序、时间、UID、GID 及 gzip 头。在相同打包环境下可再次运行 `scripts/source-archive.sh` 比较该文件的摘要。

## 文档站

按[文档站构建指南](../website/README.md)生成静态页面并检查站内链接。用本次验收过的附件构建在线画质对照，确认网站指向正确版本。站点的生成文件放在独立的 gh-pages 分支。

## 发布前清单

- 确认两端程序版本都是 0.4.16，通用程序包含 arm64 与 x86_64。确认 Windows 安装路径、迁移、碰撞保护、卸载以及托盘功能通过。
- 使用真实设备时只记录授权范围内的汇总统计。将回环、Wine、合成网络与实际设备的结果分开。未测试的平台或条件写入[验证记录](VERIFICATION.md)。
- 维护者应在同一提交创建 `v0.4.16` 标签。先把源码和标签推送到预期的公开仓库，再创建草稿 Release。附加校验清单列出的六个文件和清单本身。不要上传整个 `dist/`，其中可能包含旧版或个人副本。
- 草稿的发布说明取自 [v0.4.16.md](releases/v0.4.16.md)。逐条核对附件名、文件大小与 SHA-256，确认标签对应提交再公开。已发布的标签和附件保留原样，后续修订使用新版本。
- 发布后从未登录的环境访问项目、README、许可和下载页，重新下载公开附件，再按上方命令验证。
