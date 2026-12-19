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
 * TREX PCMCIA controller for the PowerBook 1400 (also 190/5300).
 *
 * Apple never documented TREX; the register model follows the old
 * Linux driver (T. Lindgren, 2003) -- see docs/HARDWARE.md of the
 * pb1400 project. The register block is located at
 * 0x50f1c000 + 0x10*s for each socket s (0 or 1) and is only used
 *
 *   +0x1 CFG     Bit 5: Attribute memory instead of common memory in
 *                the memory window; Bit 2: Card IRQ to INTSTAT;
 *                Bit 0,3,4: required for operation; Bit 1: DO NOT set
 *                (socket off). Turn on: 0x1d.
 *   +0x2 POWER   Bit 1: Power on. Turn on: 0x02 (1 ms after CFG).
 *   +0x3 READY   Write 0xff = Acknowledge.
 *   +0x5 STATUS  Bit 0+1: Card ready; Bit 2/3: CD1/CD2 (active low,
 *                both 0 = card inserted). Write 0xff = Acknowledge.
 *   +0x9 INTSTAT Bit 2: Status change (insertion/removal, power);
 *                Bit 4: Card requests interrupt.
 *                Write 0 = Clear status change.
 *
 * Window per socket (physical): Socket 0 from 0x80000000, Socket 1 from
 * 0x88000000. Each has a 64 MB memory window (depending on CFG bit 5, attribute
 * or common memory) and 64 MB I/O space at +0x4000000. The
 * windows are visible via pb1400_le_tag (Little Endian): the
 * 16-bit registers of the cards arrive correctly; card byte n is at
 * window address n.
 *
 * A shared, level-sensitive interrupt for both sockets
 * (PB_IRQ_TREX). trex_intr distributes the card handlers and acknowledges
 * status changes; the event thread checks STATUS (CD1/CD2) and attaches
 * cards or detaches them.
 *
 * Model: arch/mips/alchemy/dev/aupcmcia.c -- same structure (fixed
 * window per socket, event thread for insertion/removal).
 */

#include <sys/cdefs.h>
__KERNEL_RCSID(0, "$NetBSD$");

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/bus.h>
#include <sys/device.h>
#include <sys/errno.h>
#include <sys/intr.h>
#include <sys/kthread.h>
#include <sys/callout.h>

#include <dev/pcmcia/pcmciareg.h>
#include <dev/pcmcia/pcmciavar.h>
#include <dev/pcmcia/pcmciachip.h>

#include <arch/evbppc/pb1400/pb1400var.h>
#include <arch/evbppc/pb1400/mainbus.h>

/*
 * Registers (byte accesses), socket s at maa_addr + 0x10*s
 */
#define	TREX_IOMAGIC		0x54524558	/* "TREX", see ts_iomagic */
#define	TREX_REG_CFG		0x01
#define	TREX_CFG_ON		0x19	/* Bit 0,3,4; Bit 1 (socket off) off; Bit 2 only with handler */
#define	TREX_CFG_CARDIRQ	0x04	/* Card IRQ to INTSTAT Bit 4 */
#define	TREX_CFG_ATTR		0x20	/* Attribute memory instead of common memory */
#define	TREX_REG_POWER		0x02
#define	TREX_POWER_ON		0x02
#define	TREX_REG_READY		0x03	/* Write 0xff = acknowledge */
#define	TREX_REG_STATUS		0x05
#define	TREX_REG_ACK4		0x04	/* unknown; Linux writes 0xff on power-on */
#define	TREX_REG_ACK7		0x07	/* unknown; Linux: 0 per interrupt, 0xff on power-on */
#define	TREX_STATUS_READY	0x03	/* Bit 0+1: Card ready */
#define	TREX_STATUS_CD		0x0c	/* Bit 2/3: CD1/CD2, 0 = card inserted */
#define	TREX_REG_INTSTAT	0x09
#define	TREX_INTSTAT_CHANGE	0x04	/* Status change (insertion/removal) */
/*
 * Card IRQ: on real hardware bit 6 (0x40), photo 2026-12-18 (INTSTAT 40/40 with
 * Ethernet and CF card, without handler -> storm). Bit 4 came from the
 * Linux template/MAME and remains for safety.
 */
#define	TREX_INTSTAT_CARD	0x50

#define	TREX_REGSIZE		0x20	/* Register block, step 0x10 per socket */
#define	TREX_NSOCKETS		2

/*
 * Window per socket (physical)
 */
#define	TREX_MEMBASE(s)		(0x80000000u + ((s) * 0x08000000u))
#define	TREX_MEMSIZE		0x04000000	/* Memory window */
#define	TREX_IOOFS		0x04000000	/* I/O space in window */
#define	TREX_IOFIRST		0x300	/* first free I/O address */

#define	TREX_NMEMWINS		16	/* simultaneous memory mappings per socket */

struct trex_memwin {
	struct pcmcia_mem_handle *tm_pcmh;
	bool tm_attr;		/* attribute memory (instead of common) */
};

