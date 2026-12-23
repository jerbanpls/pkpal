#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Pure-stdlib 8-bit RGB/RGBA PNG reader, masked diff metrics, and side-by-side + heatmap compositor."""
from __future__ import annotations

import math
import os
import struct
import zlib
from typing import Iterable


def _paeth(a: int, b: int, c: int) -> int:
    p = a + b - c
    pa = abs(p - a)
    pb = abs(p - b)
    pc = abs(p - c)
    if pa <= pb and pa <= pc:
        return a
    return b if pb <= pc else c


def read_png_rgb(path: str) -> tuple[int, int, bytearray]:
    """Reads an 8-bit RGB or RGBA PNG into (width, height, rgb_bytes) without third-party packages."""
    with open(path, "rb") as f:
        data = f.read()
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError(f"{path}: not a PNG file")
    pos = 8
    w = h = bit_depth = color_type = 0
    idat = bytearray()
    while pos < len(data):
        length = struct.unpack_from(">I", data, pos)[0]
        ctype = data[pos + 4 : pos + 8]
        chunk = data[pos + 8 : pos + 8 + length]
        pos += 12 + length
        if ctype == b"IHDR":
            w, h, bit_depth, color_type, comp, flt, interlace = struct.unpack(">IIBBBBB", chunk)
            if bit_depth != 8 or comp != 0 or flt != 0 or interlace != 0:
                raise ValueError(f"{path}: unsupported PNG format depth={bit_depth} interlace={interlace}")
            if color_type not in (2, 6):
                raise ValueError(f"{path}: unsupported color_type={color_type}")
        elif ctype == b"IDAT":
            idat.extend(chunk)
        elif ctype == b"IEND":
            break
    bpp = 3 if color_type == 2 else 4
    stride = w * bpp
    raw = zlib.decompress(bytes(idat))
    prev = bytearray(stride)
    rgb = bytearray(w * h * 3)
    src_off = 0
    dst_off = 0
    for _ in range(h):
        ftype = raw[src_off]
        src_off += 1
        row = bytearray(raw[src_off : src_off + stride])
        src_off += stride
        if ftype == 1:  # Sub
            for i in range(bpp, stride):
                row[i] = (row[i] + row[i - bpp]) & 0xFF
        elif ftype == 2:  # Up
            for i in range(stride):
                row[i] = (row[i] + prev[i]) & 0xFF
        elif ftype == 3:  # Average
            for i in range(stride):
                left = row[i - bpp] if i >= bpp else 0
                row[i] = (row[i] + ((left + prev[i]) >> 1)) & 0xFF
        elif ftype == 4:  # Paeth
            for i in range(stride):
                left = row[i - bpp] if i >= bpp else 0
                up = prev[i]
                up_left = prev[i - bpp] if i >= bpp else 0
                row[i] = (row[i] + _paeth(left, up, up_left)) & 0xFF
        elif ftype != 0:
            raise ValueError(f"{path}: unknown PNG filter {ftype}")
        prev = row
        if bpp == 3:
            rgb[dst_off : dst_off + w * 3] = row
        else:
            # Strip alpha channel into packed RGB
            del row[3::4]
            rgb[dst_off : dst_off + w * 3] = row
        dst_off += w * 3
    return w, h, rgb


def write_png_rgb(path: str, w: int, h: int, rgb: bytes | bytearray) -> None:
    def chunk(ctype: bytes, body: bytes) -> bytes:
        crc = zlib.crc32(ctype + body) & 0xFFFFFFFF
        return struct.pack(">I", len(body)) + ctype + body + struct.pack(">I", crc)

    stride = w * 3
    raw = bytearray((stride + 1) * h)
    for y in range(h):
        raw[y * (stride + 1)] = 0
        raw[y * (stride + 1) + 1 : (y + 1) * (stride + 1)] = rgb[y * stride : (y + 1) * stride]
    ihdr = struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)
    os.makedirs(os.path.dirname(os.path.abspath(path)), exist_ok=True)
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n")
        f.write(chunk(b"IHDR", ihdr))
        f.write(chunk(b"IDAT", zlib.compress(bytes(raw), level=6)))
        f.write(chunk(b"IEND", b""))


