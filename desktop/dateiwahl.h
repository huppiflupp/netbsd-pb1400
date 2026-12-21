/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * dateiwahl.h - graphical file chooser in the style of the System 7
 * "Standard File" dialog, shared by the pb1400 desktop programs (header only).
 *
 *   folder pop-up (click: path up to /)          disk name, free space
 *   list of the folder (Finder pictograms)       [Übergeordnet] [Persönlich]
 *   (save) "Sichern als:" name field             [Neuer Ordner] (save)
 *                                                [Abbrechen] ((Öffnen/Sichern))
 *
 * Keys: arrows select, Enter opens folder / confirms, Esc cancels, Strg+Hoch
 * (or Rücktaste when opening) goes up, Strg+H shows hidden files, typing
 * jumps to the first matching name (open) or edits the name (save).
 * Mouse: click selects, double click opens; one button is enough.
 *
 * int dateiwahl(DwUmgebung *u, int save, const char *dir, const char *name,
 *               char *out, size_t outlen);
 *   returns 1 and the chosen path in out, 0 when cancelled.
 */
#ifndef PB_DATEIWAHL_H
#define PB_DATEIWAHL_H

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

typedef struct {
	Display *dpy;
	Window parent;			/* dialog is centred over it */
	XFontStruct *font;		/* bold: title, buttons */
	XFontStruct *nfont;		/* list and field */
	unsigned long black, white, gray;
	Cursor cursor;
	void (*expose)(XEvent *);	/* other windows need a redraw (may be NULL) */
} DwUmgebung;

typedef struct {
	char *name, *disp;		/* raw, Latin-1 for display */
	int isdir, isexe;
} DwEnt;

/* ---------- internal state (one dialog at a time) ---------- */

static struct {
	DwUmgebung *u;
	Window w;
	Pixmap bb;
	GC gc;
	Pixmap pic[3][2];		/* folder, document, program: black, mask */
	int W, H, save;
	char dir[PATH_MAX];
	DwEnt *e;
	int n, sel, top, rows, hidden;
	char field[NAME_MAX + 1];	/* UTF-8 */
	int fcur, fall, focus_list;
	char typed[32];
	Time typed_t;
	int lx, ly, lw, lh;		/* list area */
	int bx, bw;			/* button column */
	int by[5];			/* button rows: up, home, newdir, cancel, ok */
	int popup;			/* folder pop-up open */
	int pop_sel;
	int thumb_drag, thumb_off;
} dw;

enum { DW_UP, DW_HOME, DW_NEWDIR, DW_CANCEL, DW_OK };
#define DW_ROW 16
#define DW_SB 16

static const char *dw_pic_src[3][15] = {
	{ "", "", " ####", "#....#", "##############", "#............#", "#............#",
	  "#............#", "#............#", "#............#", "#............#", "#............#",
	  "##############", NULL },
	{ "  ########", "  #......##", "  #......#.#", "  #......####", "  #.........#",
	  "  #.........#", "  #.........#", "  #.........#", "  #.........#", "  #.........#",
	  "  #.........#", "  #.........#", "  #.........#", "  ###########", NULL },
	{ "", "       #", "      #.#", "     #...#", "    #..#..#", "   #..###..#",
	  "  #..#####..#", " #.....#.....#", "  #....#....#", "   #.......#", "    #.....#",
	  "     #...#", "      #.#", "       #", NULL },
};

/* UTF-8 -> Latin-1 (others become '?'), malloc'ed */
static char *
dw_latin1(const char *s)
{
	char *o = malloc(strlen(s) + 1), *p = o;
	const unsigned char *c = (const unsigned char *)s;

	while (*c) {
		if (*c < 0x80)
			*p++ = *c++;
		else if ((*c & 0xe0) == 0xc0 && (c[1] & 0xc0) == 0x80) {
			unsigned v = ((c[0] & 0x1f) << 6) | (c[1] & 0x3f);
			*p++ = v < 0x100 ? v : '?';
			c += 2;
		} else {
			c++;
			while ((*c & 0xc0) == 0x80)
				c++;
			*p++ = '?';
		}
	}
	*p = 0;
	return o;
}

static int
dw_tw(XFontStruct *f, const char *latin1)
{
	return XTextWidth(f, latin1, strlen(latin1));
}

/* draw UTF-8 text */
static void
dw_text(XFontStruct *f, int x, int y, const char *s, unsigned long c)
{
	char *l = dw_latin1(s);

	XSetFont(dw.u->dpy, dw.gc, f->fid);
	XSetForeground(dw.u->dpy, dw.gc, c);
	XDrawString(dw.u->dpy, dw.bb, dw.gc, x, y, l, strlen(l));
	free(l);
}

static int
dw_utw(XFontStruct *f, const char *s)
{
	char *l = dw_latin1(s);
	int r = dw_tw(f, l);

	free(l);
	return r;
}

