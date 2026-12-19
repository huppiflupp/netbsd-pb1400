/*	$NetBSD$	*/

/*-
 * Copyright (c) 2026 The pb1400 project.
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
 *
 * THIS SOFTWARE IS PROVIDED BY THE AUTHOR ``AS IS'' AND ANY EXPRESS OR
 * IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES
 * OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED.
 * IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY DIRECT, INDIRECT,
 * INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT
 * NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
 * DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
 * THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF
 * THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

/*
 * Interrupt controller "M2" for NuBus PowerBooks (5300/1400/2300).
 *
 * The Whitney prioritizes like a 68030 (levels 1-7), PBX reports the level
 * in the ICR (0x50f2a003): Bit 7 = pending (acknowledge by writing 0x80),
 * Bits 0-2 = level. Level 1 = VIA1, 2 = Pseudo-VIA2 (slots, SCSI, Baboon),
 * 4 = SCC, 7 = NMI. Numbering scheme see pb1400var.h.
 */

#include <sys/cdefs.h>
__KERNEL_RCSID(0, "$NetBSD$");

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/bus.h>
#include <sys/intr.h>
#include <sys/callout.h>

#include <powerpc/pio.h>
#include <powerpc/psl.h>
#include <machine/cpu.h>
#include <powerpc/pic/picvar.h>

#include <arch/evbppc/pb1400/pb1400var.h>

#define ICR		(PB_IO_BASE + PB_ICR_OFS)
#define VIA1(r)		(PB_IO_BASE + PB_VIA1_OFS + PB_VIA_REG(r))
#define VIA2(r)		(PB_IO_BASE + PB_VIA2_OFS + PB_VIA_REG(r))
#define BABOON_FLAGS	(PB_IO_BASE + PB_BABOON_OFS + 9)

#define SCC_ACTL	(PB_IO_BASE + PB_SCC_OFS + 2)
#define SCC_WR9_MIE	0x08	/* Master Interrupt Enable */

#define ICR_PENDING	0x80
#define ICR_LEVEL	0x07
#define VIA2_SLOTBIT	0x02	/* CA1 in Pseudo-VIA2: any slot */

static uint8_t slot_ena;	/* Software mask for slot bits */
static uint8_t baboon_ena;	/* Software mask for Baboon bits */
/*
 * Software copy of the shared VIA sources (without slot bit in VIA2).
 * m2_get_irq() reads the VIA flags directly with an empty ICR: the ICR
 * shows only the highest level, acknowledging clears the one
 * "pending" bit, and the Whitney only remembers edges. One
 * masked level 1 (PMU on VIA1 CB1) would no longer generate a new edge;
 * real hardware 2026-12-19: PMU interrupt silent, keyboard dead (k49).
 */
static uint8_t via1_ena, via2_ena;
/*
 * The Whitney cannot lock the levels themselves (SCC = 4, NMI = 7). One
 * level locked by priority (spl) would otherwise be triggered again after every instruction
 * erneut triggered (halt, e.g. during printf at IPL_HIGH).
 * - SCC: lock at the source via WR9 MIE. This is safe because zs.c performs its
 *   Two-step accesses (pointer, then value) with MSR[EE] locked. This is safe because zs.c performs its
 * - Additionally, a software mask so that m2_get_irq() never reports a locked level
 *   (the MI code calls it again after splx()).
 */
static uint8_t level_off;

static void
m2_scc_mie(bool on)
{
	register_t msr = mfmsr();

	mtmsr(msr & ~PSL_EE);
	out8(SCC_ACTL, 9);
	out8(SCC_ACTL, on ? SCC_WR9_MIE : 0);
	mtmsr(msr);
}

static void
m2_enable_irq(struct pic_ops *pic, int irq, int type)
{
	if (irq >= PB_IRQ_BAB(0)) {
		baboon_ena |= 1 << (irq - PB_IRQ_BAB(0));
		irq = PB_IRQ_BABOON;
	}
	if (irq >= PB_IRQ_SLOT(0)) {
		slot_ena |= 1 << (irq - PB_IRQ_SLOT(0));
		out8(VIA2(VIA_IER), 0x80 | VIA2_SLOTBIT);
	} else if (irq >= PB_IRQ_VIA2(0)) {
		via2_ena |= 1 << (irq - PB_IRQ_VIA2(0));
		out8(VIA2(VIA_IER), 0x80 | (1 << (irq - PB_IRQ_VIA2(0))));
	} else if (irq >= PB_IRQ_VIA1(0)) {
		via1_ena |= 1 << (irq - PB_IRQ_VIA1(0));
		out8(VIA1(VIA_IER), 0x80 | (1 << (irq - PB_IRQ_VIA1(0))));
	}
	else {
		level_off &= ~(1 << irq);
		if (irq == PB_IRQ_SCC)
			m2_scc_mie(true);
	}
}