def downsample_rgb(w: int, h: int, rgb: bytearray, target_w: int) -> tuple[int, int, bytearray]:
    if w <= target_w:
        return w, h, rgb
    scale = w / target_w
    nh = max(1, int(round(h / scale)))
    out = bytearray(target_w * nh * 3)
    for y in range(nh):
        sy = min(h - 1, int(y * scale))
        srow = sy * w * 3
        drow = y * target_w * 3
        for x in range(target_w):
            sx = min(w - 1, int(x * scale))
            si = srow + sx * 3
            di = drow + x * 3
            out[di] = rgb[si]
            out[di + 1] = rgb[si + 1]
            out[di + 2] = rgb[si + 2]
    return target_w, nh, out


# Default masks (normalized [x0, y0, x1, y1]): top-right minimap/clock HUD strip if dynamic.
DEFAULT_MASKS: list[tuple[float, float, float, float]] = [
    (0.84, 0.00, 1.00, 0.14),  # top-right clock / mini-status corner
]


def compare_pngs(
    path_a: str,
    path_b: str,
    out_composite: str | None = None,
    masks: Iterable[tuple[float, float, float, float]] = DEFAULT_MASKS,
    compare_width: int = 640,
) -> dict[str, float | int | bool | str]:
    """Compares two PNGs over unmasked pixels and optionally writes [A | B | 4x Diff Heatmap]."""
    wa, ha, ra = read_png_rgb(path_a)
    wb, hb, rb = read_png_rgb(path_b)
    # Downsample to common comparison width for fast pure-Python diff + compact HTML report images
    w, h, da = downsample_rgb(wa, ha, ra, compare_width)
    w2, h2, db = downsample_rgb(wb, hb, rb, compare_width)
    cw, ch = min(w, w2), min(h, h2)
    mask_px = [(int(m[0] * cw), int(m[1] * ch), int(m[2] * cw), int(m[3] * ch)) for m in masks]

    def masked(x: int, y: int) -> bool:
        for x0, y0, x1, y1 in mask_px:
            if x0 <= x < x1 and y0 <= y < y1:
                return True
        return False

    sum_abs = 0
    sum_sq = 0
    over_12 = 0
    sum_luma_a = 0.0
    sum_luma_b = 0.0
    n_px = 0
    comp = bytearray(cw * 3 * ch * 3) if out_composite else None

    for y in range(ch):
        ra_off = y * w * 3
        rb_off = y * w2 * 3
        c_row = y * (cw * 3) * 3 if comp is not None else 0
        for x in range(cw):
            ia = ra_off + x * 3
            ib = rb_off + x * 3
            ar, ag, ab = da[ia], da[ia + 1], da[ia + 2]
            br, bg, bb = db[ib], db[ib + 1], db[ib + 2]
            dr = abs(ar - br)
            dg = abs(ag - bg)
            db_ = abs(ab - bb)
            is_m = masked(x, y)
            if not is_m:
                n_px += 1
                sum_abs += dr + dg + db_
                sum_sq += dr * dr + dg * dg + db_ * db_
                if max(dr, dg, db_) > 12:
                    over_12 += 1
                sum_luma_a += 0.299 * ar + 0.587 * ag + 0.114 * ab
                sum_luma_b += 0.299 * br + 0.587 * bg + 0.114 * bb
            if comp is not None:
                o0 = c_row + x * 3
                o1 = c_row + (cw + x) * 3
                o2 = c_row + (cw * 2 + x) * 3
                comp[o0 : o0 + 3] = bytes((ar, ag, ab))
                comp[o1 : o1 + 3] = bytes((br, bg, bb))
                if is_m:
                    comp[o2 : o2 + 3] = bytes((40, 40, 60))
                else:
                    amp = min(255, max(dr, dg, db_) * 4)
                    comp[o2 : o2 + 3] = bytes((amp, min(255, (dr + dg + db_) * 2 // 3), 24))

    if out_composite and comp is not None:
        write_png_rgb(out_composite, cw * 3, ch, comp)

    n_ch = max(1, n_px * 3)
    mae = sum_abs / n_ch
    rmse = math.sqrt(sum_sq / n_ch)
    pct_diff = 100.0 * over_12 / max(1, n_px)
    return {
        "width_a": wa,
        "height_a": ha,
        "width_b": wb,
        "height_b": hb,
        "compared_pixels": n_px,
        "mae": round(mae, 3),
        "rmse": round(rmse, 3),
        "pct_diff_over_12": round(pct_diff, 3),
        "mean_luma_a": round(sum_luma_a / max(1, n_px), 2),
        "mean_luma_b": round(sum_luma_b / max(1, n_px), 2),
        "composite": out_composite or "",
    }
