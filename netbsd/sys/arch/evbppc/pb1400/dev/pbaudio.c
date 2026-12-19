/*	$NetBSD$	*/

/*-
 * Copyright (c) 2017, 2023, 2025 Nathanial Sloss <nathanialsloss@yahoo.com.au>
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

/*
 * Singer behind Whitney: playback via the EASC FIFO register layout.
 * audio(4) interface based on arch/mac68k/obio/ascaudio.c; registers see
 * the local ascreg.h. No recording, no DMA, and no mac68k-VIA accesses.
 * MAME's asc_easc_device serves as a behavioral reference only.
 */

#include <sys/cdefs.h>
__KERNEL_RCSID(0, "$NetBSD$");

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/bus.h>
#include <sys/device.h>
#include <sys/intr.h>
#include <sys/audioio.h>

#include <dev/audio/audio_if.h>
#include <dev/audio/linear.h>

#include <arch/evbppc/pb1400/mainbus.h>

#define PBAUDIO_SIZE		0x2000
#define ASC_FIFO_A		0x000
#define ASC_FIFO_B		0x400
#define ASC_FIFO_LEN		0x400
#define ASC_VERSION		0x800
#define ASC_MODE		0x801
#define  ASC_STOP		0
#define  ASC_FIFO		1
#define ASC_CONTROL		0x802
#define  ASC_STEREO		0x02
#define ASC_FIFOPARAM		0x803
#define  ASC_NONCOMP		0x02
#define ASC_STATUS		0x804
#define  ASC_B_HALF		0x04
#define  ASC_B_EMPTY_FULL	0x08
#define ASC_VOLUME		0x806
#define ASC_PLAYREC		0x80a
#define ASC_TEST		0x80f
#define ASC_SRCA_H		0xf04
#define ASC_SRCA_L		0xf05
#define ASC_A_LEFT_VOL		0xf06
#define ASC_A_RIGHT_VOL		0xf07
#define ASC_CTRLA		0xf08
#define ASC_IRQA		0xf09
#define ASC_SRCB_H		0xf24
#define ASC_SRCB_L		0xf25
#define ASC_B_LEFT_VOL		0xf26
#define ASC_B_RIGHT_VOL		0xf27
#define ASC_CTRLB		0xf28
#define ASC_IRQB		0xf29
#define  ASC_SRC_ENABLE		0x80
#define  ASC_IRQ_DISABLE		0x01
#define ASC_SILENCE		0x80

/* 512 stereo frames per refill; at least one full FIFO per block. */
#define PBAUDIO_QUANTUM		(ASC_FIFO_LEN / 2 * 2)
#define PBAUDIO_BLOCK_MIN	(2 * PBAUDIO_QUANTUM)
#define PBAUDIO_BLOCK_MAX	(8 * PBAUDIO_QUANTUM)

struct pbaudio_softc {
	device_t sc_dev;
	bus_space_tag_t sc_bst;
	bus_space_handle_t sc_bsh;
	kmutex_t sc_lock;
	kmutex_t sc_intr_lock;
	void *sc_ih;
	const uint8_t *sc_start;
	const uint8_t *sc_end;
	const uint8_t *sc_next;
	int sc_blksize;
	int sc_played;
	void (*sc_intr)(void *);
	void *sc_intrarg;
	uint8_t sc_volume;
};

static int pbaudio_match(device_t, cfdata_t, void *);
static void pbaudio_attach(device_t, device_t, void *);
static int pbaudio_intr(void *);
static int pbaudio_query_format(void *, audio_format_query_t *);
static int pbaudio_set_format(void *, int, const audio_params_t *,
    const audio_params_t *, audio_filter_reg_t *, audio_filter_reg_t *);
static int pbaudio_round_blocksize(void *, int, int, const audio_params_t *);
static int pbaudio_trigger_output(void *, void *, void *, int,
    void (*)(void *), void *, const audio_params_t *);
