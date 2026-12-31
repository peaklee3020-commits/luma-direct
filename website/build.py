#!/usr/bin/env python3
"""Build a static, subpath-safe GitHub Pages site from a Luma checkout."""
import argparse
import hashlib
import html
import json
from pathlib import Path
import re
import shutil
from urllib.parse import quote, unquote, urlsplit
from markdown_it import MarkdownIt

from icons import icon

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
CARGO = (ROOT / "Cargo.toml").read_text(encoding="utf-8")
VERSION = re.search(r'^version = "([^"]+)"', CARGO, re.M)[1]
REPO = re.search(r'^repository = "([^"]+)"', CARGO, re.M)[1]
OWNER, PROJECT = REPO.split("/")[-2:]
BASE = f"https://{OWNER}.github.io/{PROJECT}/"
DOWNLOAD = f"{REPO}/releases/download/v{VERSION}/"
PREFIX = f"Luma-Direct-{VERSION}-"
PUBLIC = REPO + "/blob/v" + VERSION + "/"
GROUPS = {
    "使用 Luma": [
        ("docs", "文档中心", "docs/README.md"),
        ("quickstart", "快速开始", "docs/QUICKSTART.md"),
        ("install", "下载与安装", "docs/INSTALL.md"),
        ("updates", "检查更新与升级", "docs/UPDATES.md"),
        ("guide", "使用手册", "docs/GUIDE.zh-CN.md"),
        ("troubleshooting", "常见问题与排错", "docs/TROUBLESHOOTING.md"),
        ("security", "安全与隐私", "SECURITY.md"),
        ("english", "English guide", "README.en.md"),
    ],
    "性能与开发": [
        ("verification", "性能验证", "docs/VERIFICATION-0.4.16.md"),
        ("update-tests", "升级验证", "docs/VERIFICATION.md"),
        ("display-check", "Windows 显示检测", "docs/DISPLAY-CHECK.md"),
        ("build", "源码构建", "docs/BUILD.md"),
        ("contributing", "参与贡献", "CONTRIBUTING.md"),
        ("releasing", "打包与发布", "docs/RELEASING.md"),
        ("site", "搭建文档网站", "website/README.md"),
    ],
    "关于项目": [
        ("release", f"新版 v{VERSION}", f"docs/releases/v{VERSION}.md"),
        ("changelog", "版本记录", "CHANGELOG.md"),
        ("roadmap", "未来计划", "docs/ROADMAP.md"),
        ("licensing", "许可与分发", "docs/LICENSING.md"),
        ("license", "许可全文", "LICENSE"),
    ],
}
PAGES = [row for group in GROUPS.values() for row in group]
PATHS = {src: slug + ".html" for slug, _, src in PAGES}
PATHS["README.md"] = "index.html"
MD = MarkdownIt("commonmark", {"html": False}).enable(["table", "strikethrough"])
ESC = html.escape
HERO = "面向 Windows 与 macOS 的双向远程桌面。通过局域网、NetBird 或 Tailscale 连接，支持 2K / 4K 画面、双向剪贴板和手机浏览器访问。"


def copy_asset(source, target):
    if not source.is_file() or source.is_symlink():
        raise ValueError(f"Missing or unsafe asset: {source}")
    target.parent.mkdir(exist_ok=True, parents=True)
    shutil.copyfile(source, target)


