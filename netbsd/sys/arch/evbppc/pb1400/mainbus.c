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
#include <sys/bus.h>

#include <arch/evbppc/pb1400/pb1400var.h>
#include <arch/evbppc/pb1400/mainbus.h>

#include "locators.h"

static int	mainbus_match(device_t, cfdata_t, void *);
static void	mainbus_attach(device_t, device_t, void *);

CFATTACH_DECL_NEW(mainbus, 0, mainbus_match, mainbus_attach, NULL, NULL);

/*
 * Fixed device list: without Open Firmware there is nothing to query.
 */
static const struct {
	const char	*name;
	bus_addr_t	addr;
	int		irq;
} pb1400_devs[] = {
	{ "cpu",	0,				-1 },
	{ "zsc",	PB_IO_BASE + PB_SCC_OFS,	PB_IRQ_SCC },
	{ "pbpmu",	PB_IO_BASE + PB_VIA1_OFS,	PB_IRQ_VIA1_CB1 },
	{ "wdc",	PB_IO_BASE + PB_IDE_OFS,	PB_IRQ_IDE },
	{ "wdc",	PB_IO_BASE + PB_IDE_BAY_OFS, PB_IRQ_IDE_BAY },
	{ "pbsbc",	PB_IO_BASE + PB_SCSI_OFS,	PB_IRQ_SCSI },
	{ "ecscfb",	PB_VRAM_BASE,			PB_IRQ_VBL },
	{ "trex",	PB_IO_BASE + PB_TREX_OFS,	PB_IRQ_TREX },
	{ "pbaudio",	PB_IO_BASE + PB_SOUND_OFS,	PB_IRQ_ASC },
	{ "pbfd",	PB_IO_BASE + PB_SWIM_OFS,	PB_IRQ_SWIM },
};

static int
mainbus_match(device_t parent, cfdata_t match, void *aux)
{
	return 1;
}

static int
mainbus_print(void *aux, const char *pnp)
{
	struct mainbus_attach_args *maa = aux;

	if (pnp)
		aprint_normal("%s at %s", maa->maa_name, pnp);
	if (maa->maa_addr != 0)
		aprint_normal(" addr 0x%08lx", (u_long)maa->maa_addr);
	if (maa->maa_irq >= 0)
		aprint_normal(" irq %d", maa->maa_irq);
	return UNCONF;
}

static void
mainbus_attach(device_t parent, device_t self, void *aux)
{
	struct mainbus_attach_args maa;
	u_int i;

	aprint_normal(": PowerBook (NuBus generation, Gestalt %u)\n",
	    pb1400_bi.bi_machine_id);

	for (i = 0; i < __arraycount(pb1400_devs); i++) {
		maa.maa_name = pb1400_devs[i].name;
		maa.maa_addr = pb1400_devs[i].addr;
		maa.maa_irq = pb1400_devs[i].irq;
		maa.maa_bst = &pb1400_mem_tag;
		maa.maa_dmat = &pb1400_bus_dma_tag;
		config_found(self, &maa, mainbus_print, CFARGS_NONE);
	}
}
