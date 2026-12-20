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
 * PowerBook 1400 (NuBus generation without Open Firmware): Machine initialization.
 * Based on evbppc/nintendo/machdep.c.
 */

#define _POWERPC_BUS_DMA_PRIVATE

#include <sys/cdefs.h>
__KERNEL_RCSID(0, "$NetBSD$");

#include "opt_ddb.h"
#include "opt_oea.h"

#include <sys/param.h>
#include <sys/boot_flag.h>
#include <sys/bus.h>
#include <sys/conf.h>
#include <sys/cpu.h>
#include <sys/device.h>
#include <sys/extent.h>
#include <sys/ksyms.h>
#include <sys/kernel.h>
#include <sys/mount.h>
#include <sys/msgbuf.h>
#include <sys/proc.h>
#include <sys/reboot.h>
#include <sys/sysctl.h>
#include <sys/systm.h>

#include <uvm/uvm_extern.h>

#include <machine/powerpc.h>

#include <powerpc/bus_funcs.h>
#include <powerpc/db_machdep.h>
#include <powerpc/pio.h>
#include <powerpc/pmap.h>
#include <powerpc/spr.h>
#include <powerpc/trap.h>
#include <powerpc/oea/bat.h>
#include <powerpc/oea/spr.h>
#include <powerpc/pic/picvar.h>

#include <ddb/db_active.h>
#include <ddb/db_extern.h>

#include <arch/evbppc/pb1400/pb1400var.h>

#include "ksyms.h"

#ifndef PB1400_DEFAULT_CMDLINE
#define PB1400_DEFAULT_CMDLINE "root=wd0a"	/* without BootX parameters: internal drive */
#endif

/* Timebase = processor bus / 4 = 33.33 MHz / 4 */
#define PB1400_TIMEBASE_HZ	8333333

struct powerpc_bus_space pb1400_mem_tag = {
	.pbs_flags = _BUS_SPACE_BIG_ENDIAN | _BUS_SPACE_MEM_TYPE,
};

/*
 * Little-endian view for PC Card windows (TREX): bus_space_read_2/4 swap
 * the bytes so that 16-bit registers of the cards arrive correctly.
 */
struct powerpc_bus_space pb1400_le_tag = {
	.pbs_flags = _BUS_SPACE_LITTLE_ENDIAN | _BUS_SPACE_MEM_TYPE,
	.pbs_base = 0x80000000,
	.pbs_limit = 0x90000000,
};

static char ex_storage[2][EXTENT_FIXED_STORAGE_SIZE(EXTMAP_RANGES)]
    __attribute__((aligned(8)));

static bus_addr_t
pb1400_dma_phys_to_bus_mem(bus_dma_tag_t t, bus_addr_t addr)
{
	return addr;
}

static bus_addr_t
pb1400_dma_bus_mem_to_phys(bus_dma_tag_t t, bus_addr_t addr)
{
	return addr;
}

struct powerpc_bus_dma_tag pb1400_bus_dma_tag = {
	0, 0,
	_bus_dmamap_create,
	_bus_dmamap_destroy,
	_bus_dmamap_load,
	_bus_dmamap_load_mbuf,
	_bus_dmamap_load_uio,
	_bus_dmamap_load_raw,
	_bus_dmamap_unload,
	_bus_dmamap_sync,
	_bus_dmamem_alloc,
	_bus_dmamem_free,
	_bus_dmamem_map,
	_bus_dmamem_unmap,
	_bus_dmamem_mmap,
	pb1400_dma_phys_to_bus_mem,
	pb1400_dma_bus_mem_to_phys,
};

#define PB_MAXMEM	(BOOTX_MEMMAP_MAX + 1)
#define PB_MAXAVAIL	(PB_MAXMEM + 1)	/* one more: space for the kernel */
#define PB_VECTOR_END	0x3000		/* exception vectors */
struct mem_region physmemr[PB_MAXMEM], availmemr[PB_MAXAVAIL];
struct bootx_info pb1400_bi;
char pb1400_cmdline[256];
bool pb1400_fbcons;
uint32_t pb1400_cpu_hz;

extern uint32_t pb1400_bootinfo, pb1400_bootmagic;

void initppc(u_int, u_int, u_int, void *);	/* from locore */
static void init_decrementer(void);

/*
 * Save boot_infos before the memory behind them is claimed.
 */
