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
 * Baboon IDE connection for the PowerBook 1400: machine-dependent part of the
 * MI driver dev/ic/wdc.c.
 *
 * The Baboon chip is fixed at PB_IO_BASE + PB_IDE_OFS (0x50f1a000) and
 * is already mapped 1:1 via the BATs. The Taskfile registers i (0..7)
 * are located at Base + i*4 (each 4 bytes wide, the value is in the first
 * 2 bytes), the data register at Base + 0, the auxiliary register at
 * Base + 0x38.
 *
 * Byte order: The data register presents the ATA word byte-swapped
 * -- the same Baboon chip as in the PowerBook 150/190, whose
 * swapping is corrected by mac68k with mac68k_bus_space_handle_swapped().
 * On PowerPC this corresponds to a little-endian view of the bus: the
 * 16-bit accesses without stream (IDENTIFY data) then deliver the correct
 * ATA words, the stream variants (sector data) remain untouched and
 * copy byte-serial -- as with mac68k only the non-stream variants of the
 * swapped handle are affected. 8-bit accesses (Taskfile,
 * Hilfsregister) are independent of the view.
 *
 * The interrupt is level-triggered (Baboon flag, PB_IRQ_IDE); the
 * Baboon flag/slot line is handled by pic_m2.c. There is no separate ISR register
 * like on mac68k: wdcintr is registered directly.
 *
 * Model: arch/mac68k/obio/wdc_obio.c -- same Baboon chip, there the
 * PowerBook-190 branch.
 */

#include <sys/cdefs.h>
__KERNEL_RCSID(0, "$NetBSD$");

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/bus.h>
#include <sys/device.h>
#include <sys/intr.h>
#include <sys/callout.h>
#include <sys/sysctl.h>

#include <powerpc/pic/picvar.h>
#include <powerpc/pio.h>
#include <powerpc/pcb.h>

#include <dev/ata/atavar.h>
#include <dev/ic/wdcvar.h>

#include <arch/evbppc/pb1400/mainbus.h>
#include <arch/evbppc/pb1400/pb1400var.h>

#define	WDC_PB_REG_NPORTS	0x40
#define	WDC_PB_AUXREG_OFFSET	0x38
#define	WDC_PB_AUXREG_NPORTS	1
#define	WDC_PB_FLAG_NO32	0x01	/* Config flag: no 32-bit PIO */

/*
 * Bus-space view for the IDE registers: Little-Endian (see above). Own tag,
 * because pb1400_le_tag is bound to the PC-Card window. Without extent and
 * without limit: The registers lie in the 1:1-mapped I/O window of the Whitney.
 */
static struct powerpc_bus_space wdc_pb_bst = {
	.pbs_flags = _BUS_SPACE_LITTLE_ENDIAN | _BUS_SPACE_MEM_TYPE,
};
static bool wdc_pb_bst_ready;

static void
wdc_pb_bst_init(void)
{

	if (wdc_pb_bst_ready)
		return;
	if (bus_space_init(&wdc_pb_bst, NULL, NULL, 0) != 0)
		panic("wdc_pb: cannot initialize bus space");
	wdc_pb_bst_ready = true;
}

struct wdc_pb_softc {
	struct	wdc_softc sc_wdcdev;
	struct	ata_channel *sc_chanlist[1];
	struct	ata_channel sc_channel;
	struct	wdc_regs sc_wdc_regs;
	void	*sc_ih;
	int	sc_irq;
	callout_t sc_watchdog;
};

static int	wdc_pb_match(device_t, cfdata_t, void *);
static void	wdc_pb_attach(device_t, device_t, void *);
static void	wdc_pb_watchdog(void *);
/* Runtime switch hw.wdc_pb_pio: 0 = wdc standard, 1 = own 16-bit read loop, 2 = read with 32 bits; write only at 3 via own loop */
static int wdc_pb_pio = 0;	/* k40 with 2 could not find the root on the real device */
static void (*wdc_pb_std_in)(struct ata_channel *, int, void *, size_t);
static void (*wdc_pb_std_out)(struct ata_channel *, int, void *, size_t);
static void	wdc_pb_datain(struct ata_channel *, int, void *, size_t);
static void	wdc_pb_dataout(struct ata_channel *, int, void *, size_t);

/*
 * IDE timing register of the Baboon (16 bit, Big-Endian) at base + 0x40. Location: ROM,
 * table 0x0ADDFE for form 310/311: PIO 0..4 = 0485 0284 0143 0142 0142
 * (Codex analysis 2026-12-19).  hw.wdc_pb_timing reads the current value; writing
 * only explicitly via sysctl -w (test), the driver itself changes nothing.
 */
