# 构建文档网站

[在线站点](https://peaklee3020-commits.github.io/luma-direct/) · [项目主页](../README.md) · [文档目录](../docs/README.md) · [发布说明](../docs/RELEASING.md)

站点是可放到子目录的静态文件。首页来自 [index.html](index.html)，其余页面从仓库的 Markdown 和许可文件生成。版本和仓库地址读取自 [Cargo.toml](../Cargo.toml)。搜索索引在构建时生成，输入的关键词只在当前页面处理。页面不依赖 CDN、第三方字体、遥测或远程桌面服务。

## 本地预览

在项目根目录运行。使用 Python 3.9 或更新版本。输出目录应为空，避免残留上次发布的文件。

```bash
python3 -m venv target/site-env
target/site-env/bin/python -m pip install -r website/requirements.txt
target/site-env/bin/python website/build.py --out target/site
python3 website/check.py target/site
python3 -m http.server 8080 --bind 127.0.0.1 --directory target/site
```

打开 `http://127.0.0.1:8080/`。Windows 上把 `target/site-env/bin/python` 换成 `target/site-env/Scripts/python.exe`。需要重建时，可选择新的空目录或清理自己上一次生成的站点目录。校验器会检查静态页面、站内链接、图片、下载入口、搜索索引和标题锚点。

## 包含可在线操作的画质对照

默认首页链接到本版发行附件。要在站内直接打开对照页，请先按[发行验证说明](../docs/RELEASING.md)校验发行包。将含有本版画质 HTML 及校验清单的目录传给生成器。

```bash
target/site-env/bin/python website/build.py --out target/live-site --artifacts dist
python3 website/check.py target/live-site
```

生成器会比对版本化清单的 SHA-256，核对许可，然后原样复制该 HTML 到 `quality.html`。请只使用自己构建或已验证来源的发布附件。对照页使用合成内容，只有打开它时才加载测试图。

## GitHub Pages

1. 先对照最新发布版校验源码，再从相同源码构建静态目录。检查首页下载入口、搜索、手机菜单与画质对照。发布前确认站点中的界面使用演示数据。
2. 在独立的 `gh-pages` 分支工作目录中提交生成目录的**内容**，包括 `.nojekyll`、`LICENSE` 和 `THIRD_PARTY.txt`。保持主分支存放源码。无需将 GitHub 访问令牌写入项目。
3. 在仓库的 Pages 设置中选择 `gh-pages` 分支的根目录。部署完成后，从未登录的浏览器访问主页和一篇内页并检查下载链接。

如果在自己的账号下搭建站点，使用 `--base-url https://账号.github.io/仓库名/` 指定公开 HTTPS 根地址，同时核对仓库链接和品牌使用权限。编辑指南、测试结果或安装说明时，请修改对应的 Markdown 源文件。需要增加搜索页面时，在 [build.py](build.py) 的 `GROUPS` 中登记路径和标题。
