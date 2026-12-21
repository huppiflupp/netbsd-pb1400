/*	$NetBSD$	*/

/*-
 * Copyright (c) 2006 Michael Lorenz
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
 * THIS SOFTWARE IS PROVIDED BY THE NETBSD FOUNDATION, INC. AND CONTRIBUTORS
 * ``AS IS'' AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED
 * TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
 * PURPOSE ARE DISCLAIMED.  IN NO EVENT SHALL THE FOUNDATION OR CONTRIBUTORS
 * BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
 * POSSIBILITY OF SUCH DAMAGE.
 */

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
 * Powermanager (PMU, PG&E) of the PowerBook 1400: real-time clock (todr),
 * power-off and restart.
 *
 * The PMU is connected to VIA1: its registers are located at maa->maa_addr + r*0x200
 * (VIA register r, see pb1400var.h). Communication runs via the
 * shift register: PB4 = request to the PMU (TREQ, active low), PB3 =
 * PMU acknowledgment (TACK, active low); data is clocked via CB1/CB2.
 * The PMU reports events (lid, power button) with a falling
 * edge on CB1 (PB_IRQ_VIA1_CB1), fetched with PMU_INT_ACK.
 *
 * The clock counts seconds since 1.1.1904 (difference to 1970:
 * DIFF19041970). pb1400_pmu_poweroff()/pb1400_pmu_restart() are referenced from
 * cpu_reboot() in machdep.c (weak symbols); both work
 * via polling (pbpmu_send with splhigh) and therefore also function at
 * high spl.
 *
 * Model: arch/macppc/dev/pmu.c -- same PMU protocol, there via
 * Open Firmware. The battery and brightness parts are omitted; the
 * ADB protocol is adopted, so that the keyboard
 * (adbkbd) and mouse/trackpad (adbms) register on the ADB bus (nadb).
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
#include <dev/sysmon/sysmonvar.h>
#include <uvm/uvm_extern.h>
#include <powerpc/psl.h>
#include <powerpc/spr.h>
#include <machine/cpu.h>

#include <dev/clock_subr.h>
#include <dev/adb/adbvar.h>

#include <arch/evbppc/pb1400/pb1400var.h>
#include <arch/evbppc/pb1400/mainbus.h>

#include "nadb.h"

/*
 * PMU commands (as in pmuvar.h from macppc)
 */
#define PMU_SET_RTC		0x30	/* Set real-time clock */
#define PMU_READ_RTC		0x38	/* Read real-time clock */
#define PMU_ADB_CMD		0x20	/* Send ADB packet */
#define PMU_ADB_POLL_OFF	0x21	/* Disable ADB autopoll */
#define PMU_SET_POLL_MASK	0x86	/* Set ADB autopoll mask */
#define PMU_SET_IMASK		0x70	/* Set interrupt mask */
#define PMU_INT_ACK		0x78	/* Get interrupt bits */
#define PMU_POWER_OFF		0x7e	/* Power off */
#define PMU_RESET_CPU		0xd0	/* Reset CPU */
#define PMU_SYSTEM_READY	0xdf	/* report to the PMU that we are running */
#define PMU_GET_VERSION		0xea	/* Identify thyself */

/* Bits in the interrupt and interrupt mask bytes of the PMU */
#define PMU_INT_ENVIRONMENT	0x40	/* Lid switch, On/Off button */
#define PMU_INT_ADB		0x10	/* ADB autopoll or response data */

/*
 * Interface bits to VIA1 (as in viareg.h from macppc): PB4 is the
 * request line (TREQ) to the PMU, PB3 the acknowledge (TACK), both
 * active low. The shift register is clocked via CB1; the ACR bits select
 * direction: 0x0c = shift in (CB2 to SR), 0x1c = shift out
 * (SR to CB2).
 */
/*
 * Handshake lines are on the Pseudo-VIA2 (0x50f02000) Port B, as with the
 * 68k PowerBooks and according to ROM analysis (docs/HARDWARE.md): PB1 = TACK (input,
 * active low), PB2 = TREQ (output, active low). Until 2026-12-18, the
 * driver VIA1 PB3/PB4; this only worked in the emulator, which links both lines.
 */
#define PMU_PB_ACK		0x02	/* VIA2 PB1: PMU acknowledgment */
#define PMU_PB_REQ		0x04	/* VIA2 PB2: Request to PMU */
#define PBPMU_VIA2_OFS		0x2000	/* Pseudo-VIA2 behind VIA1 */
#define PBPMU_WAIT_US		50000	/* Timeout per handshake edge */
#define PMU_ACR_SRIN		0x0c	/* ACR: Shift register via CB1/CB2 */
#define PMU_ACR_SROUT		0x10	/* ACR: additionally for shifting out */

/* VIA Interrupt Enable/Flag Bits (writing a 1 clears the flag) */
#define PMU_VIA_IER_CB1		0x10	/* Enable CB1 interrupt (PMU) */
#define PMU_VIA_IER_ON		0x90	/* IER during operation (like macppc) */
#define PMU_VIA_IFR_CB1		0x10	/* CB1 flag in IFR */

#define PBPMU_REGSIZE		0x2000	/* Register window of VIA1 */

/* Seconds between 1.1.1904 and 1.1.1970 (Mac time) */
#define DIFF19041970		2082844800

struct pbpmu_softc {
	device_t sc_dev;
	void *sc_ih;
	struct todr_chip_handle sc_todr;
	struct adb_bus_accessops sc_adbops;
	bus_space_tag_t sc_bst;
	bus_space_handle_t sc_ioh;
	bus_space_handle_t sc_ioh2;	/* Pseudo-VIA2 (Handshake) */
	int sc_failed;			/* Timeout during handshake */
	/* ADB */
	void (*sc_adb_handler)(void *, int, uint8_t *);
	void *sc_adb_cookie;
	int sc_autopoll;
	callout_t sc_watchdog;		/* Catch lost PMU interrupts */
	int sc_intr_count;		/* Interrupts since the last watchdog run */
	int sc_quiet;			/* Watchdog runs without interrupt */
	int sc_rescued;		/* Messages retrieved by the watchdog */
	/* battery (envsys) */
	struct sysmon_envsys *sc_sme;
	envsys_data_t sc_sens[6];
};