static void
pb1400_read_bootinfo(void)
{
	const struct bootx_info *bi;
	const char *params;
	size_t n;

	memset(&pb1400_bi, 0, sizeof(pb1400_bi));
	strlcpy(pb1400_cmdline, PB1400_DEFAULT_CMDLINE, sizeof(pb1400_cmdline));

	if (pb1400_bootmagic != BOOTX_MAGIC || pb1400_bootinfo == 0)
		return;

	bi = (const struct bootx_info *)(uintptr_t)pb1400_bootinfo;
	n = sizeof(pb1400_bi);
	if (bi->bi_version < 5)		/* older versions are shorter */
		n = offsetof(struct bootx_info, bi_total_size);
	memcpy(&pb1400_bi, bi, n);

	if (bi->bi_params_offset != 0) {
		params = (const char *)bi + bi->bi_params_offset;
		if (params[0] != '\0')
			strlcpy(pb1400_cmdline, params, sizeof(pb1400_cmdline));
	}
}

static void
pb1400_init_memmap(u_int startkernel, u_int endkernel)
{
	u_int i, n = 0, m = 0;
	paddr_t ks, ke, s, e;

	ks = trunc_page(startkernel);
	ke = round_page(endkernel);

	for (i = 0; i < pb1400_bi.bi_memmap_entries && i < BOOTX_MEMMAP_MAX; i++) {
		if (pb1400_bi.bi_memmap[i].size == 0)
			continue;
		physmemr[n].start = pb1400_bi.bi_memmap[i].phys;
		physmemr[n].size = pb1400_bi.bi_memmap[i].size;
		n++;
	}
	if (n == 0) {
		/* No information: the 8 MB on the mainboard */
		physmemr[0].start = 0;
		physmemr[0].size = 8 * 1024 * 1024;
		n = 1;
	}
	physmemr[n].size = 0;

	/*
	 * Available: everything except the vector area [0, PB_VECTOR_END) and the
	 * kernel [ks, ke).  BootX places the kernel on PowerBooks at 2 MB,
	 * the area below becomes usable again.  The boot_infos are
	 * already copied to pb1400_bi and may be overwritten.
	 * Empty pieces are skipped (size 0 ends the list).
	 */
	for (i = 0; i < n; i++) {
		s = physmemr[i].start;
		e = s + physmemr[i].size;
		if (s < PB_VECTOR_END)
			s = PB_VECTOR_END;
		if (s < ks && m < PB_MAXAVAIL - 1) {	/* piece below the kernel */
			availmemr[m].start = s;
			availmemr[m].size = MIN(e, ks) - s;
			m++;
		}
		if (s < ke)
			s = ke;
		if (s < e && m < PB_MAXAVAIL - 1) {	/* piece above the kernel */
			availmemr[m].start = s;
			availmemr[m].size = e - s;
			m++;
		}
	}
	availmemr[m].size = 0;
}

static void
pb1400_parse_cmdline(void)
{
	const char *cp;

	for (cp = pb1400_cmdline; *cp != '\0'; cp++) {
		if (*cp == '-' && (cp == pb1400_cmdline || cp[-1] == ' ')) {
			for (cp++; *cp != '\0' && *cp != ' '; cp++)
				BOOT_FLAG(*cp, boothowto);
			if (*cp == '\0')
				break;
		}
	}
}

/*
 * Map all RAM permanently via BAT0.
 *
 * oea_batinit() breaks RAM into powers-of-two blocks and loads only the
 * first one fixed into BAT0; for 48 MB that is 0-32 MB. For 32-48 MB there is only one
 * entry in the battable, which dsitrap loads into the "flying"
 * DBAT2/3 if needed and which is displaced again by I/O and VRAM accesses.
 * If this BAT misstep hits an exception prolog or FRAME_LEAVE
 * (RI=0, SP or CR in SPRG1), dsitrap overwrites SPRG1 and the return
 * continues with incorrect r1/CR: random memory corruption, as soon as
 * kernel stack or pool pages lie above 32 MB (under load).
 *
 * Remedy: enlarge BAT0 to the next power of two >= RAM end (at most 256 MB)
 * increase. Behind the RAM end the kernel never accesses (UVM knows no
 * pages there), so the mapping does no harm. Runs in real mode.
 */
/*
 * VRAM (0x60000000, DBAT2 from oea_iobat_add) WIMG: I+G (default) or I only.
 * Guarded only forbids out-of-order/speculative *loads* (603e UM 3.5.4,
 * 3.5.5.2); stores are never performed out of order and the 603e does not
 * combine cache-inhibited accesses, so the effect is at most on VRAM reads.
 * Device registers (DBAT1, 0x50000000) always stay I+G.
 * Switch: options PB1400_VRAM_NOGUARD (boot default) or
 * sysctl machdep.vram_guarded (0/1; X must be restarted for its mapping).
 */
#ifdef PB1400_VRAM_NOGUARD
int pb1400_vram_guarded = 0;
#else
int pb1400_vram_guarded = 1;
#endif

#define	PB_VRAM_BATL(g)	BATL(PB_VRAM_BASE, BAT_I | ((g) ? BAT_G : 0), BAT_PP_RW)