static void
m2_disable_irq(struct pic_ops *pic, int irq)
{
	if (irq >= PB_IRQ_BAB(0)) {
		baboon_ena &= ~(1 << (irq - PB_IRQ_BAB(0)));
		if (baboon_ena != 0)
			return;
		irq = PB_IRQ_BABOON;
	}
	if (irq >= PB_IRQ_SLOT(0)) {
		slot_ena &= ~(1 << (irq - PB_IRQ_SLOT(0)));
		if (slot_ena == 0)
			out8(VIA2(VIA_IER), VIA2_SLOTBIT);
	} else if (irq >= PB_IRQ_VIA2(0)) {
		via2_ena &= ~(1 << (irq - PB_IRQ_VIA2(0)));
		out8(VIA2(VIA_IER), 1 << (irq - PB_IRQ_VIA2(0)));
	} else if (irq >= PB_IRQ_VIA1(0)) {
		via1_ena &= ~(1 << (irq - PB_IRQ_VIA1(0)));
		out8(VIA1(VIA_IER), 1 << (irq - PB_IRQ_VIA1(0)));
	} else {
		level_off |= 1 << irq;
		if (irq == PB_IRQ_SCC)
			m2_scc_mie(false);
	}
}

/*
 * Is the Baboon flag for PB_IRQ_BAB(n) set? For the watchdog in
 * wdc_pb.c: if the edge on the bus does not get through because a
 * other slot source (TREX) is currently holding the line, the
 * flag remains set without triggering an interrupt.
 */
int
m2_baboon_pending(int irq)
{
	return (in8(BABOON_FLAGS) & (1 << (irq - PB_IRQ_BAB(0)))) != 0;
}

static int
lowest_bit(uint8_t v)
{
	return ffs(v) - 1;
}

/*
 * Diagnostics for the real hardware: counts which source m2_get_irq() reports
 * (Index PB_NIRQ = level with no released source, PB_NIRQ+1 = nothing
 * pending). If more than 20000 messages arrive in one second, the
 * counters are printed to the console - an interrupt storm still allows timer interrupts
 * through, but no threads, and otherwise looks like a silent hang.
 */
#ifdef PB1400_INTR_DIAG
static u_int m2_counts[PB_NIRQ + 2];
static uint32_t m2_time;

static int
m2_count(int irq, uint8_t icr)
{
	uint32_t tb_now;
	u_int i, msg_total = 0;

	m2_counts[irq == 255 ? PB_NIRQ + 1 : (irq < 0 ? PB_NIRQ : irq)]++;
	__asm volatile ("mftb %0" : "=r"(tb_now));
	if (tb_now - m2_time < 8333333	/* 1 s time base */)
		return irq;
	m2_time = tb_now;
	for (i = 0; i < PB_NIRQ + 2; i++)
		msg_total += m2_counts[i];
	if (msg_total > 20000) {
		printf("m2: %u messages/s, ICR %02x:", msg_total, icr);
		for (i = 0; i < PB_NIRQ + 2; i++)
			if (m2_counts[i] > 100)
				printf(" %s%u=%u", i == PB_NIRQ ? "empty" :
				    i == PB_NIRQ + 1 ? "nichts" : "irq",
				    i < PB_NIRQ ? i : 0, m2_counts[i]);
		printf("\n");
	}
	memset(m2_counts, 0, sizeof(m2_counts));
	return irq;
}
#endif /* PB1400_INTR_DIAG */

static int m2_get_irq_echt(struct pic_ops *, int);

static int
m2_get_irq(struct pic_ops *pic, int mode)
{
	int irq = m2_get_irq_echt(pic, mode);

#ifdef PB1400_INTR_DIAG
	/* Interrupt storm (debugging): costs one ICR read + mftb per call */
	return m2_count(irq, in8(ICR));
#else
	return irq;
#endif
}