static int	pbpmu_match(device_t, cfdata_t, void *);
static void	pbpmu_watchdog(void *);
static void	pbpmu_attach(device_t, device_t, void *);

CFATTACH_DECL_NEW(pbpmu, sizeof(struct pbpmu_softc),
    pbpmu_match, pbpmu_attach, NULL, NULL);

static struct pbpmu_softc *pbpmu0 = NULL;

static void	pbpmu_via_init(struct pbpmu_softc *);
static void	pbpmu_init(struct pbpmu_softc *);

static inline void pbpmu_write_reg(struct pbpmu_softc *, int, uint8_t);
static inline uint8_t pbpmu_read_reg(struct pbpmu_softc *, int);
static inline int pbpmu_send_byte(struct pbpmu_softc *, uint8_t);
static inline int pbpmu_read_byte(struct pbpmu_softc *, uint8_t *);
static void pbpmu_in(struct pbpmu_softc *);
static void pbpmu_out(struct pbpmu_softc *);
static void pbpmu_ack_off(struct pbpmu_softc *);
static void pbpmu_ack_on(struct pbpmu_softc *);
static int pbpmu_ack_state(struct pbpmu_softc *);
static inline void pbpmu_write_hs(struct pbpmu_softc *, int, uint8_t);
static inline uint8_t pbpmu_read_hs(struct pbpmu_softc *, int);
static struct pbpmu_softc *pbpmu_sc_power;
static int pbpmu_sysctl_power(SYSCTLFN_PROTO);
static int pbpmu_send(struct pbpmu_softc *, int, int, uint8_t *, int,
	    uint8_t *);

static int	pbpmu_intr(void *);
static int	pbpmu_todr_get(todr_chip_handle_t, struct timeval *);
static int	pbpmu_todr_set(todr_chip_handle_t, struct timeval *);

/* ADB bus registration (pattern arch/macppc/dev/pmu.c) */
static void	pbpmu_autopoll(void *, int);
static int	pbpmu_adb_send(void *, int, int, int, uint8_t *);
static void	pbpmu_adb_poll(void *);
static int	pbpmu_adb_handler(void *, int, uint8_t *);
static int	pbpmu_adb_set_handler(void *, void (*)(void *, int, uint8_t *),
		    void *);

/*
 * Power off and restart: referenced from cpu_reboot() in machdep.c as
 * weak symbols referenced; the strong definitions at the end of
 * the file resolve them.
 */
void	pb1400_pmu_poweroff(void);
void	pb1400_pmu_restart(void);

/*
 * Number of data bytes a command expects (< 0: length byte
 * precedes) or returns (0: none, 1: exactly one, > 1: length byte + data).
 * Tables taken from pmu.c from macppc.
 */
static signed char pm_send_cmd_type[] = {
	  -1,   -1,   -1,   -1,   -1,   -1,   -1,   -1,
	  -1,   -1,   -1,   -1,   -1,   -1,   -1,   -1,
	0x01, 0x01,   -1,   -1,   -1,   -1,   -1,   -1,
	0x00, 0x00,   -1,   -1,   -1,   -1,   -1, 0x00,
	  -1, 0x00, 0x02, 0x01, 0x01,   -1,   -1,   -1,
	0x00,   -1,   -1,   -1,   -1,   -1,   -1,   -1,
	0x04, 0x14,   -1, 0x03,   -1,   -1,   -1,   -1,
	0x00, 0x00, 0x02, 0x02,   -1,   -1,   -1,   -1,
	0x01, 0x01,   -1,   -1,   -1,   -1,   -1,   -1,
	0x00, 0x00,   -1,   -1, 0x01,   -1,   -1,   -1,
	0x01, 0x00, 0x02, 0x02,   -1, 0x01, 0x03, 0x01,
	0x00, 0x01, 0x00, 0x00, 0x00,   -1,   -1,   -1,
	0x02,   -1,   -1,   -1,   -1,   -1,   -1,   -1,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00,   -1,   -1,
	0x01, 0x01, 0x01,   -1,   -1,   -1,   -1,   -1,
	0x00, 0x00,   -1,   -1,   -1,   -1, 0x04, 0x04,
	0x04,   -1, 0x00,   -1,   -1,   -1,   -1,   -1,
	0x00,   -1,   -1,   -1,   -1,   -1,   -1,   -1,
	0x01, 0x02,   -1,   -1,   -1,   -1,   -1,   -1,
	0x00, 0x00,   -1,   -1,   -1,   -1,   -1,   -1,
	0x02, 0x02, 0x02, 0x04,   -1, 0x00,   -1,   -1,
	0x01, 0x01, 0x03, 0x02,   -1,   -1,   -1,   -1,
	  -1,   -1,   -1,   -1,   -1,   -1,   -1,   -1,
	  -1,   -1,   -1,   -1,   -1,   -1,   -1,   -1,
	  -1,   -1,   -1,   -1,   -1,   -1,   -1,   -1,
	  -1,   -1,   -1,   -1,   -1,   -1,   -1,   -1,
	0x00,   -1,   -1,   -1,   -1,   -1,   -1,   -1,
	0x01, 0x01,   -1,   -1, 0x00, 0x00,   -1,   -1,
	  -1, 0x04, 0x00,   -1,   -1,   -1,   -1,   -1,
	0x03,   -1, 0x00,   -1, 0x00,   -1,   -1, 0x00,
	  -1,   -1,   -1,   -1,   -1,   -1,   -1,   -1,
	  -1,   -1,   -1,   -1,   -1,   -1,   -1,   -1
};