static inline bool
pb1400_vram_batu_p(register_t batu)
{
	return (batu & BAT_Vs) != 0 && BAT_VA_MATCH_P(batu, PB_VRAM_BASE);
}

/* Returns the WIMG bits of the DBAT that maps the VRAM, -1 if none. */
static int
pb1400_vram_wimg(void)
{
	if (pb1400_vram_batu_p(mfspr(SPR_DBAT1U)))
		return (mfspr(SPR_DBAT1L) >> 3) & 0xf;
	if (pb1400_vram_batu_p(mfspr(SPR_DBAT2U)))
		return (mfspr(SPR_DBAT2L) >> 3) & 0xf;
	if (pb1400_vram_batu_p(mfspr(SPR_DBAT3U)))
		return (mfspr(SPR_DBAT3L) >> 3) & 0xf;
	return -1;
}

static void
pb1400_set_vram_guarded(int guarded)
{
	const register_t batl = PB_VRAM_BATL(guarded);
	const u_int i = BAT_VA2IDX(PB_VRAM_BASE);
	register_t msr;
	u_int j;

	msr = mfmsr();
	mtmsr(msr & ~PSL_EE);
	for (j = 0; j < BAT_VA2IDX(0x10000000); j++)
		if (battable[i + j].batu != 0)
			battable[i + j].batl = batl;
	__asm volatile ("sync" ::: "memory");	/* pending VRAM stores */
	if (pb1400_vram_batu_p(mfspr(SPR_DBAT1U)))
		mtspr(SPR_DBAT1L, batl);
	else if (pb1400_vram_batu_p(mfspr(SPR_DBAT2U)))
		mtspr(SPR_DBAT2L, batl);
	else if (pb1400_vram_batu_p(mfspr(SPR_DBAT3U)))
		mtspr(SPR_DBAT3L, batl);
	__asm volatile ("isync" ::: "memory");
	pb1400_vram_guarded = guarded;
	mtmsr(msr);
}

static void
pb1400_ram_bat(void)
{
	paddr_t ramend = 0;
	psize_t size = BAT_IDX2VA(1);
	register_t batl, batu;
	u_int i;

	for (i = 0; physmemr[i].size != 0; i++)
		ramend = MAX(ramend, physmemr[i].start + physmemr[i].size);
	while (size < ramend && size < 0x10000000)
		size <<= 1;

	batl = BATL(0, BAT_M, BAT_PP_RW);
	batu = BATU(0, ((size >> 17) - 1) << 2, BAT_Vs);
	for (i = 0; i < BAT_VA2IDX(size); i++) {
		battable[i].batl = batl;
		battable[i].batu = batu;
	}
	__asm volatile ("mtibatl 0,%0; mtibatu 0,%1;"
			"mtdbatl 0,%0; mtdbatu 0,%1; isync"
	    :: "r"(batl), "r"(batu));
}

/*
 * Progress bar n at top left on the screen (like stage2 of the loader, there
 * n = 0..2): shows on the real device without serial console how far the early boot
 * gets. Runs with and without MMU (VRAM is mapped 1:1 via BAT).
 */
static void
pb1400_progress(int n)
{
	uint32_t base = pb1400_bi.bi_disp_base, row = pb1400_bi.bi_disp_rowbytes;
	volatile uint32_t *p;
	int y, x;

	if (base == 0 || row == 0)
		return;
	for (y = 0; y < 4; y++) {
		p = (volatile uint32_t *)(uintptr_t)(base + (2 + 6 * n + y) * row);
		for (x = 0; x < 64; x += 2) {
			p[x] = ~0U;
			p[x + 1] = 0;
			__asm volatile ("dcbf 0,%0" :: "r"(&p[x]));
		}
	}
	__asm volatile ("sync");
}