def local_url(url, src, out):
    if url == BASE + "quality.html" and (out / "quality.html").is_file():
        return "quality.html"
    if url.startswith(PUBLIC):
        url = "/" + url[len(PUBLIC):]
    parts = urlsplit(url)
    if not parts.path or parts.scheme or parts.netloc:
        return url
    parent = ROOT if parts.path.startswith("/") else (ROOT / src).parent
    path = (parent / unquote(parts.path.lstrip("/"))).resolve()
    rel = path.relative_to(ROOT).as_posix()
    tail = ("?" + parts.query if parts.query else "") + ("#" + parts.fragment if parts.fragment else "")
    if rel in PATHS:
        return PATHS[rel] + tail
    if not path.exists():
        raise ValueError(f"Missing link in {src}: {url}")
    if rel == "docs/THIRD_PARTY.txt":
        return "THIRD_PARTY.txt" + tail
    if rel.startswith("docs/") and path.suffix == ".png":
        target = "media/" + rel[len("docs/"):]
        copy_asset(path, out / target)
        return quote(target) + tail
    if rel.startswith("docs/") and path.suffix == ".html" and path.parent == ROOT / "docs":
        return path.name + tail
    kind = "tree" if path.is_dir() else "blob"
    return f"{REPO}/{kind}/v{VERSION}/" + quote(rel) + tail


def article(page, out, search):
    slug, title, src = page
    text = (ROOT / src).read_text(encoding="utf-8")
    if src == "LICENSE":
        return (f'<h1 lang="en">{ESC(text.splitlines()[0])}</h1><p><a href="LICENSE">下载原始许可文本</a> · '
                f'<a href="licensing.html">查看中文说明</a></p><pre class="legal" lang="en">{ESC(text)}</pre>'), []
    text = re.sub(r'^<img [^>]*>\s*', '', text)
    env = {}
    tokens = MD.parse(text, env)
    toc, ids, sections = [], set(), []
    for idx, token in enumerate(tokens):
        if token.type == "heading_open":
            name = tokens[idx + 1].content
            base = re.sub(r"[^\w\s-]", "", name.lower()).strip().replace(" ", "-") or "section"
            key, n = base, 1
            while key in ids:
                key = f"{base}-{n}"
                n += 1
            ids.add(key)
            token.attrSet("id", key)
            if token.tag == "h2":
                toc.append((name, key))
            sections.append([name, slug + ".html" + ("#" + key if token.tag != "h1" else ""), []])
        if token.type != "inline":
            continue
        for sub in token.children or []:
            if sub.type == "link_open":
                sub.attrSet("href", local_url(sub.attrGet("href"), src, out))
            if sub.type == "image":
                sub.attrSet("src", local_url(sub.attrGet("src"), src, out))
                sub.attrSet("loading", "lazy")
            if sub.type in ("text", "code_inline") and sections:
                sections[-1][2].append(sub.content)
    for name, url, parts in sections:
        search.append([title, name, url, " ".join(parts)[:4000]])
    result = MD.renderer.render(tokens, MD.options, env)
    result = result.replace("<table>", '<div class="table-scroll" tabindex="0"><table>').replace("</table>", "</table></div>")
    return result, toc


def sidebar(slug):
    buf = ['<nav class="side" aria-label="文档导航">']
    for title, rows in GROUPS.items():
        buf.append(f'<strong>{title}</strong>')
        for target, label, _ in rows:
            here = ' aria-current="page"' if target == slug else ''
            buf.append(f'<a href="{target}.html"{here}>{ESC(label)}</a>')
    return "".join(buf) + "</nav>"


def doc_body(page, out, search):
    slug, title, src = page
    body, headings = article(page, out, search)
    toc = '<aside class="outline">'
    if headings:
        toc += '<b>本页目录</b>' + "".join(
            f'<a href="#{ESC(key)}">{ESC(name)}</a>' for name, key in headings)
    footer = f'<a class="source" href="{PUBLIC}{src}">{icon("github")} 在 GitHub 查看源文件 {icon("external")}</a>'
    toc += "</aside>"
    idx = PAGES.index(page)
    links = []
    for step, arrow in ((-1, "back"), (1, "arrow")):
        if 0 <= idx + step < len(PAGES):
            target, label, _ = PAGES[idx + step]
            text = f"{icon(arrow)} {label}" if step < 0 else f"{label} {icon(arrow)}"
            links.append(f'<a class="{arrow}" href="{target}.html">{text}</a>')
    lang = ' lang="en"' if slug == "english" else ""
    return f"""<main id="main" class="reading wrap">
      <details class="side-mobile"><summary>文档导航 {icon("down")}</summary>{sidebar(slug)}</details>
      {sidebar(slug)}
      <div class="paper"><div class="crumb"><a href="docs.html">文档</a><span>/</span>{title}</div>
        <article class="prose"{lang}>{body}</article>{footer}
        <nav class="turn" aria-label="上一篇与下一篇">{''.join(links)}</nav>
      </div>
      {toc}
    </main>"""