/* shorten UTF-8 text with "..." to max pixels; returns a static Latin-1 buffer */
static const char *
dw_fit(XFontStruct *f, const char *s, int max)
{
	static char b[NAME_MAX + 8];
	char *l = dw_latin1(s);
	int n = strlen(l);

	snprintf(b, sizeof b, "%s", l);
	free(l);
	if (dw_tw(f, b) <= max)
		return b;
	while (n > 0) {
		b[--n] = 0;
		strcpy(b + n, "...");
		if (dw_tw(f, b) <= max)
			break;
		b[n] = 0;
	}
	return b;
}

static void
dw_fill(int x, int y, int w, int h, unsigned long c)
{
	XSetForeground(dw.u->dpy, dw.gc, c);
	XFillRectangle(dw.u->dpy, dw.bb, dw.gc, x, y, w, h);
}

static void
dw_rect(int x, int y, int w, int h, unsigned long c)
{
	XSetForeground(dw.u->dpy, dw.gc, c);
	XDrawRectangle(dw.u->dpy, dw.bb, dw.gc, x, y, w - 1, h - 1);
}

static void
dw_line(int x1, int y1, int x2, int y2, unsigned long c)
{
	XSetForeground(dw.u->dpy, dw.gc, c);
	XDrawLine(dw.u->dpy, dw.bb, dw.gc, x1, y1, x2, y2);
}

static void
dw_mkpics(void)
{
	int k, x, y;

	for (k = 0; k < 3; k++) {
		unsigned char b[2 * 14] = { 0 }, m[2 * 14] = { 0 };
		for (y = 0; dw_pic_src[k][y] && y < 14; y++)
			for (x = 0; dw_pic_src[k][y][x] && x < 16; x++) {
				char ch = dw_pic_src[k][y][x];
				if (ch == '#')
					b[y * 2 + x / 8] |= 1 << (x % 8);
				if (ch == '#' || ch == '.')
					m[y * 2 + x / 8] |= 1 << (x % 8);
			}
		dw.pic[k][0] = XCreateBitmapFromData(dw.u->dpy, dw.w, (char *)b, 16, 14);
		dw.pic[k][1] = XCreateBitmapFromData(dw.u->dpy, dw.w, (char *)m, 16, 14);
	}
}

static void
dw_pic(int k, int x, int y, int inv)
{
	Display *d = dw.u->dpy;

	XSetClipOrigin(d, dw.gc, x, y);
	XSetClipMask(d, dw.gc, dw.pic[k][1]);
	XSetForeground(d, dw.gc, inv ? dw.u->black : dw.u->white);
	XFillRectangle(d, dw.bb, dw.gc, x, y, 16, 14);
	XSetClipMask(d, dw.gc, dw.pic[k][0]);
	XSetForeground(d, dw.gc, inv ? dw.u->white : dw.u->black);
	XFillRectangle(d, dw.bb, dw.gc, x, y, 16, 14);
	XSetClipMask(d, dw.gc, None);
}

static void
dw_button(int y, const char *label, int def, int on)
{
	Display *d = dw.u->dpy;
	int x = dw.bx, w = dw.bw, h = 20;
	unsigned long c = on ? dw.u->black : dw.u->gray;

	dw_fill(x, y, w, h, dw.u->white);
	XSetForeground(d, dw.gc, c);
	XDrawArc(d, dw.bb, dw.gc, x, y, 10, 10, 90 * 64, 90 * 64);
	XDrawArc(d, dw.bb, dw.gc, x + w - 11, y, 10, 10, 0, 90 * 64);
	XDrawArc(d, dw.bb, dw.gc, x, y + h - 11, 10, 10, 180 * 64, 90 * 64);
	XDrawArc(d, dw.bb, dw.gc, x + w - 11, y + h - 11, 10, 10, 270 * 64, 90 * 64);
	XDrawLine(d, dw.bb, dw.gc, x + 5, y, x + w - 6, y);
	XDrawLine(d, dw.bb, dw.gc, x + 5, y + h - 1, x + w - 6, y + h - 1);
	XDrawLine(d, dw.bb, dw.gc, x, y + 5, x, y + h - 6);
	XDrawLine(d, dw.bb, dw.gc, x + w - 1, y + 5, x + w - 1, y + h - 6);
	if (def) {		/* thick ring around the default button */
		XSetLineAttributes(d, dw.gc, 3, LineSolid, CapButt, JoinMiter);
		XDrawArc(d, dw.bb, dw.gc, x - 4, y - 4, 14, 14, 90 * 64, 90 * 64);
		XDrawArc(d, dw.bb, dw.gc, x + w - 11, y - 4, 14, 14, 0, 90 * 64);
		XDrawArc(d, dw.bb, dw.gc, x - 4, y + 9, 14, 14, 180 * 64, 90 * 64);
		XDrawArc(d, dw.bb, dw.gc, x + w - 11, y + 9, 14, 14, 270 * 64, 90 * 64);
		XDrawLine(d, dw.bb, dw.gc, x + 3, y - 4, x + w - 4, y - 4);
		XDrawLine(d, dw.bb, dw.gc, x + 3, y + 23, x + w - 4, y + 23);
		XDrawLine(d, dw.bb, dw.gc, x - 4, y + 3, x - 4, y + 16);
		XDrawLine(d, dw.bb, dw.gc, x + w + 3, y + 3, x + w + 3, y + 16);
		XSetLineAttributes(d, dw.gc, 0, LineSolid, CapButt, JoinMiter);
	}
	dw_text(dw.u->nfont, x + (w - dw_utw(dw.u->nfont, label)) / 2, y + 14, label, c);
}

