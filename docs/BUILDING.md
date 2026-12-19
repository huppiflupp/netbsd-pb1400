# Building and installing

Everything was built on Linux (x86_64). You need a NetBSD source tree, the NetBSD cross toolchain
(built by `build.sh`), Python 3, hfsutils, and for the 68k stage 1 the Retro68 toolchain (we use the
container image `ghcr.io/autc04/retro68`).

**Warning:** the install tools write boot blocks and raw disk sectors. Work on disk images first,
keep a full backup of the PowerBook's disk, and keep a way to boot Mac OS (key 1 in the menu).

## 1. Kernel

```sh
git clone https://github.com/NetBSD/src.git netbsd-src
cd netbsd-src
git checkout $(cat ../netbsd-pb1400/netbsd/UPSTREAM-BASE)
git apply ../netbsd-pb1400/netbsd/pb1400-port.diff
./build.sh -U -u -m evbppc tools
./build.sh -U -u -m evbppc kernel=PB1400        # or PB1400_DEBUG (DDB, DIAGNOSTIC, symbols)
```

The kernel is linked at 0x200000. Useful command-line options (passed by the boot loader):

| Option | Meaning |
|---|---|
| `root=NAME=NetBSD-root` | root on the wedge with this name (Apple partition name); also `root=wd0a` |
| `console=serial` | serial console instead of the framebuffer |
| `nomirror` | do not mirror kernel messages to the serial port |
| `pclk=<Hz>` | CPU clock if it cannot be derived from HID1 |

`options PB1400_INTR_DIAG` and `PB1400_TREX_DIAG` in the config print interrupt-storm and PC Card
diagnostics; they also change the timing (see FINDINGS, "bogus CIS").

## 2. Userland and root file system

A normal `./build.sh -U -u -m evbppc distribution` userland works. Make an FFS image of it
(`makefs -t ffs`) and put it into an Apple partition named `NetBSD-root` (partition type
`Apple_UNIX_SVR2`) on the PowerBook's disk; the kernel finds it as a wedge (`dk1`). We made room by
shrinking the HFS volume; the tool for that is not included here (it depends on the disk's layout).
`/etc/fstab` should use `NAME=NetBSD-root`. With 48 MB RAM a swap file helps.

## 3. Boot loader

```sh
cd boot
PB_TOOLDIR=/path/to/netbsd-tooldir ./build2.sh   # stage2 (PowerPC) + stage1 (68k, via the Retro68 container)
```

Then one of:

- **Disk image (Linux):** `install.py SOURCE.hd TARGET.hd KERNEL` copies a Mac OS disk image,
  stores stage 2 + kernel as the contiguous, invisible, locked file "PB1400 Start" and writes stage 1
  into the boot blocks. Write the image to the disk afterwards.
- **From Mac OS on the PowerBook:** build `mac-installer/` with Retro68, create a package with
  `paket.py KERNEL "PB1400 Paket"`, copy both onto the Mac and run "PB1400 Boot" (it backs up the
  original boot blocks and can remove the menu again).
- **Rescue entry (key 3):** `notfall.py IMAGE KERNEL` adds a second, independent kernel file
  ("PB1400 Notfall") to an image that already has the menu.
- **New kernel from a running NetBSD:** `PB_HOST=<address> kernel-uebers-netz.sh KERNEL` replaces
  the kernel inside the existing "PB1400 Start" over ssh (it must fit into the allocated blocks).
  `bereiche-zurueck.py` writes back only the changed 64 KiB ranges of a partition image.

At power-on the menu shows `1 Mac OS   2 NetBSD (after 10 s)   3 Rescue`.

## 4. Emulator

```sh
git clone https://github.com/mamedev/mame.git
cd mame
git checkout $(cat ../netbsd-pb1400/emulator/UPSTREAM-BASE)
git apply ../netbsd-pb1400/emulator/mame-pb1400.diff
make SUBTARGET=pb1400 SOURCES=src/mame/apple/macpb1400.cpp,src/mame/apple/macpdm.cpp NOWERROR=1
```

The driver is `macpb1400`. Without a ROM it loads an ELF kernel directly (`-quik netbsd.elf`) with the
same hand-off as BootX; with the real 4 MB ROM (`pb1400.rom`, not included) it boots Mac OS.
Environment variables such as `PB_PMU_LOG`, `PB_TREX_LOG` and `PB_TRACE68` enable logging.
The emulator does **not** model caches, edge-latched interrupt loss, PC Card power-up timing or
machine checks from silent devices — test on real hardware before trusting it.