static signed char pm_receive_cmd_type[] = {
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	  -1,   -1,   -1,   -1,   -1,   -1,   -1,   -1,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x02, 0x02,   -1,   -1,   -1,   -1,   -1, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	  -1,   -1,   -1,   -1,   -1,   -1,   -1,   -1,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x05, 0x15,   -1, 0x02,   -1,   -1,   -1,   -1,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x02, 0x02,   -1,   -1,   -1,   -1,   -1,   -1,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x02, 0x00, 0x03, 0x03,   -1,   -1,   -1,   -1,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x04, 0x04, 0x03, 0x09,   -1,   -1,   -1,   -1,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	  -1,   -1,   -1,   -1,   -1,   -1, 0x01, 0x01,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x06,   -1,   -1,   -1,   -1,   -1,   -1,   -1,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x02, 0x02,   -1,   -1,   -1,   -1,   -1,   -1,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x02, 0x00, 0x00, 0x00,   -1,   -1,   -1,   -1,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	  -1,   -1,   -1,   -1,   -1,   -1,   -1,   -1,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	  -1,   -1,   -1,   -1,   -1,   -1,   -1,   -1,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x02, 0x02,   -1,   -1, 0x02,   -1,   -1,   -1,
	0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00,
	  -1,   -1, 0x02,   -1,   -1,   -1,   -1, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	  -1,   -1,   -1,   -1,   -1,   -1,   -1,   -1,
};

static int
pbpmu_match(device_t parent, cfdata_t match, void *aux)
{
	struct mainbus_attach_args *maa = aux;

	if (strcmp(maa->maa_name, "pbpmu") != 0)
		return 0;

	return 1;
}

/*
 * PMU power control (Power Manager commands 0x10/0x18 or 0x11/0x19), to turn on the
 * serial chips (SCC, line drivers) (2026-12-19).
 * hw.pbpmu_power0/1 read: response from 0x18 or 0x19 (two bytes, upper = first).
 * Write: value goes as data byte to 0x10 or 0x11 (Bit 7 = turn on).
 */
static int
pbpmu_sysctl_power(SYSCTLFN_ARGS)
{
	struct sysctlnode node = *rnode;
	struct pbpmu_softc *sc = pbpmu_sc_power;
	int chan_sel = (int)(intptr_t)rnode->sysctl_data;
	uint8_t arg[1], resp[16];
	int reg_val, error, n;

	if (sc == NULL)
		return ENODEV;
	memset(resp, 0, sizeof(resp));
	n = pbpmu_send(sc, chan_sel ? 0x19 : 0x18, 0, NULL, sizeof(resp), resp);
	reg_val = (n < 0) ? -1 : (resp[1] << 8) | resp[2];
	node.sysctl_data = &reg_val;
	error = sysctl_lookup(SYSCTLFN_CALL(&node));
	if (error || newp == NULL)
		return error;
	arg[0] = reg_val & 0xff;
	n = pbpmu_send(sc, chan_sel ? 0x11 : 0x10, 1, arg, sizeof(resp), resp);
	printf("pbpmu: Power command %#x with %#x -> %d\n", chan_sel ? 0x11 : 0x10, arg[0], n);
	return (n < 0) ? EIO : 0;
}

/*
 * hw.pbpmu_battery: raw reply of the smart battery command 0x6f (sent like
 * Mac OS does on the 1400: length byte 0, no arguments), as hex bytes.
 */
static int
pbpmu_sysctl_battery(SYSCTLFN_ARGS)
{
	struct sysctlnode node = *rnode;
	struct pbpmu_softc *sc = pbpmu_sc_power;
	uint8_t resp[16];
	char buf[3 * 16 + 1];
	int n, i, len;

	if (sc == NULL)
		return ENODEV;
	memset(resp, 0, sizeof(resp));
	n = pbpmu_send(sc, 0x6f, 0, NULL, sizeof(resp), resp);
	if (n < 0)
		return EIO;
	buf[0] = '\0';
	len = 0;
	for (i = 1; i < uimin(n, (int)sizeof(resp)); i++)
		len += snprintf(buf + len, sizeof(buf) - len, "%s%02x",
		    i > 1 ? " " : "", resp[i]);
	node.sysctl_data = buf;
	return sysctl_lookup(SYSCTLFN_CALL(&node));
}

/*
 * hw.pbpmu_brightness: backlight via PMU command 0x41 (one data byte).  The
 * level is inverted: 1 brightest, from about 100 on the light is off (0x7f).
 * Reads return the last value written (-1 = unknown).
 */
static int pbpmu_brightness = -1;
static int pbpmu_backlight = 1;

/* Set the backlight level (0-127, PMU command 0x41); also used by ecscfb. */
int
pbpmu_set_brightness(int val)
{
	struct pbpmu_softc *sc = pbpmu_sc_power;
	uint8_t arg[1], resp[4];

	if (sc == NULL)
		return ENODEV;
	if (val < 0 || val > 0x7f)
		return EINVAL;
	arg[0] = val;
	if (pbpmu_send(sc, 0x41, 1, arg, sizeof(resp), resp) < 0)
		return EIO;
	pbpmu_brightness = val;
	return 0;
}

/* Last level written; Mac OS leaves 0x7f, so assume that before the first write. */
int
pbpmu_get_brightness(void)
{

	return pbpmu_brightness < 0 ? 0x7f : pbpmu_brightness;
}

/*
 * Backlight on/off via power control 0x11 bit 0 (with bit 7 = switch on), the
 * bit Apple's PowerBooks of this generation use for the backlight.  Not yet
 * checked on the 1400.
 */
