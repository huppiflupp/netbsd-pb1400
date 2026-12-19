#!/usr/bin/env python3
"""Decode the stage2 diagnostic bit rows from a screenshot (MAME PNG, 8 bpp).
Row n: y = 2 + 7n (+1), from x = 280; cell 8 px, 4 px gap after every 8 bits."""
import sys
from PIL import Image
NAMES = ["marker", "MSR", "SDR1", "DBAT0U", "DBAT0L", "DBAT1U", "DBAT1L", "DBAT2U", "DBAT2L",
         "DBAT3U", "DBAT3L", "buffer log", "buffer phys", "screen log", "screen phys", "RAM"]
im = Image.open(sys.argv[1]).convert("L")
for n in range(80):
    y = 2 + 7 * n + 1
    if y >= im.height: break
    v = 0; ok = True
    for b in range(32):
        x = 280 + b * 8 + (b // 8) * 4
        if im.getpixel((x, y)) > 60: ok = False; break      # no cell marker -> no row
        v = (v << 1) | (im.getpixel((x + 3, y)) < 60)
    if not ok: break
    name = NAMES[n] if n < len(NAMES) else ("Bank %d %s" % ((n - 16) // 2, ["phys", "size"][(n - 16) % 2]))
    print(f"{n:2d} {name:14s} {v:08X}")
