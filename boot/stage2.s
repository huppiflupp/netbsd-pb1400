/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 PB1400 contributors
 *
 * Stage 2 of the PB1400 boot menu: PowerPC code at the start of the boot file
 * ("PB1400 Start" on the HFS volume). Layout of the file:
 *   0x0400  supervisor entry `hook` (position independent, no TOC, no imports)
 *   0x0800  parameter block, filled by stage 1 (68k boot blocks) and installer
 *   0x1000  ELF kernel (BootX handoff: r3='BooX', r4=boot_infos, MMU off)
 *
 * Stage 1 reads the whole file into RAM below BufPtr (mapped 1:1) and enters
 * `hook` in PowerPC supervisor mode through the 68k emulator's reset escape.
 * `hook` switches the MMU off, copies the ELF segments to their physical
 * addresses, builds BootX-compatible boot_infos behind the kernel and jumps
 * to the kernel with r3='BooX', r4=boot_infos, MSR=ME.
 */

	.set	P_MAGIC,   0x800	/* 'PB14' */
	.set	P_BUF,     0x804	/* address of this file in memory */
	.set	P_LEN,     0x808	/* file length */
	.set	P_RAM,     0x80c	/* RAM size (MemTop) */
	.set	P_FB,      0x810	/* frame buffer base */
	.set	P_ROW,     0x814	/* row bytes */
	.set	P_W,       0x818	/* width */
	.set	P_H,       0x81c	/* height */
	.set	P_DEPTH,   0x820	/* bits per pixel */
	.set	P_STAGE,   0x824	/* progress marker for debugging */
	.set	P_CMDLINE, 0x840	/* kernel command line, NUL terminated (max 191) */
	.set	P_NMAP,    0x900	/* physical RAM runs found by hook */
	.set	P_MAP,     0x904	/* (phys, size) x 26 */
	.set	ELF,       0x1000

	.set	BI_SIZE,   0x128	/* struct size, params follow */

	.text
	.globl	_start
_start:
	/* 0x000: no user mode entry any more, see hook at 0x400 */
	trap
hook_main:
	/* r3 = logical buffer address; MMU on with Mac OS' mappings.  Logical and
	 * physical addresses differ on the real machine, so translate ourselves
	 * (BATs + hashed page table), show everything as bit rows on the screen,
	 * build the physical memory map, then continue at the physical address
	 * of this page with the MMU off. */
	mr	%r31, %r3
	mfmsr	%r17
	rlwinm	%r17, %r17, 0, 17, 15		/* EE off */
	mtmsr	%r17
	isync
	lwz	%r30, P_FB(%r31)
	lwz	%r29, P_ROW(%r31)
	li	%r26, 0
	lis	%r3, 0xa5a5			/* row 0: marker, hook runs */
	ori	%r3, %r3, 0xa5a5
	bl	bitrow
	mr	%r3, %r17			/* 1: MSR */
	bl	bitrow
	mfspr	%r3, 25				/* 2: SDR1 */
	bl	bitrow
	mfspr	%r3, 536			/* 3-10: DBAT0U/L .. DBAT3U/L */
	bl	bitrow
	mfspr	%r3, 537
	bl	bitrow
	mfspr	%r3, 538
	bl	bitrow
	mfspr	%r3, 539
	bl	bitrow
	mfspr	%r3, 540
	bl	bitrow
	mfspr	%r3, 541
	bl	bitrow
	mfspr	%r3, 542
	bl	bitrow
	mfspr	%r3, 543
	bl	bitrow
	mr	%r3, %r31			/* 11: buffer logical */
	bl	bitrow
	mr	%r3, %r31
	bl	xlat
	mr	%r25, %r3			/* 12: buffer physical */
	bl	bitrow
	mr	%r3, %r30			/* 13: screen logical */
	bl	bitrow
	mr	%r3, %r30
	bl	xlat
	mr	%r24, %r3			/* 14: screen physical */
	bl	bitrow
	lwz	%r3, P_RAM(%r31)		/* 15: RAM size */
	bl	bitrow
	cmpwi	%r24, -1
	bne	1f
	mr	%r24, %r30			/* unknown: assume 1:1 */
1:
	/* RAM scan in 4 KiB pages: runs (logical, physical, length), rows 16.. */
	li	%r23, 0
	li	%r20, 0
	li	%r19, 0
	lwz	%r18, P_RAM(%r31)