int
pbpmu_set_backlight(int on)
{
	struct pbpmu_softc *sc = pbpmu_sc_power;
	uint8_t arg[1], resp[4];

	if (sc == NULL)
		return ENODEV;
	arg[0] = on ? 0x81 : 0x01;
	if (pbpmu_send(sc, 0x11, 1, arg, sizeof(resp), resp) < 0)
		return EIO;
	pbpmu_backlight = on != 0;
	return 0;
}

int
pbpmu_get_backlight(void)
{

	return pbpmu_backlight;
}

static int
pbpmu_sysctl_brightness(SYSCTLFN_ARGS)
{
	struct sysctlnode node = *rnode;
	int val = pbpmu_brightness, error;

	if (pbpmu_sc_power == NULL)
		return ENODEV;
	node.sysctl_data = &val;
	error = sysctl_lookup(SYSCTLFN_CALL(&node));
	if (error || newp == NULL)
		return error;
	return pbpmu_set_brightness(val);
}

/*
 * Battery via the smart battery command 0x6f, as Mac OS uses it on the 1400
 * (length byte 0, no arguments).  Reply: format, flags (bit 0 AC adapter,
 * bit 1 charging, bit 2 battery present), then for formats 3/4 one byte each
 * charge, maximum charge, current (signed), voltage; format 5 has 16-bit
 * values.  Without a battery the machine answers format 0xff, flags 0x01.
 * Voltage and current are reported raw: their scale is not known yet.
 */
enum { PBPMU_S_AC, PBPMU_S_PRESENT, PBPMU_S_CHARGING, PBPMU_S_CHARGE,
       PBPMU_S_CURRENT, PBPMU_S_VOLTAGE, PBPMU_S_NUM };

static void
pbpmu_battery_refresh(struct sysmon_envsys *sme, envsys_data_t *edata)
{
	struct pbpmu_softc *sc = sme->sme_cookie;
	uint8_t r[16];
	int n, fmt, flags, charge = 0, max = 0, cur = 0, volt = 0, valid = 0;

	memset(r, 0, sizeof(r));
	n = pbpmu_send(sc, 0x6f, 0, NULL, sizeof(r), r);
	/* r[0] is the command byte, the reply starts at r[1] */
	if (n < 3) {
		edata->state = ENVSYS_SINVALID;
		return;
	}
	fmt = r[1];
	flags = r[2];
	if ((fmt == 3 || fmt == 4) && n >= 7) {
		charge = r[3]; max = r[4]; cur = (int8_t)r[5]; volt = r[6];
		valid = 1;
	} else if (fmt == 5 && n >= 11) {
		charge = (r[3] << 8) | r[4]; max = (r[5] << 8) | r[6];
		cur = (int16_t)((r[7] << 8) | r[8]); volt = (r[9] << 8) | r[10];
		valid = 1;
	}
	if (!(flags & 0x04))
		valid = 0;

	edata->state = ENVSYS_SVALID;
	switch (edata->sensor) {
	case PBPMU_S_AC:
		edata->value_cur = (flags & 0x01) != 0;
		break;
	case PBPMU_S_PRESENT:
		edata->value_cur = (flags & 0x04) != 0;
		break;
	case PBPMU_S_CHARGING:
		edata->value_cur = (flags & 0x02) != 0;
		break;
	case PBPMU_S_CHARGE:
		if (!valid || max == 0)
			edata->state = ENVSYS_SINVALID;
		else
			edata->value_cur = uimin(100, charge * 100 / max);
		break;
	case PBPMU_S_CURRENT:
		if (!valid)
			edata->state = ENVSYS_SINVALID;
		else
			edata->value_cur = cur;
		break;
	case PBPMU_S_VOLTAGE:
		if (!valid)
			edata->state = ENVSYS_SINVALID;
		else
			edata->value_cur = volt;
		break;
	}
}

static void
pbpmu_battery_attach(struct pbpmu_softc *sc)
{
	static const struct {
		const char *desc;
		int units;
	} s[PBPMU_S_NUM] = {
		{ "AC adapter",		ENVSYS_INDICATOR },
		{ "battery present",	ENVSYS_INDICATOR },
		{ "charging",		ENVSYS_INDICATOR },
		{ "charge (%)",		ENVSYS_INTEGER },
		{ "current (raw)",	ENVSYS_INTEGER },
		{ "voltage (raw)",	ENVSYS_INTEGER },
	};
	int i;

	sc->sc_sme = sysmon_envsys_create();
	sc->sc_sme->sme_name = device_xname(sc->sc_dev);
	sc->sc_sme->sme_cookie = sc;
	sc->sc_sme->sme_refresh = pbpmu_battery_refresh;
	sc->sc_sme->sme_class = SME_CLASS_BATTERY;
	for (i = 0; i < PBPMU_S_NUM; i++) {
		sc->sc_sens[i].units = s[i].units;
		sc->sc_sens[i].state = ENVSYS_SINVALID;
		strlcpy(sc->sc_sens[i].desc, s[i].desc, sizeof(sc->sc_sens[i].desc));
		if (sysmon_envsys_sensor_attach(sc->sc_sme, &sc->sc_sens[i]))
			goto fail;
	}
	if (sysmon_envsys_register(sc->sc_sme))
		goto fail;
	return;
fail:
	aprint_error_dev(sc->sc_dev, "unable to register battery sensors\n");
	sysmon_envsys_destroy(sc->sc_sme);
	sc->sc_sme = NULL;
}

/*
 * hw.pbpmu_sleeptest=1 (diagnostic, 2026-12-20): put the machine to sleep the
 * way the Mac OS ROM does (M2-ICR |= 0x38, PMU 0x7f 'MATT', CPU in SLEEP) and
 * find out how the PMU wakes it.  A soft reset lands in a stub at 0x100 that
 * resumes here; a hard reset reboots the machine.  Devices are not
 * reinitialised.
 */