struct trex_socket {
	struct trex_softc *ts_sc;
	int ts_num;
	device_t ts_pcmcia;	/* pcmciabus device (pcmcia), 0 if not configured */
	bool ts_attached;	/* card inserted (event thread) */
	int (*ts_intr)(void *);	/* card handler, 0 if none */
	void *ts_intrarg;
	struct callout ts_poll;	/* poll card handler (see trex_poll) */
	u_long ts_pollhits;	/* polls where the handler did something */
	u_long ts_polls;	/* polls total */
	int ts_attrmaps;	/* open attribute memory mappings */
	bus_addr_t ts_io;	/* next free I/O address */
	struct trex_memwin ts_wins[TREX_NMEMWINS];
	int ts_last_status;		/* diagnostics */
	bool ts_iodump;			/* diagnostics: show registers once */
	/*
	 * Shadow copy of CFG.  On real hardware, power-on (POWER) clears
	 * CFG bit 0; a read-modify-write would never have set it again
	 * -> attribute memory read only 00, "bogus CIS"
	 * (log 2026-12-18: CFG 18 instead of 19).
	 */
	uint8_t ts_cfg;
	/*
	 * Own tag for attribute memory: every access sets CFG bit 5
	 * only for its duration (see trex_attr_*).
	 */
	struct powerpc_bus_space ts_attrtag;
	/*
	 * Own tag for the I/O space: 16-bit write accesses depending on
	 * ts_iomode (see trex_io_mode).  Signature ts_iomagic.
	 */
	struct powerpc_bus_space ts_iotag;
	uint32_t ts_iomagic;
	int ts_iomode;
};

struct trex_softc {
	device_t sc_dev;
	pcmcia_chipset_tag_t sc_pct;
	bus_space_tag_t sc_bst;		/* register block (Big-Endian tag) */
	bus_space_handle_t sc_ioh;
	void *sc_ih;
	int sc_irq;
	int sc_wake;			/* event thread: bitmask per socket */
	lwp_t *sc_thread;
	struct trex_socket sc_socket[TREX_NSOCKETS];
	u_int sc_nintr, sc_nempty;	/* diagnostics interrupt storm */
};

static int	trex_match(device_t, cfdata_t, void *);
static void	trex_attach(device_t, device_t, void *);
static int	trex_print(void *, const char *);

static void	trex_event_thread(void *);
static int	trex_intr(void *);

static void	trex_reg_write(struct trex_socket *, int reg, uint8_t val);
static uint8_t	trex_reg_read(struct trex_socket *, int reg);
static void	trex_cfg_set(struct trex_socket *, uint8_t bits);
static void	trex_cfg_clear(struct trex_socket *, uint8_t bits);

/* Chip functions for the MI part (pcmcia) */
static int	trex_mem_alloc(pcmcia_chipset_handle_t, bus_size_t,
		    struct pcmcia_mem_handle *);
static void	trex_mem_free(pcmcia_chipset_handle_t,
		    struct pcmcia_mem_handle *);
static int	trex_mem_map(pcmcia_chipset_handle_t, int, bus_addr_t,
		    bus_size_t, struct pcmcia_mem_handle *, bus_size_t *,
		    int *);
static void	trex_mem_unmap(pcmcia_chipset_handle_t, int);
static int	trex_io_alloc(pcmcia_chipset_handle_t, bus_addr_t, bus_size_t,
		    bus_size_t, struct pcmcia_io_handle *);
static void	trex_io_free(pcmcia_chipset_handle_t,
		    struct pcmcia_io_handle *);
static int	trex_io_map(pcmcia_chipset_handle_t, int, bus_addr_t,
		    bus_size_t, struct pcmcia_io_handle *, int *);
static void	trex_io_unmap(pcmcia_chipset_handle_t, int);
static void	*trex_intr_establish(pcmcia_chipset_handle_t,
		    struct pcmcia_function *, int, int (*)(void *), void *);
static void	trex_intr_disestablish(pcmcia_chipset_handle_t, void *);
static bool	trex_shutdown(device_t, int);
static void	trex_socket_enable(pcmcia_chipset_handle_t);
static void	trex_socket_disable(pcmcia_chipset_handle_t);
static void	trex_socket_settype(pcmcia_chipset_handle_t, int);

static struct pcmcia_chip_functions trex_functions = {
	trex_mem_alloc,
	trex_mem_free,
	trex_mem_map,
	trex_mem_unmap,

	trex_io_alloc,
	trex_io_free,
	trex_io_map,
	trex_io_unmap,

	trex_intr_establish,
	trex_intr_disestablish,

	trex_socket_enable,
	trex_socket_disable,
	trex_socket_settype,
};

CFATTACH_DECL_NEW(trex, sizeof(struct trex_softc),
    trex_match, trex_attach, NULL, NULL);

static uint16_t	trex_io_read_2(bus_space_tag_t, bus_space_handle_t,
		    bus_size_t);
static void	trex_io_write_2(bus_space_tag_t, bus_space_handle_t,
		    bus_size_t, uint16_t);
static uint8_t	trex_attr_read_1(bus_space_tag_t, bus_space_handle_t,
		    bus_size_t);
static uint16_t	trex_attr_read_2(bus_space_tag_t, bus_space_handle_t,
		    bus_size_t);