#define WDC_PB_TIMING	(PB_IO_BASE + PB_IDE_OFS + 0x40)
static int
wdc_pb_sysctl_timing(SYSCTLFN_ARGS)
{
	struct sysctlnode node = *rnode;
	int reg_val, error;

	reg_val = inw(WDC_PB_TIMING);
	node.sysctl_data = &reg_val;
	error = sysctl_lookup(SYSCTLFN_CALL(&node));
	if (error || newp == NULL)
		return error;
	if (reg_val < 0 || reg_val > 0xffff)
		return EINVAL;
	printf("wdc_pb: IDE timing 0x%04x -> 0x%04x\n", inw(WDC_PB_TIMING), reg_val);
	outw(WDC_PB_TIMING, reg_val);
	return 0;
}

CFATTACH_DECL_NEW(wdc_pb, sizeof(struct wdc_pb_softc),
    wdc_pb_match, wdc_pb_attach, NULL, NULL);

/*
 * Does the IDE channel respond at all?  An empty or unpowered
 * expansion bay does not respond to bus accesses: the 603e then takes a
 * machine check (real hardware 2026-12-19: "kernel MCHK trap" in bsw1 while
 * probing wdc1, crash before login, also with k41).  Guarded here with
 * setfault() like badaddr(): read the status register, select drive 0.
 */
static bool
wdc_pb_responds(bus_addr_t reg_base)
{
	struct faultbuf env;
	volatile uint8_t *st = (volatile uint8_t *)(reg_base + 7 * 4);
	volatile uint8_t *sdh = (volatile uint8_t *)(reg_base + 6 * 4);
	uint8_t x;

	__asm volatile ("sync; isync");
	if (setfault(&env)) {
		curpcb->pcb_onfault = NULL;
		__asm volatile ("sync");
		return false;
	}
	x = *st;
	__USE(x);
	*sdh = 0xa0;
	__asm volatile ("eieio; sync; isync");
	x = *st;
	__asm volatile ("sync; isync");
	curpcb->pcb_onfault = NULL;
	__asm volatile ("sync");
	return true;
}

static int
wdc_pb_match(device_t parent, cfdata_t match, void *aux)
{
	struct mainbus_attach_args *maa = aux;
	struct wdc_regs wdr;
	int i, result = 0;

	if (strcmp(maa->maa_name, "wdc") != 0)
		return 0;

	if (!wdc_pb_responds(maa->maa_addr)) {
		printf("wdc at %#lx: channel does not respond (machine check), "
		    "skipped\n", (u_long)maa->maa_addr);
		return 0;
	}

	wdc_pb_bst_init();

	memset(&wdr, 0, sizeof(wdr));
	wdr.cmd_iot = wdr.ctl_iot = &wdc_pb_bst;

	if (bus_space_map(wdr.cmd_iot, maa->maa_addr, WDC_PB_REG_NPORTS,
	    0, &wdr.cmd_baseioh) != 0)
		return 0;

	for (i = 0; i < WDC_NREG; i++) {
		if (bus_space_subregion(wdr.cmd_iot, wdr.cmd_baseioh,
		    i * 4, 4, &wdr.cmd_iohs[i]) != 0)
			goto unmap;
	}
	wdc_init_shadow_regs(&wdr);

	if (bus_space_subregion(wdr.cmd_iot, wdr.cmd_baseioh,
	    WDC_PB_AUXREG_OFFSET, WDC_PB_AUXREG_NPORTS, &wdr.ctl_ioh)
	    != 0)
		goto unmap;

	result = wdcprobe(&wdr);

unmap:
	bus_space_unmap(wdr.cmd_iot, wdr.cmd_baseioh, WDC_PB_REG_NPORTS);
	return result;
}