scan:
	cmplw	%r23, %r18
	bge	scan_end
	mr	%r3, %r23
	bl	xlat
	cmpwi	%r20, 0
	beq	scan_new
	cmpwi	%r21, -1
	bne	1f
	cmpwi	%r3, -1
	beq	scan_ext
	b	2f
1:	add	%r4, %r21, %r20
	cmpw	%r3, %r4
	beq	scan_ext
2:	mr	%r16, %r3
	bl	run_close
	mr	%r3, %r16
scan_new:
	mr	%r22, %r23
	mr	%r21, %r3
	li	%r20, 0
scan_ext:
	addi	%r20, %r20, 0x1000
	addi	%r23, %r23, 0x1000
	b	scan
scan_end:
	cmpwi	%r20, 0
	beq	1f
	bl	run_close
1:	/* banks (d, lo, hi) -> memory map (lo + d, hi - lo), rows 16.. */
	addi	%r27, %r31, P_MAP
	mr	%r16, %r27
	mr.	%r14, %r19
	beq	2f
1:	lwz	%r4, 0(%r27)
	lwz	%r5, 4(%r27)
	lwz	%r6, 8(%r27)
	add	%r3, %r5, %r4
	subf	%r6, %r5, %r6
	stw	%r3, 0(%r16)
	stw	%r6, 4(%r16)
	bl	bitrow
	lwz	%r3, 4(%r16)
	bl	bitrow
	addi	%r27, %r27, 12
	addi	%r16, %r16, 8
	addic.	%r14, %r14, -1
	bne	1b
2:	stw	%r19, P_NMAP(%r31)

	/* the whole buffer must be physically contiguous and above 8 MiB */
	lis	%r3, 0xdead
	ori	%r3, %r3, 1
	cmpwi	%r25, -1
	beq	halt
	lis	%r4, 0x80
	ori	%r3, %r3, 2
	cmplw	%r25, %r4
	blt	halt
	lwz	%r18, P_LEN(%r31)
	li	%r23, 0x1000
1:	cmplw	%r23, %r18
	bge	2f
	add	%r3, %r31, %r23
	bl	xlat
	add	%r4, %r25, %r23
	cmpw	%r3, %r4
	bne	3f
	addi	%r23, %r23, 0x1000
	b	1b
3:	lis	%r3, 0xdead
	ori	%r3, %r3, 3
	b	halt
2:	lis	%r3, 0x600d			/* all fine */
	bl	bitrow
	bl	pause
	stw	%r25, P_BUF(%r31)
	stw	%r24, P_FB(%r31)
	addi	%r9, %r31, P_MAGIC
	dcbst	0, %r9
	addi	%r9, %r31, P_NMAP
	li	%r4, 8
	mtctr	%r4
4:	dcbst	0, %r9
	addi	%r9, %r9, 32
	bdnz	4b
	sync
	addi	%r9, %r25, 3f - _start
	mtsrr0	%r9
	rlwinm	%r9, %r17, 0, 28, 25		/* IR, DR off */
	mtsrr1	%r9
	mr	%r31, %r25
	sync
	isync
	rfi
halt:	bl	bitrow
	bl	pause
5:	b	5b

/* ------------------------------------------------------------------------ */
/* Supervisor entry (from stage 1 via the emulator reset escape).  Turn the
 * MMU and external interrupts off first; the buffer is mapped 1:1. */
	.org	0x400
hook:
	b	hook_main

3:
	li	%r3, 2
	stw	%r3, P_STAGE(%r31)
	li	%r3, 0
	bl	progress				/* bar 1: stage 2 running, MMU off */

	addi	%r28, %r31, ELF			/* r28 = ELF image */
	lwz	%r27, 0x18(%r28)		/* e_entry */
	lwz	%r26, 0x1c(%r28)		/* e_phoff */
	lhz	%r25, 0x2a(%r28)		/* e_phentsize */
	lhz	%r24, 0x2c(%r28)		/* e_phnum */
	add	%r23, %r28, %r26		/* r23 = program header */
	li	%r22, 0				/* r22 = highest end */
	mr	%r21, %r27			/* r21 = physical entry */

phdr:
	cmpwi	%r24, 0
	beq	phdr_done
	lwz	%r3, 0(%r23)			/* p_type */
	cmpwi	%r3, 1				/* PT_LOAD */
	bne	phdr_next
	lwz	%r4, 4(%r23)			/* p_offset */
	lwz	%r5, 8(%r23)			/* p_vaddr */
	lwz	%r6, 12(%r23)			/* p_paddr */
	lwz	%r7, 16(%r23)			/* p_filesz */
	lwz	%r8, 20(%r23)			/* p_memsz */
	cmpwi	%r6, 0
	bne	4f
	mr	%r6, %r5
