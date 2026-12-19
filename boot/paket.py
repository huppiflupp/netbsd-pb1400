#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Package file for the Mac installer "PB1400 Boot" (mac/bootinst):
   paket.py KERNEL ZIEL [--cmdline "root=NAME=NetBSD-root"]
Layout (big endian): 'PB1I', version 1, length of stage1, length of boot file, stage1, boot file
(boot file = stage2 with command line + stripped kernel, as created by install.py)."""
import argparse
import os, struct, subprocess, sys, tempfile
from pathlib import Path
HERE = Path(__file__).resolve().parent
p = argparse.ArgumentParser(description=__doc__)
p.add_argument('kernel', type=Path); p.add_argument('target', type=Path)
p.add_argument('--cmdline', default='root=NAME=NetBSD-root')
a = p.parse_args()
st1 = (HERE / 'build/stage1.bin').read_bytes()
st2 = bytearray((HERE / 'build/stage2.bin').read_bytes())
if len(st2) != 0x1000 or st2[0x800:0x804] != b'PB14':
    sys.exit('unexpected stage2.bin (run build2.sh)')
if len(st1) > 1024 - 0x190 or st1.find(b'PBBM') < 8:
    sys.exit('unexpected stage1.bin')
cmd = a.cmdline.encode() + b'\0'
if len(cmd) > 192:
    sys.exit('command line too long')
st2[0x840:0x840 + len(cmd)] = cmd
with tempfile.TemporaryDirectory() as td:
    ks = Path(td) / 'k'
    subprocess.run([str(Path(os.environ.get('PB_TOOLDIR', HERE.parent / 'tools/netbsd-macppc')) / 'bin/powerpc--netbsd-strip'), '-o', str(ks), str(a.kernel)], check=True)
    boot = bytes(st2) + ks.read_bytes()
a.target.write_bytes(b'PB1I' + struct.pack('>III', 1, len(st1), len(boot)) + st1 + boot)
print(f'{a.target}: stage1 {len(st1)} bytes, boot file {len(boot)} bytes, command line {a.cmdline!r}')