extern uint32_t pb_sleep_save[];
extern char pb_sreset_stub[], pb_sreset_stub_end[];
int pb_sleep_enter(void);

static int
pbpmu_sysctl_sleeptest(SYSCTLFN_ARGS)
{
	struct sysctlnode node = *rnode;
	struct pbpmu_softc *sc = pbpmu_sc_power;
	volatile uint8_t *icr = (volatile uint8_t *)0x50f2a003;
	static uint8_t vec_save[256];
	uint8_t arg[4] = { 'M', 'A', 'T', 'T' }, resp[4], icr_old;
	size_t sz = pb_sreset_stub_end - pb_sreset_stub;
	register_t msr;
	uint32_t tb0, tb1, a;
	int val = 0, error, n, s, woke;

	node.sysctl_data = &val;
	error = sysctl_lookup(SYSCTLFN_CALL(&node));
	if (error || newp == NULL || val != 1)
		return error;
	if (sc == NULL)
		return ENODEV;
	if (sz > sizeof(vec_save))
		return EINVAL;

	printf("pbpmu: sleep test: going to sleep, wake with a key\n");
	delay(500000);
	s = splhigh();
	msr = mfmsr();
	mtmsr(msr & ~PSL_EE);

	memcpy(vec_save, (void *)0x100, sz);
	memcpy((void *)0x100, pb_sreset_stub, sz);
	__syncicache((void *)0x100, sz);
	memset(pb_sleep_save, 0, 128);
	for (a = 0; a < (uint32_t)ctob(physmem); a += 32)
		__asm volatile("dcbf 0,%0" :: "r"(a) : "memory");
	__asm volatile("sync");

	icr_old = *icr;
	*icr = icr_old | 0x38;
	__asm volatile("eieio; sync");
	n = pbpmu_send(sc, 0x7f, 4, arg, sizeof(resp), resp);
	if (n < 0) {
		woke = -1;
		tb0 = tb1 = 0;
	} else {
		__asm volatile("mftb %0" : "=r"(tb0));
		woke = pb_sleep_enter();
		__asm volatile("mftb %0" : "=r"(tb1));
	}

	*icr = icr_old & 0x7f;
	__asm volatile("eieio; sync");
	memcpy((void *)0x100, vec_save, sz);
	__syncicache((void *)0x100, sz);
	mtmsr(msr);
	splx(s);

	printf("pbpmu: sleep test: PMU reply %d (%#x), woke %d, marker %08x, "
	    "srr0 %08x srr1 %08x, tb sleep %u wake-stub %u\n", n, resp[0], woke,
	    pb_sleep_save[29], pb_sleep_save[26], pb_sleep_save[27],
	    tb1 - tb0, pb_sleep_save[28] - tb0);
	pbpmu_init(sc);
	return 0;
}

static void
pbpmu_sysctl_setup(void)
{
	const struct sysctlnode *n;
	int i;
	static const char *sysctl_names[] = { "pbpmu_power0", "pbpmu_power1" };

	for (i = 0; i < 2; i++)
		sysctl_createv(NULL, 0, NULL, &n, CTLFLAG_PERMANENT | CTLFLAG_READWRITE,
		    CTLTYPE_INT, sysctl_names[i], SYSCTL_DESCR("PMU power control (0x10/0x18 resp. 0x11/0x19)"),
		    pbpmu_sysctl_power, 0, (void *)(intptr_t)i, 0, CTL_HW, CTL_CREATE, CTL_EOL);
	sysctl_createv(NULL, 0, NULL, &n, CTLFLAG_PERMANENT,
	    CTLTYPE_STRING, "pbpmu_battery", SYSCTL_DESCR("PMU smart battery reply (0x6f), hex"),
	    pbpmu_sysctl_battery, 0, NULL, 0, CTL_HW, CTL_CREATE, CTL_EOL);
	sysctl_createv(NULL, 0, NULL, &n, CTLFLAG_PERMANENT | CTLFLAG_READWRITE,
	    CTLTYPE_INT, "pbpmu_brightness", SYSCTL_DESCR("Backlight level for PMU command 0x41 (0-127)"),
	    pbpmu_sysctl_brightness, 0, NULL, 0, CTL_HW, CTL_CREATE, CTL_EOL);
	sysctl_createv(NULL, 0, NULL, &n, CTLFLAG_PERMANENT | CTLFLAG_READWRITE,
	    CTLTYPE_INT, "pbpmu_sleeptest", SYSCTL_DESCR("Write 1: sleep diagnostic (PMU 0x7f)"),
	    pbpmu_sysctl_sleeptest, 0, NULL, 0, CTL_HW, CTL_CREATE, CTL_EOL);
}

