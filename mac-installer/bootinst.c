/*
 * PB1400 Boot – installs the NetBSD boot menu on the Mac's startup volume.
 * 68k program (also runs on PowerPC Macs), built with Retro68.
 * Copyright (c) 2026 The pb1400 project. BSD-2-Clause.
 *
 * Does the same on a running Mac as rom-boot/install.py on Linux:
 *  1. Read the package file "PB1400 Paket" (rom-boot/paket.py) from its own folder,
 *     otherwise choose via dialog: stage1 + startup file (stage2 + kernel).
 *  2. Create the startup file ":PB1400 Start" contiguously in the root folder of the startup volume
 *     (AllocContig), determine its location via the FCB and read it back via the driver
 *     (identifier 'PB14' at +0x800) before modifying anything in the boot blocks.
 *  3. Save the original boot blocks once to ":PB1400 Bootbloecke", then
 *     insert stage1 at 0x190 and redirect the branch at offset 4.
 * "Remove" writes the saved boot blocks back.
 * If a file "PB1400 Automatisch" is in the program's folder, it installs without asking
 * (used for tests in the emulator via "Startup Items").
 * The on-disk file names are kept as they are for compatibility with existing installations.
 */
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <Quickdraw.h>
#include <Files.h>
#include <Memory.h>
#include <Processes.h>
#include <StandardFile.h>
#include <LowMem.h>

#define STARTNAME   "\pPB1400 Start"
#define BACKUPNAME  "\pPB1400 Bootbloecke"
#define PACKAGENAME   "\pPB1400 Paket"
#define AUTONAME    "\pPB1400 Automatisch"
#define ST1_OFS     0x190
#ifndef fsRtDirID
#define fsRtDirID   2
#endif
#ifndef kOnSystemDisk
#define kOnSystemDisk (-32768)
#endif

/* _AllocContig (trap 0xA210, A0 = parameter block); Retro68 has no glue for it */
#pragma parameter __D0 PBAllocContigSyncPB(__A0)
pascal OSErr PBAllocContigSyncPB(ParmBlkPtr pb) M68K_INLINE(0xA210);

static OSErr alloc_contig(short ref, long *count)
{
	ParamBlockRec pb;
	OSErr err;
	memset(&pb, 0, sizeof(pb));
	pb.ioParam.ioRefNum = ref;
	pb.ioParam.ioReqCount = *count;
	err = PBAllocContigSyncPB(&pb);
	*count = pb.ioParam.ioActCount;
	return err;
}

static short vol, drive_num, driver_ref;

/* output to the window and to the log (saved as "PB1400 Protokoll" at the end) */
static char log_buf[8192];
static long plen;

static void msg(const char *fmt, ...)
{
	char z[512];
	va_list ap;
	long n;
	va_start(ap, fmt);
	vsnprintf(z, sizeof(z), fmt, ap);
	va_end(ap);
	fputs(z, stdout);
	n = strlen(z);
	if (plen + n < (long)sizeof(log_buf)) { memcpy(log_buf + plen, z, n); plen += n; }
}

static unsigned long alblk_size, alblk_start;

static unsigned long be32(const unsigned char *p)
{
	return ((unsigned long)p[0] << 24) | ((unsigned long)p[1] << 16) |
	    ((unsigned long)p[2] << 8) | p[3];
}

static void setbe32(unsigned char *p, unsigned long v)
{
	p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v;
}

/* Raw access to the volume via the driver (offsets relative to the start of the volume) */
static OSErr raw_io(int do_write, unsigned long ofs, void *buf, long n)
{
	ParamBlockRec pb;
	memset(&pb, 0, sizeof(pb));
	pb.ioParam.ioRefNum = driver_ref;
	pb.ioParam.ioVRefNum = drive_num;
	pb.ioParam.ioBuffer = (Ptr)buf;
	pb.ioParam.ioReqCount = n;
	pb.ioParam.ioPosMode = fsFromStart;
	pb.ioParam.ioPosOffset = ofs;
	return do_write ? PBWriteSync(&pb) : PBReadSync(&pb);
}

static void set_locked(ConstStr255Param name, int on)
{
	FSSpec s;
	if (FSMakeFSSpec(vol, fsRtDirID, name, &s) == noErr) {
		if (on) FSpSetFLock(&s); else FSpRstFLock(&s);
	}
}

static int is_apple_bb(const unsigned char *bb)
{
	int i;
	if (bb[0] != 'L' || bb[1] != 'K')
		return 0;
	for (i = ST1_OFS; i < 1024; i++)
		if (bb[i] != 0xda)
			return 0;
	return 1;
}