static void	trex_attr_write_1(bus_space_tag_t, bus_space_handle_t,
		    bus_size_t, uint8_t);
static void	trex_attr_write_2(bus_space_tag_t, bus_space_handle_t,
		    bus_size_t, uint16_t);


static int
trex_match(device_t parent, cfdata_t match, void *aux)
{
	struct mainbus_attach_args *maa = aux;

	if (strcmp(maa->maa_name, "trex") != 0)
		return 0;

	return 1;
}

static int
trex_print(void *aux, const char *pnp)
{
	struct pcmciabus_attach_args *paa = aux;
	struct trex_socket *ts = paa->pch;

	if (pnp != NULL)
		aprint_normal(" socket %d", ts->ts_num);

	return UNCONF;
}

static void
trex_attach(device_t parent, device_t self, void *aux)
{
	struct trex_softc *sc = device_private(self);
	struct mainbus_attach_args *maa = aux;
	struct trex_socket *ts;
	struct pcmciabus_attach_args paa;
	int i;

	sc->sc_dev = self;
	sc->sc_bst = maa->maa_bst;
	sc->sc_irq = maa->maa_irq;

	if (bus_space_map(sc->sc_bst, maa->maa_addr, TREX_REGSIZE, 0,
	    &sc->sc_ioh) != 0) {
		aprint_error_dev(self, "cannot map registers\n");
		return;
	}

	aprint_normal(": TREX PCMCIA, %d sockets\n", TREX_NSOCKETS);
	aprint_naive("\n");

	sc->sc_pct = (pcmcia_chipset_tag_t) &trex_functions;

	for (i = 0; i < TREX_NSOCKETS; i++) {
		ts = &sc->sc_socket[i];
		ts->ts_sc = sc;
		ts->ts_num = i;
		callout_init(&ts->ts_poll, 0);
		ts->ts_io = TREX_IOFIRST;
		ts->ts_last_status = -1;
		ts->ts_cfg = trex_reg_read(ts, TREX_REG_CFG);	/* state from Mac OS */
		ts->ts_iotag = pb1400_le_tag;
		ts->ts_iotag.pbs_scalar.pbss_read_2 = trex_io_read_2;
		ts->ts_iotag.pbs_scalar.pbss_write_2 = trex_io_write_2;
		ts->ts_iomagic = TREX_IOMAGIC;
		ts->ts_iomode = 0;
		ts->ts_attrtag = pb1400_le_tag;
		ts->ts_attrtag.pbs_scalar.pbss_read_1 = trex_attr_read_1;
		ts->ts_attrtag.pbs_scalar.pbss_read_2 = trex_attr_read_2;
		ts->ts_attrtag.pbs_scalar.pbss_write_1 = trex_attr_write_1;
		ts->ts_attrtag.pbs_scalar.pbss_write_2 = trex_attr_write_2;

		paa.paa_busname = "pcmcia";
		paa.pct = sc->sc_pct;
		paa.pch = (pcmcia_chipset_handle_t) ts;

		ts->ts_pcmcia = config_found(self, &paa, trex_print,
		    CFARGS(.iattr = "pcmciabus"));
	}

	/*
	 * Shared level-controlled interrupt: trex_intr distributes the
	 * card handlers and acknowledges status changes.
	 */
	sc->sc_ih = intr_establish_xname(sc->sc_irq, IST_LEVEL, IPL_NET,
	    trex_intr, sc, device_xname(self));
	if (sc->sc_ih == NULL)
		aprint_error_dev(self, "cannot register interrupt %d\n",
		    sc->sc_irq);

	/* Detect cards already inserted at boot */
	sc->sc_wake = (1 << TREX_NSOCKETS) - 1;

	if (kthread_create(PRI_NONE, 0, NULL, trex_event_thread, sc,
	    &sc->sc_thread, "%s", device_xname(self)) != 0)
		panic("%s: cannot create event thread",
		    device_xname(self));

	if (!pmf_device_register1(self, NULL, NULL, trex_shutdown))
		aprint_error_dev(self, "cannot register shutdown handler\n");
}

/*
 * Before restart/shutdown: both sockets powered off, CFG as after
 * power-on.  Real hardware 2026-12-18: after "reboot" Mac OS ejected
 * CF card ejected, presumably because it was still powered on in I/O mode
 * (Mac OS only recognizes it freshly after power-on).
 */
static bool
trex_shutdown(device_t self, int how)
{
	struct trex_softc *sc = device_private(self);
	struct trex_socket *ts;
	int i;

	for (i = 0; i < TREX_NSOCKETS; i++) {
		ts = &sc->sc_socket[i];
		ts->ts_intr = NULL;
		trex_reg_write(ts, TREX_REG_POWER, 0);
		ts->ts_cfg = 0;
		trex_reg_write(ts, TREX_REG_CFG, 0);
		trex_reg_write(ts, TREX_REG_INTSTAT, 0);
	}
	delay(500000);		/* let cards discharge */
	return true;
}

/*
 * Register accesses (byte), socket s at base + 0x10*s
 */