void
initppc(u_int startkernel, u_int endkernel, u_int args, void *btinfo)
{
	extern uint32_t ticks_per_sec;
	extern uint32_t ticks_per_msec;
	extern unsigned char edata[], end[];
	register_t scratch;

	/* boot_infos lie behind the kernel, so do not touch before clearing BSS */
	memset(&edata, 0, end - edata);	/* BSS */
	pb1400_read_bootinfo();
	pb1400_progress(3);			/* bar 4: kernel running */
	pb1400_init_memmap(startkernel, endkernel);

	/* Early console: SCC channel A, polling */
	pb1400_cnattach_early();

	pb1400_parse_cmdline();
	/* Screen as console, unless the command line requests console=serial */
	pb1400_fbcons = strstr(pb1400_cmdline, "console=serial") == NULL;
	if (pb1400_fbcons)
		pb1400_earlyfb_attach(pb1400_bi.bi_disp_base,
		    pb1400_bi.bi_disp_rect[2] - pb1400_bi.bi_disp_rect[0],
		    pb1400_bi.bi_disp_rect[3] - pb1400_bi.bi_disp_rect[1],
		    pb1400_bi.bi_disp_depth, pb1400_bi.bi_disp_rowbytes);
	/* Processor clock manually (otherwise from HID1, see cpu.c) */
	{
		const char *pc = strstr(pb1400_cmdline, "pclk=");
		if (pc != NULL)
			pb1400_cpu_hz = (uint32_t)strtoul(pc + 5, NULL, 0);
	}
#ifdef BOOTHOWTO
	boothowto |= BOOTHOWTO;
#endif

	cpu_model_init();

	if (bus_space_init(&pb1400_mem_tag, NULL,
	    ex_storage[0], sizeof(ex_storage[0])))
		panic("bus_space_init failed");
	if (bus_space_init(&pb1400_le_tag, "pcmciamem",
	    ex_storage[1], sizeof(ex_storage[1])))
		panic("bus_space_init (le) failed");

	/*
	 * BATs: I/O (0x50000000) and VRAM (0x60000000) each 256 MB.
	 */
	oea_batinit(
	    PB_IO_BASE & 0xf0000000, BAT_BL_256M,
	    PB_VRAM_BASE, BAT_BL_256M,
	    0);
	pb1400_ram_bat();
	if (!pb1400_vram_guarded)
		pb1400_set_vram_guarded(0);

	oea_init(NULL);
	pb1400_progress(4);			/* Bar 5: exception vectors */

	ticks_per_sec = PB1400_TIMEBASE_HZ;
	ticks_per_msec = ticks_per_sec / 1000;
	cpu_timebase = ticks_per_sec;

	uvm_md_init();

	pmap_bootstrap(startkernel, endkernel);
	pb1400_progress(5);			/* Bar 6: Page tables */

	__asm volatile ("sync; mfmsr %0; ori %0,%0,%1; mtmsr %0; isync"
	    : "=r"(scratch)
	    : "K"(PSL_IR|PSL_DR|PSL_ME|PSL_RI));

	pb1400_progress(6);			/* Bar 7: MMU on */
	init_decrementer();

	printf("PowerBook (Gestalt %u, Architecture 0x%x), %u MB RAM, command line \"%s\"\n",
	    pb1400_bi.bi_machine_id, pb1400_bi.bi_architecture,
	    (u_int)(physmemr[0].size >> 20), pb1400_cmdline);

#if NKSYMS || defined(DDB) || defined(MODULAR)
	{
		extern void *startsym, *endsym;
		ksyms_addsyms_elf((int)((uintptr_t)endsym - (uintptr_t)startsym),
		    startsym, endsym);
	}
#endif
#ifdef DDB
	if (boothowto & RB_KDB)
		Debugger();
#endif
}

#ifdef PB1400_TLBSTAT

/*
 * Measurement kernels only: counters incremented by the 603 TLB miss
 * handlers (stubs in trap_subr.S, MMU off).  32-bit, wrap around.
 *   [0..15]  ITLB misses by 256 MB segment of the miss address
 *   [16..31] DTLB load misses by segment
 *   [32..47] DTLB store misses by segment
 *   [48..50] slow path (slot 0 of the primary PTEG did not match): I, DL, DS
 *   [51..53] PTE not found at all (-> ISI/DSI, spill or page fault)
 * Fast hits = misses - slow; slow hits = slow - not found.
 */
uint32_t pb1400_tlbstat[64] __aligned(32);

static int
pb1400_sysctl_tlbstat(SYSCTLFN_ARGS)
{
	static const char *const kind[3] = { "imiss", "dlmiss", "dsmiss" };
	struct sysctlnode node = *rnode;
	char buf[640];
	size_t o = 0;
	uint32_t tot;
	int k, s;

	for (k = 0; k < 3; k++) {
		for (tot = 0, s = 0; s < 16; s++)
			tot += pb1400_tlbstat[16 * k + s];
		o += snprintf(buf + o, sizeof(buf) - o,
		    "%s %u slow %u notfound %u seg", kind[k], tot,
		    pb1400_tlbstat[48 + k], pb1400_tlbstat[51 + k]);
		for (s = 0; s < 16 && o < sizeof(buf); s++)
			if (pb1400_tlbstat[16 * k + s] != 0)
				o += snprintf(buf + o, sizeof(buf) - o,
				    " %x:%u", s, pb1400_tlbstat[16 * k + s]);
		if (o < sizeof(buf))
			o += snprintf(buf + o, sizeof(buf) - o, "%s",
			    k < 2 ? "; " : "");
	}
	node.sysctl_data = buf;
	return sysctl_lookup(SYSCTLFN_CALL(&node));
}

