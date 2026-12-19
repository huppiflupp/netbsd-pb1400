/*	$NetBSD$	*/
/*	$OpenBSD: locore.S,v 1.4 1997/01/26 09:06:38 rahnds Exp $	*/

/*
 * Copyright (C) 1995, 1996 Wolfgang Solfrank.
 * Copyright (C) 1995, 1996 TooLs GmbH.
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 * 3. All advertising materials mentioning features or use of this software
 *    must display the following acknowledgement:
 *	This product includes software developed by TooLs GmbH.
 * 4. The name of TooLs GmbH may not be used to endorse or promote products
 *    derived from this software without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY TOOLS GMBH ``AS IS'' AND ANY EXPRESS OR
 * IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES
 * OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED.
 * IN NO EVENT SHALL TOOLS GMBH BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
 * SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
 * PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS;
 * OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY,
 * WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR
 * OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF
 * ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

/*
 * PowerBook 1400 (evbppc/pb1400): Entry from the Mac OS loader BootX.
 *
 * BootX jumps here with the MMU disabled:
 *	r3 = 'BooX' (0x426f6f58)
 *	r4 = physical address of boot_infos (see pb1400var.h)
 *	r5 = 0
 * The kernel is linked with physical == virtual address (TEXTADDR), vectors are at 0.
 */

#include "opt_ddb.h"
#include "opt_kgdb.h"
#include "opt_ppcparam.h"
#include "assym.h"

#include <sys/syscall.h>

#include <machine/param.h>
#include <machine/psl.h>
#include <machine/trap.h>
#include <machine/asm.h>

#include <powerpc/spr.h>
#include <powerpc/oea/spr.h>
#include <powerpc/oea/hid.h>
#include <powerpc/oea/bat.h>

#include "ksyms.h"

#define	bdneq	bdnzf 2,

GLOBAL(startsym)
	.long	0			/* start symbol table */
GLOBAL(endsym)
	.long	0			/* end symbol table */
GLOBAL(pb1400_bootinfo)
	.long	0			/* physical address boot_infos */
GLOBAL(pb1400_bootmagic)
	.long	0			/* r3 at entry */

	.text
	.globl	_C_LABEL(kernel_text)
_C_LABEL(kernel_text):

	.text
	.globl	__start
__start:
	/* Save passed values before anything else happens */
	lis	%r8, _C_LABEL(pb1400_bootinfo)@ha
	stw	%r4, _C_LABEL(pb1400_bootinfo)@l(%r8)
	lis	%r8, _C_LABEL(pb1400_bootmagic)@ha
	stw	%r3, _C_LABEL(pb1400_bootmagic)@l(%r8)
	/*
	 * Real hardware: the D-cache is still on and will soon be disabled and discarded without writeback
	 * Therefore write the two values immediately to memory
	 * (in the emulator there is no cache, so this was never noticed there).
	 */
	addi	%r8, %r8, _C_LABEL(pb1400_bootmagic)@l
	dcbf	0, %r8
	lis	%r8, _C_LABEL(pb1400_bootinfo)@ha
	addi	%r8, %r8, _C_LABEL(pb1400_bootinfo)@l
	dcbf	0, %r8
	sync

	/*
	 * Interrupts off, MMU off (if the loader left them on) and
	 * exception vectors to 0: Under Mac OS MSR[IP] is set (vectors at
	 * 0xfff00000 in ROM), BootX leaves it alone. Otherwise the first
	 * exception (Decrementer) will land in ROM instead of our vectors.
	 */
	mfmsr	%r12
	li	%r11, PSL_DR|PSL_IR|PSL_IP
	ori	%r11, %r11, PSL_EE
	andc	%r12, %r12, %r11
	bl	1f
1:	mflr	%r11
	addi	%r11, %r11, 2f - 1b
	mtsrr0	%r11
	mtsrr1	%r12
	isync
	rfi
