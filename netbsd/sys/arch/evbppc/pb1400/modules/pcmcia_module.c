/*	$NetBSD$	*/

/*
 * Generic module glue for PC Card drivers on the PowerBook 1400 (2026-12-20).
 * The module Makefile defines PCMCIA_MODULE_NAME and an ioconf file
 * "<name>.ioconf" that attaches the driver at pcmcia.  Loading the module
 * registers driver, attachment and cfdata; config_init_component() rescans
 * the pcmcia buses, so a card that is already inserted attaches at once.
 */

#include <sys/cdefs.h>
#include <sys/param.h>
#include <sys/module.h>
#include <sys/device.h>

#include "ioconf.c"

#define PM_CAT2(a, b)	a##b
#define PM_CAT(a, b)	PM_CAT2(a, b)
#define PM_CD		PM_CAT(cfdriver_ioconf_, PCMCIA_MODULE_NAME)
#define PM_CA		PM_CAT(cfattach_ioconf_, PCMCIA_MODULE_NAME)
#define PM_CF		PM_CAT(cfdata_ioconf_, PCMCIA_MODULE_NAME)
#define PM_MODCMD	PM_CAT(PCMCIA_MODULE_NAME, _modcmd)

MODULE(MODULE_CLASS_DRIVER, PCMCIA_MODULE_NAME, NULL);

static int
PM_MODCMD(modcmd_t cmd, void *arg)
{

	switch (cmd) {
	case MODULE_CMD_INIT:
		return config_init_component(PM_CD, PM_CA, PM_CF);
	case MODULE_CMD_FINI:
		return config_fini_component(PM_CD, PM_CA, PM_CF);
	default:
		return ENOTTY;
	}
}
