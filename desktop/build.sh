#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause
# Cross-build pbwm, pbfinder and pbedit for NetBSD/powerpc with the NetBSD toolchain.
#   TOOLDIR=<build.sh tooldir> DESTDIR=<destdir with X11 sets> ./build.sh [outdir]
# Install the results to /usr/local/bin on the PowerBook.
set -eu
: "${TOOLDIR:?set TOOLDIR to the tool directory of build.sh}"
: "${DESTDIR:?set DESTDIR to the NetBSD destdir (with xbase/xcomp)}"
HERE=$(cd "$(dirname "$0")" && pwd)
OUT=${1:-$HERE/out}
CC="$TOOLDIR/bin/powerpc--netbsd-gcc --sysroot=$DESTDIR"
X=$DESTDIR/usr/X11R7
mkdir -p "$OUT"
for p in pbwm pbfinder pbedit; do
	libs="-lX11"
	[ $p = pbwm ] && libs="-lX11 -lXext"
	$CC -Os -mcpu=603e -Wall -Wno-format-truncation -I"$X/include" -I"$HERE" \
		-o "$OUT/$p" "$HERE/$p.c" -L"$X/lib" -Wl,-rpath-link,"$X/lib" \
		-Wl,-rpath,/usr/X11R7/lib $libs
done
ls -l "$OUT"
