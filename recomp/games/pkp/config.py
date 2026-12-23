# SPDX-License-Identifier: GPL-3.0-or-later
"""Per-game configuration of the cozy life-simulation and sandbox builder with fantastical creatures (Nintendo Switch 2, title ID 0400A3A01EE4C000, version 3.0.0).

One build of main is supported (BUILD_300); the setup tool checks the build id.
Modules: main at 0x7100000000, sdk, subsdk0 (nn::movie) and rtld at the runtime's bases.
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))))
from nxrecomp.config import GameConfig, ModuleSpec          # noqa: E402

BUILD_300 = '24B7F2793553D9D274609FDD0DB4B90F032C50DB'

# Function entries in main that discovery misses (cloud island proof of concept, stored as words, never lifted in 0.11.1).
MAIN_ENTRIES = [
    0xd338, 0x18765d8, 0x1877a40, 0x1877dd8, 0x18786a0, 0x187a204, 0x187a7f0, 0x187b0bc, 0x187b478, 0x187b4b0, 0x187c3bc,
    0x187d258, 0x187d2d4, 0x187eec0, 0x187ef18, 0x187ef64, 0x187ef90, 0x187f010, 0x187f08c, 0x187f1fc, 0x187f404, 0x187f480,
    0x187f4e8, 0x18812dc, 0x1881460, 0x1881798, 0x1884490, 0x18844a0, 0x18844b4, 0x18844b8, 0x18851e8, 0x1885264, 0x1886970,
    0x1886bc0, 0x1886c14, 0x18879b0, 0x1889ce8, 0x188a008, 0x188a8b4, 0x188a904, 0x188a954, 0x188a98c, 0x188ab24, 0x188ab9c,
    0x188af6c, 0x188b078, 0x188b140, 0x188b1a8, 0x188b504, 0x188b958, 0x188d5f4, 0x188d5f8, 0x188d5fc, 0x188d600, 0x1890f50,
    0x1896f04, 0x1896f9c, 0x189701c, 0x18975a4, 0x189944c, 0x1899460, 0x189947c, 0x1899480, 0x1899508, 0x1899530, 0x1899540,
    0x189954c, 0x189986c, 0x1899934, 0x1899b74, 0x1899c88, 0x1899c9c, 0x1899cbc, 0x1899cc0, 0x1899cd4, 0x1899d28, 0x189aa4c,
    0x189aba0, 0x189c2b0, 0x18a0aec, 0x18a1b3c, 0x18a376c, 0x18a6d14, 0x18a71ec, 0x18a8920, 0x18a8968, 0x18a8cf0, 0x18a8e54,
    0x18ab408, 0x18ab464, 0x18ab4c0, 0x18ab7a0, 0x18ac340, 0x18ad474, 0x18ad478, 0x18ad480, 0x18ad488, 0x18ad490, 0x18ad494,
    0x18ad498, 0x18ad4a0, 0x18ad4a8, 0x18ad4b0, 0x18ad4b8, 0x18ad4c0, 0x18ad4c8, 0x18ad53c, 0x18ad57c, 0x18ad6dc, 0x18ad738,
    0x18ad7a8, 0x18ad804, 0x18ad8bc, 0x18adac8, 0x18adb04, 0x18adb54, 0x18adb58, 0x18adb84, 0x18adc14, 0x18adc68, 0x18adc70,
    0x18adc84, 0x18adc98, 0x18adcb4, 0x18add18, 0x18ae6b8, 0x18ae75c, 0x18af824, 0x18af9ec, 0x18afad4, 0x18afad8,
]


class Config(GameConfig):
    name = 'pkp'
    title_id = '0400A3A01EE4C000'
    version = '3.0.0'
    build_id = BUILD_300            # of main (first 20 bytes; the rest of the 32-byte field is zero)
    # in NxModule.index order; translation units about 45k instructions each (main has 10.3 M instruction words)
    modules = [
        ModuleSpec('main', 0x7100000000, 'main', shards=230, sites='main.sites'),
        ModuleSpec('sdk', 0x7500000000, 'sdk', shards=45),
        ModuleSpec('subsdk0', 0x7600000000, 'subsdk0', shards=4),
        ModuleSpec('rtld', 0x7700000000, 'rtld', shards=1, entry=True),
    ]
    overrides = {}
    # registers and flags in C locals, flags stored around calls only where a module summary says they can be read (nxrecomp/config.py)
    reg_locals = 'lean'
    # rtld's process entry (0x0) has no FDE, symbol or direct branch, so discovery never roots it (runtime/docs/S6.md)
    extra_entries = {'rtld': [0x0], 'main': MAIN_ENTRIES}
