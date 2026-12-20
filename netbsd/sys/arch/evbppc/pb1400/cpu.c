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

#include <sys/cdefs.h>
__KERNEL_RCSID(0, "$NetBSD$");

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/device.h>
#include <sys/cpu.h>
#include <sys/sysctl.h>

#include <uvm/uvm.h>

#include <powerpc/spr.h>
#include <powerpc/oea/spr.h>
#include <powerpc/oea/hid.h>
#include <powerpc/psl.h>

#include <arch/evbppc/pb1400/pb1400var.h>
#include <arch/evbppc/pb1400/mainbus.h>

static int	cpu_match(device_t, cfdata_t, void *);
static void	pb1400_idlespin(void);
static void	cpu_attach(device_t, device_t, void *);

CFATTACH_DECL_NEW(cpu, 0, cpu_match, cpu_attach, NULL, NULL);

extern struct cfdriver cpu_cd;

static int
cpu_match(device_t parent, cfdata_t cf, void *aux)
{
	struct mainbus_attach_args *maa = aux;

	return strcmp(maa->maa_name, cpu_cd.cd_name) == 0;
}

/*
 * Processor clock: Bus clock (timebase = Bus/4) times PLL ratio. The 603e
 * shows the PLL_CFG pins in HID1[0:3]; encoding according to the 603e manual,
 * table: Code -> double CPU:Bus ratio (0 = unknown).
 * "pclk=<Hz>" on the command line takes precedence.
 */
static const uint8_t pll_half[16] = {
	[0x1] = 2,  [0xc] = 3,  [0x4] = 4,  [0x6] = 5,  [0x8] = 6,  [0xe] = 7,
	[0xa] = 8,  [0x7] = 9,  [0xb] = 10, [0x9] = 11, [0xd] = 12,
};

static void
pb1400_cpu_clock(void)
{
	uint32_t hid1, bus = cpu_timebase * 4;
	u_int h;

	if (pb1400_cpu_hz != 0)
		return;
	switch (mfpvr() >> 16) {
	case 6: case 7:			/* 603e, 603ev */
		__asm volatile ("mfspr %0,1009" : "=r"(hid1));
		h = pll_half[hid1 >> 28];
		if (h != 0)
			pb1400_cpu_hz = (uint32_t)((uint64_t)bus * h / 2);
		break;
	}
}

static void
cpu_attach(device_t parent, device_t self, void *aux)
{
	struct cpu_info *ci;

	ci = cpu_attach_common(self, 0);
	if (ci == NULL)
		return;
	/*
	 * Data cache is now on (cpu_setup): memset may zero entire lines in
	 * RAM with dcbz. BAT0 maps RAM 1:1 and cacheably.
	 */
	{
		extern uint32_t memset_dcbz_end;
		memset_dcbz_end = (uint32_t)ctob(physmem);
	}
#ifdef PB1400_L2_COLORS
	/*
	 * The 1400's 128 KB board-level L2 is physically indexed and (as
	 * measured) behaves direct-mapped.  cpu_attach_common() colours pages
	 * for the L1 only (16 KB / 4 ways = one page, i.e. a single colour), so
	 * virtually contiguous pages land on random L2 sets and evict each
	 * other well below 128 KB.  Colour for the L2: 128 KB / 4 KB = 32.
	 */
	uvm_page_recolor(PB1400_L2_COLORS);
	aprint_normal_dev(self, "page colouring for L2: %d colours\n",
	    PB1400_L2_COLORS);
#endif
	ci->ci_data.cpu_cc_freq = cpu_timebase;
	ci->ci_idlespin = pb1400_idlespin;
	pb1400_cpu_clock();
	if (pb1400_cpu_hz != 0)
		aprint_normal_dev(self, "%u.%02u MHz, Bus %u.%02u MHz\n",
		    pb1400_cpu_hz / 1000000, pb1400_cpu_hz / 10000 % 100,
		    cpu_timebase * 4 / 1000000, cpu_timebase * 4 / 10000 % 100);
}

/*
 * /proc/cpuinfo (procfs, Linux node) in the style of Linux/ppc. Called by
 * arch/powerpc/powerpc/procfs_machdep.c via a weak reference.
 */
int
md_procfs_cpuinfo(char *buf, size_t *len)
{
	struct cpu_info *ci = curcpu();
	uint32_t pvr = mfpvr();
	uint32_t bus = cpu_timebase * 4;
	const char *name;
	size_t n;

	switch (pvr >> 16) {
	case 3:		name = "603"; break;
	case 6:		name = "603e"; break;
	case 7:		name = "603ev"; break;
	case 4:		name = "604"; break;
	case 9:		name = "604e"; break;
	case 8:		name = "750"; break;
	default:	name = "unknown"; break;
	}
	n = snprintf(buf, *len,
	    "processor\t: 0\n"
	    "cpu\t\t: %s\n"
	    "revision\t: %u.%u (pvr %04x %04x)\n",
	    name, (pvr >> 8) & 0xff, pvr & 0xff, pvr >> 16, pvr & 0xffff);
	if (pb1400_cpu_hz != 0 && n < *len)
		n += snprintf(buf + n, *len - n, "clock\t\t: %u.%06uMHz\n",
		    pb1400_cpu_hz / 1000000, pb1400_cpu_hz % 1000000);
	if (n < *len)
		n += snprintf(buf + n, *len - n,
		    "bus clock\t: %u.%06uMHz\n"
		    "timebase\t: %u\n"
		    "L1 cache\t: %u KB instructions + %u KB data, line %u bytes\n"
		    "fpu\t\t: yes\n"
		    "platform\t: PowerMac (NuBus Generation)\n"
		    "model\t\t: PowerBook 1400 (Gestalt %u)\n"
		    "Memory\t\t: %u MB\n",
		    bus / 1000000, bus % 1000000, cpu_timebase,
		    ci->ci_ci.icache_size / 1024, ci->ci_ci.dcache_size / 1024,
		    ci->ci_ci.dcache_line_size,
		    pb1400_bi.bi_machine_id, (u_int)(ctob(physmem) >> 20));
	*len = n < *len ? n : *len;
	return 0;
}

