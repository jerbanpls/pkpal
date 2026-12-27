# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 PKPal contributors
"""What zig builds for itself before it can link for a system (compiler_rt, the C library's import libraries, on Windows its resource
compiler too): minutes on a small PC, and the same for every link. pkp_build.py keeps it in <game>/build/zig-libs from one run to the next.

zig hands back whatever its cache holds, also an object that a power cut left as zeros. So seal() writes down every file with its hash
after a link that worked, and opened() keeps only what still is exactly that: a file more goes, a file missing or changed takes the
whole folder with it, and zig builds it again."""
import hashlib
import json
import os
import shutil

LIST = 'sealed.json'


def _hash(path):
    with open(path, 'rb') as f:
        return hashlib.file_digest(f, 'sha256').hexdigest()


def _files(folder):
    for d, _, names in os.walk(folder):
        for n in names:
            path = os.path.join(d, n)
            rel = os.path.relpath(path, folder).replace(os.sep, '/')
            if rel != LIST:
                yield rel, path


def opened(folder, compiler):
    """folder, ready to be zig's global cache: as it was sealed for this compiler (compiler_id()), else empty."""
    try:
        with open(os.path.join(folder, LIST), encoding='utf-8') as f:
            sealed = json.load(f)
        files, there = sealed['files'], dict(_files(folder))
        whole = sealed['compiler'] == compiler and all(rel in there and _hash(there[rel]) == files[rel] for rel in files)
        if whole:
            for rel in there.keys() - files.keys():
                os.remove(there[rel])
    except (OSError, ValueError, KeyError, TypeError, AttributeError):
        whole = False
    if not whole:
        shutil.rmtree(folder, ignore_errors=True)
    os.makedirs(folder, exist_ok=True)
    return folder


def seal(folder, compiler):
    """After a link that worked. A folder that cannot be listed stays unsealed: the next run starts with an empty one."""
    path = os.path.join(folder, LIST)
    try:
        shutil.rmtree(os.path.join(folder, 'tmp'), ignore_errors=True)
        sealed = {'compiler': compiler, 'files': {rel: _hash(p) for rel, p in _files(folder)}}
        with open(path + '.new', 'w', encoding='utf-8') as f:
            json.dump(sealed, f)
        os.replace(path + '.new', path)
    except OSError as e:
        print('zig-libs: not kept: %s' % e, flush=True)