/* ---------- folder contents ---------- */

static int
dw_cmp(const void *a, const void *b)
{
	return strcasecmp(((const DwEnt *)a)->name, ((const DwEnt *)b)->name);
}

static void
dw_free(void)
{
	int i;

	for (i = 0; i < dw.n; i++) {
		free(dw.e[i].name);
		free(dw.e[i].disp);
	}
	free(dw.e);
	dw.e = NULL;
	dw.n = 0;
}

/* load folder p; select the entry named sel (may be NULL). 0 on success */
static int
dw_load(const char *p, const char *sel)
{
	char real[PATH_MAX], full[PATH_MAX];
	DIR *d;
	struct dirent *de;
	struct stat st;
	int cap = 0, i;

	if (!realpath(p, real) || !(d = opendir(real)))
		return -1;
	dw_free();
	snprintf(dw.dir, sizeof dw.dir, "%s", real);
	while ((de = readdir(d))) {
		if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
			continue;
		if (de->d_name[0] == '.' && !dw.hidden)
			continue;
		snprintf(full, sizeof full, "%s/%s", strcmp(real, "/") ? real : "", de->d_name);
		if (stat(full, &st) < 0)
			continue;
		if (dw.n == cap) {
			cap = cap ? cap * 2 : 64;
			dw.e = realloc(dw.e, cap * sizeof *dw.e);
		}
		dw.e[dw.n].name = strdup(de->d_name);
		dw.e[dw.n].disp = dw_latin1(de->d_name);
		dw.e[dw.n].isdir = S_ISDIR(st.st_mode);
		dw.e[dw.n].isexe = !S_ISDIR(st.st_mode) && (st.st_mode & 0111);
		dw.n++;
	}
	closedir(d);
	qsort(dw.e, dw.n, sizeof *dw.e, dw_cmp);
	dw.sel = dw.save ? -1 : (dw.n ? 0 : -1);
	dw.top = 0;
	for (i = 0; sel && i < dw.n; i++)
		if (!strcmp(dw.e[i].name, sel))
			dw.sel = i;
	return 0;
}

static void
dw_show_sel(void)
{
	if (dw.sel < 0)
		return;
	if (dw.sel < dw.top)
		dw.top = dw.sel;
	if (dw.sel >= dw.top + dw.rows)
		dw.top = dw.sel - dw.rows + 1;
}

static void
dw_clamp(void)
{
	if (dw.top > dw.n - dw.rows)
		dw.top = dw.n - dw.rows;
	if (dw.top < 0)
		dw.top = 0;
}

static void
dw_up(void)
{
	char cur[PATH_MAX], name[NAME_MAX + 1], *s;

	snprintf(cur, sizeof cur, "%s", dw.dir);
	if (!strcmp(cur, "/"))
		return;
	s = strrchr(cur, '/');
	snprintf(name, sizeof name, "%s", s + 1);
	if (s == cur)
		s[1] = 0;
	else
		*s = 0;
	dw_load(cur, name);
	dw_show_sel();
}

/* ---------- drawing ---------- */

/* number of path components shown in the pop-up (folder first, / last) */
static int
dw_pop_count(void)
{
	int n = 1;
	const char *c;

	if (!strcmp(dw.dir, "/"))
		return 1;
	for (c = dw.dir; *c; c++)
		n += *c == '/';
	return n;
}

/* k-th entry of the pop-up: 0 = current folder */
static void
dw_pop_path(int k, char *out, size_t len)
{
	snprintf(out, len, "%s", dw.dir);
	while (k-- > 0) {
		char *s = strrchr(out, '/');
		if (!s)
			break;
		if (s == out) {
			out[1] = 0;
			break;
		}
		*s = 0;
	}
}

static const char *
dw_base(const char *p)
{
	const char *s = strrchr(p, '/');

	return !strcmp(p, "/") ? "NetBSD HD" : s ? s + 1 : p;
}