static int pbaudio_halt_output(void *);
static int pbaudio_getdev(void *, struct audio_device *);
static int pbaudio_set_port(void *, mixer_ctrl_t *);
static int pbaudio_get_port(void *, mixer_ctrl_t *);
static int pbaudio_query_devinfo(void *, mixer_devinfo_t *);
static int pbaudio_get_props(void *);
static void pbaudio_get_locks(void *, kmutex_t **, kmutex_t **);

CFATTACH_DECL_NEW(pbaudio, sizeof(struct pbaudio_softc),
    pbaudio_match, pbaudio_attach, NULL, NULL);

static const struct audio_hw_if pbaudio_hw_if = {
	.query_format = pbaudio_query_format,
	.set_format = pbaudio_set_format,
	.round_blocksize = pbaudio_round_blocksize,
	.trigger_output = pbaudio_trigger_output,
	.halt_output = pbaudio_halt_output,
	.getdev = pbaudio_getdev,
	.set_port = pbaudio_set_port,
	.get_port = pbaudio_get_port,
	.query_devinfo = pbaudio_query_devinfo,
	.get_props = pbaudio_get_props,
	.get_locks = pbaudio_get_locks,
};

static const struct audio_format pbaudio_format = {
	.mode = AUMODE_PLAY,
	.encoding = AUDIO_ENCODING_ULINEAR_LE,
	.validbits = 8,
	.precision = 8,
	.channels = 2,
	.channel_mask = AUFMT_STEREO,
	.frequency_type = 1,
	.frequency = { 22050 },
};

enum {
	PBAUDIO_OUTPUT_CLASS,
	PBAUDIO_MASTER,
};

static void
pbaudio_write(struct pbaudio_softc *sc, bus_size_t reg, uint8_t value)
{
	bus_space_write_1(sc->sc_bst, sc->sc_bsh, reg, value);
}

static uint8_t
pbaudio_read(struct pbaudio_softc *sc, bus_size_t reg)
{
	return bus_space_read_1(sc->sc_bst, sc->sc_bsh, reg);
}

static void
pbaudio_stop(struct pbaudio_softc *sc)
{
	unsigned int i;

	pbaudio_write(sc, ASC_IRQA, ASC_IRQ_DISABLE);
	pbaudio_write(sc, ASC_IRQB, ASC_IRQ_DISABLE);
	/*
	 * MODE=0 holds the last output sample (asc.cpp:1948-1953).
	 * A mode change only resets the FIFO pointers (:2170-2179).
	 * Therefore, overwrite both FIFO RAMs with unsigned silence and output this
	 * before shutting down. Without SRC, 100 us is sufficient for
	 * several 44100-Hz samples, regardless of the old SRC phase.
	 */
	pbaudio_write(sc, ASC_MODE, ASC_STOP);
	pbaudio_write(sc, ASC_CONTROL, ASC_STEREO);
	pbaudio_write(sc, ASC_TEST, 0);
	pbaudio_write(sc, ASC_PLAYREC, 0);
	pbaudio_write(sc, ASC_FIFOPARAM, ASC_NONCOMP);
	pbaudio_write(sc, ASC_CTRLA, 0);
	pbaudio_write(sc, ASC_CTRLB, 0);
	pbaudio_write(sc, ASC_MODE, ASC_FIFO);
	for (i = 0; i < ASC_FIFO_LEN; i++) {
		pbaudio_write(sc, ASC_FIFO_A, ASC_SILENCE);
		pbaudio_write(sc, ASC_FIFO_B, ASC_SILENCE);
	}
	delay(100);
	/* VERSION forces a stream update in MAME; STATUS does not. */
	(void)pbaudio_read(sc, ASC_VERSION);
	pbaudio_write(sc, ASC_MODE, ASC_STOP);
	(void)pbaudio_read(sc, ASC_STATUS);
}

