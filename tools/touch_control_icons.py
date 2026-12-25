#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Bakes the icons of mode 2's own touch controls into runtime/games/pkp/input/pkp_touch_icons_data.h.

The icons are Tabler Icons outline icons (MIT, Copyright (c) 2020-2026 Pawel Kuna, tools/release/licenses/LICENSE.TablerIcons.MIT.txt),
their path data copied below from the npm package @tabler/icons 3.49.0 (icons/outline/<name>.svg; tarball integrity
sha512-l+GnSkFETx0U26icxv1VUFnxxiTqXfCcVRiRAnyMwibupM2S2L/hSaZ9gmSgz01rkrsH/93NvLsxykqdanc6lw==), so baking needs no download. Each is
stroked with the SVG's round caps and joins at width STROKE of the 24 unit box (the SVG's 2, drawn lighter): the paths are flattened with settings_tab_icons.py's
parser and each texel's coverage comes from its distance to the nearest segment. One 96 x 96 coverage mask per icon in a 4 x 4 atlas
(384 x 384, rows top to bottom, 0 clear .. 255 covered); input/pkp_touch_controls.cpp makes the white-with-alpha image from it and tints
it per control; ui/pkp_touch_feedback.cpp draws the prompt glyph cells. The ring and the stick are canvas shapes, not baked.

    python3 -I tools/touch_control_icons.py            # writes the header
    python3 -I tools/touch_control_icons.py --png DIR  # also writes a preview PNG of the atlas (needs Pillow)