static void
dw_draw(void)
{
	DwUmgebung *u = dw.u;
	int i, y, asc = u->nfont->ascent;
	char buf[PATH_MAX];
	struct statvfs sv;
	const char *ok_label = dw.save ? "Sichern" : "Öffnen";
	int ok_on = dw.save ? dw.field[0] != 0 : dw.sel >= 0;

	dw_fill(0, 0, dw.W, dw.H, u->white);
	dw_rect(0, 0, dw.W, dw.H, u->black);
	dw_rect(3, 3, dw.W - 6, dw.H - 6, u->black);
	dw_rect(4, 4, dw.W - 8, dw.H - 8, u->black);

	/* folder pop-up */
	{
		int px = dw.lx, py = 16, pw = dw.lw;
		dw_fill(px, py, pw, 20, u->white);
		dw_rect(px, py, pw - 1, 19, u->black);
		dw_line(px + 1, py + 19, px + pw - 1, py + 19, u->black);
		dw_line(px + pw - 1, py + 1, px + pw - 1, py + 19, u->black);
		dw_pic(0, px + 6, py + 3, 0);
		XSetFont(u->dpy, dw.gc, u->font->fid);
		XSetForeground(u->dpy, dw.gc, u->black);
		{
			const char *t = dw_fit(u->font, dw_base(dw.dir), pw - 50);
			XDrawString(u->dpy, dw.bb, dw.gc, px + 28, py + 14, t, strlen(t));
		}
		{
			XPoint tri[3] = { { px + pw - 18, py + 8 }, { px + pw - 8, py + 8 }, { px + pw - 13, py + 13 } };
			XFillPolygon(u->dpy, dw.bb, dw.gc, tri, 3, Convex, CoordModeOrigin);
		}
	}

	/* list */
	dw_fill(dw.lx, dw.ly, dw.lw, dw.lh, u->white);
	dw_rect(dw.lx - 1, dw.ly - 1, dw.lw + 2, dw.lh + 2, u->black);
	if (dw.focus_list || !dw.save)
		dw_rect(dw.lx - 3, dw.ly - 3, dw.lw + 6, dw.lh + 6, u->black);
	XSetClipRectangles(u->dpy, dw.gc, 0, 0, &(XRectangle){ dw.lx, dw.ly, dw.lw - DW_SB, dw.lh }, 1, Unsorted);
	for (i = dw.top; i < dw.n && i < dw.top + dw.rows; i++) {
		DwEnt *e = &dw.e[i];
		int sel = i == dw.sel, dim = dw.save && !e->isdir;
		const char *t;
		y = dw.ly + (i - dw.top) * DW_ROW;
		if (sel)
			dw_fill(dw.lx, y, dw.lw - DW_SB, DW_ROW, u->black);
		XSetClipMask(u->dpy, dw.gc, None);
		dw_pic(e->isdir ? 0 : e->isexe ? 2 : 1, dw.lx + 4, y + 1, sel);
		XSetClipRectangles(u->dpy, dw.gc, 0, 0, &(XRectangle){ dw.lx, dw.ly, dw.lw - DW_SB, dw.lh }, 1, Unsorted);
		t = dw_fit(u->nfont, e->name, dw.lw - DW_SB - 30);
		XSetFont(u->dpy, dw.gc, u->nfont->fid);
		XSetForeground(u->dpy, dw.gc, sel ? u->white : dim ? u->gray : u->black);
		XDrawString(u->dpy, dw.bb, dw.gc, dw.lx + 24, y + 3 + asc, t, strlen(t));
	}
	XSetClipMask(u->dpy, dw.gc, None);
	/* scroll bar */
	{
		int sx = dw.lx + dw.lw - DW_SB, track = dw.lh - 2 * DW_SB - 16;
		dw_fill(sx, dw.ly, DW_SB, dw.lh, u->white);
		dw_line(sx, dw.ly, sx, dw.ly + dw.lh - 1, u->black);
		dw_line(sx, dw.ly + DW_SB, sx + DW_SB, dw.ly + DW_SB, u->black);
		dw_line(sx, dw.ly + dw.lh - DW_SB - 1, sx + DW_SB, dw.ly + dw.lh - DW_SB - 1, u->black);
		{
			XPoint a[3] = { { sx + 8, dw.ly + 4 }, { sx + 3, dw.ly + 10 }, { sx + 13, dw.ly + 10 } };
			XPoint b[3] = { { sx + 8, dw.ly + dw.lh - 5 }, { sx + 3, dw.ly + dw.lh - 11 },
				{ sx + 13, dw.ly + dw.lh - 11 } };
			unsigned long c = dw.n > dw.rows ? u->black : u->gray;
			XSetForeground(u->dpy, dw.gc, c);
			XFillPolygon(u->dpy, dw.bb, dw.gc, a, 3, Convex, CoordModeOrigin);
			XFillPolygon(u->dpy, dw.bb, dw.gc, b, 3, Convex, CoordModeOrigin);
		}
		if (dw.n > dw.rows && track > 0) {
			int ty = dw.ly + DW_SB + 1 + (int)((double)dw.top / (dw.n - dw.rows) * track);
			dw_fill(sx + 1, dw.ly + DW_SB + 1, DW_SB - 1, dw.lh - 2 * DW_SB - 2, u->gray);
			dw_fill(sx + 1, ty, DW_SB - 1, 16, u->white);
			dw_rect(sx, ty, DW_SB + 1, 16, u->black);
		}
	}

	/* right column: disk and free space */
	dw_pic(0, dw.bx, dw.ly + 2, 0);
	dw_text(u->font, dw.bx + 22, dw.ly + 13, "NetBSD HD", u->black);
	if (statvfs(dw.dir, &sv) == 0) {
		snprintf(buf, sizeof buf, "%.1f MB frei", (double)sv.f_bavail * sv.f_frsize / 1048576.0);
		for (char *c = buf; *c; c++)
			if (*c == '.')
				*c = ',';
		dw_text(u->nfont, dw.bx + 22, dw.ly + 28, buf, u->black);
	}
	dw_line(dw.bx, dw.by[DW_UP] - 10, dw.bx + dw.bw, dw.by[DW_UP] - 10, u->black);
	dw_button(dw.by[DW_UP], "Übergeordnet", 0, strcmp(dw.dir, "/") != 0);
	dw_button(dw.by[DW_HOME], "Persönlich", 0, 1);
	if (dw.save)
		dw_button(dw.by[DW_NEWDIR], "Neuer Ordner", 0, 1);
	dw_line(dw.bx, dw.by[DW_CANCEL] - 10, dw.bx + dw.bw, dw.by[DW_CANCEL] - 10, u->black);
	dw_button(dw.by[DW_CANCEL], "Abbrechen", 0, 1);
	dw_button(dw.by[DW_OK], ok_label, 1, ok_on);

	/* save: name field */
	if (dw.save) {
		int fx = dw.lx, fy = dw.ly + dw.lh + 26, fw = dw.lw;
		char *l = dw_latin1(dw.field);
		dw_text(u->font, fx, fy - 6, "Sichern als:", u->black);
		dw_rect(fx, fy, fw, 20, u->black);
		if (!dw.focus_list)
			dw_rect(fx - 2, fy - 2, fw + 4, 24, u->black);
		XSetFont(u->dpy, dw.gc, u->nfont->fid);
		if (dw.fall && !dw.focus_list && *l) {
			dw_fill(fx + 3, fy + 3, dw_tw(u->nfont, l) + 2, 14, u->black);
			XSetForeground(u->dpy, dw.gc, u->white);
		} else
			XSetForeground(u->dpy, dw.gc, u->black);
		XDrawString(u->dpy, dw.bb, dw.gc, fx + 4, fy + 4 + asc, l, strlen(l));
		if (!dw.focus_list && !dw.fall) {
			char pre[NAME_MAX + 1], *pl;
			snprintf(pre, sizeof pre, "%.*s", dw.fcur, dw.field);
			pl = dw_latin1(pre);
			dw_line(fx + 4 + dw_tw(u->nfont, pl), fy + 3, fx + 4 + dw_tw(u->nfont, pl), fy + 16, u->black);
			free(pl);
		}
		free(l);
	}

	/* folder pop-up menu */
	if (dw.popup) {
		int k, n = dw_pop_count(), px = dw.lx, py = 16, pw = dw.lw;
		if (n > (dw.H - 30) / DW_ROW)
			n = (dw.H - 30) / DW_ROW;
		dw_fill(px, py, pw, n * DW_ROW + 4, u->white);
		dw_rect(px, py, pw, n * DW_ROW + 4, u->black);
		dw_line(px + 2, py + n * DW_ROW + 4, px + pw, py + n * DW_ROW + 4, u->black);
		dw_line(px + pw, py + 2, px + pw, py + n * DW_ROW + 4, u->black);
		for (k = 0; k < n; k++) {
			int yy = py + 2 + k * DW_ROW, s = k == dw.pop_sel;
			char p[PATH_MAX];
			const char *t;
			dw_pop_path(k, p, sizeof p);
			if (s)
				dw_fill(px + 1, yy, pw - 2, DW_ROW, u->black);
			dw_pic(0, px + 6, yy + 1, s);
			t = dw_fit(u->nfont, dw_base(p), pw - 40);
			XSetFont(u->dpy, dw.gc, u->nfont->fid);
			XSetForeground(u->dpy, dw.gc, s ? u->white : u->black);
			XDrawString(u->dpy, dw.bb, dw.gc, px + 28, yy + 3 + asc, t, strlen(t));
		}
	}
	XCopyArea(u->dpy, dw.bb, dw.w, dw.gc, 0, 0, dw.W, dw.H, 0, 0);
}

