/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 PB1400 contributors
 *
 * Stage 1 of the PB1400 boot menu: 68k code in the free part of the HFS boot
 * blocks (bootblock + 0x190; the BRA at offset 4 is redirected here).  A6 points
 * to the boot blocks.  Reads the graphical menu ("PB1400 Menu", menu.c) into high
 * memory and calls it.  If that is not possible, or the Option key is held, a text
 * menu takes its place: "1" continues the normal Mac OS boot code, the other keys
 * read a boot file (stage 2 + kernel, see stage2.s) and enter its PowerPC code in
 * supervisor mode (68k emulator reset escape).  install.py patches the blocks at
 * the end with the volume-relative byte offsets and lengths of the files, which
 * must be contiguous.
 */
	.text
	.globl	_start
_start:
	movem.l	%d0-%d7/%a0-%a6,-(%sp)
	btst	#2,0x17b		/* Option: text menu */
	bne	textmenu
	lea	menu(%pc),%a4
	bsr	read
	bne	textmenu
	cmp.l	#0x50424d55,4(%a3)	/* 'PBMU' */
	bne	textmenu
	jsr	(%a3)			/* starts a system, or returns 1: Mac OS, 0: cannot work here */
	tst.w	%d0
	bne	macos
textmenu:
	pea	panel(%pc)
	.word	0xa8a3			/* EraseRect */
	lea	title(%pc),%a2
	bsr	text
	lea	choices(%pc),%a2
	bsr	text
	move.l	0x16a,%d6		/* Ticks */
	add.l	#600,%d6		/* 10 s, then NetBSD */
keys:
	move.b	0x176,%d0		/* KeyMap: bit 2 = '1', 3 = '2', 4 = '3', 5 = '4', 6 = '6' */
	btst	#2,%d0
	bne	macos
	lea	params(%pc),%a4
	btst	#4,0x178		/* Return */
	bne	dflt
	cmp.l	0x16a,%d6
	bls	dflt
	moveq	#3,%d1
1:	btst	%d1,%d0
	bne	load
	lea	12(%a4),%a4		/* params blocks in the order of the keys */
	addq.w	#1,%d1
	cmp.w	#7,%d1
	bne	1b
	bra	keys
dflt:	lea	params(%pc),%a4		/* block of the system started by default in the text menu */
	bra	load
macos:
	movem.l	(%sp)+,%d0-%d7/%a0-%a6
	jmp	138(%a6)		/* original boot block code */

text:	/* draw the record at a2: v position, Pascal string */
	move.w	#40,-(%sp)
	move.w	(%a2)+,-(%sp)
	.word	0xa893			/* MoveTo */
	move.l	%a2,-(%sp)
	.word	0xa884			/* DrawString */
	rts

read:	/* file of the block at a4 to a3; Z set if it worked */
	move.l	4(%a4),%d5		/* file length */
	beq	8f
	move.l	0x10c,%d0		/* BufPtr: top of free memory */
	sub.l	%d5,%d0
	sub.l	#0x10000,%d0
	clr.w	%d0
	cmp.l	#0x00800000,%d0		/* must stay above kernel + boot_infos */
	blo	8f
	move.l	%d0,%a3			/* a3 = buffer */
	/* With virtual memory on, logical != physical: lock the buffer physically
	 * contiguous (LockMemoryContiguous, _MemoryDispatch 4); without VM a no-op. */
	move.l	%a3,%a0
	move.l	%d5,%a1
	moveq	#4,%d0
	.word	0xa05c
	lea	-64(%sp),%sp
	move.l	%sp,%a0
	moveq	#15,%d0
1:	clr.l	(%a0)+
	dbra	%d0,1b
	move.l	%sp,%a0
	move.w	0x210,22(%a0)		/* ioVRefNum = BootDrive */
	move.w	0xb34,24(%a0)		/* ioRefNum = boot driver */
	move.l	%a3,32(%a0)		/* ioBuffer */
	move.l	%d5,36(%a0)		/* ioReqCount */
	move.w	#1,44(%a0)		/* fsFromStart */
	move.l	(%a4),46(%a0)		/* ioPosOffset */
	.word	0xa002			/* _Read (synchronous) */
	lea	64(%sp),%sp
	tst.w	%d0
	rts