def header(home):
    prefix = "" if home else "index.html"
    return f"""<a class="skip" href="#main">跳到正文</a>
    <header class="top"><div class="wrap topbar">
      <a class="brand" href="./"><img src="logo.png" alt="" width="35" height="35">Luma Direct</a>
      <nav id="nav" aria-label="主导航">
        <a href="{prefix}#features">产品优势</a>
        <a href="{prefix}#start">快速开始</a>
        <a href="docs.html">文档中心</a>
        <a href="roadmap.html">未来计划</a>
        <a class="mobileonly" href="english.html">English</a>
      </nav>
      <div class="actions">
        <button class="find js" aria-label="搜索文档" aria-controls="finder" aria-haspopup="dialog">{icon("search")}<span>搜索文档</span><kbd>⌘ K</kbd></button>
        <a class="repo" href="{REPO}" aria-label="GitHub 仓库">{icon("github")}<span>GitHub</span></a>
        <button class="hamburger js" aria-controls="nav" aria-label="导航菜单" aria-expanded="false">{icon("menu")}</button>
      </div>
    </div></header>"""


FOOT = f"""<footer class="bottom"><div class="wrap">
  <div class="footlinks">
    <a class="brand" href="./"><img src="logo.png" alt="" width="30" height="30">Luma Direct</a>
    <a href="{REPO}/releases/latest">下载 v{VERSION}</a><a href="docs.html">文档</a>
    <a href="security.html">安全</a><a href="licensing.html">许可与分发</a><a href="english.html">English</a>
    <a href="{REPO}">GitHub {icon("external")}</a>
  </div>
  <div class="disclosure"><span>© 2026 {OWNER} · <a href="license.html">Luma Direct No Capture License 1.0</a></span>
    <span>源码公开 · 非 OSI 开源 · <a href="licensing.html#特别声明">Claude 与 Anthropic 相关限制</a></span></div>
</div></footer>
<dialog id="finder" aria-label="搜索文档">
  <form method="dialog"><label>{icon("search")}<input type="search" placeholder="搜索文档，如 4K、剪贴板、无人值守" aria-label="输入关键词" autocomplete="off" autofocus></label>
    <button type="submit" aria-label="关闭搜索">{icon("close")}</button></form>
  <div id="hits" aria-live="polite"></div>
</dialog>"""


def write_page(out, base, name, title, content, desc=HERO):
    home = name == "index"
    canonical = base + ("" if home else name + ".html")
    if name == "404":
        loc = f'<base href="{ESC(base)}"><meta name="robots" content="noindex">'
    else:
        loc = f'<link rel="canonical" href="{ESC(canonical)}">'
    doc = f"""<!doctype html>
<html lang="zh-CN"><head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1, viewport-fit=cover">
<title>{ESC(title)}</title>
{loc}
<meta name="theme-color" content="#f8fbfa"><meta name="referrer" content="no-referrer">
<meta name="description" content="{ESC(desc)}">
<meta property="og:title" content="{ESC(title)}"><meta property="og:type" content="website">
<meta property="og:image" content="{ESC(base)}media/v416/mac-sharing.png"><meta property="og:description" content="{ESC(desc)}">
<link rel="icon" type="image/png" href="logo.png">
<link rel="stylesheet" href="style.css"><script defer src="main.js"></script>
</head><body class="{'home' if home else 'doc'}">
{header(home)}
{content}
{FOOT}
</body></html>
"""
    (out / f"{name}.html").write_text(doc, encoding="utf-8")