static void
trex_reg_write(struct trex_socket *ts, int reg, uint8_t val)
{
	struct trex_softc *sc = ts->ts_sc;

	bus_space_write_1(sc->sc_bst, sc->sc_ioh, ts->ts_num * 0x10 + reg,
	    val);
}

static uint8_t
trex_reg_read(struct trex_socket *ts, int reg)
{
	struct trex_softc *sc = ts->ts_sc;

	return bus_space_read_1(sc->sc_bst, sc->sc_ioh,
	    ts->ts_num * 0x10 + reg);
}

static void
trex_cfg_set(struct trex_socket *ts, uint8_t bits)
{

	ts->ts_cfg |= bits;
	trex_reg_write(ts, TREX_REG_CFG, ts->ts_cfg);
}

static void
trex_cfg_clear(struct trex_socket *ts, uint8_t bits)
{

	ts->ts_cfg &= ~bits;
	trex_reg_write(ts, TREX_REG_CFG, ts->ts_cfg);
}

/*
 * Attribute memory.  CFG bit 5 switches the memory window to
 * attribute memory (REG#).  If it remains set while the card
 * is configured (NetBSD leaves the CCR window open), on
 * real hardware the card's I/O accesses do not reach: the CF card was
 * als wdc2 found, but no drive on atabus2 (photo 2026-12-18).
 * The Linux template also resets the bit after the attribute access
 * Therefore, each individual access to attribute memory here
 * sets the bit only for its duration.
 */
static inline struct trex_socket *
trex_attr_ts(bus_space_tag_t t)
{
	return (struct trex_socket *)((uintptr_t)t -
	    offsetof(struct trex_socket, ts_attrtag));
}

static inline int
trex_attr_on(struct trex_socket *ts)
{
	int s = splhigh();

	trex_cfg_set(ts, TREX_CFG_ATTR);
	__asm volatile("eieio; sync");
	return s;
}

static inline void
trex_attr_off(struct trex_socket *ts, int s)
{
	__asm volatile("eieio; sync");
	trex_cfg_clear(ts, TREX_CFG_ATTR);
	splx(s);
}

static uint8_t
trex_attr_read_1(bus_space_tag_t t, bus_space_handle_t h, bus_size_t o)
{
	struct trex_socket *ts = trex_attr_ts(t);
	int s = trex_attr_on(ts);
	uint8_t v = bus_space_read_1(&pb1400_le_tag, h, o);

	trex_attr_off(ts, s);
	return v;
}

static uint16_t
trex_attr_read_2(bus_space_tag_t t, bus_space_handle_t h, bus_size_t o)
{
	struct trex_socket *ts = trex_attr_ts(t);
	int s = trex_attr_on(ts);
	uint16_t v = bus_space_read_2(&pb1400_le_tag, h, o);

	trex_attr_off(ts, s);
	return v;
}

static void
trex_attr_write_1(bus_space_tag_t t, bus_space_handle_t h, bus_size_t o,
    uint8_t v)
{
	struct trex_socket *ts = trex_attr_ts(t);
	int s = trex_attr_on(ts);

	bus_space_write_1(&pb1400_le_tag, h, o, v);
	trex_attr_off(ts, s);
}

static void
trex_attr_write_2(bus_space_tag_t t, bus_space_handle_t h, bus_size_t o,
    uint16_t v)
{
	struct trex_socket *ts = trex_attr_ts(t);
	int s = trex_attr_on(ts);

	bus_space_write_2(&pb1400_le_tag, h, o, v);
	trex_attr_off(ts, s);
}


static inline struct trex_socket *
trex_io_ts(bus_space_tag_t t)
{
	return (struct trex_socket *)((uintptr_t)t -
	    offsetof(struct trex_socket, ts_iotag));
}

/*
 * 16-bit I/O accesses. Mode 0: Little-Endian halfword (sthbrx/lhbrx, as
 * before); 1: two byte accesses, low address first; 2: two byte accesses,
 * high address first; 3: big-endian halfword.  Which one is right on real
 * hardware is tested by if_ep_pcmcia by switching windows (3C574, 2026-12-18:
 * writing TX_AVAIL_THRESH read back 0xa602 instead of 0x7ff).
 */
static uint16_t
trex_io_read_2(bus_space_tag_t t, bus_space_handle_t h, bus_size_t o)
{
	struct trex_socket *ts = trex_io_ts(t);

	switch (ts->ts_iomode) {
	case 1:
	case 2:
		return bus_space_read_1(&pb1400_le_tag, h, o) |
		    (bus_space_read_1(&pb1400_le_tag, h, o + 1) << 8);
	case 3:
		return bus_space_read_2(&pb1400_mem_tag, h, o);
	default:
		return bus_space_read_2(&pb1400_le_tag, h, o);
	}
}

