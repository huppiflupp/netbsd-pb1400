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
 * Zilog 85C30 (SCC) in the PowerBook 1400: machine-dependent part of the driver.
 *
 * The SCC is fixed at PB_IO_BASE + PB_SCC_OFS (0x50f04000) in the I/O window
 * of the Whitney and is already mapped 1:1 via the BATs (physical =
 * virtual). The driver still maps the registers with bus_space_map() and
 * accesses them via bus_space_read_1()/write_1().
 *
 * Channel A (channel 0 in NetBSD counting) is the serial port and thus
 * the console; channel B is channel 1. Both channels share the
 * interrupt level 4 of the M2 (PB_IRQ_SCC); therefore, only one registration
 * is done for the entire SCC; the MI layer distributes the work to both channels.
 *
 * Reference: arch/macppc/dev/zs.c -- same chip, there with Open Firmware.
 */

#include <sys/cdefs.h>
__KERNEL_RCSID(0, "$NetBSD$");

#include "opt_ddb.h"

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/bus.h>
#include <sys/device.h>
#include <sys/intr.h>
#include <sys/kernel.h>
#include <sys/proc.h>
#include <sys/tty.h>

#include <dev/ic/z8530reg.h>

#include <machine/z8530var.h>
#include <machine/cpu.h>
#include <powerpc/psl.h>

#ifdef DDB
#include <machine/db_machdep.h>
#include <ddb/db_active.h>
#include <ddb/db_extern.h>
#endif

#include <arch/evbppc/pb1400/pb1400var.h>
#include <arch/evbppc/pb1400/mainbus.h>

/* Default for the serial ports: 8N1, HUPCL. */
#define	ZS_DEF_CFLAG	(CREAD | CS8 | HUPCL)

/* Time constant of the baud rate generator for the standard baud rate. */
#define	ZS_DEF_TCONST	BPS_TO_TCONST(PB1400_SCC_CLK / 16, PB1400_CONSPEED)

/*
 * Initial states of the write registers. Channel A is already programmed by the
 * early console (dev/earlycons.c) during Attach; the values correspond to its
 * settings, so that the console does not go silent during the handover.
 */
static uint8_t zs_init_reg[16] = {
	0,					/* 0: CMD (reset etc.) */
	0,						/* 1: no interrupts yet */
	0,					/* 2: Interrupt vector */
	ZSWR3_RX_8 | ZSWR3_RX_ENABLE,		/* 3: Rx 8 Bit, Rx on */
	ZSWR4_CLK_X16 | ZSWR4_ONESB,		/* 4: x16, 1 stop bit */
	ZSWR5_TX_8 | ZSWR5_TX_ENABLE,		/* 5: Tx 8 Bit */
	0,					/* 6: TXSYNC/SYNCLO */
	0,					/* 7: RXSYNC/SYNCHI */
	0,						/* 8: Alias to the data register */
	ZSWR9_MASTER_IE,				/* 9: SCC interrupts on */
	0,					/*10: further Tx/Rx control bits */
	ZSWR11_TXCLK_BAUD | ZSWR11_RXCLK_BAUD,	/*11: Clock from the BRG */
	ZS_DEF_TCONST & 0xff,			/*12: BAUDLO */
	(ZS_DEF_TCONST >> 8) & 0xff,		/*13: BAUDHI */
	ZSWR14_BAUD_ENA,				/*14: BRG on, source RTxC */
	ZSWR15_BREAK_IE,			/*15: Break reports interrupt */
};

/* For zs_abort: the channel to which the console is attached. */
static struct zs_chanstate *zs_console_cs;

static int	zsc_match(device_t, cfdata_t, void *);
static void	zsc_attach(device_t, device_t, void *);
static int	zsc_print(void *, const char *);

CFATTACH_DECL_NEW(zsc, sizeof(struct zsc_softc),
    zsc_match, zsc_attach, NULL, NULL);

static int zsc_attached;

int	zshard(void *);
void	zssoft(void *);

