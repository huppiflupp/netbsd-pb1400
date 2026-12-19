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
#include <sys/conf.h>
#include <sys/device.h>
#include <sys/reboot.h>
#include <sys/disk.h>
#include <sys/disklabel.h>

#include <arch/evbppc/pb1400/pb1400var.h>

void	findroot(void);

void
cpu_configure(void)
{
	if (config_rootfound("mainbus", NULL) == NULL)
		panic("configure: mainbus not configured");

	genppc_cpu_configure();
	pb1400_pic_watchdog_start();
}

/*
 * Determine boot device from command line.  This must happen here and not
 * only via bootspec/device_register: the command line is only read now,
 * the devices are already attached.  With booted_device set,
 * rootconf() maps the partition itself to a wedge, if the disk has
 * an Apple partition table (then wd?a is busy, EBUSY).
 *   root=wd1a            Disk + partition (also under wedges)
 *   root=NAME=<wedge>    Wedge by name (a disk with Mac OS and NetBSD),
 *                        otherwise disk whose BSD disklabel has that name, partition a
 *                        (CF card: HFS first for Mac OS, NetBSD behind)
 */
/* Disk whose disklabel has <name> as pack name (partition a is the root) */
static device_t
findroot_packname(const char *name)
{
	deviter_t di;
	device_t dv;
	struct disk *dk;

	for (dv = deviter_first(&di, DEVITER_F_ROOT_FIRST); dv != NULL;
	    dv = deviter_next(&di)) {
		if (device_class(dv) != DV_DISK || device_is_a(dv, "dk"))
			continue;
		dk = disk_find(device_xname(dv));
		if (dk != NULL && dk->dk_label != NULL &&
		    strncmp(dk->dk_label->d_packname, name,
		    sizeof(dk->dk_label->d_packname)) == 0)
			break;
	}
	deviter_release(&di);
	return dv;
}

static void
findroot_device(void)
{
	char name[16];
	size_t n;
	device_t dv;

	if (bootspec == NULL)
		return;
	if (strncmp(bootspec, "NAME=", 5) == 0) {
		dv = dkwedge_find_by_wname(bootspec + 5);
		if (dv == NULL)
			dv = findroot_packname(bootspec + 5);
		if (dv != NULL) {
			booted_device = dv;
			booted_partition = 0;
			bootspec = NULL;	/* otherwise setroot() replaces the text */
		}
		return;
	}
	for (n = 0; n < sizeof(name) - 1 && bootspec[n] != '\0' &&
	    !(bootspec[n] >= 'a' && bootspec[n] <= 'p' && n > 0 &&
	      bootspec[n - 1] >= '0' && bootspec[n - 1] <= '9'); n++)
		name[n] = bootspec[n];
	name[n] = '\0';
	dv = device_find_by_xname(name);
	if (dv == NULL || device_class(dv) != DV_DISK)
		return;
	booted_device = dv;
	booted_partition = bootspec[n] != '\0' ? bootspec[n] - 'a' : 0;
	bootspec = NULL;
}

void
cpu_rootconf(void)
{
	findroot();
	findroot_device();

	printf("boot device: %s\n",
	    booted_device ? device_xname(booted_device) : "<unknown>");

	rootconf();
}

/*
 * Root device: "root=wd0a" or "root=/dev/wd1a" (BootX field "Root device") in the
 * command line, otherwise rootconf() asks.
 */
void
findroot(void)
{
	const char *p = strstr(pb1400_cmdline, "root=");
	static char spec[32];
	size_t i;

	if (p == NULL)
		return;
	p += 5;
	if (strncmp(p, "/dev/", 5) == 0)	/* BootX: "root=/dev/<field>" */
		p += 5;
	for (i = 0; i < sizeof(spec) - 1 && p[i] != '\0' && p[i] != ' '; i++)
		spec[i] = p[i];
	spec[i] = '\0';
	if (spec[0] != '\0') {
		bootspec = spec;
		booted_method = "bootinfo/rootdevice";
	}
}

void
device_register(device_t dev, void *aux)
{
	if (bootspec != NULL && strncmp(device_xname(dev), bootspec,
	    strlen(device_xname(dev))) == 0 && booted_device == NULL) {
		booted_device = dev;
		booted_partition = 0;
		if (strlen(bootspec) > strlen(device_xname(dev)))
			booted_partition = bootspec[strlen(device_xname(dev))] - 'a';
	}
}
