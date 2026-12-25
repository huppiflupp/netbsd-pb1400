# NetBSD on the PowerBook 1400

An experimental port of NetBSD-current to the Apple PowerBook 1400 — a NuBus-generation PowerPC
laptop (PowerPC 603e, no Open Firmware) that NetBSD/macppc has never supported. It runs on a real
PowerBook 1400cs/133 with 48 MB RAM: multi-user, network via a PC Card, ssh, sound output, X11.

The port lives in `sys/arch/evbppc/pb1400` (kernel config `PB1400`), because evbppc already hosts
PowerPC machines without Open Firmware. The machine is started by a small boot menu in the HFS boot
blocks, so Mac OS stays installed next to NetBSD.

**Status: experimental.**

<p>
<img src="photos/pb1400-x11-btop.jpg" width="380" alt="PowerBook 1400cs running btop in an X11 xterm">
<img src="photos/pb1400-x11-xeyes-dmesg.jpg" width="380" alt="PowerBook 1400cs running X11 with xeyes, xcalc and the kernel log">
</p>

## Status on real hardware

| Hardware | State |
|---|---|
| CPU (603e rev 4.0, 133 MHz), 48 MB RAM, BAT/MMU setup | works |
| Interrupt controller (Whitney/M2 ICR, pseudo-VIA2 slot lines) | works, with watchdogs for lost edge-triggered interrupts (see [FINDINGS](docs/FINDINGS.md)) |
| Display: ECSC, 800×600, 16 bpp, wscons console (`ecscfb`) | works; early framebuffer console from the first kernel printf |
| PMU: ADB keyboard + trackpad, RTC, power off, reboot (`pbpmu`) | works |
| Internal IDE disk (Baboon, PIO only, ≈2.2 MB/s) (`wdc_pb`) | works |
| Expansion bay IDE (ATAPI CD-ROM) | works; an empty or silent bay is detected and skipped |
| PC Card controller TREX, 2 sockets (`trex`) | works: 3Com 3C574-TX (`ep`), CompactFlash cards (`wdc`); card drivers can also be loadable modules (`if_ne_pcmcia`, `if_ep_pcmcia`, tested in the emulator) |
| Battery / AC adapter via PMU (`pbpmu`, envsys) | `envstat` shows AC adapter, battery present, charging; charge/current/voltage untested (no battery) |
| Backlight via PMU (`hw.pbpmu_brightness`, wsdisplay brightness/backlight) | works on the real machine; the PMU level is inverted (1 = brightest, ~104 = off, measured with a camera), wsdisplay maps 1..255 onto it. The two display keys are hardware-only and send no PMU events |
| CPU idle (`machdep.idle_mode`) | DOZE (default) and NAP work: CPU asleep 96–98 % of idle time |
| Sound output (Singer/EASC, 22 kHz stereo) (`pbaudio`) | works (playback only) |
| X11 (Xorg wsfb) | runs, slowly; 48 MB RAM is tight. A System 7 style desktop (window manager, file manager, editor) is in [desktop/](desktop/) |
| Serial port (SCC 85C30, `zstty`) | driver attaches, works in the emulator; power-up path from the ROM done, **untested on the real machine**: our cable had a 4-pin plug and sat in the ADB port, the serial port has 8 pins |
| SCSI (NCR 53C80, `pbsbc`) | attaches; untested with devices on real hardware |
| Floppy (82078), sleep, IrDA, sound input, video-out card | not supported (sleep: diagnostic only) |

A boot log from the real machine (`dmesg`, `vmstat -i`, `top`) is in [hardware-logs/](hardware-logs/).

## What is in this repository

