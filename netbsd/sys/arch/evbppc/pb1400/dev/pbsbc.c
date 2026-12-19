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
 * NCR 53C80 of the PowerBook 1400: machine-dependent part of the
 * MI driver dev/ic/ncr5380sbc.c ("pbsbc" on mainbus).
 *
 * The eight registers of the 53C80 are located at Base + i*0x10 (byte access),
 * Base is maa->maa_addr = PB_IO_BASE + PB_SCSI_OFS. A
 * 0x100-byte window is mapped; the register offsets are in sci_r0..sci_r7.
 *
 * Programmed I/O (PIO) only, no pseudo-DMA: all DMA hooks of the
 * MI driver remain NULL, and sc_min_dma_len is chosen large enough
 * so that the MI layer always selects PIO.
 *
 * Interrupt: level-triggered (pseudo-VIA2 bit, PB_IRQ_SCSI); the
 * line is handled by pic_m2.c. There is no separate ISR register as on mac68k
 * : ncr5380_intr is registered directly.
 *
 * Reference: dev/pci/nca_pci.c (same MI driver, bus_space-based)
 * and arch/mac68k/obio/sbc_obio.c (same chip in the PowerBook
 * 190/5300).
 */

#include <sys/cdefs.h>
__KERNEL_RCSID(0, "$NetBSD$");

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/bus.h>
#include <sys/device.h>
#include <sys/intr.h>
#include <sys/buf.h>

#include <dev/scsipi/scsi_all.h>
#include <dev/scsipi/scsipi_all.h>
#include <dev/scsipi/scsiconf.h>

#include <dev/ic/ncr5380reg.h>
#include <dev/ic/ncr5380var.h>

#include <arch/evbppc/pb1400/mainbus.h>

#define	PBSBC_REG_NPORTS	0x100	/* eight registers, step 0x10 */
#define	PBSBC_REG_STEP		0x10

/*
 * Threshold for the DMA comparison in the MI layer: large enough
 * so that PIO is always used (sc_dma_* is NULL anyway).
 */
#define	PBSBC_MIN_DMA_LEN	INT_MAX

static int	pbsbc_match(device_t, cfdata_t, void *);
static void	pbsbc_attach(device_t, device_t, void *);

CFATTACH_DECL_NEW(pbsbc, sizeof(struct ncr5380_softc),
    pbsbc_match, pbsbc_attach, NULL, NULL);

static int
pbsbc_match(device_t parent, cfdata_t match, void *aux)
{
	struct mainbus_attach_args *maa = aux;

	if (strcmp(maa->maa_name, "pbsbc") != 0)
		return 0;
	return 1;
}

static void
pbsbc_attach(device_t parent, device_t self, void *aux)
{
	struct ncr5380_softc *sc = device_private(self);
	struct mainbus_attach_args *maa = aux;
	bus_space_handle_t bh;

	sc->sc_dev = self;

	if (bus_space_map(maa->maa_bst, maa->maa_addr, PBSBC_REG_NPORTS,
	    0, &bh) != 0) {
		aprint_error_dev(self, "cannot map the registers\n");
		return;
	}
	sc->sc_regt = maa->maa_bst;
	sc->sc_regh = bh;

	/* Register i is located at Base + i * PBSBC_REG_STEP */
	sc->sci_r0 = 0 * PBSBC_REG_STEP;
	sc->sci_r1 = 1 * PBSBC_REG_STEP;
	sc->sci_r2 = 2 * PBSBC_REG_STEP;
	sc->sci_r3 = 3 * PBSBC_REG_STEP;
	sc->sci_r4 = 4 * PBSBC_REG_STEP;
	sc->sci_r5 = 5 * PBSBC_REG_STEP;
	sc->sci_r6 = 6 * PBSBC_REG_STEP;
	sc->sci_r7 = 7 * PBSBC_REG_STEP;

	/*
	 * CXD1180 variant, although the chip is a 53C80: The MI driver
	 * additionally checks the LST bit after setting SEL+BSY
	 * ("lost two"), and this chip sets LST if SEL is within the
	 * arbitration evaluation window - i.e. exactly when the
	 * driver itself just pulled SEL. See "XXX CXD1180 asserts LST
	 * here" in ncr5380sbc.c; therefore nca_pci.c (reference) also selects this
	 * variant. Without this: ncr5380_select() reports XS_BUSY on
	 * a free bus, and the XS_BUSY recovery in ncr5380_sched()
	 * terminates the command twice (ncr5380_reset_scsibus ->
	 * ncr5380_abort -> ... -> ncr5380_done, then the fallthrough
	 * again) - panic "ncr5380_done: state=idle".
	 */
	sc->sc_rev = NCR_VARIANT_CXD1180;

	/*
	 * PIO only, no pseudo-DMA: all DMA hooks remain NULL.
	 */
	sc->sc_pio_out = ncr5380_pio_out;
	sc->sc_pio_in = ncr5380_pio_in;
	sc->sc_dma_alloc = NULL;
	sc->sc_dma_free = NULL;
	sc->sc_dma_setup = NULL;
	sc->sc_dma_start = NULL;
	sc->sc_dma_poll = NULL;
	sc->sc_dma_eop = NULL;
	sc->sc_dma_stop = NULL;
	sc->sc_intr_on = NULL;
	sc->sc_intr_off = NULL;
	sc->sc_min_dma_len = PBSBC_MIN_DMA_LEN;

	/*
	 * No disconnects (simple) and no parity.
	 */
	sc->sc_no_disconnect = 0xff;
	sc->sc_parity_disable = 0xff;

	sc->sc_channel.chan_id = 7;	/* own SCSI-ID */
	sc->sc_adapter.adapt_minphys = minphys;

	aprint_normal("\n");

	/*
	 * Register level-triggered interrupt before ncr5380_attach(),
	 * so that the stage does not remain unattended.
	 */
	if (intr_establish_xname(maa->maa_irq, IST_LEVEL, IPL_BIO,
	    ncr5380_intr, sc, device_xname(self)) == NULL) {
		aprint_error_dev(self, "cannot register interrupt %d\n",
		    maa->maa_irq);
		/* Without interrupt, only polling (polled I/O) remains. */
		sc->sc_flags |= NCR5380_FORCE_POLLING;
	}

	ncr5380_attach(sc);
}