static void
trex_io_write_2(bus_space_tag_t t, bus_space_handle_t h, bus_size_t o,
    uint16_t v)
{
	struct trex_socket *ts = trex_io_ts(t);

	switch (ts->ts_iomode) {
	case 1:
		bus_space_write_1(&pb1400_le_tag, h, o, v & 0xff);
		bus_space_write_1(&pb1400_le_tag, h, o + 1, v >> 8);
		break;
	case 2:
		bus_space_write_1(&pb1400_le_tag, h, o + 1, v >> 8);
		bus_space_write_1(&pb1400_le_tag, h, o, v & 0xff);
		break;
	case 3:
		bus_space_write_2(&pb1400_mem_tag, h, o, v);
		break;
	default:
		bus_space_write_2(&pb1400_le_tag, h, o, v);
		break;
	}
}

/* for card drivers: set the mode, -1 if t is not a TREX I/O tag */
int
trex_io_mode(bus_space_tag_t t, int iomode)
{
	struct trex_socket *ts = trex_io_ts(t);

	if (ts->ts_iomagic != TREX_IOMAGIC)
		return -1;
	ts->ts_iomode = iomode;
	return 0;
}

/*
 * Shared interrupt: read INTSTAT per socket.  Bit 4 (card requests an
 * interrupt) with a card handler present -> call the card handler.
 * Bit 2 (status change) -> write 0 to INTSTAT, acknowledge READY and STATUS
 * with 0xff, wake the event thread.
 */
static int
trex_intr(void *arg)
{
	struct trex_softc *sc = arg;
	struct trex_socket *ts;
	int intstat, handled = 0;
	int i;

	for (i = 0; i < TREX_NSOCKETS; i++) {
		ts = &sc->sc_socket[i];
		intstat = trex_reg_read(ts, TREX_REG_INTSTAT);
		/*
		 * On every interrupt, acknowledge INTSTAT and register +7 with 0
		 * for every socket before the card driver runs (like the Linux
		 * driver).  Without this, on real hardware the card interrupt came
		 * only once or as a permanent storm: the 3C574 sent DHCP requests,
		 * the replies never arrived.  If the card keeps requesting, TREX
		 * sets the bit again.
		 * (Diagnosed on real hardware 2026-12-18.)
		 */
		trex_reg_write(ts, TREX_REG_INTSTAT, 0);
		trex_reg_write(ts, TREX_REG_ACK7, 0);

		/*
		 * Call the card handler on EVERY interrupt, not only when
		 * the card bit is set: on real hardware, writes
		 * to the CF lost interrupts ("wdc2:0:0: lost interrupt",
		 * Photo 14, 2026-12-18), presumably because the next request
		 * of the card arrived between acknowledgment and handler. wdcintr/epintr
		 * check their status themselves.
		 */
		if (ts->ts_intr != NULL) {
			if (ts->ts_intr(ts->ts_intrarg) != 0 ||
			    (intstat & TREX_INTSTAT_CARD) != 0)
				handled = 1;
		}
		if ((intstat & TREX_INTSTAT_CHANGE) != 0) {
			trex_reg_write(ts, TREX_REG_READY, 0xff);
			trex_reg_write(ts, TREX_REG_STATUS, 0xff);
			sc->sc_wake |= 1 << i;
			wakeup(&sc->sc_wake);
			handled = 1;
		}
	}

	/*
	 * Diagnostics for the real device (never seen in the emulator): a level-
	 * A level-controlled interrupt, which no one turns off, freezes the machine.
	 * Report every 100,000th trigger and the first unhandled series.
	 */
	sc->sc_nintr++;
	if (!handled)
		sc->sc_nempty++;
	else
		sc->sc_nempty = 0;
	if (sc->sc_nintr <= 3 || sc->sc_nempty == 1000 ||
	    (sc->sc_nintr % 100000) == 0)
		printf("%s: %u Interrupts, %u consecutive unhandled, "
		    "INTSTAT %02x/%02x STATUS %02x/%02x\n",
		    device_xname(sc->sc_dev), sc->sc_nintr, sc->sc_nempty,
		    trex_reg_read(&sc->sc_socket[0], TREX_REG_INTSTAT),
		    trex_reg_read(&sc->sc_socket[1], TREX_REG_INTSTAT),
		    trex_reg_read(&sc->sc_socket[0], TREX_REG_STATUS),
		    trex_reg_read(&sc->sc_socket[1], TREX_REG_STATUS));
	return 1;
}

/*
 * Event thread: checks STATUS (CD1/CD2) and attaches or detaches cards.
 */