static void
pbaudio_volume(struct pbaudio_softc *sc)
{
	const uint8_t level = sc->sc_volume >> 5;

	/* Like ascaudio: EASC level 0..7, no higher gain values. */
	pbaudio_write(sc, ASC_A_LEFT_VOL, level);
	pbaudio_write(sc, ASC_A_RIGHT_VOL, level);
	pbaudio_write(sc, ASC_B_LEFT_VOL, level);
	pbaudio_write(sc, ASC_B_RIGHT_VOL, level);
	/* asc.cpp:30: internal level in bits 2..4, Sony level in bits 5..7. */
	pbaudio_write(sc, ASC_VOLUME, (level << 2) | (level << 5));
}

static int
pbaudio_match(device_t parent, cfdata_t cf, void *aux)
{
	struct mainbus_attach_args *maa = aux;

	return strcmp(maa->maa_name, "pbaudio") == 0;
}

static void
pbaudio_attach(device_t parent, device_t self, void *aux)
{
	struct pbaudio_softc *sc = device_private(self);
	struct mainbus_attach_args *maa = aux;
	uint8_t chip_version;

	sc->sc_dev = self;
	sc->sc_bst = maa->maa_bst;
	if (bus_space_map(sc->sc_bst, maa->maa_addr, PBAUDIO_SIZE, 0,
	    &sc->sc_bsh) != 0) {
		aprint_error(": cannot map registers\n");
		return;
	}

	pbaudio_stop(sc);
	chip_version = pbaudio_read(sc, ASC_VERSION);
	aprint_normal(": Singer/EASC, Version 0x%02x, 22050 Hz, Stereo\n",
	    chip_version);

	mutex_init(&sc->sc_lock, MUTEX_DEFAULT, IPL_NONE);
	mutex_init(&sc->sc_intr_lock, MUTEX_DEFAULT, IPL_AUDIO);
	sc->sc_volume = 180;
	pbaudio_volume(sc);

	sc->sc_ih = intr_establish_xname(maa->maa_irq, IST_LEVEL, IPL_AUDIO,
	    pbaudio_intr, sc, device_xname(self));
	if (sc->sc_ih == NULL) {
		aprint_error_dev(self, "cannot register interrupt %d\n",
		    maa->maa_irq);
		mutex_destroy(&sc->sc_intr_lock);
		mutex_destroy(&sc->sc_lock);
		bus_space_unmap(sc->sc_bst, sc->sc_bsh, PBAUDIO_SIZE);
		return;
	}

	audio_attach_mi(&pbaudio_hw_if, sc, self);
}

static int
pbaudio_query_format(void *opaque, audio_format_query_t *afp)
{
	return audio_query_format(&pbaudio_format, 1, afp);
}

static int
pbaudio_set_format(void *opaque, int setmode,
    const audio_params_t *play, const audio_params_t *rec,
    audio_filter_reg_t *pfil, audio_filter_reg_t *rfil)
{
	if (setmode != AUMODE_PLAY ||
	    audio_indexof_format(&pbaudio_format, 1, AUMODE_PLAY, play) < 0)
		return EINVAL;
	/*
	 * audio_mixsample_to_linear sets the unsigned bias for internal
	 * 16-bit at bit 31; after >> 8 it is missing in the output byte.
	 * This filter, however, provides 0x80 for silence (asc.cpp:1981/2004).
	 */
	pfil->codec = audio_internal_to_linear8;
	pfil->context = NULL;
	return 0;
}

static int
pbaudio_round_blocksize(void *opaque, int blksize, int mode,
    const audio_params_t *params)
{
	blksize = uimin(uimax(blksize, PBAUDIO_BLOCK_MIN), PBAUDIO_BLOCK_MAX);
	return roundup(blksize, PBAUDIO_QUANTUM);
}

static void
pbaudio_fill(struct pbaudio_softc *sc, unsigned int frames)
{
	unsigned int i;

	KASSERT(mutex_owned(&sc->sc_intr_lock));
	for (i = 0; i < frames; i++) {
		/* Left/right samples into the two separate byte FIFOs. */
		pbaudio_write(sc, ASC_FIFO_A, *sc->sc_next++);
		pbaudio_write(sc, ASC_FIFO_B, *sc->sc_next++);
		if (sc->sc_next == sc->sc_end)
			sc->sc_next = sc->sc_start;
	}
}

