/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 PB1400 contributors
 *
 * Stage 1 of the PB1400 boot menu: 68k code in the free part of the HFS boot
 * blocks (bootblock + 0x190; the BRA at offset 4 is redirected here by
 * install.py).  A6 points to the boot blocks.  Shows a menu; "1" continues
 * the normal Mac OS boot code, "2"/Return/10 s timeout reads the boot file
 * ("3" reads the emergency boot file instead, second params block "PBBN")
 * (stage 2 + kernel, see stage2.s) from the startup volume into high memory
 * and enters its PowerPC code in supervisor mode (68k emulator reset escape).
 * The installer patches `params` with the file's volume-relative byte offset
 * and length (the file must be contiguous).
 */
	.text
	.globl	_start
_start:
	movem.l	%d0-%d7/%a0-%a6,-(%sp)
	pea	panel(%pc)
	.word	0xa8a3			/* EraseRect */
	move.l	#0x003c0028,-(%sp)	/* MoveTo(h 40, v 60): v on top */
	.word	0xa893
	pea	title(%pc)
	.word	0xa884			/* DrawString */
	move.l	#0x005a0028,-(%sp)	/* MoveTo(40, 90) */
	.word	0xa893
	pea	choices(%pc)
	.word	0xa884
	move.l	0x16a,%d6		/* Ticks */
	add.l	#600,%d6		/* 10 s, then NetBSD (default since 18.12.2026) */
keys:
	btst	#2,0x176		/* '1' */
	bne	macos
	btst	#4,0x178		/* Return */
	bne	netbsd
	btst	#3,0x176		/* '2' */
	bne	netbsd
	btst	#4,0x176		/* '3': emergency kernel */
	bne	rescue
	cmp.l	0x16a,%d6
	bhi	keys
	bra	netbsd
macos:
	movem.l	(%sp)+,%d0-%d7/%a0-%a6
	jmp	138(%a6)		/* original boot block code */

rescue:
	lea	params2(%pc),%a4
	bra	load
netbsd:
	lea	params(%pc),%a4
load:
	move.l	4(%a4),%d5		/* file length */
	beq	fail
	move.l	0x10c,%d0		/* BufPtr: top of free memory */
	sub.l	%d5,%d0
	sub.l	#0x10000,%d0
	and.l	#0xffff0000,%d0
	cmp.l	#0x00800000,%d0		/* must stay above kernel + boot_infos */
	blo	fail
	move.l	%d0,%a3			/* a3 = buffer */
	move.l	#0x00780028,-(%sp)	/* MoveTo(40, 120) */
	.word	0xa893
	pea	ldmsg(%pc)
	.word	0xa884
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
	bne	fail
	cmp.l	#0x50423134,0x800(%a3)	/* 'PB14' */
	bne	fail
	/* physical address of the buffer (GetPhysical, _MemoryDispatch 5); stage 2
	 * continues there with the MMU off.  On error assume 1:1 (no VM). */
	move.l	%a3,%d1
	clr.l	-(%sp)			/* phys.len */
	clr.l	-(%sp)			/* phys.adr */
	move.l	%d5,-(%sp)		/* log.len */
	move.l	%a3,-(%sp)		/* log.adr */
	move.l	%sp,%a0
	move.w	#1,%a1
	moveq	#5,%d0
	.word	0xa05c
	tst.w	%d0
	bne	2f
	cmp.l	12(%sp),%d5		/* one contiguous run? */
	bhi	2f
	move.l	8(%sp),%d1
2:	lea	16(%sp),%sp
	cmp.l	#0x00800000,%d1		/* must stay above kernel + boot_infos */
	blo	fail
	move.l	%d1,0x804(%a3)		/* physical base for stage 2 */
	move.l	#0x00960028,-(%sp)	/* MoveTo(40, 150) */
	.word	0xa893
	pea	stmsg(%pc)
	.word	0xa884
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
	move.l	#0x00b40028,-(%sp)	/* MoveTo(40, 180) */
	.word	0xa893
	pea	errmsg(%pc)
	.word	0xa884
	moveq	#-1,%d6			/* no more timeout: wait for a key */
	bra	keys

title:	.byte	title_end-title-1
	.ascii	"PB1400"
title_end:
choices: .byte	choices_end-choices-1
	.ascii	"1 Mac OS   2 NetBSD (after 10 s)   3 Rescue"
choices_end:
ldmsg:	.byte	ldmsg_end-ldmsg-1
	.ascii	"Loading NetBSD ..."
ldmsg_end:
stmsg:	.byte	stmsg_end-stmsg-1
	.ascii	"Starting kernel ..."
stmsg_end:
errmsg:	.byte	errmsg_end-errmsg-1
	.ascii	"Load error"
errmsg_end:
panel:	.word	35,25,140,620
	.balign	4
params:	.long	0,0			/* volume byte offset, length (installer) */
	.ascii	"PBBM"			/* marker for install.py */
params2: .long	0,0			/* emergency boot file: offset, length */
	.ascii	"PBBN"			/* marker for notfall.py */