static int is_our_bb(const unsigned char *bb)
{
	int i;
	if (bb[0] != 'L' || bb[1] != 'K' || bb[4] != ((ST1_OFS - 4) >> 8) || bb[5] != ((ST1_OFS - 4) & 0xff))
		return 0;
	for (i = ST1_OFS; i + 4 <= 1024; i++)
		if (memcmp(bb + i, "PBBM", 4) == 0)
			return 1;
	return 0;
}

static OSErr write_file(short v, long dir, ConstStr255Param name, OSType ftype,
    const void *data, long n)
{
	short ref;
	long cnt = n;
	OSErr err;
	HDelete(v, dir, name);
	err = HCreate(v, dir, name, ftype == 'TEXT' ? 'ttxt' : 'PB14', ftype);
	if (err == noErr) err = HOpenDF(v, dir, name, fsRdWrPerm, &ref);
	if (err != noErr) return err;
	err = FSWrite(ref, &cnt, data);
	FSClose(ref);
	return err;
}

static OSErr read_file(short v, long dir, ConstStr255Param name, void *data, long n)
{
	short ref;
	long cnt = n;
	OSErr err = HOpenDF(v, dir, name, fsRdPerm, &ref);
	if (err != noErr) return err;
	err = FSRead(ref, &cnt, data);
	FSClose(ref);
	return (err == noErr && cnt != n) ? eofErr : err;
}

static int ask_yes(const char *question, int auto_mode)
{
	int c, a;
	msg("%s (y/n) ", question);
	if (auto_mode) { msg("y (automatic)\n"); return 1; }
	fflush(stdout);
	c = getchar();
	a = (c == 'j' || c == 'J' || c == 'y' || c == 'Y');
	while (c != '\n' && c != '\r' && c != EOF) c = getchar();
	return a;
}

/* Open package file (first in its own folder, otherwise via dialog) and read header + stage1 + the
   start of the boot file; the rest is copied piecewise later (needs little memory). */
static unsigned char st1[1024 - ST1_OFS], head_buf[0x1000];
static unsigned long st1len, bootlen;

static short open_package(short av, long adir)
{
	FSSpec spec;
	short ref;
	long n, cnt;
	unsigned char h[16];

	if (FSMakeFSSpec(av, adir, PACKAGENAME, &spec) != noErr) {
		StandardFileReply r;
		msg("\"PB1400 Package\" not found next to the program - please select.\n");
		StandardGetFile(NULL, -1, NULL, &r);
		if (!r.sfGood) return 0;
		spec = r.sfFile;
	}
	if (FSpOpenDF(&spec, fsRdPerm, &ref) != noErr) { msg("Package cannot be opened.\n"); return 0; }
	GetEOF(ref, &n);
	cnt = 16;
	if (FSRead(ref, &cnt, h) != noErr || cnt != 16 || memcmp(h, "PB1I", 4) != 0 || be32(h + 4) != 1)
		goto bad_package;
	st1len = be32(h + 8);
	bootlen = be32(h + 12);
	if (st1len > sizeof(st1) || bootlen < sizeof(head_buf) || 16 + st1len + bootlen != (unsigned long)n)
		goto bad_package;
	cnt = st1len;
	if (FSRead(ref, &cnt, st1) != noErr || cnt != (long)st1len) goto bad_package;
	cnt = sizeof(head_buf);
	if (FSRead(ref, &cnt, head_buf) != noErr || cnt != (long)sizeof(head_buf) || memcmp(head_buf + 0x800, "PB14", 4) != 0)
		goto bad_package;
	SetFPos(ref, fsFromStart, 16 + st1len);
	return ref;
bad_package:
	msg("Invalid package file.\n");
	FSClose(ref);
	return 0;
}

