#!/usr/bin/env python3
"""Bundle local third-party notices from the exact locked build graph."""
import json
from hashlib import sha256
from pathlib import Path
from shutil import which
import subprocess
from collections import defaultdict
from os import environ

licenses = defaultdict(list)
index = set()
roots = {}
missing = {}
for target in ('aarch64-apple-darwin', 'x86_64-apple-darwin', 'x86_64-pc-windows-gnullvm'):
    meta = json.loads(subprocess.check_output(['cargo','metadata','--locked','--format-version=1','--filter-platform',target]))
    for package in meta['packages']:
        label = package['name']+' '+package['version']+'   '+str(package['license'])
        if label in index or not package['source']:
            continue
        index.add(label)
        root = Path(package['manifest_path']).parent
        key = (package['name'], package['version'])
        roots[key] = root
        candidates = [f for f in root.iterdir() if f.is_file() and
                      f.name.lower().startswith(('license','copying','notice','copyright'))]
        candidates += [f for f in (root/'LICENSES').glob('*.txt') if f.is_file()]
        if package['name'] == 'zstd-sys':
            candidates.append(root/'zstd/LICENSE')
        if not candidates:
            missing[key] = label
        for f in sorted(candidates):
            contents = f.read_text().strip()
            if not contents:
                raise ValueError(f'Empty notice for {label}: {f.name}')
            licenses[contents].append(label + '   ' + str(f.relative_to(root)))

# These exact crate archives omit the repository-level MIT grant. The
# workspace sibling ships that same license. Hashes have been checked against
# the corresponding source revisions listed in docs/LICENSING.md.
asn1 = (('asn1-rs', '0.7.2'), 'LICENSE-MIT',
        'a5c61b93b6ee1d104af9920cf020ff3c7efe818e31fe562c72261847a728f513')
str0m = (('str0m', '0.26.0'), 'LICENSE-MIT.txt',
         '5b460f37be48ac4cf2181596181cc6cae432fc2caae05944873f380730829a4b')
shared = {('asn1-rs-impl', '0.2.0'): asn1, ('is', '0.12.1'): str0m,
          ('str0m-proto', '0.8.0'): str0m, ('str0m-rust-crypto', '0.7.0'): str0m}
for key, label in sorted(missing.items()):
    if key not in shared:
        raise ValueError(f'No packaged license text for {label}')
    sibling, filename, digest = shared[key]
    data = (roots[sibling]/filename).read_bytes()
    if sha256(data).hexdigest() != digest:
        raise ValueError(f'Upstream license changed for {label}')
    licenses[data.decode().strip()].append(label + '   ' + sibling[0] + '/' + filename)
rust = Path(subprocess.check_output(['rustc','--print','sysroot'],text=True).strip())/'share/doc/rust/licenses'
for f in ('MIT.txt','Apache-2.0.txt'):
    licenses[(rust/f).read_text().strip()].append('Rust standard library   '+f)
if which('x86_64-w64-mingw32-clang++'):
    llvm = Path(environ.get('LLVM_MINGW',Path(which('x86_64-w64-mingw32-clang++')).parent.parent))
    for f in [llvm/'LICENSE.TXT',*sorted((llvm/'x86_64-w64-mingw32/share/mingw32').glob('COPYING*'))]:
        if f.is_file():
            licenses[f.read_text(errors='replace').strip()].append('LLVM MinGW   '+f.name)
if which('makensis'):
    nsis = Path(which('makensis')).resolve().parent.parent/'COPYING'
    if nsis.is_file():
        licenses[nsis.read_text(errors='replace').strip()].append('NSIS')
codec = Path(environ.get('OPENH264','.tools/openh264'))/'LICENSE'
if codec.is_file():
    licenses[codec.read_text().strip()].append('OpenH264 2.7.0   Cisco Systems')
opus = Path(environ.get('OPUS_ROOT','.tools'))/'opus-1.6.1'/'COPYING'
if opus.is_file():
    licenses[opus.read_text().strip()].append('Opus 1.6.1   Xiph.Org Foundation and contributors')
driver = Path('packaging/windows-display/LICENSE-MttVDD.txt')
licenses[driver.read_text().strip()].append(
    'Virtual Display Driver 26.12.3   Optional Windows display setup only\n'
    'https://github.com/VirtualDrivers/Virtual-Display-Driver/releases/tag/26.12.3')
Path('target').mkdir(exist_ok=True)
with open('target/THIRD_PARTY.txt','w',encoding='utf-8') as out:
    # Keep the installed file name stable so the Windows installer can
    # protect existing files on upgrades and in user-selected directories.
    print('Luma Direct — application license\n',file=out)
    print(Path('LICENSE').read_text(encoding='utf-8'),file=out)
    print('Luma Direct — third-party software notices\n',file=out)
    print('\n'.join(sorted(index)),file=out)
    for contents, names in licenses.items():
        print('\n'+'='*70+'\n'+'\n'.join(names)+'\n\n'+contents,file=out)
