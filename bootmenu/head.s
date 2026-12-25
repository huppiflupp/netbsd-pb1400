/* SPDX-License-Identifier: BSD-2-Clause
 * Head of "PB1400 Menu": called by stage 1 at offset 0 (68k, supervisor mode, before Mac OS starts). */
	.text
	.globl	_start, go_ppc
_start:
	bra.w	1f
	.ascii	"PBMU"
	.long	gfx-_start, font1-_start, font2-_start, stage2-_start
	.word	0, 10			/* 24: entry started by default, seconds */
	.word	0, 0			/* 28: number of entries */
	.space	8*12			/* 32: volume byte offset, length, picture, key code, digit, 0 (install.py) */
1:	movem.l	%d1-%d7/%a0-%a6,-(%sp)
	pea	_start(%pc)
	bsr.w	menu
	addq.l	#4,%sp
	movem.l	(%sp)+,%d1-%d7/%a0-%a6
	rts

/* go_ppc(buffer): PowerPC supervisor mode through the 68k emulator's reset escape: a 1 KiB aligned register frame on the stack
 * (PC at +0xfc, GPR n at +0x100+8n+4), magic values in a0/a1/d0/d2, then RESET. */
go_ppc:
	move.l	4(%sp),%a3
	ori.w	#0x0700,%sr
	move.l	%sp,%d0
	and.l	#0xfffffc00,%d0
	move.l	%d0,%sp
	move.w	#0xbf,%d0
1:	clr.l	-(%sp)
	dbra	%d0,1b
	lea	0x400(%a3),%a0
	move.l	%a0,0xfc(%sp)
	move.l	%a3,0x100+3*8+4(%sp)
	move.l	#0x47617279,%a0		/* 'Gary' */
	move.l	#0x05051956,%a1
	move.l	#0x0000c000,%d0
	moveq	#0,%d2
	reset
	move.l	%sp,-(%sp)
2:	.word	0xfe03
	beq	2b
	bra	2b

	.section .blob,"a"
	.balign	4
gfx:	.incbin	"build/gfx.bin"
	.balign	4
font1:	.incbin	"build/font1.bin"
	.balign	4
font2:	.incbin	"build/font2.bin"
	.balign	4
stage2:	.incbin	"build/stage2.bin"
