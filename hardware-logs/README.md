# Logs from the real machine

PowerBook 1400cs/133, 48 MB RAM, internal IBM 1.4 GB IDE disk, CD-ROM in the expansion bay,
3Com 3C574-TX in PC Card socket 1. Kernel k50 (build #126, 2026-12-19).

This kernel was built **before** the sources were translated to English, so some driver messages
are still German. Translations of those lines:

| Message | Meaning |
|---|---|
| `trex0: Schacht 0: STATUS ffffffff -> 0c (Karte fehlt)` | socket 0: no card |
| `trex0: Schacht 1: STATUS ffffffff -> 00 (Karte steckt)` | socket 1: card present |
| `... I/O 0x300+0x20 Breite 0 ...` | I/O window, width 0 |
| `ep0: I/O ohne Schreiben: ...` | I/O dump before any write (diagnostic) |
| `ep0: 16-Bit-Probe Modus 0: ... gut` | 16-bit access probe, mode 0 good |
| `trex0: Schacht 1: Karte wird abgefragt (Interrupt verloren, aufgefangen)` | lost card interrupt caught by the polling fallback |
| `pbpmu0: PMU-Interrupt verloren, vom Waechter abgeholt` | lost PMU interrupt picked up by the watchdog |
| `ecscfb0 ... 16 Bit, Konsole` | 16 bits per pixel, console |

The build path and the Ethernet address have been replaced by placeholders.
