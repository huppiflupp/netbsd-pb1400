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
 * LCD controller ECSC (Enhanced Color Screen Controller): Connection of the
 * MI driver genfb for the internal display (800x600, 8 bit).
 *
 * The frame buffer is located at pb1400_bi.bi_disp_base (0x60000000), width
 * and height are in bi_disp_rect (left, top, right, bottom), the depth
 * is in bi_disp_depth and the line length in bi_disp_rowbytes -- all
 * information from BootX. The area is already mapped via BAT, genfb
 * operates on kernel virtual memory (bus_space_vaddr).
 *
 * The color table (CLUT, 256 entries) is written via the ECSC registers at
 * PB_IO_BASE + PB_ECSC_OFS (0x50f20000): Index to offset
 * 0x40, then the three bytes R, G, B sequentially to offset 0x42; the
 * index then continues automatically.
 *
 * Without "console=serial" on the command line, wsdisplay0 becomes the system console
 * (boot messages, rc output and login on the display, input via the
 * ADB keyboard). Kernel messages are also sent to the
 * serial console via v_putc, so that debugging and test automation continue to work.
 * With "console=serial", the serial interface remains the system console and
 * wsdisplay0 remains a second console as before.
 */

#include <sys/cdefs.h>
__KERNEL_RCSID(0, "$NetBSD$");

#include <sys/param.h>
#include <sys/bus.h>
#include <sys/device.h>
#include <sys/systm.h>
#include <dev/cons.h>

#include <dev/wsfb/genfbvar.h>

#include <arch/evbppc/pb1400/pb1400var.h>
#include <arch/evbppc/pb1400/mainbus.h>

extern const u_char rasops_cmap[768];

static struct consdev *ecscfb_sercn;	/* serial console before takeover */

/* Kernel output to the screen (cnputc) and additionally serial */
static void
ecscfb_dualputc(int c)
{
	struct consdev *cn = ecscfb_sercn;

	cnputc(c);
	if (cn != NULL && cn->cn_putc != NULL) {
		if (c == '\n')
			(*cn->cn_putc)(cn->cn_dev, '\r');
		(*cn->cn_putc)(cn->cn_dev, c);
	}
}

#define ECSC_REGSIZE		0x100	/* ECSC register window */
#define ECSC_CLUT_INDEX		0x40	/* Write CLUT index */
#define ECSC_CLUT_DATA		0x42	/* CLUT data: R, G, B sequentially */

struct ecscfb_softc {
	struct genfb_softc sc_gen;
	bus_space_tag_t sc_bst;
	bus_space_handle_t sc_ioh;	/* ECSC register (CLUT) */
	bus_space_handle_t sc_fbh;	/* Framebuffer */
	bus_addr_t sc_fbpa;		/* physical address of the framebuffer */
	bus_size_t sc_fbsize;
};

static int	ecscfb_match(device_t, cfdata_t, void *);
static void	ecscfb_attach(device_t, device_t, void *);
static int	ecscfb_ioctl(void *, void *, u_long, void *, int,
		    struct lwp *);
static paddr_t	ecscfb_mmap(void *, void *, off_t, int);
static void	ecscfb_set_mapreg(void *, int, int, int, int);

static struct genfb_ops ecscfb_ops = {
	.genfb_ioctl = ecscfb_ioctl,
	.genfb_mmap = ecscfb_mmap,
};

static struct genfb_parameter_callback ecscfb_brightness_cb, ecscfb_backlight_cb;
static struct genfb_colormap_callback ecscfb_cmcb = {
	.gcc_set_mapreg = ecscfb_set_mapreg,
};

CFATTACH_DECL_NEW(ecscfb, sizeof(struct ecscfb_softc),
    ecscfb_match, ecscfb_attach, NULL, NULL);

static int
ecscfb_match(device_t parent, cfdata_t match, void *aux)
{
	struct mainbus_attach_args *maa = aux;

	if (strcmp(maa->maa_name, "ecscfb") != 0)
		return 0;

	return 1;
}