static void
wdc_pb_attach(device_t parent, device_t self, void *aux)
{
	struct wdc_pb_softc *sc = device_private(self);
	struct mainbus_attach_args *maa = aux;
	struct wdc_regs *wdr = &sc->sc_wdc_regs;
	struct ata_channel *chp = &sc->sc_channel;
	int i;

	wdc_pb_bst_init();

	sc->sc_wdcdev.sc_atac.atac_dev = self;
	sc->sc_wdcdev.regs = wdr;
	wdr->cmd_iot = wdr->ctl_iot = &wdc_pb_bst;

	if (bus_space_map(wdr->cmd_iot, maa->maa_addr, WDC_PB_REG_NPORTS,
	    0, &wdr->cmd_baseioh) != 0) {
		aprint_error_dev(self, "cannot map registers\n");
		return;
	}

	for (i = 0; i < WDC_NREG; i++) {
		if (bus_space_subregion(wdr->cmd_iot, wdr->cmd_baseioh,
		    i * 4, 4, &wdr->cmd_iohs[i]) != 0) {
			aprint_error_dev(self,
			    "cannot split control register %d\n", i);
			goto err;
		}
	}

	wdr->data32iot = wdr->cmd_iot;
	wdr->data32ioh = wdr->cmd_iohs[wd_data];

	if (bus_space_subregion(wdr->cmd_iot, wdr->cmd_baseioh,
	    WDC_PB_AUXREG_OFFSET, WDC_PB_AUXREG_NPORTS, &wdr->ctl_ioh)
	    != 0) {
		aprint_error_dev(self,
		    "cannot split auxiliary registers\n");
		goto err;
	}

	/*
	 * One channel, up to two drives (internal connector and
	 * expansion bay), PIO only -- no DMA, no multiword DMA,
	 * no Ultra-DMA.
	 */
	sc->sc_wdcdev.sc_atac.atac_cap |= ATAC_CAP_DATA16;
	/*
	 * Own PIO loops instead of wdc_datain_pio (there a function call
	 * plus memcpy per 16-bit word). 32 bit: the 68030-like I/O bus
	 * splits a 32-bit access to the 16-bit port into two cycles
	 * (dynamic bus width, PBX). ata_probe_caps() reads IDENTIFY with
	 * 16 and 32 bits and uses 32 bits only if both are equal.
	 */
	/*
	 * Do not register 32-bit PIO: on real hardware slower or
	 * faulty (k40). The 32-bit read path exists only via
	 * sysctl hw.wdc_pb_pio=2 for testing (k44, 2026-12-19).
	 */
	/* Set datain_pio/dataout_pio only after wdcattach() (see below) */
	sc->sc_wdcdev.sc_atac.atac_pio_cap = 0;
	sc->sc_chanlist[0] = chp;
	sc->sc_wdcdev.sc_atac.atac_channels = sc->sc_chanlist;
	sc->sc_wdcdev.sc_atac.atac_nchannels = 1;
	sc->sc_wdcdev.wdc_maxdrives = 2;
	chp->ch_channel = 0;
	chp->ch_atac = &sc->sc_wdcdev.sc_atac;

	wdc_init_shadow_regs(wdr);

	aprint_normal("\n");

	/*
	 * Register level-sensitive interrupt before wdcattach(), so that the
	 * stage does not remain unattended.
	 */
	sc->sc_ih = intr_establish_xname(maa->maa_irq, IST_LEVEL, IPL_BIO,
	    wdcintr, chp, device_xname(self));
	if (sc->sc_ih == NULL) {
		aprint_error_dev(self, "cannot register interrupt %d\n",
		    maa->maa_irq);
		/* Without interrupt, only polling (polled I/O) remains. */
		sc->sc_wdcdev.sc_atac.atac_cap |= ATAC_CAP_NOIRQ;
	}

	/*
	 * Watchdog (real device 2026-12-18): IDE and TREX share the
	 * edge-triggered bus CA1. If the PC card loses
	 * the line, the disk's edge is lost, wd0 ran at 12 KB/s
	 * and "lost interrupt". Check 100 times per second if the
	 * Baboon flag is set, and then mark the interrupt as pending;
	 * it will be delivered on the next splx() at IPL_BIO.
	 */
	if (sc->sc_ih != NULL) {
		sc->sc_irq = maa->maa_irq;
		callout_init(&sc->sc_watchdog, 0);
		callout_setfunc(&sc->sc_watchdog, wdc_pb_watchdog, sc);
		callout_schedule(&sc->sc_watchdog, 1);
	}

	wdcattach(chp);

	/* wdcattach() has installed the standard routines: remember, own ones first */
	wdc_pb_std_in = sc->sc_wdcdev.datain_pio;
	wdc_pb_std_out = sc->sc_wdcdev.dataout_pio;
	sc->sc_wdcdev.datain_pio = wdc_pb_datain;
	sc->sc_wdcdev.dataout_pio = wdc_pb_dataout;

	{
		static struct sysctllog *log;
		sysctl_createv(&log, 0, NULL, NULL, CTLFLAG_READWRITE,
		    CTLTYPE_INT, "wdc_pb_pio",
		    SYSCTL_DESCR("IDE-PIO: 0 Standard, 1 fast 16-bit, 2 fast 32-bit"),
		    NULL, 0, &wdc_pb_pio, 0, CTL_HW, CTL_CREATE, CTL_EOL);
		sysctl_createv(&log, 0, NULL, NULL, CTLFLAG_READWRITE,
		    CTLTYPE_INT, "wdc_pb_timing",
		    SYSCTL_DESCR("Baboon IDE timing register (ROM: PIO0 0x485 .. PIO3/4 0x142)"),
		    wdc_pb_sysctl_timing, 0, NULL, 0, CTL_HW, CTL_CREATE, CTL_EOL);
	}
	return;

err:
	bus_space_unmap(wdr->cmd_iot, wdr->cmd_baseioh, WDC_PB_REG_NPORTS);
}
static void
wdc_pb_watchdog(void *arg)
{
	struct wdc_pb_softc *sc = arg;

	if (m2_baboon_pending(sc->sc_irq))
		pic_mark_pending(sc->sc_irq);
	callout_schedule(&sc->sc_watchdog, 1);
}

