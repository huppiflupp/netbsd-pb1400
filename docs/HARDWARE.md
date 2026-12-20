# PowerBook 1400 – hardware notes

What the port relies on: addresses, interrupts and how the machine boots. Collected from Apple's
developer notes, the Linux nubus-pmac device tree, the NetBSD/mac68k drivers for the closely related
PowerBook 190, the machine's ROM behaviour, and measurements on a real PowerBook 1400cs/133.

References (not included here; get them from the original sources):

- Apple Developer Note "PowerBook 1400" (1996) and "PowerBook 5300" (serial pinout).
- nubus-pmac Linux (<https://nubus-pmac.sourceforge.net/>, <https://github.com/internetzel/nubus-pmac-linux>),
  especially `NuBusPowerBook.dts`, `nbpmac_m2.c` and the BootX hand-off structures.
  **GPL: used as hardware documentation only, no code was copied into the NetBSD sources.**
- NetBSD/mac68k: `obio/wdc_obio.c`, `dev/pm_direct.c` (PM_HW_PB5XX), `dev/adb_direct.c`
  (the PowerBook 190 uses the same Baboon/Whitney chip set).
- Tony Lindgren's experimental Linux TREX driver (2003, GPL): the only public description of the
  PCMCIA controller. Again used as documentation only.

## Overview

| Part | Chip |
|---|---|
| CPU | PowerPC 603e (PVR rev 4.0 on the test machine), 117/133 MHz, 33.33 MHz bus, 16+16 KB L1, 128 KB board L2 (direct-mapped) |
| Memory | 8 MB on board + one expansion card, max 64 MB; PBX memory controller (2 MB page table) |
| ROM | 4 MB at 0x3000_0000 (long-word accesses only) |
| Buses | 33 MHz processor bus; 68030-style I/O bus at 25 MHz behind the PBX bridge |
| Whitney | VIA1, pseudo-VIA2, SWIM II, interrupt priority, sound DMA, power control |
| Combo | SCC 85C30 (channel A = external 8-pin mini-DIN, RS-422) + NCR 53C80 SCSI |
| Baboon | IDE (internal disk + expansion bay), PC Card address decoding |
| TREX | PCMCIA controller, 2 × type II sockets |
| Floppy | Intel 82078 (drive in the expansion bay) |
| Video | ECSC (enhanced Color Screen Controller), 1 MB VRAM; 1400cs: 800×600 colour DSTN. 16 bpp works. |
| Sound | Singer codec with an EASC-like register window |
| Power | PMU = 68HC05 ("PG&E"): ADB keyboard/trackpad, battery, RTC, PRAM |

## Address map (physical)

| Address | Size | Device | Notes |
|---|---|---|---|
| 0x0000_0000 | RAM | main memory | made contiguous by PBX |
| 0x3000_0000 | 4 MB | ROM | mirrored up to 0x3FFF_FFFF |
| 0x50F0_0000 | 0x2000 | VIA1 (register stride 0x200), PMU shift register | |
| 0x50F0_2000 | 0x2000 | pseudo-VIA2 | VIA-like: register selected by A9–A12. Port A (0x1e00) = slot flags, active low: bit 0 TREX, 1 VBL, 3 Baboon, 5 video. Port B: PB1 = PMU ack, PB2 = PMU request |
| 0x50F0_4000 | 0x1000 | SCC 85C30 | ch B ctrl +0, ch A ctrl +2, data +4/+6 (mac68k layout) |
| 0x50F0_6000 | 0x2000 | 5380 pseudo-DMA (data) | |
| 0x50F1_0000 | 0x100 | NCR 53C80 registers | |
| 0x50F1_4000 | 0x2000 | Singer/EASC sound | FIFO 0x000–0x7FF, version 0x800, mode 0x801, status 0x804 |
| 0x50F1_6000 | 0x1000 | SWIM II / floppy | |
| 0x50F1_A000 | 0x40 | Baboon IDE, internal disk | register stride 4 |
| 0x50F1_A080 | 0x40 | Baboon IDE, expansion bay (CD-ROM) | **an empty or silent bay causes a machine check on access** |
| 0x50F1_A0D0 | 0x10 | Baboon control/status | +0x04 status: bit 1 IRQ internal IDE, bit 0 IRQ bay IDE, bit 2 bay empty |
| 0x50F1_A040 | | ATA timing | ROM writes 0x0283 |
| 0x50F1_C000 | 0x100 | TREX | one 0x10 block per socket |
| 0x50F2_0000 | 0x100 | ECSC registers, CLUT at +0x40 | |
| 0x50F2_A003 | 1 byte | M2 interrupt control register (ICR) | see below |
| 0x50F8_0000 | 0x100 | PBX | 0x00 bus clock, 0x08 bank enables, 0x0C DRAM refresh interval, 0x10–0x1C 2 MB page table |
| 0x5FFF_FFF8 | 8 | machine ID | 0x0A07 = PowerBook 1400 (Gestalt 310) |
| 0x6000_0000 | 1 MB | frame buffer | |
| 0x8000_0000 | 64 MB | PC Card socket 0 memory/attribute | I/O space at +0x0400_0000 |
| 0x8800_0000 | 64 MB | PC Card socket 1 | I/O space at +0x0400_0000 |

## Interrupts (M2 ICR)

Whitney generates 68030-style interrupt levels; PBX turns them into the single external PowerPC
interrupt. The source is in the ICR byte at 0x50F2_A003:

- bit 7 = interrupt pending; acknowledge by writing 0x80;
- bits 0–2 = level: 1 = VIA1 (PMU/ADB, timers), 2 = VIA2 (slot interrupts: TREX, SCSI, Baboon/IDE,
  VBL), 4 = SCC, 7 = NMI (interrupt button);
- the VIA2 slot flags (port A, active low) tell which slot interrupt is active.

**Behaviour seen on real hardware (not documented anywhere):** the ICR holds only one pending
level and behaves edge-latched. When level 2 (IDE or PC Card) is serviced while the PMU raises its
level 1 (VIA1 CB1), the PMU interrupt can be lost and the keyboard goes dead. The port therefore
(a) also checks the VIA1/VIA2 IFR registers when the ICR shows nothing pending, and (b) runs a
watchdog that re-arms a VIA interrupt whose flag stays set across two ticks. See
[FINDINGS.md](FINDINGS.md).

Clock: the PowerPC decrementer / time base runs at bus/4 = 8.33 MHz.

## How the machine boots

There is no Open Firmware. The ROM starts Mac OS; NetBSD has to be started from there. Two paths
work:

1. **BootX** (from the nubus-pmac project) loads an ELF kernel from inside Mac OS and jumps to it with
   the MMU off, `r3 = 'BooX'`, `r4 = boot_infos` (machine id 310, architecture 0x42, screen, memory
   map, command line).
2. **Our own boot loader** (`boot/`): a small 68k stage in the HFS boot blocks shows a menu before
   Mac OS loads (1 = Mac OS, 2 = NetBSD, 3 = fallback kernel), reads the kernel from a contiguous file
   on the HFS volume, switches the CPU to PowerPC mode and enters the kernel with the same
   BootX-style hand-off. This avoids booting Mac OS first and is what the real machine uses now.

The kernel is linked at 0x200000 (where BootX places it on NuBus PowerBooks).

## TREX (PCMCIA) registers

Apple never documented TREX. Per socket a register block at `0x50F1C000 + 0x10 * socket` (byte
access):

| Offset | Name | Meaning (as far as known) |
|---|---|---|
| +0x1 | config | bit 5 = map attribute memory; bit 2 = card IRQ enable; bit 0 required; bits 3/4 needed for CIS reads; bit 1 must stay clear. Power-up value 0x1d |
| +0x2 | power | bit 1 = Vcc on |
| +0x3 | ready | write 0xff = acknowledge |
| +0x5 | status | bits 0/1 = card ready; bits 2/3 = CD1/CD2 active low; write 0xff = acknowledge |
| +0x9 | int status | read = cause, write 0 = clear |

Real-hardware findings:

- After power-up the card needs time before its CIS is valid. Reading it too early gave a bogus CIS
  and no network; a 300 ms delay after enabling the socket fixed it.
- One shared interrupt (VIA2 slot bit 0) for both sockets, card IRQs and status changes. Interrupts
  are sometimes lost (see above); the driver polls as a fallback.
- 16-bit I/O works (3Com 3C574-TX tested); the byte lanes follow the 68030 bus convention.

## PMU

VIA1 shift register with external clock (CB1 = clock, CB2 = data), PB4 = request from host (active
low), PB3 = acknowledge from PMU (active low). Command/response lengths follow NetBSD/macppc `pmu.c`.
Events are signalled by a falling CB1 edge and read with command 0x78. PMU version on the test
machine: 6.

## Serial port

8-pin mini-DIN, RS-422 (SCC channel A). Pinout (Developer Note 5300, table 3-4): 1 HSKo, 2 HSKi,
3 TxD−, 4 GND, 5 RxD−, 6 TxD+, 7 GPi, 8 RxD+. A standard RS-232 USB adapter works with the usual
Mac modem cable plus null modem. Mac OS powers the port with PMU command 0x11/0x84 and clears bits 2
and 7 (active-low driver enables) of the Whitney byte at 0x50F96000 (`sysctl machdep.scc_ctl`).
**Open issue:** on the test machine no data arrives even under Mac OS with ZTerm, and a loopback at
the cable end returned nothing; the cable/adapter chain is the prime suspect (see FINDINGS).
