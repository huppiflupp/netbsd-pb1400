#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Build a Mac OS disk copy with the PB1400 boot menu.

   install.py SOURCE.hd TARGET.hd KERNEL [--cmdline "root=NAME=NetBSD-root"]

SOURCE: Mac OS startup disk (Apple partition map, one HFS volume, unmodified
Apple boot blocks, cleanly unmounted).  TARGET must not exist.  The kernel is
stored with stage 2 as contiguous file ":PB1400 Start" on the HFS volume; the
boot blocks get stage 1 plus the file's position.
"""
import argparse
import os
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from disk import hfs_partition  # noqa: E402

FILENAME = 'PB1400 Start'


class Fragmented(Exception):
    """File is not contiguous; args[0] = size of its first extent."""


def find_file_extent(img, part_start, name):
    """Return (volume byte offset, logical length) of a contiguous root file."""
    with open(img, 'rb') as f:
        base = part_start * 512
        f.seek(base + 1024)
        mdb = f.read(512)
        assert mdb[:2] == b'BD'
        alblksiz = struct.unpack_from('>I', mdb, 0x14)[0]
        alblst = struct.unpack_from('>H', mdb, 0x1c)[0]
        ct_ext = [struct.unpack_from('>HH', mdb, 0x96 + 4 * i) for i in range(3)]

        def read_cat(off, n):
            # map catalog file offset through its extents
            out = b''
            for sb, cnt in ct_ext:
                ln = cnt * alblksiz
                if off < ln:
                    f.seek(base + alblst * 512 + sb * alblksiz + off)
                    out = f.read(min(n, ln - off))
                    break
                off -= ln
            return out

        hdr = read_cat(0, 512)
        nodesize = struct.unpack_from('>H', hdr, 14 + 18)[0]
        total = struct.unpack_from('>I', hdr, 14 + 22)[0]
        for node in range(total):
            nd = read_cat(node * nodesize, nodesize)
            if len(nd) < nodesize or struct.unpack_from('>b', nd, 8)[0] != -1:
                continue
            nrecs = struct.unpack_from('>H', nd, 10)[0]
            for r in range(nrecs):
                ro = struct.unpack_from('>H', nd, nodesize - 2 * (r + 1))[0]
                keylen = nd[ro]
                parid = struct.unpack_from('>I', nd, ro + 2)[0]
                nl = nd[ro + 6]
                nm = nd[ro + 7:ro + 7 + nl].decode('mac_roman')
                if parid != 2 or nm != name:
                    continue
                d = ro + 1 + keylen
                d += d & 1
                if nd[d] != 2:
                    raise ValueError('not a file record')
                lglen = struct.unpack_from('>I', nd, d + 26)[0]
                exts = [struct.unpack_from('>HH', nd, d + 74 + 4 * i) for i in range(3)]
                sb, cnt = exts[0]
                if cnt * alblksiz < lglen:
                    raise Fragmented(cnt * alblksiz)
                return alblst * 512 + sb * alblksiz, lglen
    raise ValueError(f'{name} not found in root directory')


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('source', type=Path)
    p.add_argument('target', type=Path)
    p.add_argument('kernel', type=Path)
    p.add_argument('--cmdline', default='root=NAME=NetBSD-root')
    a = p.parse_args()
    if a.target.exists():
        sys.exit('TARGET already exists')
    st1 = (HERE / 'build/stage1.bin').read_bytes()
    st2 = bytearray((HERE / 'build/stage2.bin').read_bytes())
    if len(st2) != 0x1000 or st2[0x800:0x804] != b'PB14':
        sys.exit('unexpected stage2.bin (run build2.sh)')
    cmd = a.cmdline.encode() + b'\0'
    if len(cmd) > 192:
        sys.exit('command line too long')
    st2[0x840:0x840 + len(cmd)] = cmd

    start, size, original = hfs_partition(a.source)
    if original[:8] != bytes.fromhex('4c4b600000864418') or \
       original[0x190:] != b'\xda' * (1024 - 0x190):
        sys.exit('source has no unmodified Apple boot blocks')
    if len(st1) > 1024 - 0x190:
        sys.exit(f'stage1 too large: {len(st1)}')
    mark = st1.find(b'PBBM')
    if mark < 8:
        sys.exit('marker PBBM missing in stage1')

    shutil.copyfile(a.source, a.target)
    with tempfile.TemporaryDirectory() as td:
        bf = Path(td) / 'boot.bin'
        strip = Path(os.environ.get('PB_TOOLDIR', HERE.parent / 'tools/netbsd-macppc')) / 'bin/powerpc--netbsd-strip'
        ks = Path(td) / 'kernel'
        subprocess.run([str(strip), '-o', str(ks), str(a.kernel)], check=True)
        bf.write_bytes(bytes(st2) + ks.read_bytes())
        filler = Path(td) / 'filler'
        fillers = []
        for attempt in range(8):
            subprocess.run(['hmount', str(a.target)], check=True, stdout=subprocess.DEVNULL)
            try:
                subprocess.run(['hdel', ':' + FILENAME], stderr=subprocess.DEVNULL)
                subprocess.run(['hcopy', '-r', str(bf), ':' + FILENAME], check=True)
            finally:
                subprocess.run(['humount'], check=True)
            try:
                ofs, ln = find_file_extent(a.target, start, FILENAME)
                break
            except Fragmented as e:
                # first-fit allocation landed in a hole: plug it and retry
                filler.write_bytes(bytes(e.args[0]))
                name = f':PB1400 Filler {attempt}'
                subprocess.run(['hmount', str(a.target)], check=True, stdout=subprocess.DEVNULL)
                try:
                    subprocess.run(['hdel', ':' + FILENAME], check=True)
                    subprocess.run(['hcopy', '-r', str(filler), name], check=True)
                finally:
                    subprocess.run(['humount'], check=True)
                fillers.append(name)
        else:
            sys.exit('no contiguous free space found')
        # invisible and locked: the Finder must neither show, delete nor move it
        subprocess.run(['hmount', str(a.target)], check=True, stdout=subprocess.DEVNULL)
        try:
            subprocess.run(['hattrib', '-t', 'boot', '-c', 'PB14', '+i', '+l', ':' + FILENAME], check=True)
        finally:
            subprocess.run(['humount'], check=True)
        if fillers:
            subprocess.run(['hmount', str(a.target)], check=True, stdout=subprocess.DEVNULL)
            try:
                for name in fillers:
                    subprocess.run(['hdel', name], check=True)
            finally:
                subprocess.run(['humount'], check=True)
            ofs, ln = find_file_extent(a.target, start, FILENAME)

    patched = bytearray(original)
    struct.pack_into('>h', patched, 4, 0x190 - 4)      # BRA.W to stage 1
    blk = bytearray(st1)
    ln = (ln + 511) & ~511                          # block devices read whole sectors
    struct.pack_into('>II', blk, mark - 8, ofs, ln)
    patched[0x190:0x190 + len(blk)] = blk
    with open(a.target, 'r+b') as f:
        f.seek(start * 512)
        f.write(patched)
    print(f'{a.target}: boot file {ln} bytes at volume offset {ofs:#x}, '
          f'stage1 {len(st1)} bytes, command line {a.cmdline!r}')


if __name__ == '__main__':
    main()