2:
	/* 603e: Enable caches only after cleaning up the BATs */
	mfspr	%r11, SPR_HID0
	li	%r10, 0
	ori	%r10, %r10, (HID0_ICE|HID0_DCE)@l
	andc	%r11, %r11, %r10
	sync
	isync
	mtspr	SPR_HID0, %r11
	isync
	/*
	 * Invalidate I-cache (set and clear ICFI): BootX copied the
	 * kernel into memory where Mac-OS code previously ran. Without this
	 * old instructions may be executed (in the emulator: old DRC translations,
	 * sporadic "kernel PGM trap" on harmless instructions).
	 */
	/*
	 * Also discard D-cache (DCFI): otherwise it still holds
	 * valid, partly dirty lines from the Mac-OS era after being disabled. When the caches
	 * are re-enabled after initppc(), they reappear and
	 * overwrite what the kernel has since written without cache.
	 * All necessary data (kernel, boot_infos) has already been written back by the loader.
	 */
	ori	%r10, %r11, HID0_ICFI|HID0_DCFI
	mtspr	SPR_HID0, %r10
	isync
	mtspr	SPR_HID0, %r11
	isync

	/* Clear all BATs and segment registers */
	li	%r11, 0
	mtibatu 0, %r11
	mtibatl 0, %r11
	mtdbatu 0, %r11
	mtdbatl 0, %r11
	mtibatu 1, %r11
	mtibatl 1, %r11
	mtdbatu 1, %r11
	mtdbatl 1, %r11
	mtibatu 2, %r11
	mtibatl 2, %r11
	mtdbatu 2, %r11
	mtdbatl 2, %r11
	mtibatu 3, %r11
	mtibatl 3, %r11
	mtdbatu 3, %r11
	mtdbatl 3, %r11
	isync

	/* Clear TLB (603e: 64 entries per page, tlbie over 32 congruence classes) */
	li	%r11, 32
	mtctr	%r11
	li	%r11, 0
3:	tlbie	%r11
	addi	%r11, %r11, 0x1000
	bdnz	3b
	sync

	/*
	 * Early mapping, until oea_batinit() replaces it:
	 *  BAT0: RAM 0..256 MB, identical, cacheable
	 *  DBAT1: I/O 0x50000000..0x5fffffff (Whitney, VIA, SCC ...), non-cacheable, guarded
	 *  DBAT2: VRAM 0x60000000..0x6fffffff, non-cacheable
	 */
	li	%r11, BAT_BL_256M|BAT_Vs
	li	%r12, BAT_PP_RW
	mtibatu	0, %r11
	mtibatl	0, %r12
	mtdbatu	0, %r11
	mtdbatl	0, %r12

	lis	%r11, 0x5000
	ori	%r11, %r11, BAT_BL_256M|BAT_Vs
	lis	%r12, 0x5000
	ori	%r12, %r12, BAT_I|BAT_G|BAT_PP_RW
	mtdbatu	1, %r11
	mtdbatl	1, %r12

	lis	%r11, 0x6000
	ori	%r11, %r11, BAT_BL_256M|BAT_Vs
	lis	%r12, 0x6000
	ori	%r12, %r12, BAT_I|BAT_G|BAT_PP_RW
	mtdbatu	2, %r11
	mtdbatl	2, %r12
	isync

	/* MMU on */
	bl	4f
4:	mflr	%r11
	addi	%r11, %r11, 5f - 4b
	mfmsr	%r12
	ori	%r12, %r12, PSL_DR|PSL_IR
	mtsrr0	%r11
	mtsrr1	%r12
	isync
	rfi
5:
	/* End of kernel */
	lis	%r4, _C_LABEL(end)@ha
	addi	%r4, %r4, _C_LABEL(end)@l

#if NKSYMS || defined(DDB) || defined(MODULAR)
	lis	%r7, _C_LABEL(startsym)@ha
	addi	%r7, %r7, _C_LABEL(startsym)@l
	stw	%r4, 0(%r7)
	lis	%r7, _C_LABEL(endsym)@ha
	addi	%r7, %r7,_C_LABEL(endsym)@l
	stw	%r4, 0(%r7)
#endif

	lis	%r1, 0
	INIT_CPUINFO(%r4, %r1, %r9, %r0)

	lis	%r3, __start@ha
	addi	%r3, %r3, __start@l

	xor	%r5, %r5, %r5
	xor	%r6, %r6, %r6
	bl	_C_LABEL(initppc)

	sync
	isync
	mfspr	%r8, SPR_HID0
	ori	%r8, %r8, (HID0_ICE | HID0_DCE)@l
	isync
	mtspr	SPR_HID0, %r8
	sync
	isync

	bl	_C_LABEL(main)

loop:	b	loop			/* not reached */

	.globl	_C_LABEL(enable_intr)
_C_LABEL(enable_intr):
	mfmsr	%r3
	ori	%r3, %r3, PSL_EE@l
	mtmsr	%r3
	blr

	.globl	_C_LABEL(disable_intr)
_C_LABEL(disable_intr):
	mfmsr	%r3
 	andi.	%r3, %r3, ~PSL_EE@l
	mtmsr	%r3
	blr

#include <powerpc/powerpc/locore_subr.S>
/* Kernel entry loads only SR12-14 (see RESTORE_KERN_SRS in trap_subr.S) */
#define PB1400_LAZY_SR 1
#include <powerpc/powerpc/trap_subr.S>
#include <powerpc/powerpc/pio_subr.S>
