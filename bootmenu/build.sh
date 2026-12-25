#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause
# build.sh: pictures and fonts, stage 2 (PowerPC, container image $PPC_IMAGE), stage 1 and menu (68k, Retro68 container) -> build/stage1.bin, build/stage2.bin, build/menu.bin
set -e; cd "$(dirname "$0")"; mkdir -p build; python3 gfx.py; python3 font.py
podman run --rm --security-opt label=disable --network none -v "$PWD:$PWD" -w "$PWD" ${PPC_IMAGE:?name of a container image with powerpc-linux-gnu binutils} sh -ec 'powerpc-linux-gnu-as -mbig -mppc -o build/s2.o stage2.s; powerpc-linux-gnu-objcopy -O binary -j .text build/s2.o build/stage2.bin'
[ $(stat -c %s build/stage2.bin) = 4096 ]
podman run --rm --security-opt label=disable -v $PWD:/src -w /src ghcr.io/autc04/retro68 sh -ec 'P=/Retro68-build/toolchain/bin/m68k-apple-macos
 $P-as -m68020 -o build/s1.o stage1.s; $P-objcopy -O binary -j .text build/s1.o build/stage1.bin; $P-objdump -m m68k:68020 -d build/s1.o > build/stage1.dis
 $P-as -m68020 -o build/head.o head.s; $P-gcc -Os -m68020 -mpcrel -ffreestanding -fno-delete-null-pointer-checks -fno-tree-loop-distribute-patterns -w -c menu.c -o build/menu.o
 L=$P-ld.real; [ -x $L ] || L=$P-ld; $L -T menu.ld -o build/menu.elf build/head.o build/menu.o; $P-objcopy -O binary -j .text build/menu.elf build/menu.bin; $P-objdump -dr build/menu.elf > build/menu.dis; $P-nm -u build/menu.elf'
ls -l build/*.bin; [ $(stat -c %s build/stage1.bin) -le 624 ] || { echo "stage 1 too long"; exit 1; }