static int
zsc_match(device_t parent, cfdata_t match, void *aux)
{
	struct mainbus_attach_args *maa = aux;

	if (strcmp(maa->maa_name, "zsc") != 0)
		return 0;

	/* The SCC is built-in, one driver is sufficient. */
	if (zsc_attached)
		return 0;

	return 1;
}

static void
zsc_attach(device_t parent, device_t self, void *aux)
{
	struct zsc_softc *zsc = device_private(self);
	struct mainbus_attach_args *maa = aux;
	struct zsc_attach_args zsc_args;
	struct xzs_chanstate *xcs;
	struct zs_chanstate *cs;
	int channel, s, error;

	zsc_attached = 1;
	zsc->zsc_dev = self;
	zsc->sc_iot = maa->maa_bst;

	error = bus_space_map(zsc->sc_iot, maa->maa_addr, PB_SCC_REG_SIZE, 0,
	    &zsc->sc_ioh);
	if (error != 0) {
		aprint_error(": cannot map the registers (error %d)\n",
		    error);
		return;
	}
	aprint_normal("\n");

	/*
	 * Create software state per channel.
	 */
	for (channel = 0; channel < 2; channel++) {
		xcs = &zsc->sc_xcs[channel];
		cs = XZS_TO_CS(xcs);
		zsc->zsc_cs[channel] = cs;

		xcs->xzs_zsc = zsc;
		xcs->xzs_csr_ofs = (channel == 0) ?
		    PB_SCC_CH_A_CSR : PB_SCC_CH_B_CSR;
		xcs->xzs_data_ofs = (channel == 0) ?
		    PB_SCC_CH_A_DATA : PB_SCC_CH_B_DATA;

		zs_lock_init(cs);
		cs->cs_channel = channel;
		cs->cs_private = NULL;
		cs->cs_ops = &zsops_null;

		memcpy(cs->cs_creg, zs_init_reg, sizeof(cs->cs_creg));
		memcpy(cs->cs_preg, zs_init_reg, sizeof(cs->cs_preg));

		/* Clock of the baud rate generator: RTxC divided by 16. */
		cs->cs_brg_clk = PB1400_SCC_CLK / 16;
		cs->cs_defspeed = zs_get_speed(cs);
		cs->cs_defcflag = ZS_DEF_CFLAG;

		/* Matches cs_defcflag (without -crtscts). */
		cs->cs_rr0_dcd = ZSRR0_DCD;
		cs->cs_rr0_cts = 0;
		cs->cs_wr5_dtr = ZSWR5_DTR;
		cs->cs_wr5_rts = 0;

		if (channel == 0)
			zs_console_cs = cs;
	}

	/*
	 * Register interrupts before the child drivers: their Attach writes the
	 * master enable (WR9) of the SCC, from then on level 4 may run. Without
	 * handler, the level-controlled stage remains stuck and hangs
	 * the interrupt dispatcher in an infinite loop.
	 */
	zsc->sc_si = softint_establish(SOFTINT_SERIAL, zssoft, zsc);
	if (zsc->sc_si == NULL) {
		aprint_error_dev(self,
		    "cannot create the software interrupt\n");
		return;
	}

	zsc->sc_ih = intr_establish_xname(PB_IRQ_SCC, IST_LEVEL, IPL_SERIAL,
	    zshard, zsc, device_xname(self));
	if (zsc->sc_ih == NULL) {
		aprint_error_dev(self, "cannot register interrupt %d\n",
		    PB_IRQ_SCC);
		return;
	}

	/*
	 * Search for child driver (zstty) per channel; its Attach configures the
	 * hardware.
	 */
	for (channel = 0; channel < 2; channel++) {
		zsc_args.channel = channel;
		zsc_args.consdev = NULL;
		zsc_args.hwflags = (channel == 0) ? ZS_HWFLAG_CONSOLE : 0;
		cs = zsc->zsc_cs[channel];

		if (!config_found(self, &zsc_args, zsc_print, CFARGS_NONE) &&
		    channel != 0) {
			/*
			 * No driver found: reset channel. Channel A
			 * remains untouched, otherwise we lose the
			 * early console.
			 */
			s = splzs();
			zs_write_reg(cs, 9, ZSWR9_B_RESET);
			splx(s);
		}
	}

	/*
	 * Interrupt vector and interrupt master enable: both channels affect
	 * them, so write to channel A.
	 */
	cs = zsc->zsc_cs[0];
	s = splzs();
	zs_write_reg(cs, 2, zs_init_reg[2]);
	zs_write_reg(cs, 9, zs_init_reg[9]);
	splx(s);
}