8:	moveq	#-1,%d0
	rts

load:
	bsr	read
	bne	fail
	cmp.l	#0x50423134,0x800(%a3)	/* 'PB14' */
	bne	fail
	move.l	%a3,0x804(%a3)		/* stage 2 finds the physical address itself */
	move.l	%d5,0x808(%a3)
	move.l	0x108,0x80c(%a3)	/* MemTop = RAM size */
	move.l	0x8a4,%a0		/* MainDevice */
	move.l	(%a0),%a0
	move.w	40(%a0),%d0		/* gdRect.right - left */
	sub.w	36(%a0),%d0
	ext.l	%d0
	move.l	%d0,0x818(%a3)
	move.w	38(%a0),%d0		/* gdRect.bottom - top */
	sub.w	34(%a0),%d0
	ext.l	%d0
	move.l	%d0,0x81c(%a3)
	move.l	22(%a0),%a0		/* gdPMap */
	move.l	(%a0),%a0
	move.l	(%a0),0x810(%a3)	/* baseAddr */
	moveq	#0,%d0
	move.w	4(%a0),%d0
	and.w	#0x3fff,%d0
	move.l	%d0,0x814(%a3)		/* rowBytes */
	move.w	32(%a0),%d0
	move.l	%d0,0x820(%a3)		/* pixelSize */
	/* Enter PowerPC supervisor mode through the 68k emulator's reset escape:
	 * a 1 KiB aligned register frame on the stack (PC at +0xfc, GPR n at
	 * +0x100+8n+4), magic values in a0/a1/d0/d2, then RESET. */
	ori.w	#0x0700,%sr		/* interrupts off */
	move.l	%sp,%d0
	and.l	#0xfffffc00,%d0
	move.l	%d0,%sp
	move.w	#0xbf,%d0
1:	clr.l	-(%sp)
	dbra	%d0,1b
	lea	0x400(%a3),%a0		/* stage 2 supervisor entry (buffer + 0x400) */
	move.l	%a0,0xfc(%sp)
	move.l	%a3,0x100+3*8+4(%sp)	/* r3 = buffer */
	move.l	#0x47617279,%a0		/* 'Gary' */
	move.l	#0x05051956,%a1
	move.l	#0x0000c000,%d0
	moveq	#0,%d2
	reset
	move.l	%sp,-(%sp)
2:	.word	0xfe03
	beq	2b
	/* not expected to come back */
fail:
	lea	errmsg(%pc),%a2
	bsr	text
	moveq	#-1,%d6			/* no more timeout: wait for a key */
	bra	keys

	.balign	2
title:	.word	60
	.byte	title_end-.-1
	.ascii	"PowerBook 1400 PowerPC"
title_end:
	.balign	2
choices:	.word	90
	.byte	choices_end-.-1
	.ascii	"1 Mac OS  2 NetBSD (10 s)  3 BeOS  4 Rhapsody  6 Windows NT"
choices_end:
	.balign	2
errmsg:	.word	180
	.byte	errmsg_end-.-1
	.ascii	"Load error"
errmsg_end:
	.balign	2
panel:	.word	35,25,140,620
	.balign	4
menu:	.long	0,0			/* graphical menu */
	.ascii	"PBMG"
params:	.long	0,0			/* volume byte offset, length (installer) */
	.ascii	"PBBM"			/* marker for install.py */
	.long	0,0			/* emergency boot file: offset, length */
	.ascii	"PBBN"			/* marker for notfall.py */
	.long	0,0			/* key 4 */
	.ascii	"PBB4"
	.long	0,0			/* key 6 */
	.ascii	"PBB6"			/* all filled in by install.py */