static void
pbpmu_attach(device_t parent, device_t self, void *aux)
{
	struct pbpmu_softc *sc = device_private(self);
	struct mainbus_attach_args *maa = aux;
	uint8_t cmd[2] = {2, 0};
	uint8_t resp[16];

	sc->sc_dev = self;
	sc->sc_bst = maa->maa_bst;

	if (bus_space_map(sc->sc_bst, maa->maa_addr, PBPMU_REGSIZE, 0,
	    &sc->sc_ioh) != 0) {
		aprint_error_dev(self, "cannot map registers\n");
		return;
	}
	if (bus_space_map(sc->sc_bst, maa->maa_addr + PBPMU_VIA2_OFS,
	    PB_VIA_REG(3), 0, &sc->sc_ioh2) != 0) {
		aprint_error_dev(self, "cannot map VIA2\n");
		return;
	}

	pbpmu_via_init(sc);

	pbpmu0 = sc;

	sc->sc_ih = intr_establish_xname(maa->maa_irq, IST_LEVEL, IPL_TTY,
	    pbpmu_intr, sc, device_xname(self));
	if (sc->sc_ih == NULL)
		aprint_error_dev(self, "cannot register interrupt %d\n",
		    maa->maa_irq);

	pbpmu_init(sc);

	/* report to PMU that the kernel is running */
	pbpmu_send(sc, PMU_SYSTEM_READY, 1, cmd, 16, resp);

	if (pbpmu_send(sc, PMU_GET_VERSION, 0, NULL, 16, resp) > 1)
		aprint_normal(": PMU version %d\n", resp[1]);
	else
		aprint_normal(": PMU%s\n", sc->sc_failed ?
		    " does not respond (timeout during handshake)" : "");

	/* ADB bus: keyboard and mouse/trackpad are connected directly to the PMU */
	sc->sc_adbops.cookie = sc;
	sc->sc_adbops.send = pbpmu_adb_send;
	sc->sc_adbops.poll = pbpmu_adb_poll;
	sc->sc_adbops.autopoll = pbpmu_autopoll;
	sc->sc_adbops.set_handler = pbpmu_adb_set_handler;
#if NNADB > 0
	config_found(self, &sc->sc_adbops, nadb_print,
	    CFARGS(.iattr = "adb_bus"));
#endif

	sc->sc_todr.todr_gettime = pbpmu_todr_get;
	sc->sc_todr.todr_settime = pbpmu_todr_set;
	sc->sc_todr.todr_dev = self;
	todr_attach(&sc->sc_todr);

	/* Report peripheral power state (serial, etc.), create sysctl */
	/* no PMU command at startup (k48 2026-12-19); only via sysctl */
	pbpmu_sc_power = sc;
	pbpmu_sysctl_setup();
	pbpmu_battery_attach(sc);

	callout_init(&sc->sc_watchdog, 0);
	callout_setfunc(&sc->sc_watchdog, pbpmu_watchdog, sc);
	callout_schedule(&sc->sc_watchdog, hz);
}

/*
 * Interface to the PMU on VIA1: PB4 is the request line (TREQ) to the
 * PMU and must be an output, PB3 is the acknowledge (TACK) and remains an input.
 * PB4 starts high (idle state), so the PMU does not see a request
 * during initialization.
 */
static void
pbpmu_via_init(struct pbpmu_softc *sc)
{

	pbpmu_write_hs(sc, VIA_PB, pbpmu_read_hs(sc, VIA_PB) | PMU_PB_REQ);
	pbpmu_write_hs(sc, VIA_DDRB,
	    pbpmu_read_hs(sc, VIA_DDRB) | PMU_PB_REQ);
}

static void
pbpmu_init(struct pbpmu_softc *sc)
{
	uint8_t pmu_imask, resp[16];

	/*
	 * Interrupts to be acknowledged by the PMU: lid switch and
	 * power button (Environment) as well as ADB.
	 */
	pmu_imask = PMU_INT_ENVIRONMENT | PMU_INT_ADB;
	pbpmu_send(sc, PMU_SET_IMASK, 1, &pmu_imask, 16, resp);
}

/*
 * Register accesses (byte), VIA register r at base + r*0x200
 */
static inline void
pbpmu_write_reg(struct pbpmu_softc *sc, int reg, uint8_t value)
{

	bus_space_write_1(sc->sc_bst, sc->sc_ioh, PB_VIA_REG(reg), value);
}

static inline uint8_t
pbpmu_read_reg(struct pbpmu_softc *sc, int reg)
{

	return bus_space_read_1(sc->sc_bst, sc->sc_ioh, PB_VIA_REG(reg));
}

static inline void
pbpmu_write_hs(struct pbpmu_softc *sc, int reg, uint8_t value)
{

	bus_space_write_1(sc->sc_bst, sc->sc_ioh2, PB_VIA_REG(reg), value);
}

static inline uint8_t
pbpmu_read_hs(struct pbpmu_softc *sc, int reg)
{

	return bus_space_read_1(sc->sc_bst, sc->sc_ioh2, PB_VIA_REG(reg));
}

/* wait until the acknowledge is 'on'; 0 = ok, -1 = timeout */
static int
pbpmu_wait(struct pbpmu_softc *sc, int an)
{
	int n;

	for (n = 0; n < PBPMU_WAIT_US; n++) {
		if (pbpmu_ack_state(sc) == an)
			return 0;
		delay(1);
	}
	sc->sc_failed = 1;
	return -1;
}

static inline int
pbpmu_send_byte(struct pbpmu_softc *sc, uint8_t data)
{

	pbpmu_out(sc);
	pbpmu_write_reg(sc, VIA_SR, data);
	pbpmu_ack_off(sc);
	/* wait for PMU acknowledge */
	if (pbpmu_wait(sc, 1) != 0) {
		pbpmu_ack_on(sc);
		return -1;
	}
	pbpmu_ack_on(sc);
	return pbpmu_wait(sc, 0);
}

static inline int
pbpmu_read_byte(struct pbpmu_softc *sc, uint8_t *data)
{
	volatile uint8_t junk;

	pbpmu_in(sc);
	junk = pbpmu_read_reg(sc, VIA_SR);	/* Dummy read */
	__USE(junk);
	pbpmu_ack_off(sc);
	if (pbpmu_wait(sc, 1) != 0) {
		pbpmu_ack_on(sc);
		return -1;
	}
	pbpmu_ack_on(sc);
	if (pbpmu_wait(sc, 0) != 0)
		return -1;
	*data = pbpmu_read_reg(sc, VIA_SR);
	return 0;
}

/*
 * Shift register direction: shift in (CB2 to SR), clock via CB1
 */
static void
pbpmu_in(struct pbpmu_softc *sc)
{
	volatile uint8_t reg;

	reg = pbpmu_read_reg(sc, VIA_ACR);
	reg &= ~PMU_ACR_SROUT;
	reg |= PMU_ACR_SRIN;
	pbpmu_write_reg(sc, VIA_ACR, reg);
}

