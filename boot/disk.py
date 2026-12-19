#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Install the wrapper in a NEW disk copy; never change the input image."""
import argparse
import hashlib
from pathlib import Path
import shutil
import struct

HERE = Path(__file__).resolve().parent

def hfs_partition(path):
    with path.open('rb') as f:
        ddm = f.read(512)
        if ddm[:2] != b'ER' or struct.unpack_from('>H', ddm, 2)[0] != 512:
            raise ValueError('512-byte Apple Driver Descriptor Map required')
        f.seek(512)
        entry = f.read(512)
        if entry[:2] != b'PM':
            raise ValueError('Apple Partition Map required')
        count = struct.unpack_from('>I', entry, 4)[0]
        if not 1 <= count <= 63:
            raise ValueError('unexpected partition count')
        found = []
        for n in range(1, count + 1):
            f.seek(n * 512)
            entry = f.read(512)
            if entry[:2] != b'PM':
                raise ValueError('invalid APM entry')
            start, size = struct.unpack_from('>II', entry, 8)
            if entry[48:80].rstrip(b'\0') == b'Apple_HFS':
                if start < count + 1 or size < 4 or (start+size)*512 > path.stat().st_size:
                    raise ValueError('HFS partition outside disk')
                found.append((start, size))
        if len(found) != 1:
            raise ValueError('exactly one HFS partition required')
        start, size = found[0]
        f.seek(start*512)
        block = f.read(1024)
        if f.read(2) != b'BD':
            raise ValueError('not classic HFS')
        return start, size, block

def install(source, target, menu):
    source, target = source.resolve(), target.resolve()
    if HERE not in target.parents or target.suffix != '.hd':
        raise ValueError('output must be a .hd below rom-boot')
    if target.exists() or target == source:
        raise ValueError('output must not exist')
    start, size, original = hfs_partition(source)
    # Supported Apple boot block only. Preserve every executable byte and all
    # PC-relative references. The 0xda padding is not executable.
    if original[:8] != bytes.fromhex('4c4b600000864418'):
        raise ValueError('unsupported bootblock header')
    if original[0x190:] != b'\xda'*(1024-0x190):
        raise ValueError('expected unused 0xda area absent')
    if original[0x18e:0x190] != bytes.fromhex('4e75'):
        raise ValueError('unexpected original code boundary')
    if not 1 <= len(menu) <= 1024-0x190:
        raise ValueError('menu does not fit')
    patched = bytearray(original)
    struct.pack_into('>h', patched, 4, 0x190-4)  # BRA.W base is extension word
    patched[0x190:0x190+len(menu)] = menu
    # Exclusive creation; clean up only our own incomplete output on error.
    with target.open('xb') as out:
        try:
            with source.open('rb') as inp:
                shutil.copyfileobj(inp, out, 4*1024*1024)
            out.seek(start*512)
            out.write(patched)
        except BaseException:
            target.unlink()
            raise
    backup = target.with_suffix('.bootblocks.bin')
    with backup.open('xb') as f:
        f.write(original)
    print(f'HFS sector {start}, length {size}; original SHA256 {hashlib.sha256(original).hexdigest()}')
    print(f'Created {target}; original bootblocks {backup}')

if __name__ == '__main__':
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('source', type=Path)
    p.add_argument('target', type=Path)
    a = p.parse_args()
    install(a.source, a.target, (HERE/'build/menu.bin').read_bytes())
