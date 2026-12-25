# Graphical boot menu

Replaces the text menu from [`boot/`](../boot/) with a graphical one, for a PowerBook 1400 that carries several systems.

<img src="screenshot.png" width="480" alt="Boot menu with seven pictograms and a countdown">

It runs before Mac OS, from the unused part of the HFS boot blocks. Choose with the arrow keys and Return or with the number; after the
countdown the default starts. Hold Option at start for the old text menu. Only systems whose boot file is on the disk are shown.

**No operating system is included.** The pictograms are our own drawings, no logos. A 96x84 picture `private/KEY.png` replaces one on your
own machine.

| File | Content |
|---|---|
| `stage1.s` | 68k code in the boot blocks (620 of 624 bytes): loads the file "PB1400 Menu"; text menu if that fails |
| `head.s`, `menu.c`, `menu.ld` | the menu (68k), 8 or 16 bits per pixel, 800x600 |
| `stage2.s` | PowerPC code in front of each kernel; shows its register values below the pictograms (key D: for 10 s) |
| `gfx.py`, `font.py` | draw the pictograms; turn Open Sans into bitmaps at build time |
| `install.py` | puts the menu and boot files into a disk **image** that already has the text menu |
| `aros-partition.py`, `os2-partition.py` | add a partition for AROS or OS/2 to an image |

## Building

Needs Podman, Python 3 with Pillow, the Open Sans fonts, hfsutils, and a container image with `powerpc-linux-gnu` binutils:

```sh
PPC_IMAGE=your-image ./build.sh     # MONO_FONT=/path/font.ttf if JetBrains Mono is not installed
python3 install.py disk.img 2 10    # default: key 2, after 10 seconds
```

`6=kernel.elf` on the command line of `install.py` also installs a boot file for key 6; the same works for 4, 5 and 7.

## Status

Tested on a real PowerBook 1400cs/133 on 25 December 2026. Menu and keys work, also with an external ADB keyboard. From this version
Mac OS, NetBSD and BeOS came up to the desktop or login (BeOS froze about two minutes later, cause unknown); OS/2 starts but stops
after its logo. Rhapsody and Windows NT have been started
from it only in the emulator so far.

## Two things we learned

- **Sector 0 must not end in 55 AA.** The ROM crashes at start if a disk with an Apple partition map has a PC boot signature.
- **The backlight can stay off until a system switches it on.** The menu therefore sets the brightness itself through `_PMgrOp` (PMU
  command 0x41; the scale is inverted, low values are bright).