/*
 * Shift register direction: shift out (SR to CB2), clock via CB1
 */
static void
pbpmu_out(struct pbpmu_softc *sc)
{
	volatile uint8_t reg;

	reg = pbpmu_read_reg(sc, VIA_ACR);
	reg |= PMU_ACR_SROUT;
	reg |= PMU_ACR_SRIN;
	pbpmu_write_reg(sc, VIA_ACR, reg);
}

/* VIA2 PB2: request to the PMU (active low) */
static void
pbpmu_ack_off(struct pbpmu_softc *sc)
{
	volatile uint8_t reg;

	reg = pbpmu_read_hs(sc, VIA_PB);
	reg &= ~PMU_PB_REQ;
	pbpmu_write_hs(sc, VIA_PB, reg);
}

static void
pbpmu_ack_on(struct pbpmu_softc *sc)
{
	volatile uint8_t reg;

	reg = pbpmu_read_hs(sc, VIA_PB);
	reg |= PMU_PB_REQ;
	pbpmu_write_hs(sc, VIA_PB, reg);
}

/* VIA2 PB1: PMU acknowledgment (active low) */
static int
pbpmu_ack_state(struct pbpmu_softc *sc)
{

	return ((pbpmu_read_hs(sc, VIA_PB) & PMU_PB_ACK) == 0);
}

/*
 * Send command to the PMU and read response (if any). Whether a
 * length byte precedes and how long the response is, is in the
 * tables pm_send_cmd_type/pm_receive_cmd_type.
 */
static int
pbpmu_send(struct pbpmu_softc *sc, int cmd, int length, uint8_t *in_msg,
    int rlen, uint8_t *out_msg)
{
	int i, rcv_len = -1, s;
	uint8_t out_len, intreg;

	s = splhigh();
	intreg = pbpmu_read_reg(sc, VIA_IER);
	intreg &= PMU_VIA_IER_CB1;
	pbpmu_write_reg(sc, VIA_IER, intreg);

	/* wait for idle state */
	if (pbpmu_wait(sc, 0) != 0)
		goto pmu_fail;

	/* send command */
	if (pbpmu_send_byte(sc, cmd) != 0)
		goto pmu_fail;

	/* Send length, if necessary */
	if (pm_send_cmd_type[cmd] < 0) {
		if (pbpmu_send_byte(sc, length) != 0)
			goto pmu_fail;
	}

	for (i = 0; i < length; i++) {
		if (pbpmu_send_byte(sc, in_msg[i]) != 0)
			goto pmu_fail;
	}

	/* check if data can be read */
	rcv_len = pm_receive_cmd_type[cmd];
	if (rcv_len == 0)
		goto done;

	/* read command */
	if (rcv_len == 1) {
		if (pbpmu_read_byte(sc, out_msg) != 0)
			goto pmu_fail;
		goto done;
	} else
		out_msg[0] = cmd;
	if (rcv_len < 0) {
		if (pbpmu_read_byte(sc, &out_len) != 0)
			goto pmu_fail;
		rcv_len = out_len + 1;
	}
	for (i = 1; i < uimin(rcv_len, rlen); i++)
		if (pbpmu_read_byte(sc, &out_msg[i]) != 0)
			goto pmu_fail;

done:
	pbpmu_write_reg(sc, VIA_IER, (intreg == 0) ? 0 : PMU_VIA_IER_ON);
	splx(s);

	return rcv_len;

pmu_fail:
	rcv_len = -1;
	goto done;
}

/*
 * PMU interrupt (VIA1 CB1): clear flag and retrieve pending events with
 * INT_ACK. ADB messages go to the ADB handler; lid open/close
 * events are not yet handled here.
 */
/*
 * Watchdog (k50, 2026-12-19): On real hardware, under k49 the
 * PMU interrupt remained silent after startup (counter stuck at 30, keyboard dead),
 * while PMU commands continued to be answered. A CB1 edge that arrives at
 * a locked level is lost in M2; the PMU then waits forever for
 * INT_ACK. Every 100 ms: if the CB1 flag is set, retrieve it; if no
 * interrupt occurred for 2 s, send INT_ACK once as a precaution (without a message, the PMU answers 0).
 */
static void
pbpmu_watchdog(void *arg)
{
	struct pbpmu_softc *sc = arg;
	int s, prev_rescued;

	s = spltty();
	if (sc->sc_intr_count != 0) {
		sc->sc_intr_count = 0;
		sc->sc_quiet = 0;
	} else if ((pbpmu_read_reg(sc, VIA_IFR) & PMU_VIA_IFR_CB1) != 0 ||
	    ++sc->sc_quiet >= 20) {
		sc->sc_quiet = 0;
		prev_rescued = sc->sc_rescued;
		if ((pbpmu_read_reg(sc, VIA_IFR) & PMU_VIA_IFR_CB1) != 0)
			sc->sc_rescued++;
		(void)pbpmu_intr(sc);
		sc->sc_intr_count = 0;
		if (prev_rescued == 0 && sc->sc_rescued == 1)
			printf("%s: PMU interrupt lost, retrieved by watchdog\n",
			    device_xname(sc->sc_dev));
	}
	splx(s);
	callout_schedule(&sc->sc_watchdog, hz / 10);
}