static int
pb1400_sysctl_tlbstat_reset(SYSCTLFN_ARGS)
{
	struct sysctlnode node = *rnode;
	int v = 0, error;

	node.sysctl_data = &v;
	error = sysctl_lookup(SYSCTLFN_CALL(&node));
	if (error || newp == NULL)
		return error;
	memset(pb1400_tlbstat, 0, sizeof(pb1400_tlbstat));
	return 0;
}

/* Current BAT registers (to check which fixed BATs are really loaded). */
static int
pb1400_sysctl_bats(SYSCTLFN_ARGS)
{
	struct sysctlnode node = *rnode;
	char buf[320];

	snprintf(buf, sizeof(buf),
	    "IBAT0 %08x %08x IBAT1 %08x %08x IBAT2 %08x %08x "
	    "IBAT3 %08x %08x DBAT0 %08x %08x DBAT1 %08x %08x "
	    "DBAT2 %08x %08x DBAT3 %08x %08x",
	    (uint32_t)mfspr(SPR_IBAT0U), (uint32_t)mfspr(SPR_IBAT0L),
	    (uint32_t)mfspr(SPR_IBAT1U), (uint32_t)mfspr(SPR_IBAT1L),
	    (uint32_t)mfspr(SPR_IBAT2U), (uint32_t)mfspr(SPR_IBAT2L),
	    (uint32_t)mfspr(SPR_IBAT3U), (uint32_t)mfspr(SPR_IBAT3L),
	    (uint32_t)mfspr(SPR_DBAT0U), (uint32_t)mfspr(SPR_DBAT0L),
	    (uint32_t)mfspr(SPR_DBAT1U), (uint32_t)mfspr(SPR_DBAT1L),
	    (uint32_t)mfspr(SPR_DBAT2U), (uint32_t)mfspr(SPR_DBAT2L),
	    (uint32_t)mfspr(SPR_DBAT3U), (uint32_t)mfspr(SPR_DBAT3L));
	node.sysctl_data = buf;
	return sysctl_lookup(SYSCTLFN_CALL(&node));
}

SYSCTL_SETUP(sysctl_pb1400_tlbstat, "pb1400 TLB miss statistics")
{
	sysctl_createv(clog, 0, NULL, NULL, CTLFLAG_PERMANENT,
	    CTLTYPE_STRING, "tlbstat",
	    SYSCTL_DESCR("603 TLB miss counters (PB1400_TLBSTAT)"),
	    pb1400_sysctl_tlbstat, 0, NULL, 0, CTL_MACHDEP, CTL_CREATE, CTL_EOL);
	sysctl_createv(clog, 0, NULL, NULL,
	    CTLFLAG_PERMANENT | CTLFLAG_READWRITE,
	    CTLTYPE_INT, "tlbstat_reset",
	    SYSCTL_DESCR("write to clear machdep.tlbstat"),
	    pb1400_sysctl_tlbstat_reset, 0, NULL, 0,
	    CTL_MACHDEP, CTL_CREATE, CTL_EOL);
	sysctl_createv(clog, 0, NULL, NULL, CTLFLAG_PERMANENT,
	    CTLTYPE_STRING, "bats",
	    SYSCTL_DESCR("current IBAT/DBAT registers (upper lower)"),
	    pb1400_sysctl_bats, 0, NULL, 0, CTL_MACHDEP, CTL_CREATE, CTL_EOL);
}
#endif /* PB1400_TLBSTAT */

/* machdep.vram_guarded: read = G bit of the live VRAM DBAT, write 0/1. */
static int
pb1400_sysctl_vram_guarded(SYSCTLFN_ARGS)
{
	struct sysctlnode node = *rnode;
	int v, w, error;

	w = pb1400_vram_wimg();
	v = w < 0 ? -1 : (w & 1);
	node.sysctl_data = &v;
	error = sysctl_lookup(SYSCTLFN_CALL(&node));
	if (error || newp == NULL)
		return error;
	if (v != 0 && v != 1)
		return EINVAL;
	pb1400_set_vram_guarded(v);
	return 0;
}

SYSCTL_SETUP(sysctl_pb1400_vram, "pb1400 VRAM WIMG")
{
	sysctl_createv(clog, 0, NULL, NULL,
	    CTLFLAG_PERMANENT | CTLFLAG_READWRITE,
	    CTLTYPE_INT, "vram_guarded",
	    SYSCTL_DESCR("VRAM BAT/PTE guarded bit (1 = I+G, 0 = I only)"),
	    pb1400_sysctl_vram_guarded, 0, NULL, 0,
	    CTL_MACHDEP, CTL_CREATE, CTL_EOL);
}

/*
 * machdep.scc_ctl: Whitney byte at 0x50f96000. The Mac OS ROM (SerialPower)
 * clears bits 2 and 7 after powering the SCC via PMU command 0x11/0x84, and sets
 * them again when switching the port off: active-low line driver enables.
 * Reached 1:1 through DBAT1 (I+G).
 */
