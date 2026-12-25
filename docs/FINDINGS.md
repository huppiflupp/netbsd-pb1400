# Findings: problems solved on the way

Symptom → cause → fix, in roughly the order they came up. Most real-hardware problems were invisible
in the emulator; the lesson for anyone touching this machine is to ask for every hardware behaviour
"what does MAME *not* model here?".

## Booting on the real machine

**The kernel never started after "Starting kernel…".**
Under Mac OS with virtual memory on, a buffer's logical address is not its physical address, and
`GetPhysical` failed with -623 even for a locked buffer. stage2 now translates addresses itself while
Mac OS's MMU setup is still active: data BATs first, then the hashed page table from SDR1 (primary
and secondary hash), each page must be mapped and physically contiguous; then `rfi` to the physical
address with the MMU off. A RAM map for the kernel is built by scanning 4 KB pages and grouping them
by (physical − logical) offset.

**Three progress bars, then nothing (data cache).**
`locore.S` turned off the I- and D-cache on entry without flushing the D-cache. The first stores
(boot_infos pointer, magic) stayed in the cache, and re-enabling the cache later revived stale dirty
Mac OS lines. Fix: `dcbf` after those stores and set `HID0_DCFI` (flash invalidate) together with
`ICFI`. MAME has no cache model, so this never showed up there.

**Seven bars, no text.** Until the framebuffer console attaches, output only went to the serial
port. An early framebuffer console (`earlycons.c`, Spleen 8×16, `dcbf` after each pixel row) now
shows everything from the first printf, including early panics.

**Hang at `pbpmu0`.** The PMU handshake on the 1400 runs through pseudo-VIA2 port B (PB2 = request,
PB1 = acknowledge), like on 68k PowerBooks, not through VIA1 PB3/PB4. The emulator connected both,
so it worked there. Every handshake edge now has a 50 ms timeout.

**Silent hang with a frozen clock (interrupt storm, ICR = 0x80).** The real Whitney keeps the
pending bit set with level 0 until it is acknowledged with 0x80. The driver treated level 0 as
masked and did not acknowledge, so the interrupt came back immediately (≈260 000/s). Fix: ack and
ignore level 0. MAME clears the bit by itself.

**Machine check in `bsw1` right after `atabus0`.** The expansion bay IDE channel (0x50F1A080) did
not respond (flaky hardware or an empty bay); the first write from `wdcprobe` caused a machine check.
`wdc_pb_match` now probes the status register and the drive select under `setfault()` (like
`badaddr()`) and skips the channel if it faults. Note: the framebuffer console wraps instead of
scrolling, so the panic lines at the top of a photo continue the bottom line.

## Interrupts

**Lost interrupts on the shared slot line.** IDE (Baboon) and PC Card (TREX) share the VIA2 CA1
"slot" line, and CA1 latches edges only. While one source holds the line, a second one creates no
new edge. Symptoms: `lost interrupt` on the internal disk (11 KB/s), sluggish system. Fixes:
read the slot flags (VIA2 port A) as levels and service every pending enabled source; serve slot
sources round-robin; plus watchdogs (100 Hz callouts) in `wdc_pb`, `trex` and `pbpmu` that pick up
a pending flag and mark the level pending via `pic_mark_pending()`.
Result: internal disk 512-byte I/O 8 KB/s → 256 KB/s; backup over the network 12 KB/s → 640 KB/s.

**Keyboard dead after boot.** The PMU interrupt (VIA1 CB1, level 1) was lost while level 2 was
being serviced; the PMU then waits forever for an INT_ACK and sends nothing, not even key events.
`pbpmu` now has a watchdog that checks the CB1 flag every 100 ms and fetches the event. On the real
machine it triggered once after 165 s; afterwards >5000 PMU interrupts and a working keyboard.
A generic fallback in `pic_m2` (check the VIA IFRs when the ICR shows nothing; re-arm a VIA source
whose flag stays set across two ticks) is implemented and emulator-tested but not yet confirmed on
the real machine.

