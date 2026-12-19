#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Add a fallback ("rescue") kernel to the boot menu (key 3), like a fallback entry in GRUB.

Works on a disk image (APM, HFS partition with the boot menu installed):
  - creates the contiguous, invisible, locked file "PB1400 Notfall"
    (stage2 + stripped kernel); an existing file is replaced;
  - writes the new stage1 (with key 3) to the boot blocks, keeping the location
    of the normal boot file (parameters before "PBBM") from the old boot blocks;
  - stores offset and length of the rescue file before "PBBN".
The normal boot file "PB1400 Start" is not touched.

Aufruf: notfall.py ABBILD KERNEL [--cmdline "root=NAME=NetBSD-root"]
"""
import argparse
import os
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from disk import hfs_partition  # noqa: E402
from install import Fragmented, find_file_extent  # noqa: E402

NAME = 'PB1400 Notfall'


def hfs(*args, check=True):
    return subprocess.run(list(args), check=check, stdout=subprocess.DEVNULL,
                          stderr=subprocess.DEVNULL)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('image', type=Path)
    ap.add_argument('kernel', type=Path)
    ap.add_argument('--cmdline', default='root=NAME=NetBSD-root')
    a = ap.parse_args()

    st1 = (HERE / 'build/stage1.bin').read_bytes()
    st2 = bytearray((HERE / 'build/stage2.bin').read_bytes())
    if len(st2) != 0x1000 or st2[0x800:0x804] != b'PB14':
        sys.exit('unexpected stage2.bin (run build2.sh)')
    m1, m2 = st1.find(b'PBBM'), st1.find(b'PBBN')
    if m1 < 8 or m2 < 8 or len(st1) > 1024 - 0x190:
        sys.exit('stage1.bin has no rescue entry (run build2.sh)')
    cmd = a.cmdline.encode() + b'\0'
    st2[0x840:0x840 + len(cmd)] = cmd

    start, size, old_bb = hfs_partition(a.image)
    old_bb = bytearray(old_bb)
    am = old_bb.find(b'PBBM', 0x190, 1024)
    if am < 0 or struct.unpack_from('>h', old_bb, 4)[0] != 0x190 - 4:
        sys.exit('boot blocks without boot menu: run install.py or the Mac installer first')
    ofs1, ln1 = struct.unpack_from('>II', old_bb, am - 8)

    with tempfile.TemporaryDirectory() as td:
        ks = Path(td) / 'kernel'
        strip = Path(os.environ.get('PB_TOOLDIR', HERE.parent / 'tools/netbsd-macppc')) / 'bin/powerpc--netbsd-strip'
        subprocess.run([str(strip), '-o', str(ks), str(a.kernel)], check=True)
        bf = Path(td) / 'notfall.bin'
        bf.write_bytes(bytes(st2) + ks.read_bytes())
        filler = Path(td) / 'fillers'
        fillers = []
        hfs('hmount', str(a.image))
        try:
            hfs('hattrib', '-l', ':' + NAME, check=False)   # unlock if present
            hfs('hdel', ':' + NAME, check=False)
        finally:
            hfs('humount')
        for attempt in range(8):
            hfs('hmount', str(a.image))
            try:
                hfs('hdel', ':' + NAME, check=False)
                hfs('hcopy', '-r', str(bf), ':' + NAME)
            finally:
                hfs('humount')
            try:
                ofs, ln = find_file_extent(a.image, start, NAME)
                break
            except Fragmented as e:
                filler.write_bytes(bytes(e.args[0]))
                n = f':PB1400 Notfall-Filler {attempt}'
                hfs('hmount', str(a.image))
                try:
                    hfs('hdel', ':' + NAME)
                    hfs('hcopy', '-r', str(filler), n)
                finally:
                    hfs('humount')
                fillers.append(n)
        else:
            sys.exit('no contiguous free space found')
        hfs('hmount', str(a.image))
        try:
            hfs('hattrib', '-t', 'boot', '-c', 'PB14', '+i', '+l', ':' + NAME)
            for n in fillers:
                hfs('hdel', n)
        finally:
            hfs('humount')
        ofs, ln = find_file_extent(a.image, start, NAME)

    blk = bytearray(st1)
    struct.pack_into('>II', blk, m1 - 8, ofs1, ln1)
    struct.pack_into('>II', blk, m2 - 8, ofs, (ln + 511) & ~511)
    new_bb = bytearray(old_bb)
    new_bb[0x190:1024] = b'\xda' * (1024 - 0x190)
    new_bb[0x190:0x190 + len(blk)] = blk
    with open(a.image, 'r+b') as f:
        f.seek(start * 512)
        f.write(new_bb)
    print(f'{a.image}: rescue file {ln} bytes at volume offset {ofs:#x}; '
          f'boot file unchanged at {ofs1:#x} ({ln1} bytes); stage1 {len(st1)} bytes')


if __name__ == '__main__':
    main()
