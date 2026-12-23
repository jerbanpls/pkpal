#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The unchanged third-party files of a desktop package, each from its maker, by address, size and sha256.

    python3 -I game-build/scripts/fetch_parts.py <windows-x64 | linux-x64 | macos-arm64> <out folder> [--cache <folder for the downloads>]

<out folder> gets the package's own layout and the licence texts in licenses/. A download of another size or checksum stops the run.
  windows-x64   tools/build/zig, tools/python with lz4 and capstone, upscalers/fsr3, upscalers/streamline (make-release.ps1 -Parts)
  linux-x64     tools/linux/zig, tools/linux/python with lz4 and capstone (launcher/scripts/make-linux.sh)
  macos-arm64   tools/macos/python with lz4 and capstone (make-payload.sh); Apple's compiler builds the game there
What each piece is and under which licence: game-build/release_b/BUNDLED_TOOLS.txt; keep the two together, and Zig, lz4 and capstone at
one version on all systems. Needs Python 3.12 or newer.
"""
import argparse
import hashlib
import os
import pathlib
import shutil
import sys
import tarfile
import urllib.request
import zipfile

FFX = 'https://raw.githubusercontent.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/7539ae8b6568ad29ed78a753404351daf3b5cca7/Kits/FidelityFX/'  # v2.4.0

STANDALONE = 'https://github.com/astral-sh/python-build-standalone/releases/download/20261013/'
PYPI = 'https://files.pythonhosted.org/packages/'
# the licences of what is linked into python-build-standalone's Python, from its repository at the same tag
STANDALONE_LICENCES = ('python-licenses.rst', 'https://raw.githubusercontent.com/astral-sh/python-build-standalone/20261013/python-licenses.rst',
                       105875, 'e43fb936c6655d7996dba480d7ebdea492d6040ec388eb8ed9d1000f72de8cab', 'licenses/NOTICE.Python-standalone.rst')
# Of that Python the package takes the program and its library, without what no script of ours uses: windows (Tk), tests, pip, and the
# database module with a licence of its own.
UNUSED = ('test/', 'idlelib/', 'tkinter/', 'turtledemo/', 'ensurepip/', 'site-packages/', 'config-3.13', 'lib-dynload/_tkinter.', 'lib-dynload/_dbm.')


def standalone(system):
    return {'python/bin/python3.13': f'tools/{system}/python/bin/python3', 'python/lib/python3.13/': f'tools/{system}/python/lib/python3.13/',
            'python/lib/python3.13/LICENSE.txt': 'licenses/LICENSE.Python.PSF.txt'}


# name, address, size, sha256, {what: where}. For an archive, `what` is a file or a folder/ inside it ('' = everything); else the file.
WINDOWS = [
    ('zig-x86_64-windows-0.17.0.zip', 'https://ziglang.org/download/0.17.0/zig-x86_64-windows-0.17.0.zip',
     100268137, 'b5663f69581dcf391293fbf16c06cb80d81d806545ce618b4d0bab7f0eb8c428',
     {'zig-x86_64-windows-0.17.0/zig.exe': 'tools/build/zig/zig.exe', 'zig-x86_64-windows-0.17.0/lib/': 'tools/build/zig/lib/',
      'zig-x86_64-windows-0.17.0/README.md': 'tools/build/zig/README.md', 'zig-x86_64-windows-0.17.0/LICENSE': 'tools/build/zig/LICENSE'}),
    ('python-3.13.15-embed-amd64.zip', 'https://www.python.org/ftp/python/3.13.15/python-3.13.15-embed-amd64.zip',
     11009825, 'd1f04d990aee1253d8569e8e5104e30fa9f5fa830899f14843448872d936a2cf', {'': 'tools/python/'}),
    ('capstone-5.0.9-py3-none-win_amd64.whl', 'https://files.pythonhosted.org/packages/50/e6/6f06fdb6a9ed32b2f7cd9c036b92d5324112c3ef7080f2c71efc367d40dd/capstone-5.0.9-py3-none-win_amd64.whl',
     1273459, '732cedbbb56d42e723f14d7af6387f1454194a820b4b96b56d1e53f865ef85d0', {'': 'tools/python/Lib/site-packages/'}),
    ('lz4-4.4.5-cp313-cp313-win_amd64.whl', 'https://files.pythonhosted.org/packages/18/e0/f06028aea741bbecb2a7e9648f4643235279a770c7ffaf70bd4860c73661/lz4-4.4.5-cp313-cp313-win_amd64.whl',
     99502, 'da68497f78953017deb20edff0dba95641cc86e7423dfadf7c0264e1ac60dc22', {'': 'tools/python/Lib/site-packages/'}),
    ('amd_fidelityfx_loader_vk.dll', FFX + 'signedbin/amd_fidelityfx_loader_vk.dll',
     39184, '38a56a01fb3565c0757d9f5c1e4e69de4b65e5f2e5769b323b200dc1f142bab9', 'upscalers/fsr3/amd_fidelityfx_loader_vk.dll'),
    ('amd_fidelityfx_upscaler_vk.dll', FFX + 'signedbin/amd_fidelityfx_upscaler_vk.dll',
     36135696, '4a7e895af6e0b615d40a84d59eb8c2b1054ad91cdd0c739567940270d51bdab7', 'upscalers/fsr3/amd_fidelityfx_upscaler_vk.dll'),
    ('ffx-license.md', FFX + 'docs/license.md',
     65770, '32357259b965d6a8001e9e508ba60eda6034027c5923a7d226ffbaff813c2bfb', 'licenses/LICENSE.FidelityFX-SDK-v2.4.0.txt'),
    ('streamline-sdk-v2.14.16.zip', 'https://github.com/NVIDIA-RTX/Streamline/releases/download/v2.14.16/streamline-sdk-v2.14.16.zip',
     276016170, '32041e51db0cab709a271b72a352281b690c2abbd669a827809401a5dd23956b',
     {'bin/x64/sl.interposer.dll': 'upscalers/streamline/sl.interposer.dll', 'bin/x64/sl.common.dll': 'upscalers/streamline/sl.common.dll',
      'bin/x64/sl.dlss.dll': 'upscalers/streamline/sl.dlss.dll', 'license.txt': 'licenses/LICENSE.Streamline.MIT.txt',
      '3rd-party-licenses.md': 'licenses/NOTICE.Streamline-3rd-party.md',
      # the licence the launcher shows before it downloads NVIDIA's DLSS file (fetch_dlss.py); that file is not taken from here
      'bin/x64/nvngx_dlss.license.txt': 'licenses/LICENSE.NVIDIA-RTX-SDKs.txt'}),
]
LINUX_PACKAGES = 'tools/linux/python/lib/python3.13/site-packages/'
LINUX = [
    ('zig-x86_64-linux-0.17.0.tar.xz', 'https://ziglang.org/download/0.17.0/zig-x86_64-linux-0.17.0.tar.xz',
     57332648, '1cbe9df9f27e6b78d14ccbca43b6703a404ef79ef1c463de901d7f088d4e2026',
     {'zig-x86_64-linux-0.17.0/zig': 'tools/linux/zig/zig', 'zig-x86_64-linux-0.17.0/lib/': 'tools/linux/zig/lib/',
      'zig-x86_64-linux-0.17.0/README.md': 'tools/linux/zig/README.md', 'zig-x86_64-linux-0.17.0/LICENSE': 'licenses/LICENSE.zig.MIT.txt'}),
    ('cpython-3.13.16+20261013-x86_64-unknown-linux-gnu-install_only_stripped.tar.gz',
     STANDALONE + 'cpython-3.13.16%2B20261013-x86_64-unknown-linux-gnu-install_only_stripped.tar.gz',
     35099487, 'd0080766b6b74aeb81e1949ef0d9a20e6c17f7b160fb295a69b936ccb17660be', standalone('linux')),
    ('capstone-5.0.9-py3-none-manylinux_2_17_x86_64.manylinux2014_x86_64.whl',
     PYPI + 'd1/39/17747862222bb062e86b501f1f148d5ff589b77908b080d30f7f085cbfb7/capstone-5.0.9-py3-none-manylinux_2_17_x86_64.manylinux2014_x86_64.whl',
     1485316, '273fd8d747d2e35c88f91450be51a603ecfaafb00d96d9f315dcb8689c86193e', {'': LINUX_PACKAGES}),
    ('lz4-4.4.5-cp313-cp313-manylinux2014_x86_64.manylinux_2_17_x86_64.manylinux_2_28_x86_64.whl',
     PYPI + 'd2/fb/ba9256c48266a09012ed1d9b0253b9aa4fe9cdff094f8febf5b26a4aa2a2/lz4-4.4.5-cp313-cp313-manylinux2014_x86_64.manylinux_2_17_x86_64.manylinux_2_28_x86_64.whl',
     1368257, '451039b609b9a88a934800b5fc6ee401c89ad9c175abf2f4d9f8b2e4ef1afc64', {'': LINUX_PACKAGES}),
    STANDALONE_LICENCES,
]
MACOS_PACKAGES = 'tools/macos/python/lib/python3.13/site-packages/'
MACOS = [
    ('cpython-3.13.16+20261013-aarch64-apple-darwin-install_only_stripped.tar.gz',
     STANDALONE + 'cpython-3.13.16%2B20261013-aarch64-apple-darwin-install_only_stripped.tar.gz',
     25268458, '16a5332fb0dcb77f163fc8f8cbccd95be1644cc53e68e5d2a79f50afd6680a0e', standalone('macos')),
    ('capstone-5.0.9-py3-none-macosx_11_0_arm64.whl',
     PYPI + '42/9a/4eecfbc94961cda70301fd13de69042be1943bee456e37bc1369840601b1/capstone-5.0.9-py3-none-macosx_11_0_arm64.whl',
     1202361, 'fc269c5082e17d7f9f265cd6980e2fdc6ab572df913951d76db0357e06b8001d', {'': MACOS_PACKAGES}),
    ('lz4-4.4.5-cp313-cp313-macosx_11_0_arm64.whl',
     PYPI + '8f/3f/ea3334e59de30871d773963997ecdba96c4584c5f8007fd83cfc8f1ee935/lz4-4.4.5-cp313-cp313-macosx_11_0_arm64.whl',
     207163, 'b424df1076e40d4e884cfcc4c77d815368b7fb9ebcd7e634f937725cd9a8a72a', {'': MACOS_PACKAGES}),
    STANDALONE_LICENCES,
]
PARTS = {'windows-x64': WINDOWS, 'linux-x64': LINUX, 'macos-arm64': MACOS}


def sha256(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        while b := f.read(1 << 20):
            h.update(b)
    return h.hexdigest()


def download(cache, name, url, size, digest):
    path = cache / name
    if path.is_file() and path.stat().st_size == size and sha256(path) == digest:
        return path
    for attempt in (1, 2, 3):
        try:
            print(f'{name}: {url}', flush=True)
            with urllib.request.urlopen(urllib.request.Request(url, headers={'User-Agent': 'PKPal-build'}), timeout=60) as r, open(path, 'wb') as f:
                shutil.copyfileobj(r, f, 1 << 20)
            break
        except OSError as e:
            if attempt == 3:
                sys.exit(f'error: {name}: {e}')
            print(f'{name}: {e}: trying again', flush=True)
    if (have := path.stat().st_size) != size or sha256(path) != digest:
        path.unlink()
        sys.exit(f'error: {name}: {have} bytes that are not the pinned file ({size} bytes, sha256 {digest})')
    return path


def unpack(archive, wanted, out):
    """Every file under its `where`. Modes are kept, links are not taken: a package may be unpacked on a drive without them."""
    if zipfile.is_zipfile(archive):
        with zipfile.ZipFile(archive) as z:
            put(archive, wanted, out, {i.filename: i for i in z.infolist() if not i.is_dir()}, z.open, lambda i: 0o644)
    else:
        with tarfile.open(archive) as t:
            put(archive, wanted, out, {i.name: i for i in t if i.isfile()}, t.extractfile, lambda i: 0o755 if i.mode & 0o100 else 0o644)


def put(archive, wanted, out, members, read, mode):
    for what, where in wanted.items():
        tree = what == '' or what.endswith('/')
        unused = UNUSED if what.startswith('python/lib/') else ()
        names = [n for n in members if (n.startswith(what) and not n[len(what):].startswith(unused) if tree else n == what)]
        if not names:
            sys.exit(f'error: {archive.name} has no {what}')
        for n in names:
            dst = (out / where / n[len(what):]) if tree else out / where
            if not dst.resolve().is_relative_to(out):
                sys.exit(f'error: {archive.name}: {n} would land outside the folder')
            dst.parent.mkdir(parents=True, exist_ok=True)
            with read(members[n]) as src, open(dst, 'wb') as f:
                shutil.copyfileobj(src, f, 1 << 20)
            os.chmod(dst, mode(members[n]))


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('system', choices=PARTS)
    ap.add_argument('out', type=pathlib.Path)
    ap.add_argument('--cache', type=pathlib.Path)
    a = ap.parse_args()
    out = a.out.resolve()
    if out.exists() and any(out.iterdir()):
        sys.exit(f'error: {out} is not empty')
    out.mkdir(parents=True, exist_ok=True)
    cache = (a.cache or out.parent / (out.name + '-downloads')).resolve()
    cache.mkdir(parents=True, exist_ok=True)
    for name, url, size, digest, where in PARTS[a.system]:
        path = download(cache, name, url, size, digest)
        if isinstance(where, dict):
            unpack(path, where, out)
        else:
            (out / where).parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(path, out / where)
    if a.system == 'windows-x64':
        # the two texts BUNDLED_TOOLS.txt names in licenses/
        shutil.copyfile(out / 'tools/build/zig/LICENSE', out / 'licenses/LICENSE.zig.MIT.txt')
        shutil.copyfile(out / 'tools/python/LICENSE.txt', out / 'licenses/LICENSE.Python.PSF.txt')
        # the embeddable Python looks only where this file says: its own zip, its folder, and the packages above
        (out / 'tools/python/python313._pth').write_text('python313.zip\n.\nLib\\site-packages\n')
    n = sum(1 for p in out.rglob('*') if p.is_file())
    print(f'{n} files in {os.fspath(out)}')


if __name__ == '__main__':
    main()