#define PB_SCC_CTL_PA	0x50f96000

static int
pb1400_sysctl_scc_ctl(SYSCTLFN_ARGS)
{
	struct sysctlnode node = *rnode;
	volatile uint8_t *r = (volatile uint8_t *)PB_SCC_CTL_PA;
	int v, error;

	v = *r;
	__asm volatile("eieio");
	node.sysctl_data = &v;
	error = sysctl_lookup(SYSCTLFN_CALL(&node));
	if (error || newp == NULL)
		return error;
	if (v < 0 || v > 0xff)
		return EINVAL;
	*r = v;
	__asm volatile("eieio; sync");
	return 0;
}

SYSCTL_SETUP(sysctl_pb1400_scc_ctl, "pb1400 SCC line driver control")
{
	sysctl_createv(clog, 0, NULL, NULL,
	    CTLFLAG_PERMANENT | CTLFLAG_READWRITE,
	    CTLTYPE_INT, "scc_ctl",
	    SYSCTL_DESCR("Whitney 0x50f96000 (bits 2, 7 = SCC drivers, active low)"),
	    pb1400_sysctl_scc_ctl, 0, NULL, 0,
	    CTL_MACHDEP, CTL_CREATE, CTL_EOL);
}

/*
 * machdep.trex.sN_rXX: raw TREX socket registers that the Mac OS ROM socket
 * services program per window but our trex driver leaves at their reset value:
 * +0x6 memory window timing (bits 0-5 wait clocks, bits 6-7 clock factor),
 * +0x8 window control (bit 3 depends on the window attributes), +0xa I/O timing.
 * For measurements on the real machine; no driver uses them yet.
 */
#define PB_TREX_PA	0x50f1c000

static int
pb1400_sysctl_trexreg(SYSCTLFN_ARGS)
{
	struct sysctlnode node = *rnode;
	volatile uint8_t *r = (volatile uint8_t *)(PB_TREX_PA + rnode->sysctl_num - 1000);
	int v, error;

	v = *r;
	__asm volatile("eieio");
	node.sysctl_data = &v;
	error = sysctl_lookup(SYSCTLFN_CALL(&node));
	if (error || newp == NULL)
		return error;
	if (v < 0 || v > 0xff)
		return EINVAL;
	*r = v;
	__asm volatile("eieio; sync");
	return 0;
}

SYSCTL_SETUP(sysctl_pb1400_trexreg, "pb1400 TREX timing registers")
{
	static const int regs[] = { 0x6, 0x8, 0xa };
	const struct sysctlnode *tn;
	char name[16];
	int s, i;

	if (sysctl_createv(clog, 0, NULL, &tn, CTLFLAG_PERMANENT,
	    CTLTYPE_NODE, "trex", SYSCTL_DESCR("TREX socket registers (raw)"),
	    NULL, 0, NULL, 0, CTL_MACHDEP, CTL_CREATE, CTL_EOL) != 0)
		return;
	for (s = 0; s < 2; s++)
		for (i = 0; i < 3; i++) {
			snprintf(name, sizeof(name), "s%d_r%02x", s, regs[i]);
			sysctl_createv(clog, 0, &tn, NULL,
			    CTLFLAG_PERMANENT | CTLFLAG_READWRITE,
			    CTLTYPE_INT, name, NULL,
			    pb1400_sysctl_trexreg, 0, NULL, 0,
			    1000 + 0x10 * s + regs[i], CTL_EOL);
		}
}

/*
 * machdep.iotime (read-only string): bus cycle measurement.  Reads/writes
 * harmless registers 2000 times each with interrupts blocked and reports
 * ns per access (timebase, loop overhead from a cached RAM variable
 * subtracted).  Writes only store the value just read (or 0 to the VIA IER,
 * which changes nothing).  machdep.pbxregs: PBX registers 0x00-0x1c.
 */
#define PB_IOT_N	2000

static volatile uint32_t pb_iot_ram;

static inline uint32_t
pb_tbl(void)
{
	uint32_t t;

	__asm volatile("mftb %0" : "=r"(t));
	return t;
}

static uint32_t
pb_iot_r8(volatile uint8_t *p)
{
	uint32_t t0, t1;
	int i;

	__asm volatile("sync");
	t0 = pb_tbl();
	for (i = 0; i < PB_IOT_N; i++)
		(void)*p;
	__asm volatile("sync");
	t1 = pb_tbl();
	return t1 - t0;
}

static uint32_t
pb_iot_r16(volatile uint16_t *p)
{
	uint32_t t0, t1;
	int i;

	__asm volatile("sync");
	t0 = pb_tbl();
	for (i = 0; i < PB_IOT_N; i++)
		(void)*p;
	__asm volatile("sync");
	t1 = pb_tbl();
	return t1 - t0;
}