static void
trex_event_thread(void *arg)
{
	struct trex_softc *sc = arg;
	struct trex_socket *ts;
	int s, i, st, attach, detach;

	for (;;) {
		s = splhigh();
		if (sc->sc_wake == 0) {
			splx(s);
			tsleep(&sc->sc_wake, PWAIT, "trex_event", hz);
			s = splhigh();
		}
		sc->sc_wake = 0;

		attach = detach = 0;
		for (i = 0; i < TREX_NSOCKETS; i++) {
			ts = &sc->sc_socket[i];
			if (ts->ts_pcmcia == NULL)
				continue;

			st = trex_reg_read(ts, TREX_REG_STATUS);
			if (ts->ts_last_status < 0 ||
			    ((st ^ ts->ts_last_status) & TREX_STATUS_CD) != 0) {
				/* only report slot change; bit 4 follows card IRQ */
				printf("%s: Socket %d: STATUS %02x -> %02x "
				    "(card %s)\n", device_xname(sc->sc_dev), i,
				    ts->ts_last_status, st,
				    (st & TREX_STATUS_CD) == 0 ? "present" : "absent");
				ts->ts_last_status = st;
			}
			if ((st & TREX_STATUS_CD) == 0) {
				/* both CD lines low: card inserted */
				if (!ts->ts_attached) {
					attach |= 1 << i;
					ts->ts_attached = true;
				}
			} else {
				if (ts->ts_attached) {
					detach |= 1 << i;
					ts->ts_attached = false;
				}
			}
		}
		splx(s);

		for (i = 0; i < TREX_NSOCKETS; i++) {
			ts = &sc->sc_socket[i];
			if (ts->ts_pcmcia == NULL)
				continue;
			if (detach & (1 << i)) {
				trex_socket_disable(
				    (pcmcia_chipset_handle_t) ts);
				pcmcia_card_detach(ts->ts_pcmcia,
				    DETACH_FORCE);
			} else if (attach & (1 << i)) {
				pcmcia_card_attach(ts->ts_pcmcia);
			}
		}
	}
}

/*
 * Memory: no real allocation needed -- the handle is the
 * Memory window of the socket; mapped in trex_mem_map.
 */
static int
trex_mem_alloc(pcmcia_chipset_handle_t pch, bus_size_t size,
    struct pcmcia_mem_handle *pcmh)
{
	struct trex_socket *ts = (struct trex_socket *) pch;

	pcmh->memt = &pb1400_le_tag;
	pcmh->size = size;
	pcmh->realsize = size;
	pcmh->addr = 0;
	pcmh->mhandle = ts->ts_num;

	return 0;
}

static void
trex_mem_free(pcmcia_chipset_handle_t pch, struct pcmcia_mem_handle *pcmh)
{
	/* nothing to do */
}

static int
trex_mem_map(pcmcia_chipset_handle_t pch, int kind, bus_addr_t card_addr,
    bus_size_t size, struct pcmcia_mem_handle *pcmh, bus_size_t *offsetp,
    int *windowp)
{
	struct trex_socket *ts = (struct trex_socket *) pch;
	bool attr = (kind & PCMCIA_MEM_ATTR) != 0;
	struct trex_memwin *tw;
	int win, i, err, s;

	/* find free window slot */
	s = splhigh();
	win = -1;
	for (i = 0; i < TREX_NMEMWINS; i++) {
		tw = &ts->ts_wins[i];
		if (tw->tm_pcmh == NULL) {
			tw->tm_pcmh = pcmh;
			tw->tm_attr = attr;
			win = i;
			break;
		}
	}
	splx(s);

	if (win < 0)
		return ENOMEM;

	if (attr)
		ts->ts_attrmaps++;

	pcmh->memt = attr ? &ts->ts_attrtag : &pb1400_le_tag;
	err = bus_space_map(pcmh->memt,
	    TREX_MEMBASE(ts->ts_num) + card_addr, size, 0, &pcmh->memh);
	if (err != 0) {
		s = splhigh();
		ts->ts_wins[win].tm_pcmh = NULL;
		splx(s);
		if (attr)
			ts->ts_attrmaps--;
		return err;
	}

	pcmh->size = size;
	*offsetp = 0;
	*windowp = win;

	return 0;
}

static void
trex_mem_unmap(pcmcia_chipset_handle_t pch, int win)
{
	struct trex_socket *ts = (struct trex_socket *) pch;
	struct pcmcia_mem_handle *pcmh;
	struct trex_memwin *tw;
	bool attr;
	int s;

	KASSERT(win >= 0 && win < TREX_NMEMWINS);

	tw = &ts->ts_wins[win];
	s = splhigh();
	pcmh = tw->tm_pcmh;
	attr = tw->tm_attr;
	tw->tm_pcmh = NULL;
	splx(s);

	if (pcmh == NULL) {
		aprint_error_dev(ts->ts_sc->sc_dev,
		    "Socket %d: Unmap of a free window %d\n",
		    ts->ts_num, win);
		return;
	}

	/*
	 * pcmh->memt remains valid: pcmcia_scan_cis remaps the same handle
	 * after the unmap without calling mem_alloc again.
	 */
	bus_space_unmap(pcmh->memt, pcmh->memh, pcmh->size);

	if (attr) {
		KASSERT(ts->ts_attrmaps > 0);
		ts->ts_attrmaps--;
	}
}

/*
 * I/O space: card byte n is located at window address +0x4000000+n.
 */