static int menu_install(short av, long adir, int auto_mode, unsigned char *bb)
{
	unsigned char *copy_buf, saved_bb[1024], new_bb[1024];
	unsigned long ofs, rlen, rest;
	long cnt, mark;
	short ref, pref;
	OSErr err;
	FInfo fi;
	unsigned char *fcb;
	int pristine = is_apple_bb(bb);

	if (!pristine && !is_our_bb(bb)) {
		msg("Unknown boot blocks on the startup volume - aborting, nothing changed.\n");
		return 0;
	}
	if (!pristine && (read_file(vol, fsRtDirID, BACKUPNAME, saved_bb, 1024) != noErr || !is_apple_bb(saved_bb))) {
		msg("Boot menu is installed, but the backup is missing - aborting.\n");
		return 0;
	}
	pref = open_package(av, adir);
	if (pref == 0) return 0;
	for (mark = 8; mark + 4 <= (long)st1len; mark++)
		if (memcmp(st1 + mark, "PBBM", 4) == 0) break;
	if (mark + 4 > (long)st1len) { msg("Marker PBBM missing.\n"); FSClose(pref); return 0; }
	msg("Package: stage1 %lu bytes, boot file %lu bytes, command line \"%s\"\n",
	    st1len, bootlen, (char *)head_buf + 0x840);
	msg(pristine ? "Boot menu is being reinstalled.\n" : "Boot menu is already installed - updating.\n");
	if (!ask_yes("Install the boot menu now?", auto_mode)) { FSClose(pref); return 0; }

	if (pristine) {
		err = write_file(vol, fsRtDirID, BACKUPNAME, 'bblk', bb, 1024);
		if (err != noErr) { msg("Backup of boot blocks failed (%d).\n", err); FSClose(pref); return 0; }
		set_locked(BACKUPNAME, 1);
		memcpy(saved_bb, bb, 1024);
		msg("Original boot blocks saved to \"PB1400 Bootbloecke\".\n");
	}

	/* Create start file contiguously and fill it in chunks */
	copy_buf = (unsigned char *)NewPtr(32768);
	if (copy_buf == NULL) { msg("Not enough memory.\n"); FSClose(pref); return 0; }
	set_locked(STARTNAME, 0);
	HDelete(vol, fsRtDirID, STARTNAME);
	err = HCreate(vol, fsRtDirID, STARTNAME, 'PB14', 'boot');
	if (err == noErr) err = HOpenDF(vol, fsRtDirID, STARTNAME, fsRdWrPerm, &ref);
	if (err != noErr) { msg("Creating start file: Error %d\n", err); FSClose(pref); return 0; }
	cnt = bootlen;
	err = alloc_contig(ref, &cnt);
	if (err != noErr) {
		msg("No contiguous space for %lu bytes (Error %d).\n", bootlen, err);
		msg("Tip: Free up space or defragment the volume.\n");
		FSClose(ref); FSClose(pref); HDelete(vol, fsRtDirID, STARTNAME); return 0;
	}
	for (rest = bootlen; rest > 0 && err == noErr; rest -= cnt) {
		cnt = rest > 32768 ? 32768 : rest;
		err = FSRead(pref, &cnt, copy_buf);
		if (err == noErr || err == eofErr) err = FSWrite(ref, &cnt, copy_buf);
		if (cnt == 0) { err = eofErr; break; }
	}
	FSClose(pref);
	if (err == noErr) err = SetEOF(ref, bootlen);
	if (err != noErr) { msg("Writing: Error %d\n", err); FSClose(ref); return 0; }
	/* Location from FCB: first extent (fcbExtRec at +38), must cover the entire file */
	fcb = (unsigned char *)LMGetFCBSPtr() + ref;
	{
		unsigned short sb = (fcb[38] << 8) | fcb[39], bc = (fcb[40] << 8) | fcb[41];
		if ((unsigned long)bc * alblk_size < bootlen) {
			msg("Boot file not in one piece (%u blocks) - abort.\n", bc);
			FSClose(ref); return 0;
		}
		ofs = alblk_start * 512 + (unsigned long)sb * alblk_size;
	}
	FSClose(ref);
	FlushVol(NULL, vol);
	{
		FSSpec s;
		if (FSMakeFSSpec(vol, fsRtDirID, STARTNAME, &s) == noErr && FSpGetFInfo(&s, &fi) == noErr) {
			fi.fdFlags |= fInvisible;
			FSpSetFInfo(&s, &fi);
		}
	}
	set_locked(STARTNAME, 1);
	FlushVol(NULL, vol);

	/* Cross-check via the driver: is the file really there? */
	if (raw_io(0, ofs, copy_buf, sizeof(head_buf)) != noErr || memcmp(copy_buf, head_buf, sizeof(head_buf)) != 0) {
		msg("Verification at volume offset 0x%lX failed - boot blocks unchanged.\n", ofs);
		DisposePtr((Ptr)copy_buf);
		return 0;
	}
	DisposePtr((Ptr)copy_buf);
	msg("Boot file located at volume offset 0x%lX (verified).\n", ofs);

	/* Boot blocks: original + jump to stage1 + stage1 with location of boot file */
	memcpy(new_bb, saved_bb, 1024);
	new_bb[4] = (ST1_OFS - 4) >> 8;
	new_bb[5] = (ST1_OFS - 4) & 0xff;
	memcpy(new_bb + ST1_OFS, st1, st1len);
	rlen = (bootlen + 511) & ~511UL;
	setbe32(new_bb + ST1_OFS + mark - 8, ofs);
	setbe32(new_bb + ST1_OFS + mark - 4, rlen);
	err = raw_io(1, 0, new_bb, 1024);
	if (err == noErr) err = raw_io(0, 0, bb, 1024);
	if (err != noErr || memcmp(bb, new_bb, 1024) != 0) {
		msg("Writing/checking boot blocks: error %d - please run 'remove'!\n", err);
		return 0;
	}
	msg("Done. The boot menu will appear on the next start.\n");
	return 1;
}

