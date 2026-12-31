#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p dist
python3 - <<'PY'
import gzip
from pathlib import Path
import tarfile

name = 'Luma-Direct-0.4.16'
files = [Path(p) for p in ('.gitignore', '.gitattributes', '.clang-format', 'Cargo.toml',
                          'Cargo.lock', 'LICENSE', 'README.md', 'README.en.md',
                          'CHANGELOG.md', 'CONTRIBUTING.md', 'SECURITY.md',
                          '.github/PULL_REQUEST_TEMPLATE.md', '.github/ISSUE_TEMPLATE/config.yml',
                          '.github/ISSUE_TEMPLATE/bug_report.yml', '.github/ISSUE_TEMPLATE/feature_request.yml')]
for root in ('assets', 'core', 'native', 'packaging', 'scripts', 'tests', 'docs', 'website'):
    for path in sorted(Path(root).rglob('*')):
        if path.is_file() and path.suffix in {
            '.rs', '.swift', '.hpp', '.h', '.cpp', '.mm', '.sh', '.py', '.plist', '.rc', '.manifest',
            '.html', '.css', '.svg', '.js', '.mjs', '.nsi', '.nsh', '.ico', '.icns', '.png', '.txt', '.md'
        }:
            assert not path.is_symlink()
            files.append(path)
archive = Path('dist') / (name + '-Source.tar.gz')
with archive.open('wb') as raw, gzip.GzipFile(filename='', fileobj=raw, mode='wb', mtime=0) as output:
    with tarfile.open(fileobj=output, mode='w') as bundle:
        for path in files:
            data = bundle.gettarinfo(str(path), arcname=name+'/'+str(path))
            data.uid = data.gid = data.mtime = 0
            data.uname = data.gname = ''
            data.mode = 0o755 if path.stat().st_mode & 0o111 else 0o644
            with path.open('rb') as f:
                bundle.addfile(data, f)
with tarfile.open(archive) as bundle:
    assert len(bundle.getmembers()) == len(files)
    for path in files:
        assert bundle.extractfile(name+'/'+str(path)).read() == path.read_bytes()
print('Source archive verified:',len(files),'files')
PY
scripts/checksums.sh
