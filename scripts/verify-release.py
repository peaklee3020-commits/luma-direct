#!/usr/bin/env python3
"""Verify six Luma release artifacts, their signed manifest and the source tree offline."""

import argparse
import hashlib
import html
from pathlib import Path, PurePosixPath
import re
import subprocess
import tarfile
import zipfile
from urllib.parse import unquote, urlparse


ROOT = Path(__file__).resolve().parents[1]
CARGO = (ROOT / "Cargo.toml").read_text(encoding="utf-8")
VERSION = re.search(r'^version = "([^"]+)"', CARGO, re.MULTILINE)[1]
REPO = re.search(r'^repository = "([^"]+)"', CARGO, re.MULTILINE)[1]
NAME = f"Luma-Direct-{VERSION}"
SUMS = f"SHA256SUMS-{VERSION}.txt"
SUFFIXES = ("macOS-Universal.dmg", "Windows-x64-Setup.exe",
            "Windows-x64-Display-Setup.exe", "Display-Check-Windows-x64.zip",
            "Quality.html", "Source.tar.gz")
ARTIFACTS = {NAME + "-" + suffix for suffix in SUFFIXES}


def require(ok, message):
    if not ok:
        raise SystemExit(f"Release verification failed: {message}")


def digest(data):
    return hashlib.sha256(data).hexdigest()


def markdown_links():
    references = 0
    files = (sorted(ROOT.glob("*.md")) + sorted((ROOT / "docs").rglob("*.md")) +
             sorted((ROOT / "website").rglob("*.md")) +
             sorted((ROOT / ".github").rglob("*.md")))
    for doc in files:
        contents = doc.read_text(encoding="utf-8")
        links = re.findall(r"\]\(([^\s)]+)\)", contents)
        links.extend(re.findall(r'<img\b[^>]*\bsrc="([^"]+)"', contents))
        for ref in links:
            local = ref
            if ref.startswith(REPO + "/releases/download/"):
                version, _, name = ref.split("/releases/download/", 1)[1].partition("/")
                allowed = ARTIFACTS | {SUMS, SUMS + ".sig"}
                if version in {"v0.4.15", "v0.4.16"}:
                    # Historical reports and pinned bootstrap links keep their original filenames.
                    allowed = {item.replace(VERSION, version[1:]) for item in ARTIFACTS | {SUMS}}
                else:
                    require(version == "v" + VERSION, ref)
                require(name in allowed, ref)
                references += 1
                continue
            prefix = REPO + "/blob/v" + VERSION + "/"
            if ref.startswith(prefix):
                local = "/" + ref[len(prefix):]
            link = urlparse(local)
            if link.scheme:
                continue
            if local.startswith("/"):
                target = ROOT / unquote(link.path[1:])
            elif link.path:
                target = doc.parent / unquote(link.path)
            else:
                target = doc
            target = target.resolve()
            require(ROOT in target.parents and target.exists(),
                    f"{doc.relative_to(ROOT)} links to {ref}")
            if link.fragment and target.suffix == ".md":
                titles = re.findall(r"^#+ (.*)$", target.read_text(encoding="utf-8"), re.MULTILINE)
                anchors = {re.sub(r"[^\w\s-]", "", t.lower()).strip().replace(" ", "-")
                           for t in titles}
                require(unquote(link.fragment) in anchors, f"missing section {ref}")
            references += 1
    print(f"OK {references} internal links and release references in {len(files)} documents")


def tree(revision):
    output = subprocess.check_output(
        ["git", "ls-tree", "-rz", "--full-tree", revision, "--"], cwd=ROOT)
    entries = {}
    for line in output.split(b"\0"):
        if not line:
            continue
        info, name = line.split(b"\t", 1)
        mode, kind, oid = info.decode().split()
        require(kind == "blob" and mode in ("100644", "100755"), f"file mode {mode}")
        entries[name.decode()] = (int(mode[-3:], 8), oid)
    return entries