/* ---------- actions ---------- */

static void
dw_join(char *out, size_t len, const char *dir, const char *name)
{
	snprintf(out, len, "%s/%s", strcmp(dir, "/") ? dir : "", name);
}

static void
dw_set_field(const char *s)
{
	snprintf(dw.field, sizeof dw.field, "%s", s);
	dw.fcur = strlen(dw.field);
	dw.fall = 1;
}

/* small modal question for "Neuer Ordner": reuses the name field */
static void
dw_newdir(void)
{
	char p[PATH_MAX], name[NAME_MAX + 1];
	int k;

	for (k = 1; k < 100; k++) {
		snprintf(name, sizeof name, k == 1 ? "Neuer Ordner" : "Neuer Ordner %d", k);
		dw_join(p, sizeof p, dw.dir, name);
		if (access(p, F_OK) < 0)
			break;
	}
	if (mkdir(p, 0755) < 0)
		return;
	dw_load(dw.dir, name);
	dw_show_sel();
}

/* default button / double click. returns 1 when done */
static int
dw_activate(char *out, size_t outlen)
{
	char p[PATH_MAX];
	struct stat st;

	if (dw.save && !dw.focus_list) {
		if (!dw.field[0])
			return 0;
		if (dw.field[0] == '/')
			snprintf(p, sizeof p, "%s", dw.field);
		else if (dw.field[0] == '~' && getenv("HOME"))
			snprintf(p, sizeof p, "%s%s", getenv("HOME"), dw.field + 1);
		else
			dw_join(p, sizeof p, dw.dir, dw.field);
		if (stat(p, &st) == 0 && S_ISDIR(st.st_mode)) {	/* a folder was typed: go there */
			dw_load(p, NULL);
			dw_set_field("");
			return 0;
		}
		snprintf(out, outlen, "%s", p);
		return 1;
	}
	if (dw.sel < 0)
		return 0;
	dw_join(p, sizeof p, dw.dir, dw.e[dw.sel].name);
	if (dw.e[dw.sel].isdir) {
		dw_load(p, NULL);
		return 0;
	}
	if (dw.save) {		/* file in the list: take its name */
		dw_set_field(dw.e[dw.sel].name);
		dw.focus_list = 0;
		return 0;
	}
	snprintf(out, outlen, "%s", p);
	return 1;
}