static int
pbaudio_trigger_output(void *opaque, void *start, void *end, int blksize,
    void (*intr)(void *), void *intrarg, const audio_params_t *params)
{
	struct pbaudio_softc *sc = opaque;
	const size_t size = (uint8_t *)end - (uint8_t *)start;

	KASSERT(mutex_owned(&sc->sc_intr_lock));
	if (blksize < PBAUDIO_BLOCK_MIN || blksize > PBAUDIO_BLOCK_MAX ||
	    blksize % PBAUDIO_QUANTUM != 0 || size < 2 * (size_t)blksize ||
	    size % blksize != 0)
		return EINVAL;

	pbaudio_stop(sc);
	sc->sc_start = start;
	sc->sc_end = end;
	sc->sc_next = start;
	sc->sc_blksize = blksize;
	sc->sc_played = 0;
	sc->sc_intr = intr;
	sc->sc_intrarg = intrarg;

	pbaudio_write(sc, ASC_TEST, 0);
	pbaudio_write(sc, ASC_PLAYREC, 0);
	/* EASC ignores CONTROL; the original ASC requires bit 1. */
	pbaudio_write(sc, ASC_CONTROL, ASC_STEREO);
	pbaudio_write(sc, ASC_FIFOPARAM, ASC_NONCOMP);
	/* EASC: 44100 * (0x7fff + 1) / 65536 = 22050 Hz per FIFO. */
	pbaudio_write(sc, ASC_SRCA_H, 0x7f);
	pbaudio_write(sc, ASC_SRCA_L, 0xff);
	pbaudio_write(sc, ASC_SRCB_H, 0x7f);
	pbaudio_write(sc, ASC_SRCB_L, 0xff);
	pbaudio_write(sc, ASC_CTRLA, ASC_SRC_ENABLE);
	pbaudio_write(sc, ASC_CTRLB, ASC_SRC_ENABLE);
	pbaudio_volume(sc);

	/* The mode change empties the FIFOs: only refill afterwards. */
	pbaudio_write(sc, ASC_MODE, ASC_FIFO);
	pbaudio_fill(sc, ASC_FIFO_LEN);
	(void)pbaudio_read(sc, ASC_STATUS);
	/* Both channels run at the same speed; FIFO B clocks the refill. */
	pbaudio_write(sc, ASC_IRQB, 0);
	return 0;
}

static int
pbaudio_intr(void *opaque)
{
	struct pbaudio_softc *sc = opaque;
	uint8_t status;

	mutex_enter(&sc->sc_intr_lock);
	status = pbaudio_read(sc, ASC_STATUS);
	if (sc->sc_intr == NULL) {
		pbaudio_stop(sc);
		mutex_exit(&sc->sc_intr_lock);
		return 1;
	}
	if ((status & ASC_B_HALF) == 0) {
		mutex_exit(&sc->sc_intr_lock);
		return 0;
	}

	/*
	 * Reading status alone does not clear the level for a half-empty EASC FIFO.
	 * Lock the source, refill limited, then unlock again. Whitney
	 * follows the ASC line; the ICR acknowledgment is handled by pic_m2.c.
	 */
	pbaudio_write(sc, ASC_IRQB, ASC_IRQ_DISABLE);
	/*
	 * HALF together with EMPTY/FULL means empty, not full.
	 * On underrun, EASC continues reading the old sample at the stationary rdptr
	 * (asc.cpp:2029-2040). First output silence, then continue with empty FIFOs.
	 * Do not consume/credit additional ring data.
	 */
	if ((status & ASC_B_EMPTY_FULL) != 0) {
		pbaudio_stop(sc);
		pbaudio_write(sc, ASC_CTRLA, ASC_SRC_ENABLE);
		pbaudio_write(sc, ASC_CTRLB, ASC_SRC_ENABLE);
		pbaudio_write(sc, ASC_MODE, ASC_FIFO);
	}
	pbaudio_fill(sc, ASC_FIFO_LEN / 2);
	(void)pbaudio_read(sc, ASC_STATUS);

	/*
	 * Report only consumed FIFO halves, not the refill.
	 * Even after an underrun, credit at most one half; thus
	 * a block that has not yet been fully played is never freed.
	 */
	sc->sc_played += PBAUDIO_QUANTUM;
	if (sc->sc_played == sc->sc_blksize) {
		sc->sc_played = 0;
		sc->sc_intr(sc->sc_intrarg);
	}
	pbaudio_write(sc, ASC_IRQB, 0);
	mutex_exit(&sc->sc_intr_lock);
	return 1;
}

