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
 * Early console via the SCC (Channel A = serial port), in polling mode.
 * 9600 baud (standard for MAME null modems), 8N1, clock RTxC = 3.6864 MHz. Replaced as soon as zstty attaches.
 */

#include <sys/cdefs.h>
__KERNEL_RCSID(0, "$NetBSD$");

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/conf.h>
#include <dev/cons.h>
#include <dev/wscons/wsconsio.h>

#include <powerpc/pio.h>

#include <arch/evbppc/pb1400/pb1400var.h>

#define SCC_ACTL	(PB_IO_BASE + PB_SCC_OFS + 2)
#define SCC_ADATA	(PB_IO_BASE + PB_SCC_OFS + 6)

#define RR0_RXCHAR	0x01
#define RR0_TXEMPTY	0x04

#ifndef PB1400_CONSPEED_TC
#define PB1400_CONSPEED_TC	10	/* 9600: 3686400 / (32 * 9600) - 2; 57600 = 0 */
#endif

static void
scc_wr(int reg, uint8_t val)
{
	out8(SCC_ACTL, reg);
	out8(SCC_ACTL, val);
}

static void
pb1400_scc_init(void)
{
	(void)in8(SCC_ACTL);		/* Reset register pointer */
	scc_wr(9, 0x80);		/* Reset Channel A */
	delay(10);
	scc_wr(4, 0x44);		/* x16, 1 stop bit, no parity */
	scc_wr(3, 0xc0);		/* Rx 8 Bit */
	scc_wr(5, 0x60 | 0x82);		/* Tx 8 Bit, DTR, RTS */
	scc_wr(11, 0x50);		/* Rx/Tx clock = baud rate generator */
	scc_wr(12, PB1400_CONSPEED_TC & 0xff);
	scc_wr(13, (PB1400_CONSPEED_TC >> 8) & 0xff);
	scc_wr(14, 0x01);		/* Enable BRG, source RTxC */
	scc_wr(3, 0xc1);		/* Rx an */
	scc_wr(5, 0x60 | 0x8a);		/* Tx an */
	scc_wr(1, 0x00);		/* No interrupts */
	scc_wr(9, 0x00);		/* Disable MIE */
}

int
pb1400_cngetc(dev_t dev)
{
	while ((in8(SCC_ACTL) & RR0_RXCHAR) == 0)
		;
	return in8(SCC_ADATA);
}

static int
pb1400_cngetc_poll(dev_t dev)
{
	if ((in8(SCC_ACTL) & RR0_RXCHAR) == 0)
		return -1;
	return in8(SCC_ADATA);
}

/*
 * Early screen output: writes each console output additionally directly into
 * the frame buffer (Spleen 8x16 from wsfont), until ecscfb/wsdisplay takes over the console.
 * On real hardware without a serial cable, the only view of the
 * early boot and an early panic. 8, 16 and 32 bpp; black on white.
 * At the bottom edge, it continues at the top (no scrolling, VRAM is slow).
 */
extern struct wsdisplay_font spleen8x16;

static struct {
	uintptr_t base;
	u_int row, bpp, cols, lines, col, line;
} efb;

static void
efb_fill(uintptr_t p, u_int n, u_int bg)
{
	u_int i;

	for (i = 0; i < n; i += efb.bpp) {
		switch (efb.bpp) {
		case 1: *(volatile uint8_t *)(p + i) = bg; break;
		case 2: *(volatile uint16_t *)(p + i) = bg; break;
		default: *(volatile uint32_t *)(p + i) = bg; break;
		}
		if (((p + i) & 31) == 0)
			__asm volatile ("dcbf 0,%0" :: "r"(p + i));
	}
	__asm volatile ("dcbf 0,%0; sync" :: "r"(p + n - 1));
}

static u_int
efb_color(int vg)
{
	switch (efb.bpp) {
	case 1: return vg ? 0xff : 0x00;	/* Mac-CLUT: 0 white, 255 black */
	case 2: return vg ? 0x0000 : 0x7fff;
	default: return vg ? 0x000000 : 0xffffff;
	}
}

static void
efb_newline(void)
{
	u_int y;

	efb.col = 0;
	if (++efb.line >= efb.lines)
		efb.line = 0;
	for (y = 0; y < 16; y++)
		efb_fill(efb.base + (efb.line * 16 + y) * efb.row,
		    efb.cols * 8 * efb.bpp, efb_color(0));
}

static void
efb_putc(int c)
{
	const u_char *g;
	uintptr_t p;
	u_int x, y;

	c &= 0xff;
	if (c == '\n') {
		efb_newline();
		return;
	}
	if (c == '\r') {
		efb.col = 0;
		return;
	}
	if (c == '\b') {
		if (efb.col > 0)
			efb.col--;
		return;
	}
	if (c < spleen8x16.firstchar ||
	    c >= spleen8x16.firstchar + spleen8x16.numchars)
		c = '?';
	if (efb.col >= efb.cols)
		efb_newline();
	g = (const u_char *)spleen8x16.data + (c - spleen8x16.firstchar) * 16;
	for (y = 0; y < 16; y++) {
		p = efb.base + (efb.line * 16 + y) * efb.row + efb.col * 8 * efb.bpp;
		for (x = 0; x < 8; x++) {
			u_int f = efb_color((g[y] << x) & 0x80);
			switch (efb.bpp) {
			case 1: *(volatile uint8_t *)(p + x) = f; break;
			case 2: *(volatile uint16_t *)(p + 2 * x) = f; break;
			default: *(volatile uint32_t *)(p + 4 * x) = f; break;
			}
		}
		__asm volatile ("dcbf 0,%0; dcbf 0,%1" ::
		    "r"(p), "r"(p + 8 * efb.bpp - 1));
	}
	__asm volatile ("sync");
	efb.col++;
}

void
pb1400_earlyfb_attach(uint32_t base, u_int width, u_int height, u_int depth,
    u_int rowbytes)
{
	if (base == 0 || rowbytes == 0 || width < 8 || height < 16 ||
	    (depth != 8 && depth != 16 && depth != 32))
		return;
	efb.base = base;
	efb.row = rowbytes;
	efb.bpp = depth / 8;
	efb.cols = width / 8;
	efb.lines = height / 16;
	efb.line = 9;			/* Below the loader's diagnostic lines */
	efb_newline();
}

void
pb1400_cnputc(dev_t dev, int c)
{
	if (efb.base != 0 && cn_tab != NULL && cn_tab->cn_putc == pb1400_cnputc)
		efb_putc(c);
	int spin = 200000;		/* XXX temporary: do not wait indefinitely */

	if (c == '\n')
		pb1400_cnputc(dev, '\r');
	while ((in8(SCC_ACTL) & RR0_TXEMPTY) == 0 && --spin > 0)
		;
	if (spin > 0)
		out8(SCC_ADATA, c);
}

static void
pb1400_cnpollc(dev_t dev, int on)
{
}

static int
pb1400_cngetc_any(dev_t dev)
{
	int c;

	do {
		c = pb1400_cngetc_poll(dev);
	} while (c < 0);
	return c;
}

static struct consdev pb1400_earlycons = {
	.cn_getc = pb1400_cngetc_any,
	.cn_putc = pb1400_cnputc,
	.cn_pollc = pb1400_cnpollc,
	.cn_dev = NODEV,
	.cn_pri = CN_NORMAL,
};

void
pb1400_cnattach_early(void)
{
	pb1400_scc_init();
	cn_tab = &pb1400_earlycons;
}