static int
trex_io_alloc(pcmcia_chipset_handle_t pch, bus_addr_t start,
    bus_size_t size, bus_size_t align, struct pcmcia_io_handle *pih)
{
	struct trex_socket *ts = (struct trex_socket *) pch;
	bus_space_handle_t ioh;
	int err;

	if (start == 0) {
		/* simple counter per socket, starting at 0x300 */
		start = roundup(ts->ts_io, align);
		if (start < TREX_IOFIRST)
			start = TREX_IOFIRST;
	}
	ts->ts_io = start + size;

	pih->iot = &ts->ts_iotag;
	pih->addr = start;
	pih->size = size;
	pih->flags = 0;

	err = bus_space_map(pih->iot,
	    TREX_MEMBASE(ts->ts_num) + TREX_IOOFS + start, size, 0, &ioh);
	if (err == 0) {
		pih->ihandle = (void *) (uintptr_t) ioh;
		/*
		 * Like i82365: ioh is already valid at allocation time.  if_ep_pcmcia
		 * copies sc_ioh before pcmcia_io_map(); without this ep accessed
		 * address 0+x in RAM (3C574 on real hardware: reads returned
		 * the last written value; finding by Codex 2026-12-18).
		 */
		pih->ioh = ioh;
	}

	return err;
}

static void
trex_io_free(pcmcia_chipset_handle_t pch, struct pcmcia_io_handle *pih)
{

	if (pih->ihandle == NULL)
		return;
	bus_space_unmap(pih->iot,
	    (bus_space_handle_t) (uintptr_t) pih->ihandle, pih->size);
	pih->ihandle = NULL;
}

static int
trex_io_map(pcmcia_chipset_handle_t pch, int width, bus_addr_t offset,
    bus_size_t size, struct pcmcia_io_handle *pih, int *windowp)
{
	int err;

	struct trex_socket *ts = (struct trex_socket *) pch;
	int i;

	err = bus_space_subregion(pih->iot,
	    (bus_space_handle_t) (uintptr_t) pih->ihandle, offset, size,
	    &pih->ioh);
	*windowp = 0;

	/* Diagnose real hardware: show the first registers once */
	if (err == 0 && !ts->ts_iodump) {
		ts->ts_iodump = true;
		printf("%s: Socket %d: I/O %#lx+%#lx Width %d CFG %02x:",
		    device_xname(ts->ts_sc->sc_dev), ts->ts_num,
		    (u_long)(pih->addr + offset), (u_long)size, width,
		    trex_reg_read(ts, TREX_REG_CFG));
		for (i = 1; i < 8 && i < (int)size; i++)
			printf(" %02x", bus_space_read_1(pih->iot, pih->ioh, i));
		printf("\n");
	}

	return err;
}

static void
trex_io_unmap(pcmcia_chipset_handle_t pch, int win)
{
	/*
	 * trex_io_map only subdivides the handle that was already allocated;
	 * nothing needs to be undone for subregions.
	 */
}

/*
 * Real hardware 2026-12-18: Card interrupts from the 3C574 did not arrive
 * (3 TREX interrupts in the entire run), DHCP responses were left pending.
 * Until the interrupt path is clarified, call the card handler additionally at
 * every clock tick (100 Hz) at IPL_NET. The drivers check themselves
 * status; a call without an event costs only one register access.
 */
static void
trex_poll(void *arg)
{
	struct trex_socket *ts = arg;
	int s;

	s = splnet();
	if (ts->ts_intr != NULL) {
		if (ts->ts_intr(ts->ts_intrarg) != 0 &&
		    ts->ts_pollhits++ == 0)
			printf("%s: Socket %d: Card is being polled "
			    "(Interrupt lost, caught)\n",
			    device_xname(ts->ts_sc->sc_dev), ts->ts_num);
		ts->ts_polls++;
		callout_schedule(&ts->ts_poll, 1);
	}
	splx(s);
}

/*
 * Card interrupts: only remember the handler per socket and set CFG bit 2
 * (card IRQ on). The shared interrupt is already running.
 */
static void *
trex_intr_establish(pcmcia_chipset_handle_t pch,
    struct pcmcia_function *pf, int ipl, int (*handler)(void *), void *arg)
{
	struct trex_socket *ts = (struct trex_socket *) pch;
	int s;

	/*
	 * Only one handler per socket; the shared interrupt runs
	 * at IPL_NET, so the specified ipl is predetermined.
	 */
	s = splhigh();
	if (ts->ts_intr != NULL) {
		splx(s);
		aprint_error_dev(ts->ts_sc->sc_dev,
		    "Socket %d: Interrupt already pending\n", ts->ts_num);
		return NULL;
	}
	ts->ts_intr = handler;
	ts->ts_intrarg = arg;
	trex_cfg_set(ts, TREX_CFG_CARDIRQ);
	splx(s);
	/*
	 * Fallback polling at 100 Hz: catches lost card interrupts
	 * within at most 10 ms (CF during write, 2026-12-18).  The
	 * handlers are designed for shared interrupts and check their
	 * status; without an event, a call costs one register access.
	 */
	callout_reset(&ts->ts_poll, 1, trex_poll, ts);

	return (void *) ts;
}

static void
trex_intr_disestablish(pcmcia_chipset_handle_t pch, void *ih)
{
	struct trex_socket *ts = (struct trex_socket *) pch;

	KASSERT(ih == (void *) ts);

	ts->ts_intr = NULL;
	ts->ts_intrarg = NULL;
	trex_cfg_clear(ts, TREX_CFG_CARDIRQ);
	callout_stop(&ts->ts_poll);
}

#ifdef PB1400_TREX_DIAG
/*
 * Diagnostics for real hardware: show registers and the first bytes of the attribute memory
 * (CIS) after power-on, even and odd addresses.
 */