static uint32_t
pb_iot_r32(volatile uint32_t *p)
{
	uint32_t t0, t1;
	int i;

	__asm volatile("sync");
	t0 = pb_tbl();
	for (i = 0; i < PB_IOT_N; i++)
		(void)*p;
	__asm volatile("sync");
	t1 = pb_tbl();
	return t1 - t0;
}

static uint32_t
pb_iot_w8(volatile uint8_t *p, uint8_t v)
{
	uint32_t t0, t1;
	int i;

	__asm volatile("sync");
	t0 = pb_tbl();
	for (i = 0; i < PB_IOT_N; i++)
		*p = v;
	__asm volatile("sync");
	t1 = pb_tbl();
	return t1 - t0;
}

static uint32_t
pb_iot_w16(volatile uint16_t *p, uint16_t v)
{
	uint32_t t0, t1;
	int i;

	__asm volatile("sync");
	t0 = pb_tbl();
	for (i = 0; i < PB_IOT_N; i++)
		*p = v;
	__asm volatile("sync");
	t1 = pb_tbl();
	return t1 - t0;
}

/* ticks for PB_IOT_N accesses -> ns per access minus the loop overhead */
static int
pb_iot_ns(uint32_t ticks, uint32_t base)
{
	extern uint32_t ticks_per_sec;
	uint64_t d = ticks > base ? ticks - base : 0;

	return (int)(d * 1000000000ULL / ticks_per_sec / PB_IOT_N);
}

static char pb_iot_buf[512];

static int
pb1400_sysctl_iotime(SYSCTLFN_ARGS)
{
	struct sysctlnode node = *rnode;
	volatile uint8_t *via_ier = (volatile uint8_t *)(PB_IO_BASE + PB_VIA_REG(14));
	volatile uint16_t *ata_tim = (volatile uint16_t *)0x50f1a040;
	volatile uint8_t *trex_st = (volatile uint8_t *)(0x50f1c000 + 0x10 + 0x05);
	volatile uint8_t *trex_a = (volatile uint8_t *)(0x50f1c000 + 0x10 + 0x0a);
	volatile uint8_t *sccctl = (volatile uint8_t *)0x50f96000;
	volatile uint32_t *pbx0 = (volatile uint32_t *)0x50f80000;
	uint32_t b8, b16, b32, r_ram, w_ram;
	uint32_t r_via, w_via, r_ata, w_ata, r_trex, w_trex, r_scc, r_pbx;
	uint16_t tim;
	uint8_t ta;
	int s;

	s = splhigh();
	b8 = pb_iot_r8((volatile uint8_t *)&pb_iot_ram);
	b16 = pb_iot_r16((volatile uint16_t *)&pb_iot_ram);
	b32 = pb_iot_r32(&pb_iot_ram);
	r_ram = b32;
	w_ram = pb_iot_w8((volatile uint8_t *)&pb_iot_ram, 1);
	r_via = pb_iot_r8(via_ier);
	w_via = pb_iot_w8(via_ier, 0x00);	/* bit 7 = 0, mask 0: no change */
	r_ata = pb_iot_r16(ata_tim);
	tim = *ata_tim;
	w_ata = pb_iot_w16(ata_tim, tim);
	r_trex = pb_iot_r8(trex_st);
	ta = *trex_a;
	w_trex = pb_iot_w8(trex_a, ta);
	r_scc = pb_iot_r8(sccctl);
	r_pbx = pb_iot_r32(pbx0);
	splx(s);

	snprintf(pb_iot_buf, sizeof(pb_iot_buf),
	    "ns/access (n=%d, loop overhead subtracted; raw ticks ram r8 %u r16 %u r32 %u w8 %u): "
	    "via1 r8 %d w8 %d; ata-timing(0x%04x) r16 %d w16 %d; "
	    "trex r8 %d w8 %d; whitney-96000 r8 %d; pbx r32 %d",
	    PB_IOT_N, b8, b16, r_ram, w_ram,
	    pb_iot_ns(r_via, b8), pb_iot_ns(w_via, w_ram),
	    tim, pb_iot_ns(r_ata, b16), pb_iot_ns(w_ata, w_ram),
	    pb_iot_ns(r_trex, b8), pb_iot_ns(w_trex, w_ram),
	    pb_iot_ns(r_scc, b8), pb_iot_ns(r_pbx, b32));
	node.sysctl_data = pb_iot_buf;
	node.sysctl_size = strlen(pb_iot_buf) + 1;
	return sysctl_lookup(SYSCTLFN_CALL(&node));
}

static char pb_pbx_buf[128];