static int menu_remove(unsigned char *bb)
{
	unsigned char saved_bb[1024];
	OSErr err;
	if (!is_our_bb(bb)) { msg("Boot menu is not installed.\n"); return 0; }
	if (read_file(vol, fsRtDirID, BACKUPNAME, saved_bb, 1024) != noErr || !is_apple_bb(saved_bb)) {
		msg("Backup 'PB1400 Bootbloecke' missing or invalid.\n");
		return 0;
	}
	if (!ask_yes("Write the original boot blocks back?", 0)) return 0;
	err = raw_io(1, 0, saved_bb, 1024);
	if (err == noErr) err = raw_io(0, 0, bb, 1024);
	if (err != noErr || memcmp(bb, saved_bb, 1024) != 0) { msg("Error %d!\n", err); return 0; }
	set_locked(STARTNAME, 0);
	HDelete(vol, fsRtDirID, STARTNAME);
	set_locked(BACKUPNAME, 0);
	HDelete(vol, fsRtDirID, BACKUPNAME);
	FlushVol(NULL, vol);
	msg("Boot menu removed, Mac OS starts directly again.\n");
	return 1;
}

int main(void)
{
	HParamBlockRec vp;
	ProcessSerialNumber psn = { 0, kCurrentProcess };
	ProcessInfoRec pi;
	FSSpec app, auto_spec;
	Str255 vname;
	long sysdir;
	unsigned char bb[1024];
	int auto_mode, c;

	msg("PB1400 Boot - NetBSD Boot Menu for the PowerBook 1400 (pb1400 project)\n\n");
	memset(&pi, 0, sizeof(pi));
	pi.processInfoLength = sizeof(pi);
	pi.processAppSpec = &app;
	GetProcessInformation(&psn, &pi);
	auto_mode = FSMakeFSSpec(app.vRefNum, app.parID, AUTONAME, &auto_spec) == noErr;

	if (FindFolder(kOnSystemDisk, kSystemFolderType, false, &vol, &sysdir) != noErr) {
		msg("Startup volume not found.\n"); goto finish;
	}
	memset(&vp, 0, sizeof(vp));
	vp.volumeParam.ioNamePtr = vname;
	vp.volumeParam.ioVRefNum = vol;
	if (PBHGetVInfoSync(&vp) != noErr) { msg("Getting volume info failed.\n"); goto finish; }
	drive_num = vp.volumeParam.ioVDrvInfo;
	driver_ref = vp.volumeParam.ioVDRefNum;
	alblk_size = vp.volumeParam.ioVAlBlkSiz;
	alblk_start = vp.volumeParam.ioAlBlSt;
	vname[vname[0] + 1] = 0;
	msg("Startup volume \"%s\": Drive %d, Driver %d, Blocks %lu bytes starting at sector %lu\n",
	    (char *)vname + 1, drive_num, driver_ref, alblk_size, alblk_start);
	if (vp.volumeParam.ioVSigWord != 0x4244 || vp.volumeParam.ioVFSID != 0) {
		msg("Not a standard HFS volume (signature %04X) - not supported.\n",
		    (unsigned)vp.volumeParam.ioVSigWord);
		goto finish;
	}
	if (raw_io(0, 0, bb, 1024) != noErr) { msg("Reading the boot blocks failed.\n"); goto finish; }
	msg("Boot blocks: %s\n\n", is_apple_bb(bb) ? "Original from Apple" :
	    is_our_bb(bb) ? "PB1400 boot menu installed" : "unknown");

	if (auto_mode) {
		menu_install(app.vRefNum, app.parID, 1, bb);
		goto finish;
	}
	msg("1 = install/update boot menu\n2 = remove boot menu\nq = quit\n> ");
	fflush(stdout);
	c = getchar();
	{ int d; do d = getchar(); while (d != '\n' && d != '\r' && d != EOF); }
	if (c == '1') menu_install(app.vRefNum, app.parID, 0, bb);
	else if (c == '2') menu_remove(bb);
finish:
	{
		/* Place log file next to the program (line endings for SimpleText: \r) */
		long k;
		for (k = 0; k < plen; k++) if (log_buf[k] == '\n') log_buf[k] = '\r';
		write_file(app.vRefNum, app.parID, "\pPB1400 Protokoll", 'TEXT', log_buf, plen);
	}
	msg("\nPress Return to quit.\n");
	if (!auto_mode) getchar();
	return 0;
}