static void
ecscfb_attach(device_t parent, device_t self, void *aux)
{
	struct ecscfb_softc *sc = device_private(self);
	struct mainbus_attach_args *maa = aux;
	struct bootx_info *bi = &pb1400_bi;
	prop_dictionary_t dict = device_properties(self);
	u_int width, height, depth, rowbytes;
	bus_addr_t fbaddr;
	bus_size_t fbsize;
	void *fbvaddr;
	int i;

	sc->sc_gen.sc_dev = self;
	sc->sc_bst = maa->maa_bst;

	/* ECSC registers for the color table */
	if (bus_space_map(sc->sc_bst, PB_IO_BASE + PB_ECSC_OFS,
	    ECSC_REGSIZE, 0, &sc->sc_ioh) != 0) {
		aprint_error_dev(self, "cannot map the registers\n");
		return;
	}

	width = bi->bi_disp_rect[2] - bi->bi_disp_rect[0];
	height = bi->bi_disp_rect[3] - bi->bi_disp_rect[1];
	depth = bi->bi_disp_depth;
	rowbytes = bi->bi_disp_rowbytes;
	if (width == 0 || height == 0 || depth == 0 || rowbytes == 0) {
		aprint_error_dev(self, "BootX reports no display\n");
		return;
	}

	fbaddr = bi->bi_disp_base;
	if (fbaddr == 0)
		fbaddr = maa->maa_addr;
	fbsize = bi->bi_fb_size;
	if (fbsize == 0)
		fbsize = (bus_size_t)height * rowbytes;

	if (bus_space_map(sc->sc_bst, fbaddr, fbsize,
	    BUS_SPACE_MAP_LINEAR, &sc->sc_fbh) != 0) {
		aprint_error_dev(self, "cannot map the framebuffer\n");
		return;
	}
	fbvaddr = bus_space_vaddr(sc->sc_bst, sc->sc_fbh);
	sc->sc_fbpa = fbaddr;
	sc->sc_fbsize = fbsize;

	prop_dictionary_set_uint32(dict, "width", width);
	prop_dictionary_set_uint32(dict, "height", height);
	prop_dictionary_set_uint32(dict, "depth", depth);
	prop_dictionary_set_uint32(dict, "linebytes", rowbytes);
	prop_dictionary_set_uint32(dict, "address", (uint32_t)fbaddr);
	prop_dictionary_set_uint64(dict, "virtual_address",
	    (uintptr_t)fbvaddr);
	ecscfb_cmcb.gcc_cookie = sc;
	prop_dictionary_set_uint64(dict, "cmap_callback",
	    (uintptr_t)&ecscfb_cmcb);
	prop_dictionary_set_bool(dict, "is_console", pb1400_fbcons);
	prop_dictionary_set_uint64(dict, "brightness_callback",
	    (uintptr_t)&ecscfb_brightness_cb);
	prop_dictionary_set_uint64(dict, "backlight_callback",
	    (uintptr_t)&ecscfb_backlight_cb);
	/*
	 * Shadow framebuffer in RAM (~470 KB): rasops reads from RAM when scrolling
	 * instead of from uncached VRAM and writes only to it.
	 */
	prop_dictionary_set_bool(dict, "enable_shadowfb", true);

	genfb_init(&sc->sc_gen);

	aprint_naive("\n");
	aprint_normal(": %u x %u, %u Bit%s\n", width, height, depth,
	    pb1400_fbcons ? ", Console" : "");

	ecscfb_sercn = cn_tab;
	genfb_attach(&sc->sc_gen, &ecscfb_ops);
	/*
	 * Kernel messages additionally serial only with "sermirror" in the
	 * command line: 9600 baud costs ~1 ms per character (k44, 2026-12-19).
	 */
	if (pb1400_fbcons && cn_tab != ecscfb_sercn &&
	    strstr(pb1400_cmdline, "nomirror") == NULL)
		v_putc = ecscfb_dualputc;
	else
		ecscfb_sercn = NULL;

	/*
	 * Standard palette: rasops ANSI colors instead of the r3g3b2 table,
	 * the hardware that genfb writes itself.
	 */
	for (i = 0; i < 256; i++) {
		ecscfb_set_mapreg(sc, i, rasops_cmap[i * 3],
		    rasops_cmap[i * 3 + 1], rasops_cmap[i * 3 + 2]);
	}
}

/*
 * Write CLUT entry: set index, then R, G, B; the index continues
 * afterwards itself.
 */