**Interrupt storm as soon as TREX exists (emulator).** A level-triggered slot source masked by
`spl` keeps the line asserted. Fix: park the slot bit in the VIA2 IER while masked and re-enable it
in `m2_enable_irq`. `pic_m2` also needs `PIC_FLAG_LEVEL_MASK`, otherwise `pic_handle_intr()` enables
EE while the IDE line is still active and `wdcintr` runs twice.

## Memory and CPU

**Crash under disk load after about a minute** (corrupted UVM page queues). `CLEAR_RESERVATION` in
`trap_subr.S` was only done on MULTIPROCESSOR kernels. An interrupt handler can leave a reservation
behind (failed CAS without `stwcx.`), the interrupted `stwcx.` then succeeds with a stale value.
Now the reservation is also cleared on uniprocessor kernels.

**RAM above 32 MB via "floating" BATs only.** `oea_batinit` maps RAM in powers of two: with 48 MB,
only 0–32 MB are in BAT0 and 32–48 MB are loaded on demand by `dsitrap`, which would be fatal in the
middle of an exception prologue. `pb1400_ram_bat()` sizes BAT0 to the next power of two (64 MB).

**Memory is slow, and that is the hardware.** Measured: 15 ns cache hit, 360–590 ns cache miss,
1.2–2.1 µs cache + TLB miss (603e software table walk). Streaming read ≈ 40 MB/s, write 23 MB/s,
memcpy 15 MB/s (70 ns FPM DRAM behind PBX at 33 MHz, ≈ 800 ns per 32-byte line). Using `dcbz` for
large cacheable destinations in libc `memcpy`/`memset` gives +30 % / +60 %. Careful: `dcbz` on
cache-inhibited memory (framebuffer) raises an alignment exception, so it is only used above a size
threshold and never in libkern/standalone code.

**There is a 128 KB board-level L2, and it is on.** A pointer chase in random order shows 15 ns up to
16 KB (L1), ~340 ns for 20–64 KB (L2) and ~660 ns from 256 KB (DRAM). Above 64 KB the L2 hit rate
dropped: it is physically indexed and direct-mapped, while NetBSD coloured pages for the L1 only
(16 KB / 4 ways = one colour). `options PB1400_L2_COLORS=32` calls `uvm_page_recolor(32)`:
96–128 KB working sets went from 466–558 ns to 400–410 ns per miss.

**IBAT1 was a duplicate of IBAT0.** The 601-only "restore fixed BATs" tail of the kernel-entry
macro was patched out only inside `trapstart`..`trapend`; the copies in the external-interrupt and
decrementer vectors stayed live, so every interrupt from user mode loaded IBAT1 with IBAT0. Two
valid overlapping BATs are a programming error with undefined results on the 603e (manual 5.3).
Fixed; a candidate for rare hangs seen earlier.

**TLB.** I/O (0x50000000) and VRAM (0x60000000) are mapped by DBATs, so drivers never take TLB
misses there. The 603 TLB miss handlers now skip the CTR save/restore when the first PTE of the
primary PTEG hits. Hash table size stays at 8192 PTEGs, measured with fork/COW/pipe benchmarks: 4096 PTEGs make fork 9 %
slower (more misses on the slow path), 16384 make fork 5 % faster but pipe ping-pong 15 % slower and cost
512 KB more.
Mapping the VRAM cache-inhibited but not guarded (`sysctl machdep.vram_guarded=0`) gave no gain
under X (x11perf within noise; X draws via the shadow framebuffer anyway), so the default stays.

**Hardware health check** (to rule out 30-year-old parts): 12 MB RAM test with 40 patterns × 3
passes, two full reads of the disk with identical checksums, and 380 MB over the 3C574 PC Card in
parallel – no errors, no lost interrupts, no machine checks.