static int
m2_get_irq_echt(struct pic_ops *pic, int mode)
{
	uint8_t icr, pend;
	int bit;

	/*
	 * Slot sources (IDE via Baboon, TREX) share the
	 * CA1 bus line of the pseudo-VIA2. CA1 only remembers edges:
	 * if a source is already holding the line, a second one does not generate a new
	 * Flank, its interrupt would be lost (real device 2026-12-18:
	 * "lost interrupt" on wd0 and the CF card, MAME does not
	 * model this). Therefore, read the lines themselves as levels and report each
	 * released, pending source as long as one is pending.
	 * pic_handle_intr() calls us up to 255 times again; sources blocked via spl
	 * are removed from slot_ena by the MI code (m2_disable_irq).
	 */
	if (slot_ena != 0) {
		uint8_t slots = ~in8(VIA2(VIA_ANH)) & slot_ena & 0x3f;

		if ((slots & (1 << (PB_IRQ_BABOON - PB_IRQ_SLOT(0)))) &&
		    (in8(BABOON_FLAGS) & baboon_ena) == 0)
			slots &= ~(1 << (PB_IRQ_BABOON - PB_IRQ_SLOT(0)));
		if (slots != 0) {
			out8(VIA2(VIA_IFR), VIA2_SLOTBIT);	/* Flank consumed */
			/*
			 * Round-robin instead of always the lowest bit: if TREX
			 * (Bit 0) holds its line permanently, the IDE via
			 * Baboon (Bit 3) would never get a turn (real device
			 * 2026-12-18: irq 24 at 216/s, wd0 only 12 KB/s).
			 */
			{
				static int slot_last;
				uint8_t slots_above = slots & ~((2 << slot_last) - 1);
				bit = lowest_bit(slots_above != 0 ? slots_above : slots);
				slot_last = bit;
			}
			if (PB_IRQ_SLOT(bit) == PB_IRQ_BABOON) {
				uint8_t bab = in8(BABOON_FLAGS) & baboon_ena;
				if (bab != 0)
					return PB_IRQ_BAB(lowest_bit(bab));
			}
			return PB_IRQ_SLOT(bit);
		}
	}

	icr = in8(ICR);
	if ((icr & ICR_PENDING) == 0) {
		/* Catch up masked VIA stage (see via1_ena) */
		if (via1_ena != 0 &&
		    (pend = in8(VIA1(VIA_IFR)) & via1_ena & 0x7f) != 0)
			return PB_IRQ_VIA1(lowest_bit(pend));
		if (via2_ena != 0 &&
		    (pend = in8(VIA2(VIA_IFR)) & via2_ena & 0x7f) != 0)
			return PB_IRQ_VIA2(lowest_bit(pend));
		return 255;
	}

	switch (icr & ICR_LEVEL) {
	case 0:
		/*
		 * Real device (photo 2026-12-18): the Whitney keeps ICR_PENDING
		 * even without a pending stage (ICR = 0x80), until it is acknowledged.
		 * Without acknowledgment ~260000 interrupts/s, not even the clock
		 * still to come. MAME cleared the bit automatically.
		 */
		break;
	case 1:
		pend = in8(VIA1(VIA_IFR)) & in8(VIA1(VIA_IER)) & 0x7f;
		if (pend == 0)
			break;
		return PB_IRQ_VIA1(lowest_bit(pend));
	case 2:
		pend = in8(VIA2(VIA_IFR)) & in8(VIA2(VIA_IER)) & 0x7f;
		if (pend & VIA2_SLOTBIT) {
			uint8_t slots = ~in8(VIA2(VIA_ANH)) & slot_ena;
			/*
			 * Baboon multiplexes two IDE buses onto a single slot line.
			 * If only the currently pending source is blocked (the
			 * other keeps the line free), the line is considered
			 * blocked: otherwise the raw slot number would be
			 * returned without a handler.
			 */
			if ((slots & (1 << (PB_IRQ_BABOON - PB_IRQ_SLOT(0)))) &&
			    (in8(BABOON_FLAGS) & baboon_ena) == 0)
				slots &= ~(1 << (PB_IRQ_BABOON - PB_IRQ_SLOT(0)));
			if (slots != 0) {
				bit = lowest_bit(slots);
				if (PB_IRQ_SLOT(bit) == PB_IRQ_BABOON) {
					uint8_t bab = in8(BABOON_FLAGS) & baboon_ena;
					if (bab != 0)
						return PB_IRQ_BAB(lowest_bit(bab));
				}
				return PB_IRQ_SLOT(bit);
			}
			/*
			 * A slot line remains asserted, but its source is blocked by
			 * spl (e.g., IDE, while TREX is enabled). Without blocking,
			 * the interrupt would fire immediately:
			 * park the slot bit in VIA2. m2_enable_irq() releases it
			 * again as soon as a slot source is enabled.
			 */
			if ((~in8(VIA2(VIA_ANH)) & 0x3f) != 0)
				out8(VIA2(VIA_IER), VIA2_SLOTBIT);
			else
				out8(VIA2(VIA_IFR), VIA2_SLOTBIT);
			pend &= ~VIA2_SLOTBIT;
		}
		if (pend == 0)
			break;
		return PB_IRQ_VIA2(lowest_bit(pend));
	default:
		if (level_off & (1 << (icr & ICR_LEVEL)))
			return 255;	/* locked: source holds the line, no acknowledgment */
		return icr & ICR_LEVEL;
	}

	/* Level reported, but no enabled source: acknowledge and ignore */
	out8(ICR, ICR_PENDING);
#ifdef PB1400_INTR_DIAG
	m2_counts[PB_NIRQ]++;
#endif
	return 255;
}