| Path | Content |
|---|---|
| [`netbsd/pb1400-port.diff`](netbsd/pb1400-port.diff) | the whole port as one patch against NetBSD-current (`netbsd/UPSTREAM-BASE`) |
| [`netbsd/sys/`](netbsd/sys/) | the new files of the port, for reading without applying the patch |
| [`boot/`](boot/) | boot loader: 68k stage 1 in the HFS boot blocks (menu: 1 = Mac OS, 2 = NetBSD, 3 = rescue kernel), PowerPC stage 2 (MMU-off hand-off like BootX), and the tools to install it |
| [`mac-installer/`](mac-installer/) | "PB1400 Boot", a small Mac OS program that installs the boot menu from inside Mac OS (Retro68) |
| [`emulator/mame-pb1400.diff`](emulator/mame-pb1400.diff) | a MAME driver for the PowerBook 1400 (`macpb1400`), used for most of the development |
| [`desktop/`](desktop/) | pbwm, pbfinder, pbedit: a small Xlib desktop in the style of System 7 |
| [`docs/HARDWARE.md`](docs/HARDWARE.md) | addresses, interrupts, boot hand-off, TREX and PMU notes |
| [`docs/FINDINGS.md`](docs/FINDINGS.md) | problems solved on the way — most of them invisible in the emulator |
| [`docs/BUILDING.md`](docs/BUILDING.md) | how to build and install |

## How it boots

The ROM always starts the 68k Mac OS boot path. Our stage 1 sits in the unused part of the HFS boot
blocks and shows a menu before Mac OS loads. For NetBSD it reads a contiguous file ("PB1400 Start":
stage 2 + kernel) from the HFS volume, switches into PowerPC code, and stage 2 translates the buffer
addresses through Mac OS's page table, turns the MMU off and enters the kernel at 0x200000 with a
BootX-compatible `boot_infos` structure. The root file system is an Apple partition named
`NetBSD-root` on the internal disk (`root=NAME=NetBSD-root`). The kernel can also be started with
the nubus-pmac project's BootX (tested in the emulator).

## Prior art

As far as we could find, nobody had booted NetBSD on a NuBus PowerMac or PowerBook before:

- 2001: Phil Frost asked on port-macppc about porting NetBSD to his PowerBook 1400; the thread
  contains questions, no code.
- 2022: Stan Johnson asked on port-macppc about NetBSD on NuBus PowerMacs; the answer was that no
  successful boot had ever been reported.
- Linux ran on these machines through the nubus-pmac project (and MkLinux earlier); its device tree
  and drivers were the best hardware documentation available.

## The PowerBook 1400 projects

| Repository | What it is |
|---|---|
| [bootmenu-pb1400](https://github.com/huppiflupp/bootmenu-pb1400) | graphical boot menu that starts all of them |
| **netbsd-pb1400** (this one) | NetBSD, and the MAME driver for the PowerBook 1400 |
| [beos-pb1400](https://github.com/huppiflupp/beos-pb1400) | BeOS R5 |
| [rhapsody-pb1400](https://github.com/huppiflupp/rhapsody-pb1400) | Apple Rhapsody DR2 |
| [winnt-pb1400](https://github.com/huppiflupp/winnt-pb1400) | Windows NT 4.0 |
| [aros-pb1400](https://github.com/huppiflupp/aros-pb1400) | AROS |
| [os2-pb1400](https://github.com/huppiflupp/os2-pb1400) | OS/2 Warp (PowerPC Edition) |
| [adb-pico](https://github.com/huppiflupp/adb-pico) | Raspberry Pi Pico as an ADB keyboard, for remote control |

## How this was made — please read

This port was developed by its owner together with AI coding assistants (Anthropic Claude, OpenAI
Codex, and local Qwen models): most of the code, the comments and this documentation were written by
the assistants, then built, run and debugged on the real PowerBook and in the emulator.

NetBSD's [commit guidelines](https://www.netbsd.org/developers/commit-guidelines.html) presume code
generated by large language models to be tainted; it must not be committed without prior written
approval by core. This repository is therefore **not a submission to NetBSD**. It is a public record
of what works, of the hardware behaviour we found, and a starting point for anyone who wants to write
a proper port.

## Licenses

- NetBSD parts: BSD-2-Clause (new files, "The pb1400 project"), or the license of the NetBSD file
  they modify or derive from; the original copyright notices are kept.
- MAME parts: BSD-3-Clause, like the rest of MAME.
- Boot loader, tools, Mac installer: BSD-2-Clause, see [LICENSE](LICENSE).
- No Apple ROM, no Mac OS files and no GPL code are included. GPL sources (Linux nubus-pmac, the
  Linux TREX driver) were only read as hardware documentation.

Not affiliated with Apple or The NetBSD Foundation.