"""
import argparse
import importlib.util
import math
import os

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
OUT = os.path.join(ROOT, "runtime", "games", "pkp", "input", "pkp_touch_icons_data.h")

spec = importlib.util.spec_from_file_location("tab_icons", os.path.join(HERE, "settings_tab_icons.py"))
tab = importlib.util.module_from_spec(spec)
spec.loader.exec_module(tab)

# The outline icons' paths (every <path> of the SVG but the stroke="none" frame), as published in @tabler/icons 3.49.0.
TABLER = {
    "menu-2": ["M4 6l16 0", "M4 12l16 0", "M4 18l16 0"],
    "backpack": ["M5 18v-6a6 6 0 0 1 6 -6h2a6 6 0 0 1 6 6v6a3 3 0 0 1 -3 3h-8a3 3 0 0 1 -3 -3", "M10 6v-1a2 2 0 1 1 4 0v1",
                 "M9 21v-4a2 2 0 0 1 2 -2h2a2 2 0 0 1 2 2v4", "M11 10h2"],
    "arrow-big-up-lines": ["M9 12h-3.586a1 1 0 0 1 -.707 -1.707l6.586 -6.586a1 1 0 0 1 1.414 0l6.586 6.586a1 1 0 0 1 -.707 1.707h-3.586v3h-6v-3",
                           "M9 21h6", "M9 18h6"],
    "hand-grab": ["M8 11v-3.5a1.5 1.5 0 0 1 3 0v2.5", "M11 9.5v-3a1.5 1.5 0 0 1 3 0v3.5", "M14 7.5a1.5 1.5 0 0 1 3 0v2.5",
                  "M17 9.5a1.5 1.5 0 0 1 3 0v4.5a6 6 0 0 1 -6 6h-2h.208a6 6 0 0 1 -5.012 -2.7l-.196 -.3c-.312 -.479 -1.407 -2.388 -3.286 "
                  "-5.728a1.5 1.5 0 0 1 .536 -2.022a1.867 1.867 0 0 1 2.28 .28l1.47 1.47"],
    "mood-smile": ["M3 12a9 9 0 1 0 18 0a9 9 0 1 0 -18 0", "M9 10l.01 0", "M15 10l.01 0", "M9.5 15a3.5 3.5 0 0 0 5 0"],
    "camera": ["M5 7h1a2 2 0 0 0 2 -2a1 1 0 0 1 1 -1h6a1 1 0 0 1 1 1a2 2 0 0 0 2 2h1a2 2 0 0 1 2 2v9a2 2 0 0 1 -2 2h-14a2 2 0 0 1 -2 -2v-9a2 2 "
               "0 0 1 2 -2", "M9 13a3 3 0 1 0 6 0a3 3 0 0 0 -6 0"],
    "hand-click": ["M8 13v-8.5a1.5 1.5 0 0 1 3 0v7.5", "M11 11.5v-2a1.5 1.5 0 0 1 3 0v2.5", "M14 10.5a1.5 1.5 0 0 1 3 0v1.5",
                   "M17 11.5a1.5 1.5 0 0 1 3 0v4.5a6 6 0 0 1 -6 6h-2h.208a6 6 0 0 1 -5.012 -2.7l-.196 -.3c-.312 -.479 -1.407 -2.388 -3.286 "
                   "-5.728a1.5 1.5 0 0 1 .536 -2.022a1.867 1.867 0 0 1 2.28 .28l1.47 1.47", "M5 3l-1 -1", "M4 7h-1", "M14 3l1 -1",
                   "M15 6h1"],
    "x": ["M18 6l-12 12", "M6 6l12 12"],
    "settings": ["M10.325 4.317c.426 -1.756 2.924 -1.756 3.35 0a1.724 1.724 0 0 0 2.573 1.066c1.543 -.94 3.31 .826 2.37 2.37a1.724 1.724 0 0 "
                 "0 1.065 2.572c1.756 .426 1.756 2.924 0 3.35a1.724 1.724 0 0 0 -1.066 2.573c.94 1.543 -.826 3.31 -2.37 2.37a1.724 1.724 0 0 "
                 "0 -2.572 1.065c-.426 1.756 -2.924 1.756 -3.35 0a1.724 1.724 0 0 0 -2.573 -1.066c-1.543 .94 -3.31 -.826 -2.37 -2.37a1.724 "
                 "1.724 0 0 0 -1.065 -2.572c-1.756 -.426 -1.756 -2.924 0 -3.35a1.724 1.724 0 0 0 1.066 -2.573c-.94 -1.543 .826 -3.31 2.37 "
                 "-2.37c1 .608 2.296 .07 2.572 -1.065", "M9 12a3 3 0 1 0 6 0a3 3 0 0 0 -6 0"],
    "info-circle": ["M3 12a9 9 0 1 0 18 0a9 9 0 0 0 -18 0", "M12 9h.01", "M11 12h1v4h1"],
    "star": ["M12 17.75l-6.172 3.245l1.179 -6.873l-5 -4.867l6.9 -1l3.086 -6.253l3.086 6.253l6.9 1l-5 4.867l1.179 6.873l-6.158 -3.245"],
    "sort-descending": ["M4 6l9 0", "M4 12l7 0", "M4 18l7 0", "M15 15l3 3l3 -3", "M18 6l0 12"],
    "check": ["M5 12l5 5l10 -10"],
    "walk": ["M12 4a1 1 0 1 0 2 0a1 1 0 1 0 -2 0", "M7 21l3 -4", "M16 21l-2 -4l-3 -3l1 -6", "M6 12l2 -3l4 -1l3 3l3 1"],
    "run": ["M11.007 5a2 2 0 1 0 4 0a2 2 0 1 0 -4 0", "M4 17l5 1l.75 -1.5", "M15 21v-4l-4 -3l1 -6", "M7 12v-3l5 -1l3 3l3 1"],
}

# Cell order = touch_controls::Icon in input/pkp_touch_controls.cpp (cell i: column i % 4, row i / 4).
ICONS = [
    ("Menu", "menu-2"),
    ("Bag", "backpack"),
    ("Jump", "arrow-big-up-lines"),   # an up arrow over motion lines (the old drawn arc read badly)
    ("PickUp", "hand-grab"),
    ("Emote", "mood-smile"),
    ("Photo", "camera"),
    ("Action", "hand-click"),         # a pointing hand with a click's rays: interact (the old dot under two arcs read as Wi-Fi)
    # the prompt glyphs by meaning (ui/pkp_touch_feedback.cpp, mode 2)
    ("Close", "x"),
    ("Settings", "settings"),
    ("Info", "info-circle"),
    ("Favorite", "star"),
    ("Sort", "sort-descending"),
    ("Confirm", "check"),
    # the Sprint button: running on (lit), walking only (off)
    ("Walk", "walk"),
    ("Run", "run"),
]
CELL = 96
COLS, ROWS = 4, 4
BOX, STROKE = 24.0, 1.5   # the viewBox side, and the stroke width drawn (the SVG has 2: lighter, beside the game art)


def segments(name):
    """The icon's flattened stroke segments in cell texels (the 24 unit box fills the cell, as the SVG pads its own glyph)."""
    k = CELL / BOX
    out = []
    for d in TABLER[name]:
        for poly in tab.polygons(d):
            pts = [(x * k, y * k) for x, y in poly]
            if len(pts) == 1:
                pts.append(pts[0])
            out += zip(pts, pts[1:])
    return out