/*
 * Idle loop with statistics (2026-12-20).  machdep.idle_mode: 0 = spin (no
 * power saving), 1 = DOZE (603e default in NetBSD), 2 = NAP.  The 603e enters
 * the mode selected in HID0 when MSR[POW] is set; an interrupt wakes it.  In
 * NAP the caches no longer snoop the bus.  That is safe here: nothing on the
 * 1400 masters the memory bus besides the CPU (IDE, PC Card, SCSI and floppy
 * are programmed I/O, sound and video have their own buffers).  The time base
 * and decrementer keep running in both modes.
 * machdep.idle_stat: "wakeups W idle_tb I tb T" (cumulative), so idle share =
 * dI/dT and wakeups/s = dW/(dT/timebase) over an interval.
 */
static int pb_idle_mode = 1;
static volatile uint64_t pb_idle_wakeups, pb_idle_tb;

static inline uint64_t
pb_idle_mftb(void)
{
	uint32_t hi, lo, hi2;

	do {
		__asm volatile("mftbu %0; mftb %1; mftbu %2"
		    : "=r"(hi), "=r"(lo), "=r"(hi2));
	} while (hi != hi2);
	return ((uint64_t)hi << 32) | lo;
}

static void
pb1400_idlespin(void)
{
	register_t msr;
	uint64_t t0;

	if (pb_idle_mode == 0 || powersave <= 0)
		return;
	t0 = pb_idle_mftb();
	__asm volatile(
		"sync;"
		"mfmsr	%0;"
		"oris	%0,%0,%1@h;"	/* enter power saving mode */
		"mtmsr	%0;"
		"isync;"
	    :	"=r"(msr)
	    :	"J"(PSL_POW));
	pb_idle_tb += pb_idle_mftb() - t0;
	pb_idle_wakeups++;
}

static void
pb_idle_set_hid0(int mode)
{
	register_t hid0;
	int s;

	s = splhigh();
	hid0 = mfspr(SPR_HID0);
	hid0 &= ~(HID0_DOZE | HID0_NAP | HID0_SLEEP);
	if (mode == 2)
		hid0 |= HID0_NAP | HID0_DPM;
	else
		hid0 |= HID0_DOZE | HID0_DPM;
	__asm volatile("sync");
	mtspr(SPR_HID0, hid0);
	__asm volatile("sync; isync");
	splx(s);
}

static int
sysctl_pb_idle_mode(SYSCTLFN_ARGS)
{
	struct sysctlnode node = *rnode;
	int val = pb_idle_mode, error;

	node.sysctl_data = &val;
	error = sysctl_lookup(SYSCTLFN_CALL(&node));
	if (error || newp == NULL)
		return error;
	if (val < 0 || val > 2)
		return EINVAL;
	pb_idle_set_hid0(val);
	pb_idle_mode = val;
	return 0;
}

static int
sysctl_pb_idle_stat(SYSCTLFN_ARGS)
{
	struct sysctlnode node = *rnode;
	char buf[96];
	uint64_t w, i, t;
	int s;

	s = splhigh();
	w = pb_idle_wakeups;
	i = pb_idle_tb;
	t = pb_idle_mftb();
	splx(s);
	snprintf(buf, sizeof(buf), "wakeups %llu idle_tb %llu tb %llu",
	    (unsigned long long)w, (unsigned long long)i, (unsigned long long)t);
	node.sysctl_data = buf;
	return sysctl_lookup(SYSCTLFN_CALL(&node));
}

SYSCTL_SETUP(sysctl_pb_idle_setup, "PB1400 idle mode")
{
	sysctl_createv(clog, 0, NULL, NULL, CTLFLAG_PERMANENT | CTLFLAG_READWRITE,
	    CTLTYPE_INT, "idle_mode",
	    SYSCTL_DESCR("Idle: 0 = spin, 1 = DOZE, 2 = NAP"),
	    sysctl_pb_idle_mode, 0, NULL, 0, CTL_MACHDEP, CTL_CREATE, CTL_EOL);
	sysctl_createv(clog, 0, NULL, NULL, CTLFLAG_PERMANENT,
	    CTLTYPE_STRING, "idle_stat",
	    SYSCTL_DESCR("Idle statistics: wakeups, time base ticks idle, time base now"),
	    sysctl_pb_idle_stat, 0, NULL, 0, CTL_MACHDEP, CTL_CREATE, CTL_EOL);
}
