#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 PKPal contributors
"""Puts one unified diff into a copy of one file, for Windows, which has no `patch` program.

The result has the same bytes as with the real `patch`: the translator built from it must be the same on every system.
A hunk may have moved, but its old lines must stand there exactly.
"""
import argparse
import re
import sys

HUNK = re.compile(rb"@@ -(\d+)(?:,(\d+))? \+\d+(?:,(\d+))? @@")


class PatchError(Exception):
    pass


def split_lines(data):
    """The lines without their ends (LF or CR LF)."""
    lines = data.replace(b"\r\n", b"\n").split(b"\n")
    if not lines[-1]:
        lines.pop()
    return lines


def is_file_head(lines, i):
    return lines[i].startswith(b"--- ") and i + 1 < len(lines) and lines[i + 1].startswith(b"+++ ")


def read_hunk(lines, i, head):
    """The hunk whose body begins at line i: (place in the old file, old lines, new lines), and the line after it."""
    old_count, new_count = (1 if n is None else int(n) for n in head.group(2, 3))
    old, new = [], []
    while len(old) < old_count or len(new) < new_count:
        if i == len(lines):
            raise PatchError("the last hunk is cut short")
        mark, text = lines[i][:1] or b" ", lines[i][1:]
        if mark not in b" -+\\":
            raise PatchError(f"line {i + 1} is no line of a hunk")
        if mark in b" -":
            old.append(text)
        if mark in b" +":
            new.append(text)
        i += 1
    if len(old) != old_count or len(new) != new_count:
        raise PatchError(f"the hunk that ends at line {i} has other line counts than its head says")
    # A hunk without old lines (diff -U0) goes before line A here; GNU patch puts it after. Our patches have
    # context lines, where both agree.
    return (int(head.group(1)) - 1, old, new), i


def read_patch(data):
    lines = split_lines(data)
    i = next((i for i in range(len(lines)) if is_file_head(lines, i)), None)
    if i is None:
        raise PatchError("no unified diff in it")
    i += 2
    hunks = []
    while i < len(lines):
        head = HUNK.match(lines[i])
        if head:
            hunk, i = read_hunk(lines, i + 1, head)
            hunks.append(hunk)
            continue
        if is_file_head(lines, i):
            raise PatchError("it changes a second file")
        if lines[i][:1] in (b" ", b"+", b"-", b"@") and lines[i] != b"-- ":   # "-- " ends a mail made by git
            raise PatchError(f"line {i + 1} belongs to no hunk")
        i += 1
    if not hunks:
        raise PatchError("no hunk in it")
    return hunks


def find(lines, wanted, place, first):
    """Where `wanted` stands, nearest to `place` and not before `first`; None if nowhere."""
    last = len(lines) - len(wanted)
    for distance in range(max(place - first, last - place, 0) + 1):
        for at in (place - distance, place + distance):
            if first <= at <= last and lines[at:at + len(wanted)] == wanted:
                return at
    return None


def apply(lines, hunks):
    result, done, moved = [], 0, 0
    for number, (place, old, new) in enumerate(hunks, 1):
        at = find(lines, old, place + moved, done)
        if at is None:
            if find(lines, new, place + moved, done) is not None:
                raise PatchError(f"hunk {number} is already in")
            raise PatchError(f"hunk {number} fits nowhere")
        result += lines[done:at] + new
        done, moved = at + len(old), at - place
    return result + lines[done:]


def patched(source, patch):
    lines = apply(split_lines(source), read_patch(patch))
    end = b"\r\n" if b"\r\n" in source else b"\n"
    ends_with_newline = not source or source.endswith(b"\n")
    return end.join(lines) + (end if lines and ends_with_newline else b"")


def read(path):
    with open(path, "rb") as f:
        return f.read()


def main():
    ap = argparse.ArgumentParser(description="Puts a unified diff into a copy of a file.", allow_abbrev=False)
    ap.add_argument("-o", dest="out", metavar="OUT", required=True)
    ap.add_argument("-s", "--quiet", "--silent", action="store_true", help="accepted like patch does, changes nothing")
    ap.add_argument("-N", "--forward", action="store_true", help="accepted like patch does, changes nothing")
    ap.add_argument("source", metavar="IN")
    ap.add_argument("patch", metavar="PATCH")
    a = ap.parse_args()
    try:
        result = patched(read(a.source), read(a.patch))
        with open(a.out, "wb") as f:
            f.write(result)
    except (PatchError, OSError) as e:
        print(f"{a.patch}: {e}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
