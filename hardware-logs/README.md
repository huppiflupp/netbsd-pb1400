# Logs from the real machine

PowerBook 1400cs/133, 48 MB RAM, internal IBM 1.4 GB IDE disk, CD-ROM in the expansion bay,
3Com 3C574-TX in PC Card socket 1. Kernel build #128 (2026-12-19), the code in this repository.

- `dmesg-2026-12-19.txt`: boot messages
- `system-info-2026-12-19.txt`: `uname`, `sysctl hw`, `vmstat -i`, `top`, `df`

Notes:

- "clamping number of blocks to 512" is the generic MI disklabel fallback (there is no NetBSD
  disklabel; the partitions come from the Apple partition map as wedges dk0/dk1).
- "Card is being polled (Interrupt lost, caught)" is the PC Card driver's fallback for a lost
  edge-triggered interrupt (see docs/FINDINGS.md).
- "clock gained N days" after the first boot comes from the PMU real-time clock.
- `m2 irq N masked` in `vmstat -i` counts interrupts handled while their source was masked
  (deferred and replayed by the interrupt controller code).

The build path and the Ethernet address have been replaced by placeholders.