/*
 * Access data port directly: The handle is the virtual address in the
 * cache-locked, protected I/O window; read and write accesses
 * to it are executed by the 603e in program order. "stream" here means
 * without byte swapping, i.e., lhz/lwz or sth/stw like bus_space_*_stream_*.
 */
static void
wdc_pb_datain(struct ata_channel *chp, int flags, void *bf, size_t len)
{
	struct wdc_regs *wdr = CHAN_TO_WDC_REGS(chp);
	volatile uint16_t *p16 = (volatile uint16_t *)wdr->cmd_iohs[wd_data];
	uint8_t *b = bf;

	if (wdc_pb_pio == 0 && wdc_pb_std_in != NULL) {
		(*wdc_pb_std_in)(chp, flags & ~ATA_DRIVE_CAP32, bf, len);
		return;
	}
	if (wdc_pb_pio < 2)
		flags &= ~ATA_DRIVE_CAP32;

	if ((flags & ATA_DRIVE_CAP32) && ((uintptr_t)b & 3) == 0) {
		volatile uint32_t *p32 = (volatile uint32_t *)p16;
		uint32_t *d = (uint32_t *)b;

		for (; len >= 32; len -= 32, d += 8) {
			d[0] = *p32; d[1] = *p32; d[2] = *p32; d[3] = *p32;
			d[4] = *p32; d[5] = *p32; d[6] = *p32; d[7] = *p32;
		}
		for (; len >= 4; len -= 4)
			*d++ = *p32;
		b = (uint8_t *)d;
	}
	if (((uintptr_t)b & 1) == 0) {
		uint16_t *d = (uint16_t *)b;

		for (; len >= 16; len -= 16, d += 8) {
			d[0] = *p16; d[1] = *p16; d[2] = *p16; d[3] = *p16;
			d[4] = *p16; d[5] = *p16; d[6] = *p16; d[7] = *p16;
		}
		for (; len >= 2; len -= 2)
			*d++ = *p16;
		b = (uint8_t *)d;
	} else {
		for (; len >= 2; len -= 2, b += 2) {
			uint16_t v = *p16;
			memcpy(b, &v, 2);
		}
	}
	if (len > 0) {
		uint16_t v = *p16;
		memcpy(b, &v, 1);
	}
}

static void
wdc_pb_dataout(struct ata_channel *chp, int flags, void *bf, size_t len)
{
	struct wdc_regs *wdr = CHAN_TO_WDC_REGS(chp);
	volatile uint16_t *p16 = (volatile uint16_t *)wdr->cmd_iohs[wd_data];
	const uint8_t *b = bf;

	if (wdc_pb_pio < 3 && wdc_pb_std_out != NULL) {
		(*wdc_pb_std_out)(chp, flags & ~ATA_DRIVE_CAP32, bf, len);
		return;
	}
	if (wdc_pb_pio < 2)
		flags &= ~ATA_DRIVE_CAP32;

	if ((flags & ATA_DRIVE_CAP32) && ((uintptr_t)b & 3) == 0) {
		volatile uint32_t *p32 = (volatile uint32_t *)p16;
		const uint32_t *d = (const uint32_t *)b;

		for (; len >= 32; len -= 32, d += 8) {
			*p32 = d[0]; *p32 = d[1]; *p32 = d[2]; *p32 = d[3];
			*p32 = d[4]; *p32 = d[5]; *p32 = d[6]; *p32 = d[7];
		}
		for (; len >= 4; len -= 4)
			*p32 = *d++;
		b = (const uint8_t *)d;
	}
	if (((uintptr_t)b & 1) == 0) {
		const uint16_t *d = (const uint16_t *)b;

		for (; len >= 16; len -= 16, d += 8) {
			*p16 = d[0]; *p16 = d[1]; *p16 = d[2]; *p16 = d[3];
			*p16 = d[4]; *p16 = d[5]; *p16 = d[6]; *p16 = d[7];
		}
		for (; len >= 2; len -= 2)
			*p16 = *d++;
		b = (const uint8_t *)d;
	} else {
		for (; len >= 2; len -= 2, b += 2) {
			uint16_t v;
			memcpy(&v, b, 2);
			*p16 = v;
		}
	}
	if (len > 0) {
		uint16_t v = 0;
		memcpy(&v, b, 1);
		*p16 = v;
	}
	__asm volatile("eieio" ::: "memory");
}