static void
trex_cis_show(struct trex_socket *ts, int ms)
{
	bus_space_handle_t h;
	int i;

	printf("%s: Socket %d: ready after %d ms, CFG %02x POWER %02x "
	    "STATUS %02x INTSTAT %02x\n", device_xname(ts->ts_sc->sc_dev),
	    ts->ts_num, ms, trex_reg_read(ts, TREX_REG_CFG),
	    trex_reg_read(ts, TREX_REG_POWER),
	    trex_reg_read(ts, TREX_REG_STATUS),
	    trex_reg_read(ts, TREX_REG_INTSTAT));
	if (bus_space_map(&ts->ts_attrtag, TREX_MEMBASE(ts->ts_num), 32, 0,
	    &h) != 0)
		return;
	printf("%s: Socket %d: CIS even:", device_xname(ts->ts_sc->sc_dev),
	    ts->ts_num);
	for (i = 0; i < 32; i += 2)
		printf(" %02x", bus_space_read_1(&ts->ts_attrtag, h, i));
	printf(" odd:");
	for (i = 1; i < 16; i += 2)
		printf(" %02x", bus_space_read_1(&ts->ts_attrtag, h, i));
	printf("\n");
	bus_space_unmap(&ts->ts_attrtag, h, 32);
}
#endif /* PB1400_TREX_DIAG */

static void
trex_socket_enable(pcmcia_chipset_handle_t pch)
{
	struct trex_socket *ts = (struct trex_socket *) pch;
	struct trex_softc *sc = ts->ts_sc;
	int i, status;

	if ((trex_reg_read(ts, TREX_REG_POWER) & TREX_POWER_ON) != 0 &&
	    (trex_reg_read(ts, TREX_REG_STATUS) & TREX_STATUS_READY) ==
	    TREX_STATUS_READY) {
		/* Power is still on (see trex_socket_disable) */
		ts->ts_cfg = TREX_CFG_ON |
		    (ts->ts_intr != NULL ? TREX_CFG_CARDIRQ : 0);
		trex_reg_write(ts, TREX_REG_CFG, ts->ts_cfg);
		return;
	}
	ts->ts_cfg = TREX_CFG_ON | (ts->ts_intr != NULL ? TREX_CFG_CARDIRQ : 0);
	trex_reg_write(ts, TREX_REG_CFG, ts->ts_cfg);
	delay(1000);	/* 1 ms after CFG */
	trex_reg_write(ts, TREX_REG_POWER, TREX_POWER_ON);

	/* wait up to 2 s for "card ready" (real CF cards take longer) */
	for (i = 0; i < 2000; i++) {
		status = trex_reg_read(ts, TREX_REG_STATUS);
		if ((status & TREX_STATUS_READY) == TREX_STATUS_READY) {
			/*
			 * PC Card standard: at least 20 ms after power-on
			 * before the first access.  Freshly powered cards
			 * (Ethernet in socket 0) otherwise returned "bogus CIS".
			 */
			delay(100000);
			/* rewrite CFG after power-on (bit 0) */
			trex_reg_write(ts, TREX_REG_CFG, ts->ts_cfg);
			/* arm the interrupt logic (as in the Linux driver) */
			trex_reg_write(ts, TREX_REG_ACK7, 0xff);
			trex_reg_write(ts, TREX_REG_READY, 0xff);
			trex_reg_write(ts, TREX_REG_ACK4, 0xff);
			trex_reg_write(ts, TREX_REG_STATUS, 0xff);
			/*
			 * After these writes the 3C574 still needs time before
			 * its CIS is readable.  Up to k43 the diagnostic output provided
			 * that delay (two lines, also on the serial port at 9600 baud:
			 * ~0.25 s); k44 without it: "bogus CIS", no ep0 (2026-12-19).
			 */
			delay(300000);
#ifdef PB1400_TREX_DIAG
			trex_cis_show(ts, i);
#endif
			return;
		}
		delay(1000);
	}
	aprint_error_dev(sc->sc_dev, "Socket %d: card not ready "
	    "(STATUS %02x)\n", ts->ts_num, status);
}

static void
trex_socket_disable(pcmcia_chipset_handle_t pch)
{
	struct trex_socket *ts = (struct trex_socket *) pch;

	/*
	 * If the card is still inserted, power stays on.  NetBSD disables the
	 * function after probing and enables it again on open; the real
	 * CF card never reported DRDY again after that power cycle
	 * ("wdc2:0:0: wait timed out", photo 2026-12-18). Only card IRQ off.
	 */
	if (ts->ts_attached &&
	    (trex_reg_read(ts, TREX_REG_STATUS) & TREX_STATUS_CD) == 0) {
		trex_cfg_clear(ts, TREX_CFG_CARDIRQ);
		return;
	}
	trex_reg_write(ts, TREX_REG_POWER, 0);
	ts->ts_cfg = 0;
	trex_reg_write(ts, TREX_REG_CFG, 0);
}

static void
trex_socket_settype(pcmcia_chipset_handle_t pch, int type)
{
	/* nothing to do: I/O cards always work */
}