def quality_page(folder, out):
    name = PREFIX + "Quality.html"
    if folder is None:
        return DOWNLOAD + name
    files = (folder / f"SHA256SUMS-{VERSION}.txt").read_text(encoding="utf-8").splitlines()
    page = (folder / name).read_bytes()
    expected = hashlib.sha256(page).hexdigest() + "  " + name
    license_text = (ROOT / "LICENSE").read_text(encoding="utf-8")
    if files.count(expected) != 1 or ESC(license_text).encode() not in page:
        raise ValueError("Offline comparison failed SHA-256 or license check")
    (out / "quality.html").write_bytes(page)
    return "quality.html"


def build(out, base, artifacts):
    if urlsplit(base).scheme != "https" or not urlsplit(base).netloc or any(c in base for c in "?#\n\r"):
        raise ValueError("Specify the public HTTPS root of the site")
    base = base.rstrip("/") + "/"
    out.mkdir(parents=True, exist_ok=True)
    if any(out.iterdir()):
        raise ValueError("Use a new empty directory for the generated website")
    for name in ["style.css", "main.js", "landscape.svg"]:
        copy_asset(HERE / name, out / name)
    copy_asset(ROOT / "assets/Luma.png", out / "logo.png")
    copy_asset(ROOT / "LICENSE", out / "LICENSE")
    copy_asset(ROOT / "docs/THIRD_PARTY.txt", out / "THIRD_PARTY.txt")
    for png in ("sharing", "session-web", "session-settings", "online", "web-sharing"):
        rel = f"v416/mac-{png}.png"
        copy_asset(ROOT / "docs" / rel, out / "media" / rel)
    for experiment in (ROOT / "docs").glob("*.html"):
        copy_asset(experiment, out / experiment.name)
    options = {
        "VERSION": VERSION, "REPO": REPO,
        "QUALITY": quality_page(artifacts, out),
        "WIN": DOWNLOAD + PREFIX + "Windows-x64-Setup.exe",
        "MAC": DOWNLOAD + PREFIX + "macOS-Universal.dmg",
    }
    def expand(match):
        key = match[1]
        return icon(key[2:]) if key.startswith("i.") else ESC(options[key])
    hero = re.sub(r"@@([\w.]+)@@", expand, (HERE / "index.html").read_text(encoding="utf-8"))
    write_page(out, base, "index", "Luma Direct · Windows 与 Mac 双向远程桌面", hero)
    search = []
    for page in PAGES:
        content = doc_body(page, out, search)
        slug, title, source = page
        description = next((s[3][:125] for s in search if s[0] == title and len(s[3]) > 76), HERO)
        write_page(out, base, slug, f"{title} · Luma Direct", content, description)
    missing = '<main class="wrap section missing" id="main"><div class="eyebrow">404</div><h1>没有找到这个页面</h1><p>试试搜索文档，或从目录重新开始。</p><a class="btn solid" href="docs.html">进入文档中心</a></main>'
    write_page(out, base, "404", "没有找到页面 · Luma Direct", missing)
    (out / ".nojekyll").touch()
    (out / "search.json").write_text(json.dumps(search, ensure_ascii=False, separators=(",", ":")), encoding="utf-8")
    urls = [base] + [base + slug + ".html" for slug, _, _ in PAGES]
    items = "".join(f"<url><loc>{ESC(url)}</loc></url>" for url in urls)
    (out / "sitemap.xml").write_text('<?xml version="1.0" encoding="UTF-8"?>\n'
        '<urlset xmlns="http://www.sitemaps.org/schemas/sitemap/0.9">' + items + '</urlset>\n', encoding="utf-8")
    (out / "robots.txt").write_text("User-agent: *\nAllow: /\nSitemap: " + base + "sitemap.xml\n", encoding="utf-8")
    print(f"Luma Direct {VERSION}: {len(PAGES)} docs, {len(search)} searchable sections in {out}")


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--out", type=Path, required=True)
    cli.add_argument("--base-url", default=BASE)
    cli.add_argument("--artifacts", type=Path)
    args = cli.parse_args()
    build(args.out, args.base_url, args.artifacts)