4:	/* entry inside this segment? translate vaddr -> paddr */
	subf	%r9, %r5, %r27
	cmplw	%r9, %r8
	bge	5f
	add	%r21, %r6, %r9
5:	add	%r4, %r28, %r4			/* source */
	/* copy p_filesz bytes */
	cmpwi	%r7, 0
	beq	7f
	mtctr	%r7
	addi	%r4, %r4, -1
	addi	%r9, %r6, -1
6:	lbzu	%r10, 1(%r4)
	stbu	%r10, 1(%r9)
	bdnz	6b
7:	/* zero the rest (bss) */
	subf.	%r10, %r7, %r8
	ble	9f
	mtctr	%r10
	add	%r9, %r6, %r7
	addi	%r9, %r9, -1
	li	%r11, 0
8:	stbu	%r11, 1(%r9)
	bdnz	8b
9:	/* write back data cache, invalidate instruction cache */
	add	%r10, %r6, %r8			/* segment end */
	cmplw	%r10, %r22
	ble	10f
	mr	%r22, %r10
10:	rlwinm	%r9, %r6, 0, 0, 26		/* align down to 32 */
11:	dcbst	0, %r9
	sync
	icbi	0, %r9
	addi	%r9, %r9, 32
	cmplw	%r9, %r10
	blt	11b
	sync
	isync
phdr_next:
	add	%r23, %r23, %r25
	addi	%r24, %r24, -1
	b	phdr

phdr_done:
	li	%r3, 3
	stw	%r3, P_STAGE(%r31)
	li	%r3, 1
	bl	progress				/* bar 2: kernel loaded */

	/* boot_infos behind the kernel, 64 KiB aligned, 8 KiB cleared */
	addi	%r20, %r22, 0x7fff
	addi	%r20, %r20, 0x7fff
	addi	%r20, %r20, 1
	rlwinm	%r20, %r20, 0, 0, 15		/* r20 = boot_infos */
	li	%r3, 0x800
	mtctr	%r3
	addi	%r9, %r20, -4
	li	%r11, 0
12:	stwu	%r11, 4(%r9)
	bdnz	12b

	li	%r3, 5
	stw	%r3, 0x000(%r20)		/* version */
	li	%r3, 1
	stw	%r3, 0x004(%r20)		/* compatible version */
	lwz	%r4, P_FB(%r31)
	stw	%r4, 0x008(%r20)		/* logical display base */
	stw	%r4, 0x030(%r20)		/* display base */
	li	%r3, 310
	stw	%r3, 0x00c(%r20)		/* machine id: PowerBook 1400 */
	li	%r3, 0x42
	stw	%r3, 0x010(%r20)		/* NUBUS | NUBUS_POWERBOOK */
	lwz	%r3, P_W(%r31)
	stw	%r3, 0x024(%r20)		/* rect: right */
	lwz	%r3, P_H(%r31)
	stw	%r3, 0x028(%r20)		/* rect: bottom */
	lwz	%r3, P_DEPTH(%r31)
	stw	%r3, 0x02c(%r20)
	lwz	%r3, P_ROW(%r31)
	stw	%r3, 0x034(%r20)
	lwz	%r3, P_NMAP(%r31)		/* memory map from the scan */
	cmpwi	%r3, 0
	bne	16f
	lwz	%r3, P_RAM(%r31)
	stw	%r3, 0x050(%r20)		/* fallback: 0 .. RAM size */
	li	%r3, 1
	stw	%r3, 0x11c(%r20)
	b	17f
16:	stw	%r3, 0x11c(%r20)
	mtctr	%r3
	addi	%r4, %r31, P_MAP - 4
	addi	%r9, %r20, 0x04c - 4
18:	lwzu	%r10, 4(%r4)
	stwu	%r10, 4(%r9)
	lwzu	%r10, 4(%r4)
	stwu	%r10, 4(%r9)
	bdnz	18b
17:
	lis	%r3, 0x10
	stw	%r3, 0x120(%r20)		/* frame buffer size */
	li	%r3, BI_SIZE
	stw	%r3, 0x048(%r20)		/* params offset */
	li	%r3, BI_SIZE + 256
	stw	%r3, 0x124(%r20)		/* total size */
	/* command line */
	addi	%r4, %r31, P_CMDLINE - 1
	addi	%r9, %r20, BI_SIZE - 1
	li	%r3, 191
	mtctr	%r3