def mask_of(name):
    """Coverage of the stroke: each texel centre's distance to the nearest segment against half the stroke width (one texel of ramp)."""
    half = STROKE * CELL / BOX / 2
    far = half + 1.0
    best = [far] * (CELL * CELL)
    for (x0, y0), (x1, y1) in segments(name):
        dx, dy = x1 - x0, y1 - y0
        ll = dx * dx + dy * dy
        for ty in range(max(0, int(min(y0, y1) - far)), min(CELL, int(max(y0, y1) + far) + 1)):
            py = ty + 0.5
            for tx in range(max(0, int(min(x0, x1) - far)), min(CELL, int(max(x0, x1) + far) + 1)):
                px = tx + 0.5
                t = 0.0 if ll == 0 else max(0.0, min(1.0, ((px - x0) * dx + (py - y0) * dy) / ll))
                d = math.hypot(px - x0 - t * dx, py - y0 - t * dy)
                if d < best[ty * CELL + tx]:
                    best[ty * CELL + tx] = d
    return [round(255 * max(0.0, min(1.0, half + 0.5 - d))) for d in best]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--png", help="also write a preview PNG of the atlas into this folder")
    args = ap.parse_args()
    w, h = CELL * COLS, CELL * ROWS
    atlas = [0] * (w * h)
    for i, (_, icon) in enumerate(ICONS):
        m = mask_of(icon)
        cx, cy = (i % COLS) * CELL, (i // COLS) * CELL
        for y in range(CELL):
            atlas[(cy + y) * w + cx:(cy + y) * w + cx + CELL] = m[y * CELL:(y + 1) * CELL]
    lines = [
        "// SPDX-License-Identifier: GPL-3.0-or-later",
        "// Generated by tools/touch_control_icons.py from Tabler Icons 3.49.0 outline icons (MIT, Copyright (c) 2020-2026 Pawel Kuna). Do",
        "// not edit.",
        "// The touch controls' icon atlas: coverage (0 clear .. 255 covered), rows top to bottom, 96 x 96 cells, 4 per row:",
        "// " + ", ".join(f"{i} {n} ({t})" for i, (n, t) in enumerate(ICONS)) + ".",
        "#pragma once",
        "#include <cstdint>",
        "",
        "namespace nxrt::games::pkp::touch_icons {",
        "",
        f"constexpr int kCell = {CELL}, kCols = {COLS}, kRows = {ROWS}, kWidth = {w}, kHeight = {h};",
        "",
        "constexpr uint8_t kCoverage[kWidth * kHeight] = {",
    ]
    for r in range(h):
        lines.append("    " + ",".join(str(v) for v in atlas[r * w:(r + 1) * w]) + ",")
    lines += ["};", "", "}  // namespace nxrt::games::pkp::touch_icons", ""]
    with open(OUT, "w", newline="\n", encoding="utf-8") as f:
        f.write("\n".join(lines))
    print(f"{len(ICONS)} icons -> {os.path.relpath(OUT, ROOT)}")
    if args.png:
        from PIL import Image
        os.makedirs(args.png, exist_ok=True)
        im = Image.new("L", (w, h))
        im.putdata(atlas)
        im.save(os.path.join(args.png, "touch_icons.png"))


if __name__ == "__main__":
    main()