static void
ecscfb_set_mapreg(void *v, int idx, int r, int g, int b)
{
	struct ecscfb_softc *sc = v;

	bus_space_write_1(sc->sc_bst, sc->sc_ioh, ECSC_CLUT_INDEX, idx);
	bus_space_write_1(sc->sc_bst, sc->sc_ioh, ECSC_CLUT_DATA, r);
	bus_space_write_1(sc->sc_bst, sc->sc_ioh, ECSC_CLUT_DATA, g);
	bus_space_write_1(sc->sc_bst, sc->sc_ioh, ECSC_CLUT_DATA, b);
}

/*
 * wsdisplay brightness (0-255) and backlight (0/1) through the PMU backlight
 * command 0x41.  Its 7-bit level runs the other way round: measured on a
 * PowerBook 1400cs with a camera, 1 is the brightest, the light fades from
 * about 60 on and is off from about 100; 0 is dim again.  So 1-255 maps to
 * 96-1 and "off" (backlight 0 or brightness 0) sends 127.  The power control
 * bit for the backlight (pbpmu_set_backlight) is not used: unverified here.
 * pbpmu may attach after ecscfb, then the calls return ENODEV.
 */
#define ECSCFB_PMU_OFF		127
#define ECSCFB_PMU_DIM		96
#define ECSCFB_PMU_BRIGHT	1

static int ecscfb_level = 255;		/* wsdisplay brightness */
static int ecscfb_light = 1;		/* wsdisplay backlight */

static int
ecscfb_pmu_level(int val)
{

	if (val <= 0)
		return ECSCFB_PMU_OFF;
	return ECSCFB_PMU_DIM -
	    (val - 1) * (ECSCFB_PMU_DIM - ECSCFB_PMU_BRIGHT) / 254;
}

static int
ecscfb_get_brightness(void *cookie, int *val)
{

	*val = ecscfb_level;
	return 0;
}

static int
ecscfb_set_brightness(void *cookie, int val)
{

	if (val < 0)
		val = 0;
	if (val > 255)
		val = 255;
	ecscfb_level = val;
	if (!ecscfb_light)
		return 0;
	return pbpmu_set_brightness(ecscfb_pmu_level(val));
}

static int
ecscfb_upd_brightness(void *cookie, int delta)
{

	return ecscfb_set_brightness(cookie, ecscfb_level + delta);
}

static int
ecscfb_get_backlight(void *cookie, int *val)
{

	*val = ecscfb_light;
	return 0;
}

static int
ecscfb_set_backlight(void *cookie, int val)
{

	ecscfb_light = val != 0;
	return pbpmu_set_brightness(ecscfb_light ?
	    ecscfb_pmu_level(ecscfb_level) : ECSCFB_PMU_OFF);
}

static struct genfb_parameter_callback ecscfb_brightness_cb = {
	.gpc_get_parameter = ecscfb_get_brightness,
	.gpc_set_parameter = ecscfb_set_brightness,
	.gpc_upd_parameter = ecscfb_upd_brightness,
};

static struct genfb_parameter_callback ecscfb_backlight_cb = {
	.gpc_get_parameter = ecscfb_get_backlight,
	.gpc_set_parameter = ecscfb_set_backlight,
};

static int
ecscfb_ioctl(void *v, void *vs, u_long cmd, void *data, int flag,
    struct lwp *l)
{

	switch (cmd) {
	case WSDISPLAYIO_GTYPE:
		*(u_int *)data = WSDISPLAY_TYPE_GENFB;
		return 0;
	}

	return EPASSTHROUGH;
}

static paddr_t
ecscfb_mmap(void *v, void *vs, off_t off, int prot)
{
	struct ecscfb_softc *sc = v;

	/*
	 * Framebuffer from offset 0 (X11 wsfb), uncached like in the kernel.
	 * Guarded (PTE WIMG = I+G) unless machdep.vram_guarded=0 /
	 * PB1400_VRAM_NOGUARD: then I only (PMAP_MD_PREFETCHABLE).  Applies
	 * to mappings faulted in after the switch (restart X).
	 */
	if (off < 0 || off >= sc->sc_fbsize)
		return -1;
	return bus_space_mmap(sc->sc_bst, sc->sc_fbpa, off, prot,
	    pb1400_vram_guarded ? 0 : BUS_SPACE_MAP_PREFETCHABLE);
}