**Compiler flags.** `-mcpu=603e` brings nothing measurable for userland (measured on the real
machine too: shell, awk, gzip, bzip2, sort, sed, openssl within ±4 %; the CPU waits for memory). `-Os` makes binaries 25 %
smaller but CPU-bound programs slower (awk +35 %). Under `-Os` gcc outlines register restores into
libgcc's `_restgpr_*_x`, which breaks `ld.elf_so` and rump; build libc and `ld.elf_so` with `-O2`.
For the kernel, `-Os` shrinks text from 3.05 to 2.26 MB but makes the context switch ~10 % slower (pipe
ping-pong 61.5–62.8 µs → 66.7–71.1 µs, 3 runs each). The kernel is therefore built with `-Os` and only the
system call / context switch path (~20 files: trap, syscall, scheduler, sleep queues, locks, pipes, pmap,
interrupts) with `-O2` (`makeoptions PB1400_MIXOPT=1`, list in `Makefile.pb1400.inc`): same speed as `-O2`
(58.8–62.3 µs), text 2.29 MB, 708 KB more free RAM. `PB1400_O2` builds the old all-`-O2` kernel.
`config(1)` accepts neither `+=` nor dots in `makeoptions` names, hence the switch plus a `.for` loop in the
Makefile include; editing that include does not trigger a rebuild, so delete the objects.