static int
pbpmu_intr(void *arg)
{
	struct pbpmu_softc *sc = arg;
	int len;
	uint8_t resp[16];

	sc->sc_intr_count++;
	/* clear CB1 flag (writing a 1 clears the flag) */
	pbpmu_write_reg(sc, VIA_IFR, PMU_VIA_IFR_CB1);

	len = pbpmu_send(sc, PMU_INT_ACK, 0, NULL, 16, resp);
	if ((len < 1) || (resp[1] == 0))
		return 1;

	if (resp[1] & PMU_INT_ADB)
		pbpmu_adb_handler(sc, len - 1, &resp[1]);
	else {
		/*
		 * Other PMU events (brightness/volume buttons, PC Card,
		 * environment): not handled yet, log the first ones so the
		 * buttons of the real machine can be identified.
		 */
		static int pbpmu_events_logged;
		char buf[3 * 16 + 1];
		int i, n = 0;

		if (pbpmu_events_logged < 64) {
			pbpmu_events_logged++;
			for (i = 1; i < len && i < 16; i++)
				n += snprintf(buf + n, sizeof(buf) - n, " %02x",
				    resp[i]);
			printf("%s: PMU event, %d bytes:%s\n",
			    device_xname(sc->sc_dev), len - 1, buf);
		}
	}

	return 1;
}

/*
 * pass ADB autopoll mask to the PMU (like macppc pmu_autopoll).
 */
static void
pbpmu_autopoll(void *cookie, int flag)
{
	struct pbpmu_softc *sc = cookie;
	/* magical incantation to re-enable autopolling */
	uint8_t cmd[] = {0, PMU_SET_POLL_MASK, (flag >> 8) & 0xff, flag & 0xff};
	uint8_t resp[16];

	if (sc->sc_autopoll == flag)
		return;

	if (flag) {
		pbpmu_send(sc, PMU_ADB_CMD, 4, cmd, 16, resp);
	} else {
		pbpmu_send(sc, PMU_ADB_POLL_OFF, 0, NULL, 16, resp);
	}
	sc->sc_autopoll = flag & 0xffff;
}

/*
 * distribute incoming ADB messages to the registered handler. The PMU
 * turns off autopoll after each LISTEN, so turn it back on upon its
 * acknowledgment (ACK) (like macppc pmu_adb_handler).
 */
static int
pbpmu_adb_handler(void *cookie, int len, uint8_t *data)
{
	struct pbpmu_softc *sc = cookie;
	uint8_t resp[16];

	if (sc->sc_adb_handler != NULL) {
		sc->sc_adb_handler(sc->sc_adb_cookie, len, data);
		if ((data[1] & 0x0c) == 0x08) {
			uint8_t cmd[] = {0, PMU_SET_POLL_MASK,
			    (sc->sc_autopoll >> 8) & 0xff,
			    sc->sc_autopoll & 0xff};
			pbpmu_send(sc, PMU_ADB_CMD, 4, cmd, 16, resp);
		}
		return 0;
	}
	return -1;
}

/*
 * send ADB command packet to the PMU (like macppc pmu_adb_send).
 */
static int
pbpmu_adb_send(void *cookie, int poll, int command, int len, uint8_t *data)
{
	struct pbpmu_softc *sc = cookie;
	int i;
	uint8_t packet[16], resp[16];

	/* construct an ADB command packet and send it */
	packet[0] = command;
	packet[1] = 0;
	packet[2] = len;
	for (i = 0; i < len; i++)
		packet[i + 3] = data[i];
	(void)pbpmu_send(sc, PMU_ADB_CMD, len + 3, packet, 16, resp);

	return 0;
}

/*
 * trigger PMU poll cycle (for devices without autopoll).
 */
static void
pbpmu_adb_poll(void *cookie)
{
	struct pbpmu_softc *sc = cookie;
	int s;

	s = spltty();
	pbpmu_intr(sc);
	splx(s);
}

/*
 * register callback for incoming ADB messages.
 */
static int
pbpmu_adb_set_handler(void *cookie, void (*handler)(void *, int, uint8_t *),
    void *hcookie)
{
	struct pbpmu_softc *sc = cookie;

	/* register a callback for incoming ADB messages */
	sc->sc_adb_handler = handler;
	sc->sc_adb_cookie = hcookie;
	return 0;
}

static int
pbpmu_todr_get(todr_chip_handle_t tch, struct timeval *tvp)
{
	struct pbpmu_softc *sc = device_private(tch->todr_dev);
	uint32_t sec;
	int count = 10;
	int ok = FALSE;
	uint8_t resp[16];

	while ((count > 0) && (!ok)) {
		pbpmu_send(sc, PMU_READ_RTC, 0, NULL, 16, resp);

		memcpy(&sec, &resp[1], 4);
		tvp->tv_sec = sec - DIFF19041970;
		ok = (sec > DIFF19041970) && (sec < 0xf0000000);
		if (!ok)
			aprint_error_dev(sc->sc_dev,
			    "got garbage from rtc (%08x)\n", sec);
		count--;
	}
	if (count == 0) {
		aprint_error_dev(sc->sc_dev,
		    "unable to get a sane time value\n");
		tvp->tv_sec = 0;
	}
	tvp->tv_usec = 0;
	return 0;
}

static int
pbpmu_todr_set(todr_chip_handle_t tch, struct timeval *tvp)
{
	struct pbpmu_softc *sc = device_private(tch->todr_dev);
	uint32_t sec;
	uint8_t resp[16];

	sec = tvp->tv_sec + DIFF19041970;
	if (pbpmu_send(sc, PMU_SET_RTC, 4, (uint8_t *)&sec, 16, resp) >= 0)
		return 0;
	return -1;
}

void
pb1400_pmu_poweroff(void)
{
	struct pbpmu_softc *sc;
	uint8_t cmd[] = {'M', 'A', 'T', 'T'};
	uint8_t resp[16];

	if (pbpmu0 == NULL)
		return;
	sc = pbpmu0;
	if (pbpmu_send(sc, PMU_POWER_OFF, 4, cmd, 16, resp) >= 0)
		while (1);
}

void
pb1400_pmu_restart(void)
{
	struct pbpmu_softc *sc;
	uint8_t resp[16];

	if (pbpmu0 == NULL)
		return;
	sc = pbpmu0;
	if (pbpmu_send(sc, PMU_RESET_CPU, 0, NULL, 16, resp) >= 0)
		while (1);
}