static int
zsc_print(void *aux, const char *name)
{
	struct zsc_attach_args *args = aux;

	if (name != NULL)
		aprint_normal("%s: ", name);

	if (args->channel != -1)
		aprint_normal(" channel %d", args->channel);

	return UNCONF;
}

/*
 * Level 4 hard interrupt. The MI layer processes both channels, here
 * the follow-up work goes to the software interrupt.
 */
int
zshard(void *arg)
{
	struct zsc_softc *zsc = arg;
	int handled;

	handled = zsc_intr_hard(zsc);
	if (handled == 0) {
		/*
		 * No channel reports anything in RR3. To prevent the shared
		 * level from deadlocking, the SCC interrupt output
		 * is reset.
		 */
		zs_write_csr(zsc->zsc_cs[0], ZSWR0_CLR_INTR);
	}
	if (zsc->zsc_cs[0]->cs_softreq || zsc->zsc_cs[1]->cs_softreq)
		softint_schedule(zsc->sc_si);

	return handled;
}

/*
 * Software interrupt: perform the deferred work from the channels.
 */
void
zssoft(void *arg)
{
	struct zsc_softc *zsc = arg;

	zsc_intr_soft(zsc);
}

/*
 * Current baud rate of a channel, determined from the time constant of the
 * Baud rate generator. Registers 12 and 13 are read-only; if chip 0 reports
 * the standard baud rate of the early console, use it.
 */
int
zs_get_speed(struct zs_chanstate *cs)
{
	int tconst, speed;

	tconst = zs_read_reg(cs, 12);
	tconst |= zs_read_reg(cs, 13) << 8;
	if (tconst <= 0)
		return PB1400_CONSPEED;

	speed = TCONST_TO_BPS(cs->cs_brg_clk, tconst);
	return speed > 0 ? speed : PB1400_CONSPEED;
}

/*
 * Set baud rate. The SCC has no switchable clock sources: the
 * baud rate generator always runs from RTxC; Tx and Rx derive their clock from
 * the generator -- just like the early console.
 */
int
zs_set_speed(struct zs_chanstate *cs, int bps)
{
	int tc, s;

	if (bps == 0)
		return 0;

	tc = BPS_TO_TCONST(cs->cs_brg_clk, bps);
	if (tc < 0 || tc > 0xffff)
		return EINVAL;

	s = splzs();
	cs->cs_preg[4] = ZSWR4_CLK_X16;
	cs->cs_preg[11] = ZSWR11_RXCLK_BAUD | ZSWR11_TXCLK_BAUD;
	cs->cs_preg[14] = ZSWR14_BAUD_ENA;	/* BRG on, source RTxC */
	cs->cs_preg[12] = tc & 0xff;
	cs->cs_preg[13] = (tc >> 8) & 0xff;
	splx(s);

	/* The caller writes the pending registers. */
	return 0;
}

/*
 * Modem control lines and flow control. The hardware
 * flow control of the SCC is unusable: if Carrier drops, the
 * receiver is disabled, and if CTS drops, the sender stops mid-
 * character. Therefore, HFC is never set; instead, CTS is monitored
 * via the status interrupt (handled by the MI layer).
 */
