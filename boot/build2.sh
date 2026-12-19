#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause
# Builds stage1 (68k, Retro68 container) and stage2 (PowerPC, NetBSD cross toolchain).
set -euo pipefail
cd "$(dirname "$0")"
mkdir -p build
ppc=${PB_TOOLDIR:-../tools/netbsd-macppc}/bin/powerpc--netbsd-
"${ppc}as" -mppc -o build/stage2.o stage2.s
"${ppc}objcopy" -O binary -j .text build/stage2.o build/stage2.bin
podman run --rm -v "$PWD":/w:Z -w /w ghcr.io/autc04/retro68:latest sh -c '
  T=/Retro68-build/toolchain/bin/m68k-apple-macos-
  ${T}as -m68020 -o build/stage1.o stage1.s &&
  ${T}objcopy -O binary -j .text build/stage1.o build/stage1.bin &&
  ${T}objdump -m m68k:68020 -d build/stage1.o > build/stage1.disasm'
python3 -c "
from pathlib import Path
s1=Path('build/stage1.bin').read_bytes(); s2=Path('build/stage2.bin').read_bytes()
print(f'stage1 {len(s1)} bytes (max {1024-0x190}), stage2 {len(s2)} bytes')
assert len(s1)<=1024-0x190 and len(s2)==0x1000"