static void
dw_field_key(KeySym ks, const char *kb, int n)
{
	int len = strlen(dw.field);

	if (dw.fall && ((n == 1 && (unsigned char)kb[0] >= 32 && kb[0] != 127) || ks == XK_BackSpace ||
	    ks == XK_Delete)) {
		dw.field[0] = 0;
		dw.fcur = len = 0;
		dw.fall = 0;
		if (ks == XK_BackSpace || ks == XK_Delete)
			return;
	}
	dw.fall = 0;
	if (ks == XK_BackSpace && dw.fcur > 0) {
		int p = dw.fcur - 1;
		while (p > 0 && ((unsigned char)dw.field[p] & 0xc0) == 0x80)
			p--;
		memmove(dw.field + p, dw.field + dw.fcur, len - dw.fcur + 1);
		dw.fcur = p;
	} else if (ks == XK_Delete && dw.fcur < len) {
		int p = dw.fcur + 1;
		while (p < len && ((unsigned char)dw.field[p] & 0xc0) == 0x80)
			p++;
		memmove(dw.field + dw.fcur, dw.field + p, len - p + 1);
	} else if (ks == XK_Left && dw.fcur > 0) {
		dw.fcur--;
		while (dw.fcur > 0 && ((unsigned char)dw.field[dw.fcur] & 0xc0) == 0x80)
			dw.fcur--;
	} else if (ks == XK_Right && dw.fcur < len) {
		dw.fcur++;
		while (dw.fcur < len && ((unsigned char)dw.field[dw.fcur] & 0xc0) == 0x80)
			dw.fcur++;
	} else if (ks == XK_Home)
		dw.fcur = 0;
	else if (ks == XK_End)
		dw.fcur = len;
	else if (n == 1 && (unsigned char)kb[0] >= 32 && kb[0] != 127) {
		unsigned char c = kb[0];
		char u8[2];
		int ul = 1;
		if (c < 0x80)
			u8[0] = c;
		else {
			u8[0] = 0xc0 | (c >> 6);
			u8[1] = 0x80 | (c & 0x3f);
			ul = 2;
		}
		if (len + ul < (int)sizeof dw.field - 1) {
			memmove(dw.field + dw.fcur + ul, dw.field + dw.fcur, len - dw.fcur + 1);
			memcpy(dw.field + dw.fcur, u8, ul);
			dw.fcur += ul;
		}
	}
}

/* typing in the list: jump to the first name starting with what was typed */
static void
dw_typeahead(const char *kb, int n, Time t)
{
	int i, l;

	if (t - dw.typed_t > 1000)
		dw.typed[0] = 0;
	dw.typed_t = t;
	l = strlen(dw.typed);
	if (l + n < (int)sizeof dw.typed - 1) {
		memcpy(dw.typed + l, kb, n);
		dw.typed[l + n] = 0;
	}
	for (i = 0; i < dw.n; i++)
		if (strncasecmp(dw.e[i].disp, dw.typed, strlen(dw.typed)) >= 0)
			break;
	if (i == dw.n)
		i = dw.n - 1;
	dw.sel = i;
	dw_show_sel();
}

static int
dw_button_at(int x, int y)
{
	int k;

	if (x < dw.bx || x >= dw.bx + dw.bw)
		return -1;
	for (k = 0; k < 5; k++) {
		if (k == DW_NEWDIR && !dw.save)
			continue;
		if (y >= dw.by[k] && y < dw.by[k] + 20)
			return k;
	}
	return -1;
}

