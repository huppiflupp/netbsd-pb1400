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

#ifndef _EVBPPC_PB1400_PB1400VAR_H_
#define _EVBPPC_PB1400_PB1400VAR_H_

#include <sys/types.h>
#include <sys/bus.h>

/*
 * Hardware addresses (physical = virtual via BATs), see docs/HARDWARE.md
 */
#define PB_IO_BASE		0x50f00000	/* Whitney I/O window */
#define PB_IO_SIZE		0x00040000
#define PB_VIA1_OFS		0x00000	/* VIA1, register step 0x200 */
#define PB_VIA2_OFS		0x02000	/* Pseudo-VIA2 */
#define PB_SCC_OFS		0x04000	/* SCC 85C30 */
#define PB_SCSI_DMA_OFS		0x06000	/* 5380 Pseudo-DMA */
#define PB_SCSI_OFS		0x10000	/* NCR 53C80, step 0x10 */
#define PB_SCSI_HDMA_OFS	0x12000	/* 5380 Pseudo-DMA with handshake */
#define PB_SOUND_OFS		0x14000	/* Singer */
#define PB_SWIM_OFS		0x16000	/* SWIM II / 82078 */
#define PB_IDE_OFS		0x1a000	/* Baboon IDE */
#define PB_IDE_BAY_OFS	0x1a080	/* Baboon IDE, second bus: expansion bay */
#define PB_BABOON_OFS		0x1a0d0	/* Baboon control, flags at +9 */
#define PB_TREX_OFS		0x1c000	/* PCMCIA */
#define PB_ECSC_OFS		0x20000	/* LCD controller */
#define PB_ICR_OFS		0x2a003	/* M2 interrupt control register */

#define PB_VRAM_BASE		0x60000000
#define PB_VRAM_SIZE		0x00100000

#define PB_VIA_REG(n)		((n) * 0x200)
#define VIA_PB		0
#define VIA_PA		1
#define VIA_DDRB	2
#define VIA_DDRA	3
#define VIA_T1CL	4
#define VIA_T1CH	5
#define VIA_SR		10
#define VIA_ACR		11
#define VIA_PCR		12
#define VIA_IFR		13
#define VIA_IER		14
#define VIA_ANH		15

/*
 * Interrupt numbers of the M2 controller (as counted in the Linux nubus-pmac port):
 *   0..7   ICR level (4 = SCC, 7 = NMI)
 *   8..15  VIA1 IFR bit (8+n)
 *  16..23  Pseudo-VIA2 IFR bit (16+n)
 *  24..31  Slot bit in VIA2 Port A (24+n)
 *  32..34  Baboon flag bit (32+n)
 */
#define PB_IRQ_SCC		4
#define PB_IRQ_NMI		7
#define PB_IRQ_VIA1(n)		(8 + (n))
#define PB_IRQ_VIA1_SR		PB_IRQ_VIA1(2)	/* PMU-Schieberegister */
#define PB_IRQ_VIA1_CB1		PB_IRQ_VIA1(4)	/* PMU-Interrupt */
#define PB_IRQ_VIA2(n)		(16 + (n))
#define PB_IRQ_SCSI_DRQ		PB_IRQ_VIA2(0)
#define PB_IRQ_SCSI		PB_IRQ_VIA2(3)
#define PB_IRQ_ASC		PB_IRQ_VIA2(4)	/* Singer/EASC, Bit 0x10 */
#define PB_IRQ_SWIM		PB_IRQ_VIA2(5)
#define PB_IRQ_SLOT(n)		(24 + (n))
#define PB_IRQ_TREX		PB_IRQ_SLOT(0)
#define PB_IRQ_VBL		PB_IRQ_SLOT(1)
#define PB_IRQ_BABOON		PB_IRQ_SLOT(3)
#define PB_IRQ_VIDEOCARD	PB_IRQ_SLOT(5)
#define PB_IRQ_BAB(n)		(32 + (n))
#define PB_IRQ_IDE		PB_IRQ_BAB(1)
#define PB_IRQ_IDE_BAY	PB_IRQ_BAB(0)
#define PB_NIRQ			40

/*
 * boot_infos from BootX (Version 5). Fields as in the public BootX protocol.
 */
#define BOOTX_MAGIC		0x426f6f58	/* 'BooX' */
#define BOOTX_MEMMAP_MAX	26
#define BOOT_ARCH_PCI		0x00000001
#define BOOT_ARCH_NUBUS		0x00000002
#define BOOT_ARCH_NUBUS_PDM	0x00000010
#define BOOT_ARCH_NUBUS_PERFORMA 0x00000020
#define BOOT_ARCH_NUBUS_POWERBOOK 0x00000040

struct bootx_info {
	uint32_t bi_version;
	uint32_t bi_compat_version;
	uint32_t bi_logical_display_base;
	uint32_t bi_machine_id;		/* Gestalt; PowerBook 1400 = 310 */
	uint32_t bi_architecture;
	uint32_t bi_devtree_offset;
	uint32_t bi_devtree_size;
	uint32_t bi_disp_rect[4];	/* left, top, right, bottom */
	uint32_t bi_disp_depth;
	uint32_t bi_disp_base;
	uint32_t bi_disp_rowbytes;
	uint32_t bi_disp_colors_offset;
	uint32_t bi_disp_regentry_offset;
	uint32_t bi_ramdisk;		/* Offset from structure start */
	uint32_t bi_ramdisk_size;
	uint32_t bi_params_offset;	/* Kernel command line, offset */
	struct {
		uint32_t phys;
		uint32_t size;
	} bi_memmap[BOOTX_MEMMAP_MAX];
	uint32_t bi_memmap_entries;
	uint32_t bi_fb_size;
	uint32_t bi_total_size;
};

#define MACHID_POWERBOOK5300	128
#define MACHID_POWERBOOKDUO2300	124
#define MACHID_POWERBOOK1400	310

extern struct bootx_info pb1400_bi;	/* Copy, in machdep.c */
extern char pb1400_cmdline[];
extern bool pb1400_fbcons;		/* display is console (without console=serial) */
extern uint32_t pb1400_cpu_hz;		/* CPU clock (HID1 PLL or pclk=), 0 = unknown */
extern int pb1400_vram_guarded;		/* VRAM WIMG: 1 = I+G (default), 0 = I only */
int md_procfs_cpuinfo(char *, size_t *);	/* /proc/cpuinfo, cpu.c */
extern struct powerpc_bus_space pb1400_mem_tag;
extern struct powerpc_bus_space pb1400_le_tag;	/* PC Card window */
extern struct powerpc_bus_dma_tag pb1400_bus_dma_tag;

void	pb1400_pic_init(void);
void	pb1400_cnattach_early(void);
void	pb1400_earlyfb_attach(uint32_t, u_int, u_int, u_int, u_int);
int	pb1400_cngetc(dev_t);
void	pb1400_cnputc(dev_t, int);

void	pb1400_pic_watchdog_start(void);

/* dev/pbpmu.c: backlight (used by ecscfb for wsdisplay brightness/backlight) */
int	pbpmu_set_brightness(int);	/* 0-127 */
int	pbpmu_get_brightness(void);
int	pbpmu_set_backlight(int);
int	pbpmu_get_backlight(void);

#endif /* _EVBPPC_PB1400_PB1400VAR_H_ */
int	trex_io_mode(bus_space_tag_t, int);	/* dev/trex.c: 16-bit I/O variant */
int	m2_baboon_pending(int);	/* pic_m2.c: Baboon flag for PB_IRQ_BAB(n) is set */