13:	lbzu	%r10, 1(%r4)
	stbu	%r10, 1(%r9)
	cmpwi	%r10, 0
	beq	14f
	bdnz	13b
14:	/* flush boot_infos */
	mr	%r9, %r20
	li	%r3, 0x100
	mtctr	%r3
15:	dcbst	0, %r9
	addi	%r9, %r9, 32
	bdnz	15b
	sync

	li	%r3, 4
	stw	%r3, P_STAGE(%r31)

	li	%r3, 2
	bl	progress				/* bar 3: jump into the kernel */
	/* BootX handoff */
	addi	%r1, %r20, -16
	lis	%r3, 0x426f			/* 'Bo' */
	ori	%r3, %r3, 0x6f58		/* 'oX' */
	mr	%r4, %r20
	li	%r5, 0
	mtsrr0	%r21
	li	%r9, 0x1000			/* MSR: ME only, MMU off, IP 0 */
	mtsrr1	%r9
	sync
	isync
	rfi

	.org	P_MAGIC
	.long	0x50423134
	.org	0xa00				/* helpers behind the parameter block */
/* run_close: current run r22 (logical), r21 (physical or -1), r20 (length).
 * Mapped runs are grouped by offset d = physical - logical into up to 8 banks
 * (d, lowest logical, highest logical end) at P_MAP; gaps inside a bank
 * (pages Mac OS has not touched yet) count as mapped linearly.  Leaf. */
run_close:
	cmpwi	%r21, -1
	beqlr
	subf	%r5, %r22, %r21			/* d */
	add	%r6, %r22, %r20			/* end */
	addi	%r7, %r31, P_MAP
	mr.	%r8, %r19
	beq	2f
1:	lwz	%r9, 0(%r7)
	cmpw	%r9, %r5
	bne	3f
	lwz	%r9, 4(%r7)
	cmplw	%r22, %r9
	bge	4f
	stw	%r22, 4(%r7)
4:	lwz	%r9, 8(%r7)
	cmplw	%r6, %r9
	blelr
	stw	%r6, 8(%r7)
	blr
3:	addi	%r7, %r7, 12
	addic.	%r8, %r8, -1
	bne	1b
2:	cmpwi	%r19, 8
	bgelr
	stw	%r5, 0(%r7)
	stw	%r22, 4(%r7)
	stw	%r6, 8(%r7)
	addi	%r19, %r19, 1
	blr

/* bitrow: r3 as 32 bit cells in row r26 (x from byte 280, 4 lines, 7 apart);
 * 1 = 6 black pixels, 0 = 1 black pixel, gap after each 8 bits.  MMU on,
 * logical screen r30, row bytes r29.  Uses r3-r10, ctr; r26++. */
bitrow:
	mulli	%r4, %r26, 7
	addi	%r4, %r4, 2
	mullw	%r4, %r4, %r29
	add	%r4, %r4, %r30
	addi	%r4, %r4, 280
	li	%r5, 4
1:	mr	%r6, %r4
	mr	%r7, %r3
	li	%r8, 0
2:	li	%r9, -1
	stb	%r9, 0(%r6)
	li	%r10, 0
	cmpwi	%r7, 0
	bge	3f
	li	%r10, -1
3:	stb	%r10, 1(%r6)
	stb	%r10, 2(%r6)
	stb	%r10, 3(%r6)
	stb	%r10, 4(%r6)
	stb	%r10, 5(%r6)
	li	%r10, 0
	stb	%r10, 6(%r6)
	stb	%r10, 7(%r6)
	addi	%r6, %r6, 8
	andi.	%r9, %r8, 7
	cmpwi	%r9, 7
	bne	4f
	stb	%r10, 0(%r6)
	stb	%r10, 1(%r6)
	stb	%r10, 2(%r6)
	stb	%r10, 3(%r6)
	addi	%r6, %r6, 4
4:	slwi	%r7, %r7, 1
	addi	%r8, %r8, 1
	cmpwi	%r8, 32
	blt	2b
	mr	%r6, %r4
	li	%r9, 10
	mtctr	%r9
5:	dcbf	0, %r6
	addi	%r6, %r6, 32
	bdnz	5b
	add	%r4, %r4, %r29
	addi	%r5, %r5, -1
	cmpwi	%r5, 0
	bne	1b
	sync
	addi	%r26, %r26, 1
	blr

