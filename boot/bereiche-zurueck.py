#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Write the changed ranges of a partition back to the PowerBook over ssh.

  ranges-zurueck.py OLD NEW DEVICE [--host H] [--yes]

OLD    = partition freshly read from the machine (e.g. dd if=/dev/rdk0),
NEW    = the same partition after the change (same size),
DEVICE = raw device on the PowerBook (e.g. /dev/rdk0).
Compares in 64 KiB blocks and merges adjacent ones.  Before writing it checks
that the device still matches OLD (md5), writes sector-exact and
verifies against NEW afterwards.  Without --yes it only shows the ranges.
"""
import argparse
import hashlib
import os
import subprocess
import sys

BLK = 65536
SSH = ['ssh', '-o', 'StrictHostKeyChecking=no', '-o', 'UserKnownHostsFile=/dev/null',
       '-o', 'LogLevel=ERROR', '-o', 'ConnectTimeout=60', '-o', 'ControlMaster=no',
       '-o', 'ControlPath=none']


def md5_device(host, device, ofs, ln):
    bs = BLK if ofs % BLK == 0 and ln % BLK == 0 else 512   # raw device: large blocks are much faster
    r = subprocess.run(SSH + [f'root@{host}', f'dd if={device} bs={bs} skip={ofs // bs} count={ln // bs} 2>/dev/null | md5'],
                       capture_output=True, text=True, check=True, timeout=1800)
    return r.stdout.strip().split()[-1]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('old'); ap.add_argument('new'); ap.add_argument('device')
    ap.add_argument('--host', default=os.environ.get('PB_HOST'))
    ap.add_argument('--yes', action='store_true')
    a = ap.parse_args()
    old = open(a.old, 'rb').read()
    new = open(a.new, 'rb').read()
    if len(old) != len(new) or len(old) % 512:
        sys.exit('sizes differ')
    ranges = []
    for i in range(0, len(old), BLK):
        if old[i:i + BLK] != new[i:i + BLK]:
            e = min(i + BLK, len(old))
            if ranges and ranges[-1][1] == i:
                ranges[-1][1] = e
            else:
                ranges.append([i, e])
    total = sum(e - s for s, e in ranges)
    print(f'{len(ranges)} ranges, {total} bytes')
    for s, e in ranges:
        print(f'  {s:#012x}..{e:#012x} ({(e - s) // 1024} KiB)')
    if not a.yes:
        return
    # before: the device must still match what was read
    for s, e in ranges:
        actual = md5_device(a.host, a.device, s, e - s)
        if actual != hashlib.md5(old[s:e]).hexdigest():
            sys.exit(f'device changed since it was read at {s:#x}: aborting, nothing written')
    for s, e in ranges:
        bs = BLK if s % BLK == 0 and (e - s) % BLK == 0 else 512
        cmd = f'dd of={a.device} ibs=512 obs={bs} seek={s // bs} 2>/dev/null'  # obs collects full blocks from the pipe
        subprocess.run(SSH + [f'root@{a.host}', cmd], input=new[s:e], check=True, timeout=3600)
        actual = md5_device(a.host, a.device, s, e - s)
        expected = hashlib.md5(new[s:e]).hexdigest()
        print(f'  {s:#012x}: {"ok" if actual == expected else "WRONG"}')
        if actual != expected:
            sys.exit('checksum wrong after writing')
    subprocess.run(SSH + [f'root@{a.host}', 'sync'], check=True)
    print('done, all ranges verified')


if __name__ == '__main__':
    main()