**Bus cycles through the PBX bridge** (`sysctl machdep.iotime`, 2000 accesses each, interrupts off):
every access to an I/O register costs 440–550 ns, whatever the device (Baboon 506/441 ns read/write,
TREX 546/480 ns, Whitney 467 ns, even the PBX's own registers 546 ns); VIA1 takes 1.27 µs. That is
11–14 cycles of the 25 MHz 68030-style I/O bus and caps any programmed I/O at ≈4 MB/s for 16-bit
accesses. Stores to I/O are not posted: a write costs almost as much as a read.

**PBX registers** (0x50F80000): register 0 bits 0/1 = bus clock class (bit 0 = 33 MHz); 0x10–0x1C =
bank decoder (one nibble per 2 MB page, value = bank). Register 0x0C is the DRAM refresh interval:
the ROM writes 0x308 / 0x410 / 0x4E0 for 25 / 33 / 40 MHz (≈31 clocks per µs), so it is no knob for
memory access speed.

## PC Cards (TREX)

**Card interrupt bit.** On real hardware the card interrupt is INTSTAT bit 6 (0x40), not bit 4 as
in the Linux driver; the card IRQ enable (config bit 2) must only be set once a handler exists.
TREX holds the card interrupt until it is acknowledged: write 0 to INTSTAT (+9) and to +7 for every
socket on every interrupt, and write 0xff to +7, +3, +4, +5 when powering a card.

**Attribute memory bit.** Config bit 5 (REG#) must only be set for the duration of an attribute
access; NetBSD keeps the CCR window mapped for the life of the function. Each socket has its own
bus_space tag that sets the bit around single accesses.

**Bogus CIS / cards read as 00.** Powering a socket clears config bit 0, and without bit 0 the card
returns only 00. Read-modify-write kept writing back the lost bit. Use a shadow copy of the config
register and rewrite it once the card is ready. Even then, the 3C574-TX needs ≈300 ms after power-up
before its CIS is valid.

**Power cycling.** After `pcmcia_function_disable` cut the power, the CF card never came back. The
socket now stays powered while a card is inserted; only the card IRQ is turned off.

**3C574 read back the last written value.** `trex_io_alloc` must set `pih->ioh` already;
`if_ep_pcmcia` copies the handle before `pcmcia_io_map()`.

**Network performance.** ep0 runs at 100baseTX full duplex; ssh transfers reach ≈320–380 KB/s,
limited by the crypto on the 133 MHz CPU. Raw TCP reaches ≈1.0 MB/s in and ≈0.88 MB/s out with the CPU at
100 % system time: the time goes into the PC Card I/O cycles, not the FIFO copy loop.

**Timing registers.** Apple's TREX socket services in the ROM (`SSSETWINDOW`, MacsBug names are in the ROM)
program per socket +0x6 (memory window: bits 0–5 wait clocks from the CIS speed, bits 6–7 a clock
factor), +0xA (I/O window timing) and +0x8 bit 3 (from the window attributes). On the real machine the
3C574 socket has +0x6 = 0x48, +0xA = 0. Larger +0xA values cost 4–7 % throughput, so 0 is already the
fastest. Setting +0x8 bit 3 kills the card's I/O immediately (do not try without a console).

## Disk

The Baboon IDE timing register is at 0x50F1A040; the ROM table for Gestalt 310 has PIO 0–4 =
0x0485, 0x0284, 0x0143, 0x0142, 0x0142. Mac OS already leaves the fastest value (0x0142) set.
Throughput ≈ 2.2 MB/s (≈900 ns per 16-bit word through PBX and Baboon); there is no DMA.

The ROM ejects a PC Card CF card on every restart, so the root file system moved to the internal
disk: the HFS partition was shrunk and an Apple partition named "NetBSD-root" added; the kernel
finds it via `root=NAME=NetBSD-root` (dk1 via the Apple partition map wedge).

## Power management (PMU)

The PMU commands were taken from a trace of Mac OS 7.6 booting in the emulator (`PB_PMU_LOG=1`):
- **Battery:** `0x6f` with length byte 0 returns 6 bytes: format, flags (bit 0 AC adapter, bit 1 charging,
  bit 2 battery present), charge, maximum charge, current (signed), voltage (formats 3/4; format 5 has
  16-bit values). Without a battery the real machine answers `ff 01 …` (format 0xff, only the AC bit).
  `pbpmu` reports this through envsys (`envstat`).
- **Backlight:** `0x41` with one data byte (Mac OS sends 0x7f at startup, after `d9 00`). `ecscfb` passes
  wsdisplay's brightness (0–255) and backlight on/off to `pbpmu`, so `wsconsctl display.brightness` works.
- **Sleep:** the ROM ORs 0x38 into the M2 interrupt control byte (0x50F2A003), sends `0x7f` with the four
  bytes "MATT" and marks the Power Manager globals with 'SARA' at `[$D18]+$112` (wake vector at `+$12`).
  `0x7e` + "MATT" is power off. The PowerPC reset vector takes a warm path (via a table at SPRG3) only after
  a soft reset with HID0[NHR] still set; whether the PMU wakes the CPU with a soft or a hard reset is not yet
  known. `hw.pbpmu_sleeptest` is a diagnostic for exactly that question (installs a soft-reset stub at 0x100).

**Idle:** NetBSD already selects DOZE on the 603e; an idle loop with counters (`machdep.idle_stat`) shows the
CPU really sleeps 96 % of the idle time with ~106 wakeups/s (HZ=100). NAP (`machdep.idle_mode=2`) works too
(no bus master besides the CPU, so the missing cache snooping does not matter): stable under disk and network
load with checksums, ping latency unchanged. Without a battery or a power meter the saving is not measured.

## Loadable PC Card drivers

`sys/arch/evbppc/pb1400/modules/pcmcia_module.c` is generic module glue: a module directory under
`sys/modules/` only needs a Makefile (`-DPCMCIA_MODULE_NAME=…`, the MI driver sources) and an ioconf file
(`pseudo-root pcmcia*` and `xx* at pcmcia? function ?`). `config_init_component()` rescans the pcmcia buses,
so an inserted card attaches on `modload` and detaches on `modunload`. Modules are built with stricter
warnings than the kernel (`-Wno-sign-compare` needed for the MI drivers) and must create the `opt_*.h` /
needs-flag headers themselves. A driver must not also be built into the kernel (duplicate symbols).

## Serial port

The Mac OS ROM powers the external port (SCC channel A) in `SerialPower` like this: PMU command 0x11
with data 0x84, then it clears bits 2 and 7 of the Whitney byte at 0x50F96000 (active-low line
driver enables); switching off sends 0x11/0x04 and sets the bits again. On the real machine both
were already in the "on" state and the SCC transmits (TX interrupts match the characters sent), yet
nothing arrived at the other end even under Mac OS with ZTerm, and the USB-serial adapter went hot.
The explanation came on 25 December 2026: the plug of our cable has 4 pins, so it had been in the ADB port all the
time (+5 V on pin 3, which may be why the adapter went hot). The serial port has 8 pins and has never been tested;
none of the results above say anything about it.

## Desktop (X11)

- Xlib only: with 48 MB RAM, Xorg plus window manager, file manager, an xterm and the editor leave a few MB
  free. GTK editors are out of reach, Motif (nedit) is not in the base system; hence own programs.
- The X fonts of NetBSD's xbase (and of current Linux distributions) carry only the `iso10646-1` encoding;
  font patterns ending in `iso8859-1` find nothing, patterns must end in `-*-*`.
- A reparenting window manager that manages its own windows (the About box) sets its client event mask in
  `manage()`; the window then has to select Expose again and be drawn once, the first Expose is already gone.
- With one mouse button, Ctrl+click is the context menu, as on the classic Mac.

## Emulator (MAME) notes

- The ROM needs machine ID 0x0A07 at 0x5FFFFFF8 to select the PowerBook 1400 product record
  (0x0904 selects the Duo 2300 record, with no bay and no PC Card).
- The PMU high-level emulation must know the smart-battery commands (0x6F, 0x63), the PRAM write
  format (offset, length, data), the PMU firmware download (`e1 "BORG"`, 32 KB) and answer `e2`
  with 0x62 afterwards, and report the media bay module ID via command 0x4D (3 = ATA, 7 = empty).
- The pseudo-VIA2 decodes registers from A9–A12 over the whole 0x2000 block.
- The PPC DRC translated user-mode instruction fetches like supervisor fetches (NetBSD's supervisor
  BAT then mapped them) – fixed in the frontend.
- Performance: a reuse cache keyed by physical page and a high-water mark for dynamic TLB flushes
  took the emulator from 60–90 % to ≈940 % real time.

Real-hardware behaviour that let bugs slip past the emulator is modelled behind `PB_REAL=1` (the
default of `emu/start.sh` when no other switches are given), each checked with an old kernel that
failed on the real machine and a later one that works: Whitney ICR pending latch, edge-only slot line
on VIA2 CA1, CIS invalid for 300 ms after power-on, machine check from a silent media bay, PMU
handshake wired only via VIA2, PC Card REG# honoured for I/O, latched TREX card interrupt, PC Card Vcc
reaching the card, PMU power reply bytes, IDE PIO at ~900 ns per 16-bit word, ~500 ns per I/O bus
access (`PB_IO_NS`). Opt-in: silent serial
line, CF eject on reboot. Still not modelled: caches and memory timing.

**Whitney rule, checked against the Mac OS ROM.** A purely edge-triggered ICR model (a level that is
still asserted when the ICR is acknowledged is never reported again) hung the Mac OS 7.6 start at the
grey screen: the ROM's 68k emulator acknowledges (`b9`) while VIA1 is still asserted and then polls the
ICR, which read `00`, so the VIA1 handler never ran again. The model now in `PB_REAL` ("sticky"): a
rising line sets a pending latch that stays set without any level until acknowledged (ICR = 0x80, which
the real machine does), but live levels above the mask still interrupt and show in the ICR. With it Mac
OS 7.6 reaches the Finder (also with the IDE timing model), NetBSD boots and the regression kernels
behave as on the real machine. The earlier "winner" rule, which reproduced a keyboard death seen with
one kernel, hangs the Mac OS start too and is therefore ruled out as an explanation; that keyboard loss
must come from the PMU / VIA shift-register side. `PB_ICR_TRACE=<n>` logs IPL and ICR events.