static int
pbaudio_halt_output(void *opaque)
{
	struct pbaudio_softc *sc = opaque;

	KASSERT(mutex_owned(&sc->sc_intr_lock));
	pbaudio_stop(sc);
	sc->sc_intr = NULL;
	sc->sc_intrarg = NULL;
	sc->sc_start = sc->sc_end = sc->sc_next = NULL;
	sc->sc_played = 0;
	return 0;
}

static int
pbaudio_getdev(void *opaque, struct audio_device *dev)
{
	strlcpy(dev->name, "Singer EASC", sizeof(dev->name));
	strlcpy(dev->version, "1", sizeof(dev->version));
	strlcpy(dev->config, "pbaudio", sizeof(dev->config));
	return 0;
}

static int
pbaudio_set_port(void *opaque, mixer_ctrl_t *mc)
{
	struct pbaudio_softc *sc = opaque;

	if (mc->dev != PBAUDIO_MASTER)
		return ENXIO;
	if (mc->type != AUDIO_MIXER_VALUE || mc->un.value.num_channels != 1)
		return EINVAL;
	mutex_enter(&sc->sc_intr_lock);
	sc->sc_volume = mc->un.value.level[AUDIO_MIXER_LEVEL_MONO];
	pbaudio_volume(sc);
	mutex_exit(&sc->sc_intr_lock);
	return 0;
}

static int
pbaudio_get_port(void *opaque, mixer_ctrl_t *mc)
{
	struct pbaudio_softc *sc = opaque;

	if (mc->dev != PBAUDIO_MASTER)
		return ENXIO;
	if (mc->type != AUDIO_MIXER_VALUE || mc->un.value.num_channels != 1)
		return EINVAL;
	mc->un.value.level[AUDIO_MIXER_LEVEL_MONO] = sc->sc_volume;
	return 0;
}

static int
pbaudio_query_devinfo(void *opaque, mixer_devinfo_t *di)
{
	di->mixer_class = PBAUDIO_OUTPUT_CLASS;
	di->next = di->prev = AUDIO_MIXER_LAST;
	switch (di->index) {
	case PBAUDIO_OUTPUT_CLASS:
		di->type = AUDIO_MIXER_CLASS;
		strlcpy(di->label.name, AudioCoutputs, sizeof(di->label.name));
		return 0;
	case PBAUDIO_MASTER:
		di->type = AUDIO_MIXER_VALUE;
		strlcpy(di->label.name, AudioNmaster, sizeof(di->label.name));
		di->un.v.num_channels = 1;
		di->un.v.delta = 32;
		strlcpy(di->un.v.units.name, AudioNvolume,
		    sizeof(di->un.v.units.name));
		return 0;
	default:
		return ENXIO;
	}
}

static int
pbaudio_get_props(void *opaque)
{
	return AUDIO_PROP_PLAYBACK;
}

static void
pbaudio_get_locks(void *opaque, kmutex_t **intr, kmutex_t **thread)
{
	struct pbaudio_softc *sc = opaque;

	*intr = &sc->sc_intr_lock;
	*thread = &sc->sc_lock;
}
