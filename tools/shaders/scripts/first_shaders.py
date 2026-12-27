#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 PKPal contributors
"""The shaders a session needs, for launcher/app/assets/first_shaders.txt: Set up translates them first, and then the game can be played.

Usage: first_shaders.py <results.tsv> <shader_order.txt>... > launcher/app/assets/first_shaders.txt

shader_order.txt is what the game writes beside itself: the name of each block it loaded (16 hex digits of a hash of the block, nothing
of the shader itself). Give the one of a first start with an empty save first, then those of long sessions. results.tsv, of a finished
cache, leaves out what the game files do not have."""
import sys

with open(sys.argv[1], encoding='utf-8') as f:
    known = {line.split('\t', 1)[0] for line in f}
names = {}
for file in sys.argv[2:]:
    with open(file, encoding='utf-8') as f:
        names.update(dict.fromkeys(name for name in f.read().split() if name in known))
sys.stdout.write(''.join(name + '\n' for name in names))
