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

#include <uvm/uvm.h>

#include <powerpc/spr.h>
#include <powerpc/oea/spr.h>

#include <arch/evbppc/pb1400/pb1400var.h>
#include <arch/evbppc/pb1400/mainbus.h>

static int	cpu_match(device_t, cfdata_t, void *);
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