def source(path, revision):
    # Do not unpack a release artifact into the working tree.
    expected = tree(revision) if revision else {}
    seen = set()
    with tarfile.open(path, "r:gz") as archive:
        for item in archive:
            parts = PurePosixPath(item.name).parts
            require(item.isfile() and len(parts) >= 2 and parts[0] == NAME and
                    ".." not in parts and "\\" not in item.name, "unsafe source member")
            rel = "/".join(parts[1:])
            require(rel not in seen and item.name == NAME + "/" + rel, f"duplicate path {rel}")
            require(not {".git", ".tools", "dist", "target", ".env", "__pycache__"}.intersection(parts),
                    f"private directory in {rel}")
            seen.add(rel)
            local = ROOT / rel
            require(ROOT in local.resolve().parents and local.is_file() and
                    not local.is_symlink(), f"missing source {rel}")
            require(item.size == local.stat().st_size, f"size mismatch {rel}")
            data = archive.extractfile(item).read()
            require(data == local.read_bytes(), f"working tree mismatch {rel}")
            if revision:
                require(rel in expected, f"untracked file {rel}")
                mode, oid = expected[rel]
                require(item.mode == mode, f"executable bit {rel}")
                algo = "sha1" if len(oid) == 40 else "sha256"
                calculated = hashlib.new(algo, f"blob {len(data)}\0".encode() + data)
                require(oid == calculated.hexdigest(), f"Git content mismatch {rel}")
    require({"website/build.py", "website/style.css", "website/main.js", "website/index.html",
             "website/README.md", "docs/ROADMAP.md", "docs/QUICKSTART.md",
             "LICENSE", "Cargo.lock", "README.md", "CHANGELOG.md", "assets/Luma.png",
             ".github/ISSUE_TEMPLATE/bug_report.yml", ".github/ISSUE_TEMPLATE/feature_request.yml",
             ".github/ISSUE_TEMPLATE/config.yml", ".github/PULL_REQUEST_TEMPLATE.md",
             "scripts/package.sh", "docs/THIRD_PARTY.txt",
             "core/src/lib.rs", "native/shared/luma.h"}.issubset(seen), "incomplete source")
    if revision:
        require(set(expected) == seen, f"missing Git paths {sorted(set(expected) - seen)}")
    print(f"OK {len(seen)} source files" + (f" match Git {revision}" if revision else ""))


def manifest(folder):
    lines = (folder / SUMS).read_text(encoding="ascii").splitlines()
    names = set()
    for line in lines:
        entry = re.fullmatch(r"([a-f0-9]{64})  ([A-Za-z0-9_.-]+)", line)
        require(entry and entry[2] in ARTIFACTS and entry[2] not in names, "unexpected checksum entry")
        path = folder / entry[2]
        require(path.is_file() and not path.is_symlink() and path.stat().st_size > 0, entry[2])
        require(digest(path.read_bytes()) == entry[1], "checksum " + entry[2])
        names.add(entry[2])
    require(names == ARTIFACTS, "incomplete SHA-256 manifest")
    print(f"OK {len(names)} release artifacts and {SUMS}")


def notices(folder):
    license_text = (ROOT / "LICENSE").read_bytes()
    third = (ROOT / "docs/THIRD_PARTY.txt").read_bytes()
    require(b"LicenseRef-Luma-Direct-NC-1.0" in license_text, "project license")
    require(b"10.3. NAMED EXCLUSION" in license_text and b"Claude Code" in license_text and
            b"Anthropic, PBC" in license_text and b"10.2. NO CAPTURE" in license_text, "license conditions")
    driver = (folder / (NAME + "-Windows-x64-Display-Setup.exe")).read_bytes()
    require(license_text in driver and
            (ROOT / "packaging/windows-display/LICENSE-MttVDD.txt").read_bytes() in driver,
            "driver setup notices")
    page = (folder / (NAME + "-Quality.html")).read_text(encoding="utf-8")
    require(html.escape(license_text.decode()) in page, "offline comparison notices")
    with zipfile.ZipFile(folder / (NAME + "-Display-Check-Windows-x64.zip")) as z:
        exe = "Luma-Display-Check.exe"
        allowed = {exe, "README.txt", "SHA256SUMS.txt", "LICENSE.txt",
                   "THIRD_PARTY.txt", "OPENH264-LICENSE.txt"}
        require(set(z.namelist()) == allowed and len(z.namelist()) == len(allowed),
                "unexpected diagnostic files")
        require(z.testzip() is None, "diagnostic zip CRC")
        require(z.read("LICENSE.txt") == license_text and
                license_text in z.read("THIRD_PARTY.txt") and z.read("THIRD_PARTY.txt").endswith(third) and
                z.read("OPENH264-LICENSE.txt").strip() in third, "diagnostic notices")
        require(z.read("SHA256SUMS.txt").decode().strip() == digest(z.read(exe)) + "  " + exe,
                "diagnostic executable digest")
    print("OK driver, diagnostic archive and comparison page licenses")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--dist", type=Path, default=ROOT / "dist")
    parser.add_argument("--revision", help="check every source file and mode against this Git commit")
    parser.add_argument("--docs-only", action="store_true", help="validate documentation links only")
    parser.add_argument("--unsigned-local", action="store_true",
                        help="check an unsigned developer build, never for publication")
    args = parser.parse_args()
    markdown_links()
    if not args.docs_only:
        manifest(args.dist)
        if not args.unsigned_local:
            signature = args.dist / (SUMS + ".sig")
            require(signature.is_file() and not signature.is_symlink() and signature.stat().st_size == 64,
                    "release signature missing or malformed")
            subprocess.run(["node", str(ROOT / "scripts/update-sign.mjs"), "verify", str(args.dist / SUMS)],
                           check=True)
        source(args.dist / (NAME + "-Source.tar.gz"), args.revision)
        notices(args.dist)


if __name__ == "__main__":
    main()
