#!/usr/bin/env python3
"""Offline verification of the generated Luma Direct project site."""
from html.parser import HTMLParser
from pathlib import Path
from urllib.parse import unquote, urlsplit
import argparse
import json
import re
import xml.etree.ElementTree as ET


class Document(HTMLParser):
    def __init__(self, path):
        super().__init__()
        self.path = path
        self.ids, self.urls, self.controls = set(), [], []
        self.feed(path.read_text(encoding="utf-8"))
        self.close()

    def handle_starttag(self, element, attrs):
        attrs = dict(attrs)
        if "id" in attrs:
            key = attrs["id"]
            if key in self.ids:
                raise ValueError(f"Duplicate ID {key} in {self.path.name}")
            self.ids.add(key)
        if "aria-controls" in attrs:
            self.controls.extend(attrs["aria-controls"].split())
        if element == "img" and "alt" not in attrs:
            raise ValueError(f"Missing alt text in {self.path.name}")
        for attr in ["href", "src"]:
            if attr in attrs:
                self.urls.append(attrs[attr])
        if "data-img" in attrs:
            self.urls.append("media/v416/mac-" + attrs["data-img"] + ".png")


def check(folder):
    root = folder.resolve()
    repo = Path(__file__).resolve().parents[1]
    cargo = (repo / "Cargo.toml").read_text(encoding="utf-8")
    version = re.search(r'^version = "([^"]+)"', cargo, re.M)[1]
    upstream = re.search(r'^repository = "([^"]+)"', cargo, re.M)[1]
    downloads = f"{upstream}/releases/download/v{version}/Luma-Direct-{version}-"
    for file in ("index.html", "404.html", ".nojekyll", "logo.png", "landscape.svg", "main.js",
                 "style.css", "search.json", "LICENSE", "THIRD_PARTY.txt", "robots.txt", "sitemap.xml"):
        if not (root / file).is_file():
            raise ValueError(f"Missing {file}")
    for file in ("LICENSE", "docs/THIRD_PARTY.txt"):
        if (root / Path(file).name).read_bytes() != (repo / file).read_bytes():
            raise ValueError(f"License or notices differ: {file}")
    ET.parse(root / "landscape.svg")
    site = ET.parse(root / "sitemap.xml")
    for file in root.rglob("*"):
        if ".git" in file.relative_to(root).parts:
            continue
        if file.is_symlink() or file.name in {".env", ".DS_Store"}:
            raise ValueError(f"Unexpected entry {file}")
    docs = {}
    for path in root.glob("*.html"):
        if path.name == "quality.html" or (repo / "docs" / path.name).is_file():
            # Standalone experiments use their own assets and DOM.
            continue
        if "@@" in path.read_text(encoding="utf-8"):
            raise ValueError(f"Unexpanded placeholder in {path.name}")
        docs[path] = Document(path)
    index = docs[root / "index.html"]
    for suffix in ("macOS-Universal.dmg", "Windows-x64-Setup.exe"):
        if downloads + suffix not in index.urls:
            raise ValueError(f"Missing installer link for {suffix}")
    sections = json.loads((root / "search.json").read_text(encoding="utf-8"))
    for topic, title, url, text in sections:
        if not topic or not title or urlsplit(url).scheme or urlsplit(url).netloc:
            raise ValueError(f"Invalid search record: {url}")
        index.urls.append(url)
    for loc in site.findall(".//{*}loc"):
        index.urls.append(urlsplit(loc.text).path.split("/")[-1] or "index.html")
    review = 0
    for path, doc in docs.items():
        for key in doc.controls:
            if key not in doc.ids:
                raise ValueError(f"Missing control {key} in {path.name}")
        for url in doc.urls:
            parts = urlsplit(url)
            if parts.scheme in ("https", "mailto"):
                continue
            if parts.scheme or parts.netloc or parts.path.startswith("/"):
                raise ValueError(f"Unexpected link in {path.name}: {url}")
            target = (root / unquote(parts.path)).resolve() if parts.path else path
            if target == root:
                target = root / "index.html"
            if root not in target.parents or not target.is_file():
                raise ValueError(f"Broken link in {path.name}: {url}")
            if target in docs and parts.fragment and unquote(parts.fragment) not in docs[target].ids:
                raise ValueError(f"Missing anchor from {path.name}: {url}")
            review += 1
    if len(sections) < 10:
        raise ValueError("Empty or incomplete search index")
    print(f"OK {len(docs)} pages, {review} local references, {len(sections)} search records, both installers and notices")


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("directory", type=Path)
    check(cli.parse_args().directory)