static int
dateiwahl(DwUmgebung *u, int save, const char *dir, const char *name, char *out, size_t outlen)
{
	Display *d = u->dpy;
	XSetWindowAttributes sa;
	XEvent ev;
	int res = -1, rx = 0, ry = 0, pw = 600, last_idx = -1;
	Time last_t = 0;
	Window ch, rr;
	unsigned bw_, dep, uw, uh;

	memset(&dw, 0, sizeof dw);
	dw.u = u;
	dw.save = save;
	dw.rows = 14;
	dw.lx = 18;
	dw.ly = 48;
	dw.lw = 270;
	dw.lh = dw.rows * DW_ROW;
	dw.bx = dw.lx + dw.lw + 22;
	dw.bw = 120;
	dw.W = dw.bx + dw.bw + 18;
	dw.H = dw.ly + dw.lh + (save ? 64 : 18);
	dw.by[DW_UP] = dw.ly + 52;
	dw.by[DW_HOME] = dw.by[DW_UP] + 30;
	dw.by[DW_NEWDIR] = dw.by[DW_HOME] + 30;
	dw.by[DW_OK] = dw.H - 38;
	dw.by[DW_CANCEL] = dw.by[DW_OK] - 32;
	dw.focus_list = !save;

	if (XGetGeometry(d, u->parent, &rr, &rx, &ry, &uw, &uh, &bw_, &dep)) {
		pw = uw;
	}
	XTranslateCoordinates(d, u->parent, DefaultRootWindow(d), 0, 0, &rx, &ry, &ch);
	rx += (pw - dw.W) / 2;
	ry += 30;
	if (rx + dw.W > DisplayWidth(d, DefaultScreen(d)))
		rx = DisplayWidth(d, DefaultScreen(d)) - dw.W;
	if (ry + dw.H > DisplayHeight(d, DefaultScreen(d)))
		ry = DisplayHeight(d, DefaultScreen(d)) - dw.H;
	if (rx < 0) rx = 0;
	if (ry < 0) ry = 0;
	sa.override_redirect = True;
	sa.background_pixel = u->white;
	sa.event_mask = ExposureMask | ButtonPressMask | ButtonReleaseMask | PointerMotionMask | KeyPressMask;
	dw.w = XCreateWindow(d, DefaultRootWindow(d), rx, ry, dw.W, dw.H, 0, CopyFromParent, InputOutput,
	    CopyFromParent, CWOverrideRedirect | CWBackPixel | CWEventMask, &sa);
	dw.gc = XCreateGC(d, dw.w, 0, NULL);
	dw.bb = XCreatePixmap(d, dw.w, dw.W, dw.H, DefaultDepth(d, DefaultScreen(d)));
	dw_mkpics();
	XMapRaised(d, dw.w);
	XSync(d, False);
	XGrabKeyboard(d, dw.w, False, GrabModeAsync, GrabModeAsync, CurrentTime);
	XGrabPointer(d, dw.w, False, ButtonPressMask | ButtonReleaseMask | PointerMotionMask, GrabModeAsync,
	    GrabModeAsync, None, u->cursor, CurrentTime);

	if (!dir || dw_load(dir, name) < 0)
		if (!getenv("HOME") || dw_load(getenv("HOME"), NULL) < 0)
			dw_load("/", NULL);
	if (save)
		dw_set_field(name ? name : "");
	dw_show_sel();

	while (res < 0) {
		dw_clamp();
		dw_draw();
		XNextEvent(d, &ev);
		if (ev.type == Expose && ev.xany.window != dw.w) {
			if (u->expose)
				u->expose(&ev);
			continue;
		}
		if (ev.type == MotionNotify) {
			while (XCheckTypedWindowEvent(d, dw.w, MotionNotify, &ev))
				;
			if (dw.popup) {
				int k = (ev.xmotion.y - 18) / DW_ROW, n = dw_pop_count();
				dw.pop_sel = ev.xmotion.x >= dw.lx && ev.xmotion.x < dw.lx + dw.lw && ev.xmotion.y >= 18 &&
				    k < n ? k : -1;
			} else if (dw.thumb_drag) {
				int track = dw.lh - 2 * DW_SB - 16;
				if (track > 0 && dw.n > dw.rows)
					dw.top = (int)((double)(ev.xmotion.y - dw.thumb_off - dw.ly - DW_SB - 1) / track *
					    (dw.n - dw.rows) + 0.5);
			}
			continue;
		}
		if (ev.type == ButtonRelease) {
			dw.thumb_drag = 0;
			if (dw.popup) {
				dw.popup = 0;
				if (dw.pop_sel > 0) {
					char p[PATH_MAX], from[PATH_MAX], *s;
					dw_pop_path(dw.pop_sel, p, sizeof p);
					dw_pop_path(dw.pop_sel - 1, from, sizeof from);
					s = strrchr(from, '/');
					dw_load(p, s ? s + 1 : NULL);
					dw_show_sel();
				}
			}
			continue;
		}
		if (ev.type == ButtonPress) {
			int x = ev.xbutton.x, y = ev.xbutton.y, b;
			if (ev.xbutton.button == Button4 || ev.xbutton.button == Button5) {
				dw.top += ev.xbutton.button == Button4 ? -3 : 3;
				continue;
			}
			if (x < 0 || y < 0 || x >= dw.W || y >= dw.H)
				continue;
			if (y >= 16 && y < 36 && x >= dw.lx && x < dw.lx + dw.lw) {
				dw.popup = 1;
				dw.pop_sel = 0;
				continue;
			}
			if ((b = dw_button_at(x, y)) >= 0) {
				if (b == DW_UP)
					dw_up();
				else if (b == DW_HOME && getenv("HOME"))
					dw_load(getenv("HOME"), NULL);
				else if (b == DW_NEWDIR)
					dw_newdir();
				else if (b == DW_CANCEL)
					res = 0;
				else if (b == DW_OK) {
					if (dw.save && dw.focus_list && (dw.sel < 0 || !dw.e[dw.sel].isdir))
						dw.focus_list = 0;
					if (dw_activate(out, outlen))
						res = 1;
				}
				continue;
			}
			if (x >= dw.lx + dw.lw - DW_SB && x < dw.lx + dw.lw && y >= dw.ly && y < dw.ly + dw.lh) {
				int track = dw.lh - 2 * DW_SB - 16;
				int ty = dw.ly + DW_SB + 1 + (dw.n > dw.rows ? (int)((double)dw.top / (dw.n - dw.rows) * track) : 0);
				if (y < dw.ly + DW_SB)
					dw.top--;
				else if (y >= dw.ly + dw.lh - DW_SB)
					dw.top++;
				else if (y < ty)
					dw.top -= dw.rows - 1;
				else if (y >= ty + 16)
					dw.top += dw.rows - 1;
				else {
					dw.thumb_drag = 1;
					dw.thumb_off = y - ty;
				}
				continue;
			}
			if (x >= dw.lx && x < dw.lx + dw.lw - DW_SB && y >= dw.ly && y < dw.ly + dw.lh) {
				int i = dw.top + (y - dw.ly) / DW_ROW;
				dw.focus_list = 1;
				if (i >= dw.n) {
					dw.sel = -1;
					continue;
				}
				dw.sel = i;
				if (dw.save && !dw.e[i].isdir)
					dw_set_field(dw.e[i].name);
				if (i == last_idx && ev.xbutton.time - last_t < 400) {
					last_idx = -1;
					if (dw_activate(out, outlen))
						res = 1;
					continue;
				}
				last_idx = i;
				last_t = ev.xbutton.time;
				continue;
			}
			if (dw.save && y >= dw.ly + dw.lh + 24 && y < dw.ly + dw.lh + 48) {
				dw.focus_list = 0;
				dw.fall = 0;
				dw.fcur = strlen(dw.field);
			}
			continue;
		}
		if (ev.type == KeyPress) {
			char kb[16];
			KeySym ks;
			int n = XLookupString(&ev.xkey, kb, sizeof kb, &ks, NULL);
			int ctrl = ev.xkey.state & ControlMask;
			if (ks == XK_Escape || (ctrl && ks == XK_period))
				res = 0;
			else if (ks == XK_Return || ks == XK_KP_Enter) {
				if (dw.save && dw.focus_list && (dw.sel < 0 || !dw.e[dw.sel].isdir))
					dw.focus_list = 0;
				if (dw_activate(out, outlen))
					res = 1;
			} else if (ctrl && ks == XK_Up)
				dw_up();
			else if (ctrl && ks == XK_Down) {
				if (dw.sel >= 0 && dw.e[dw.sel].isdir)
					dw_activate(out, outlen);
			} else if (ctrl && (ks == XK_h || ks == XK_H)) {
				char keep[NAME_MAX + 1] = "";
				if (dw.sel >= 0)
					snprintf(keep, sizeof keep, "%s", dw.e[dw.sel].name);
				dw.hidden = !dw.hidden;
				dw_load(dw.dir, keep[0] ? keep : NULL);
				dw_show_sel();
			} else if (ks == XK_Tab && dw.save)
				dw.focus_list = !dw.focus_list;
			else if (ks == XK_Up || ks == XK_Down || ks == XK_Prior || ks == XK_Next) {
				int dlt = ks == XK_Up ? -1 : ks == XK_Down ? 1 : ks == XK_Prior ? -(dw.rows - 1) : dw.rows - 1;
				if (dw.n) {
					dw.sel = dw.sel < 0 ? 0 : dw.sel + dlt;
					if (dw.sel < 0)
						dw.sel = 0;
					if (dw.sel >= dw.n)
						dw.sel = dw.n - 1;
					if (dw.save && !dw.e[dw.sel].isdir)
						dw_set_field(dw.e[dw.sel].name);
					dw_show_sel();
				}
			} else if (dw.save && !dw.focus_list)
				dw_field_key(ks, kb, n);
			else if (ks == XK_BackSpace)
				dw_up();
			else if (ks == XK_Home && dw.n) {
				dw.sel = 0;
				dw_show_sel();
			} else if (ks == XK_End && dw.n) {
				dw.sel = dw.n - 1;
				dw_show_sel();
			} else if (n == 1 && (unsigned char)kb[0] > 32 && kb[0] != 127 && !ctrl && dw.n)
				dw_typeahead(kb, n, ev.xkey.time);
		}
	}
	XUngrabKeyboard(d, CurrentTime);
	XUngrabPointer(d, CurrentTime);
	for (int k = 0; k < 3; k++) {
		XFreePixmap(d, dw.pic[k][0]);
		XFreePixmap(d, dw.pic[k][1]);
	}
	XFreePixmap(d, dw.bb);
	XFreeGC(d, dw.gc);
	XDestroyWindow(d, dw.w);
	XSync(d, False);
	dw_free();
	return res;
}

#endif