static int
pb1400_sysctl_pbxregs(SYSCTLFN_ARGS)
{
	struct sysctlnode node = *rnode;
	volatile uint32_t *r = (volatile uint32_t *)0x50f80000;
	uint32_t v[8];
	int i;

	for (i = 0; i < 8; i++) {
		v[i] = r[i];
		__asm volatile("eieio");
	}
	snprintf(pb_pbx_buf, sizeof(pb_pbx_buf),
	    "00:%08x 04:%08x 08:%08x 0c:%08x 10:%08x 14:%08x 18:%08x 1c:%08x",
	    v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7]);
	node.sysctl_data = pb_pbx_buf;
	node.sysctl_size = strlen(pb_pbx_buf) + 1;
	return sysctl_lookup(SYSCTLFN_CALL(&node));
}

SYSCTL_SETUP(sysctl_pb1400_iotime, "pb1400 bus cycle measurement")
{
	sysctl_createv(clog, 0, NULL, NULL, CTLFLAG_PERMANENT,
	    CTLTYPE_STRING, "iotime", SYSCTL_DESCR("Bus cycle times (measured on read)"),
	    pb1400_sysctl_iotime, 0, NULL, 0, CTL_MACHDEP, CTL_CREATE, CTL_EOL);
	sysctl_createv(clog, 0, NULL, NULL, CTLFLAG_PERMANENT,
	    CTLTYPE_STRING, "pbxregs", SYSCTL_DESCR("PBX registers 0x00-0x1c"),
	    pb1400_sysctl_pbxregs, 0, NULL, 0, CTL_MACHDEP, CTL_CREATE, CTL_EOL);
}

void
mem_regions(struct mem_region **mem, struct mem_region **avail)
{
	*mem = physmemr;
	*avail = availmemr;
}

void
cpu_startup(void)
{
	oea_startup("PowerBook 1400");
	aprint_normal("pmap: %u PTEGs, hash table %u KB\n",
	    pmap_pteg_cnt, pmap_pteg_cnt * 64 / 1024);

	bus_space_mallocok();

	pic_init();
	pb1400_pic_init();
	oea_install_extint(pic_ext_intr);
}

int adbkbd_cnattach(void);

void
consinit(void)
{
	/*
	 * The early serial console remains until zstty or wsdisplay (ecscfb)
	 * take over.  With screen console, the ADB keyboard must already now
	 * must be reserved as the console keyboard; it is attached before ecscfb.
	 */
	if (pb1400_fbcons)
		adbkbd_cnattach();
}

/*
 * Power off and restart are handled via the Power Manager (PMU).
 * Until the PMU driver is ready: halt.
 */
void pb1400_pmu_poweroff(void) __weak;
void pb1400_pmu_restart(void) __weak;

void
cpu_reboot(int howto, char *what)
{
	static int syncdone = false;

	if (cold) {
		howto |= RB_HALT;
		goto haltsys;
	}

	boothowto = howto;

	if ((howto & RB_NOSYNC) == 0 && panicstr == NULL) {
		if (!syncdone) {
			syncdone = true;
			vfs_sync_all(curlwp);
		}
		while (vfs_unmountall1(curlwp, false, false) ||
		    config_detach_all(boothowto) ||
		    vfs_unmount_forceone(curlwp))
			;
	} else {
		if (!db_active)
			suspendsched();
	}

	pmf_system_shutdown(boothowto);
	splhigh();

	if ((howto & (RB_DUMP | RB_HALT)) == RB_DUMP)
		oea_dumpsys();

haltsys:
	doshutdownhooks();

	if ((howto & RB_POWERDOWN) == RB_POWERDOWN && pb1400_pmu_poweroff) {
		printf("power off\n\n");
		pb1400_pmu_poweroff();
		delay(1000000);
		printf("power off failed!\n\n");
	}

	if ((howto & RB_HALT) || pb1400_pmu_restart == NULL) {
		printf("The operating system has halted.\n");
		for (;;)
			;
	}

	printf("rebooting...\n\n");
	pb1400_pmu_restart();
	for (;;)
		;
}

static void
init_decrementer(void)
{
	extern uint32_t ns_per_tick;
	extern uint32_t ticks_per_intr;
	extern uint32_t ticks_per_sec;
	int scratch, msr;

	__asm volatile ("mfmsr %0; andi. %1,%0,%2; mtmsr %1"
	    : "=r"(msr), "=r"(scratch) : "K"((u_short)~PSL_EE));
	ns_per_tick = 1000000000 / ticks_per_sec;
	ticks_per_intr = ticks_per_sec / hz;
	cpu_timebase = ticks_per_sec;
	curcpu()->ci_lasttb = mftbl();
	mtspr(SPR_DEC, ticks_per_intr);
	mtmsr(msr);
}