int
zs_set_modes(struct zs_chanstate *cs, int cflag)
{
	int s;

	if ((cflag & CDTRCTS) && (cflag & (CRTSCTS | MDMBUF)))
		return EINVAL;

	s = splzs();
	if ((cflag & (CLOCAL | MDMBUF)) != 0)
		cs->cs_rr0_dcd = 0;
	else
		cs->cs_rr0_dcd = ZSRR0_DCD;

	if ((cflag & CRTSCTS) != 0) {
		cs->cs_wr5_dtr = ZSWR5_DTR;
		cs->cs_wr5_rts = 0;
		cs->cs_rr0_cts = ZSRR0_CTS;
	} else if ((cflag & CDTRCTS) != 0) {
		cs->cs_wr5_dtr = 0;
		cs->cs_wr5_rts = ZSWR5_DTR;
		cs->cs_rr0_cts = ZSRR0_CTS;
	} else if ((cflag & MDMBUF) != 0) {
		cs->cs_wr5_dtr = 0;
		cs->cs_wr5_rts = ZSWR5_DTR;
		cs->cs_rr0_cts = ZSRR0_DCD;
	} else {
		cs->cs_wr5_dtr = ZSWR5_DTR;
		cs->cs_wr5_rts = 0;
		cs->cs_rr0_cts = 0;
	}
	splx(s);

	/* The caller writes the pending registers. */
	return 0;
}

/*
 * User request to enter the kernel debugger (Break on console).
 */
void
zs_abort(void)
{
	struct zs_chanstate *cs = zs_console_cs;
	int rr0;

	if (cs == NULL)
		return;

	/* Wait until the Break is over. XXX - limit wait time? */
	do {
		rr0 = zs_read_csr(cs);
	} while (rr0 & ZSRR0_BREAK);

#if defined(DDB)
	if (!db_active)
		Debugger();
#endif
}

/********************************************************
 * Register access
 *
 * A register number is written to the control register, then the register
 * is read or written through it; data goes through the
 * data register.
 ********************************************************/

uint8_t
zs_read_reg(struct zs_chanstate *cs, uint8_t reg)
{
	struct xzs_chanstate *xcs = CS_TO_XZS(cs);
	struct zsc_softc *zsc = xcs->xzs_zsc;
	register_t msr = mfmsr();
	uint8_t val;

	/* Pointer + access must be uninterruptible: pic_m2.c writes WR9 in interrupt */
	mtmsr(msr & ~PSL_EE);
	bus_space_write_1(zsc->sc_iot, zsc->sc_ioh, xcs->xzs_csr_ofs, reg);
	val = bus_space_read_1(zsc->sc_iot, zsc->sc_ioh, xcs->xzs_csr_ofs);
	mtmsr(msr);
	return val;
}

void
zs_write_reg(struct zs_chanstate *cs, uint8_t reg, uint8_t val)
{
	struct xzs_chanstate *xcs = CS_TO_XZS(cs);
	struct zsc_softc *zsc = xcs->xzs_zsc;
	register_t msr = mfmsr();

	mtmsr(msr & ~PSL_EE);
	bus_space_write_1(zsc->sc_iot, zsc->sc_ioh, xcs->xzs_csr_ofs, reg);
	bus_space_write_1(zsc->sc_iot, zsc->sc_ioh, xcs->xzs_csr_ofs, val);
	mtmsr(msr);
}

uint8_t
zs_read_csr(struct zs_chanstate *cs)
{
	struct xzs_chanstate *xcs = CS_TO_XZS(cs);
	struct zsc_softc *zsc = xcs->xzs_zsc;

	return bus_space_read_1(zsc->sc_iot, zsc->sc_ioh, xcs->xzs_csr_ofs);
}

void
zs_write_csr(struct zs_chanstate *cs, uint8_t val)
{
	struct xzs_chanstate *xcs = CS_TO_XZS(cs);
	struct zsc_softc *zsc = xcs->xzs_zsc;

	bus_space_write_1(zsc->sc_iot, zsc->sc_ioh, xcs->xzs_csr_ofs, val);
}

uint8_t
zs_read_data(struct zs_chanstate *cs)
{
	struct xzs_chanstate *xcs = CS_TO_XZS(cs);
	struct zsc_softc *zsc = xcs->xzs_zsc;

	return bus_space_read_1(zsc->sc_iot, zsc->sc_ioh, xcs->xzs_data_ofs);
}

void
zs_write_data(struct zs_chanstate *cs, uint8_t val)
{
	struct xzs_chanstate *xcs = CS_TO_XZS(cs);
	struct zsc_softc *zsc = xcs->xzs_zsc;

	bus_space_write_1(zsc->sc_iot, zsc->sc_ioh, xcs->xzs_data_ofs, val);
}