/*
 * Watchdog: if an enabled VIA flag persists for two cycles (100 ms) in a row,
 * its edge has been lost. Briefly disable and re-enable the source:
 * enable: the VIA's IRQ line falls and rises, the Whitney sees
 * a new edge and normal processing starts. Does not call
 * handlers itself. hw.m2_rescued counts the interventions (via printf
 * only the first one).
 */
static callout_t m2_watchdog_co;
static uint8_t m2_prev1, m2_prev2;
static u_int m2_rescued;

static void
m2_retrigger(bus_addr_t ier, uint8_t bits)
{
	register_t msr = mfmsr();

	mtmsr(msr & ~PSL_EE);
	out8(ier, bits);		/* lock: line falls */
	out8(ier, 0x80 | bits);		/* release: new edge */
	mtmsr(msr);
}

static void
m2_watchdog(void *arg)
{
	uint8_t p1, p2, h1, h2;
	int s = splhigh();

	p1 = via1_ena ? (in8(VIA1(VIA_IFR)) & via1_ena & 0x7f) : 0;
	p2 = via2_ena ? (in8(VIA2(VIA_IFR)) & via2_ena & 0x7f) : 0;
	h1 = p1 & m2_prev1;
	h2 = p2 & m2_prev2;
	m2_prev1 = p1;
	m2_prev2 = p2;
	if (h1 != 0)
		m2_retrigger(VIA1(VIA_IER), h1);
	if (h2 != 0)
		m2_retrigger(VIA2(VIA_IER), h2);
	splx(s);
	if ((h1 | h2) != 0 && m2_rescued++ == 0)
		printf("m2: VIA edge lost (VIA1 %02x VIA2 %02x), re-triggered"
		    "triggered\n", h1, h2);
	callout_schedule(&m2_watchdog_co, hz / 20);
}

void
pb1400_pic_watchdog_start(void)
{
	callout_init(&m2_watchdog_co, 0);
	callout_setfunc(&m2_watchdog_co, m2_watchdog, NULL);
	callout_schedule(&m2_watchdog_co, hz);
}

static void
m2_ack_irq(struct pic_ops *pic, int irq)
{
	out8(ICR, ICR_PENDING);
}

static struct pic_ops m2_pic = {
	.pic_name = "m2",
	.pic_numintrs = PB_NIRQ,
	.pic_cookie = NULL,
	/*
	 * Lock level-sensitive sources (IDE, TREX) during their handler.
	 * Without this, pic_handle_intr() releases MSR[EE] while the line is still
	 * asserted: the nested entry notices the same IRQ as "pending"
	 * before, and splx() calls the handler a second time without a new
	 * interrupt (wdcintr then encountered a freshly started transfer).
	 */
	.pic_flags = PIC_FLAG_LEVEL_MASK,
	.pic_enable_irq = m2_enable_irq,
	.pic_reenable_irq = m2_enable_irq,
	.pic_disable_irq = m2_disable_irq,
	.pic_get_irq = m2_get_irq,
	.pic_ack_irq = m2_ack_irq,
	.pic_establish_irq = dummy_pic_establish_intr,
};

void
pb1400_pic_init(void)
{
	/* Lock everything until drivers register interrupts */
	out8(VIA1(VIA_IER), 0x7f);
	out8(VIA2(VIA_IER), 0x7f);
	slot_ena = baboon_ena = via1_ena = via2_ena = 0;
	out8(ICR, ICR_PENDING);

	pic_add(&m2_pic);
}
