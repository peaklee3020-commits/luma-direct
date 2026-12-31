# 发布 0.4.17 与独立复核

[构建](BUILD.md) · [验证记录](VERIFICATION.md) · [分发与许可](LICENSING.md) · [本版说明](releases/v0.4.17.md)

## 如何核对已经下载的发行包

在干净的仓库中检出对应标签，把[发布页面](https://github.com/peaklee3020-commits/luma-direct/releases/tag/v0.4.17)上由维护者上传的六个文件、版本化校验清单和同名的 `.sig` 签名放进同一个目录。以下命令需要 Python 3、Node.js 22 和 Git，不会启动应用或安装驱动。

```bash
git clone --branch v0.4.17 https://github.com/peaklee3020-commits/luma-direct.git
cd luma-direct
python3 scripts/verify-release.py --dist /path/to/downloads --revision v0.4.17
```

脚本核对清单中的全部文件、离线工具内部摘要和许可、源码归档和对应 Git 树的字节内容及可执行位。文档链接只核对项目内文件、章节及发布附件名称，不会向第三方发送请求。单独下载维护者的源码包后，可解压进入源码目录，省略 `--revision`，此时只对照解压目录中的内容。GitHub 自动生成的 `Source code (zip)` 与 `Source code (tar.gz)` 采用独立打包方式。

校验结果不能替代对仓库、标签与发布账号的信任检查。macOS 使用固定的本地证书签名，未做公证。Windows 应用及安装程序未做 Authenticode 签名。测试与校验通过也不代表完成了独立安全审计。

## 发布身份和备份

维护者使用两把独立的私钥。Ed25519 密钥签署完整的版本校验清单，另一把用于生成固定的 Mac 应用签名。只有公钥可以进入源码仓库。固定证书的私钥和对应证书必须一起备份。

- 默认签名目录为 `~/.config/luma-direct-publisher`，也可设置 `LUMA_PUBLISHER` 指向仓库以外的专用目录。目录权限为 0700，私钥文件权限为 0600。私钥未另外设置口令，请使用加密磁盘与离线加密备份，限制构建账户访问。不得把密钥放入源码、提交历史、日志或 Release 附件。
- **已有项目升级时恢复原密钥**。仓库已有固定公钥时，`node scripts/update-sign.mjs init` 会拒绝覆盖。只有初始化独立分发渠道时，才应先修改仓库地址、明确移除原公钥并生成自己的密钥。旧客户端不会信任其他更新公钥。
- **本地 Mac 签名仅初始化一次**，使用 `scripts/mac-sign.sh init`，再按[构建说明](BUILD.md#签名和分发)准备 rcodesign。新机恢复原来的 `macos/` 目录，勿重新生成。改用 Developer ID 时，通过 `MAC_IDENTITY` 指定已安装的正式身份，并单独完成公证。更换签名需要公布迁移说明，原客户端会拒绝把不同签名当作普通更新。
- 如果发布密钥丢失或泄露，应停止签发，通告影响范围并提供可经独立渠道核对的手动迁移包。不要只在新版本里替换公钥后继续推送。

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
python3 scripts/verify-release.py --revision HEAD --unsigned-local
node scripts/update-sign.mjs sign dist/SHA256SUMS-0.4.17.txt
python3 scripts/verify-release.py --revision HEAD
```

先用 `--unsigned-local` 核对未对外分发的构建，再签名并进行不带该选项的最终验收。签名文件为 64 字节的原始 Ed25519 签名，签署清单的全部原始字节。上传后不可改动换行符。重新构建时使用干净的发布目录，签名工具拒绝覆盖现有签名。

安装包和镜像包含签名、时间或压缩元数据，自行构建后的二进制摘要可能不同。维护者源码归档会固定文件次序、时间、UID、GID 及 gzip 头。在相同打包环境下可再次运行 `scripts/source-archive.sh` 比较该文件的摘要。

## 文档站

按[文档站构建指南](../website/README.md)生成静态页面并检查站内链接。用本次验收过的附件构建在线画质对照，确认网站指向正确版本。站点的生成文件放在独立的 gh-pages 分支。

## 发布前清单

- 确认两端程序版本都是 0.4.17，通用程序包含 arm64 与 x86_64。确认 Windows 安装路径、迁移、碰撞保护、卸载以及托盘功能通过。
- 使用真实设备时只记录授权范围内的汇总统计。将回环、Wine、合成网络与实际设备的结果分开。未测试的平台或条件写入[验证记录](VERIFICATION.md)。
- 维护者应在同一提交创建 `v0.4.17` 标签。先把源码和标签推送到预期的公开仓库，再创建草稿 Release。附加校验清单列出的六个文件、清单本身与 `SHA256SUMS-0.4.17.txt.sig`，共八个附件。不要上传整个 `dist/`，其中可能包含旧版或个人副本。
- 草稿的发布说明取自 [v0.4.17.md](releases/v0.4.17.md)。逐条核对附件名、文件大小与 SHA-256，确认标签对应提交再公开。已发布的标签和附件保留原样，后续修订使用新版本。
- 发布后从未登录的环境访问项目、README、许可和下载页，重新下载公开附件，再按上方命令验证。