/* xlat: logical r3 -> physical r3 (-1 if unmapped), using the data BATs and
 * the hashed page table (read with data translation off).  Uses r3-r12, ctr. */
	.macro	batchk u, l
	mfspr	%r4, \u
	mfspr	%r5, \l
	andi.	%r6, %r4, 2			/* Vs */
	beq	9f
	rlwinm	%r6, %r4, 30, 21, 31		/* BL */
	slwi	%r6, %r6, 17
	ori	%r6, %r6, 0xffff
	oris	%r6, %r6, 1			/* mask = BL<<17 | 0x1ffff */
	andc	%r7, %r3, %r6
	andc	%r8, %r4, %r6
	rlwinm	%r8, %r8, 0, 0, 14
	cmpw	%r7, %r8
	bne	9f
	andc	%r8, %r5, %r6
	rlwinm	%r8, %r8, 0, 0, 14
	and	%r7, %r3, %r6
	or	%r3, %r8, %r7
	blr
9:
	.endm
xlat:
	batchk	536, 537
	batchk	538, 539
	batchk	540, 541
	batchk	542, 543
	mfsrin	%r4, %r3
	andis.	%r5, %r4, 0x8000		/* T: direct store */
	bne	8f
	rlwinm	%r4, %r4, 0, 8, 31		/* VSID */
	rlwinm	%r5, %r3, 20, 16, 31		/* page index */
	rlwinm	%r6, %r4, 0, 13, 31
	xor	%r6, %r6, %r5			/* primary hash */
	rlwinm	%r7, %r5, 22, 26, 31		/* API */
	slwi	%r8, %r4, 7
	or	%r8, %r8, %r7
	oris	%r8, %r8, 0x8000		/* V | VSID | H=0 | API */
	mfspr	%r9, 25				/* SDR1 */
	li	%r12, 2
1:	rlwinm	%r10, %r6, 22, 23, 31		/* hash[0:8] */
	andi.	%r11, %r9, 0x1ff
	and	%r10, %r10, %r11
	slwi	%r10, %r10, 16
	rlwinm	%r11, %r9, 0, 0, 15
	or	%r10, %r10, %r11
	rlwimi	%r10, %r6, 6, 16, 25		/* PTEG address */
	mfmsr	%r11
	rlwinm	%r4, %r11, 0, 28, 26		/* DR off */
	mtmsr	%r4
	isync
	li	%r4, 8
	mtctr	%r4
2:	lwz	%r4, 0(%r10)
	cmpw	%r4, %r8
	beq	3f
	addi	%r10, %r10, 8
	bdnz	2b
	mtmsr	%r11
	isync
	not	%r6, %r6			/* secondary hash */
	rlwinm	%r6, %r6, 0, 13, 31
	ori	%r8, %r8, 0x40
	addi	%r12, %r12, -1
	cmpwi	%r12, 0
	bne	1b
8:	li	%r3, -1
	blr
3:	lwz	%r4, 4(%r10)
	mtmsr	%r11
	isync
	rlwinm	%r4, %r4, 0, 0, 19
	rlwinm	%r3, %r3, 0, 20, 31
	or	%r3, %r3, %r4
	blr

/* progress bar n (r3) at the top left: 4 lines from line 2+6n, 256 bytes wide,
 * alternating 0/~0 per word (visible at any depth), pushed past the cache
 * (dcbf).  Uses r3-r10, ctr. */
progress:
	lwz	%r4, P_FB(%r31)
	lwz	%r5, P_ROW(%r31)
	mulli	%r6, %r3, 6
	addi	%r6, %r6, 2
	mullw	%r6, %r6, %r5
	add	%r4, %r4, %r6
	li	%r7, 4
	li	%r9, -1
	li	%r10, 0
1:	li	%r8, 32
	mtctr	%r8
	mr	%r6, %r4
2:	stw	%r9, 0(%r6)
	stw	%r10, 4(%r6)
	dcbf	0, %r6
	addi	%r6, %r6, 8
	bdnz	2b
	add	%r4, %r4, %r5
	addi	%r7, %r7, -1
	cmpwi	%r7, 0
	bne	1b
	sync
	blr

/* pause: about 10 s (time base = bus clock / 4 = 8.33 MHz), so the rows can
 * be photographed.  Uses r3-r5. */
pause:
	mftb	%r3
	lis	%r5, 0x04f8			/* 83 M ticks */
1:	mftb	%r4
	subf	%r4, %r3, %r4
	cmplw	%r4, %r5
	blt	1b
	blr

	.org	ELF
