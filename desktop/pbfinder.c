/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * pbfinder - file manager in the style of a 1990s desktop for NetBSD on the
 * PowerBook 1400. Xlib only.
 *
 *   pbfinder [path [path2]]
 *
 * Folder tree on the left, editable path bar, one or two panes, icon / list /
 * detail views. File operations: context menu (right button) and keys
 * (F2 rename, F5 copy, F6 move, F7 new folder, Del trash, Tab other pane,
 * Ctrl+L path bar, Ctrl+1/2/3 views, Ctrl+H hidden files, Backspace up).
 */
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/Xatom.h>
#include <X11/cursorfont.h>
#include <X11/keysym.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pwd.h>
#include <grp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "tasten.h"

#define TOOL_H 26
#define ADDR_H 24
#define STAT_H 17
#define SB 16
#define HDR_H 19
#define COLHDR_H 17
#define ROW_H 16
#define ICON_CW 84
#define ICON_CH 60
#define SPLIT 4
#define DBL_MS 450

enum { V_ICONS, V_LIST, V_DETAILS };

/* ---------- helpers ---------- */

static char *
latin1(const char *s)
{
	char *o = malloc(strlen(s) + 1), *p = o;
	const unsigned char *u = (const unsigned char *)s;

	while (*u) {
		if (*u < 0x80)
			*p++ = *u++;
		else if ((*u & 0xe0) == 0xc0 && (u[1] & 0xc0) == 0x80) {
			unsigned c = ((u[0] & 0x1f) << 6) | (u[1] & 0x3f);
			*p++ = c < 0x100 ? c : '?';
			u += 2;
		} else if ((*u & 0xf0) >= 0xe0 && (u[1] & 0xc0) == 0x80 && (u[2] & 0xc0) == 0x80) {
			u++;
			while ((*u & 0xc0) == 0x80)
				u++;
			*p++ = '?';
		} else
			*p++ = *u++;
	}
	*p = 0;
	return o;
}

/* static Latin-1 copy of a UTF-8 literal (ring of buffers, for UI strings) */
static const char *
L(const char *s)
{
	static char buf[8][256];
	static int i;
	char *t = latin1(s);

	i = (i + 1) % 8;
	snprintf(buf[i], sizeof buf[i], "%s", t);
	free(t);
	return buf[i];
}

static long
now_ms(void)
{
	struct timeval tv;

	gettimeofday(&tv, NULL);
	return tv.tv_sec * 1000L + tv.tv_usec / 1000;
}

static char *
trim(char *s)
{
	char *e;

	while (*s == ' ' || *s == '\t')
		s++;
	e = s + strlen(s);
	while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\n' || e[-1] == '\r'))
		*--e = 0;
	return s;
}

static void
join(char *out, size_t len, const char *dir, const char *name)
{
	if (!strcmp(dir, "/"))
		snprintf(out, len, "/%s", name);
	else
		snprintf(out, len, "%s/%s", dir, name);
}

/* shell single-quote */
static void
shq(char *out, size_t len, const char *s)
{
	size_t o = 0;

	if (o + 1 < len)
		out[o++] = '\'';
	for (; *s && o + 5 < len; s++) {
		if (*s == '\'') {
			memcpy(out + o, "'\\''", 4);
			o += 4;
		} else
			out[o++] = *s;
	}
	if (o + 1 < len)
		out[o++] = '\'';
	out[o] = 0;
}

/* ---------- pictures ---------- */

static const char *pic_folder[] = {
	"", "", "", "", "", "",
	"   ########",
	"  #........#",
	" ############################",
	" #..........................#",
	" #..........................#",
	" #..........................#",
	" #..........................#",
	" #..........................#",
	" #..........................#",
	" #..........................#",
	" #..........................#",
	" #..........................#",
	" #..........................#",
	" #..........................#",
	" #..........................#",
	" #..........................#",
	" #..........................#",
	" #..........................#",
	" ############################",
	NULL
};

static const char *pic_doc[] = {
	"",
	"     ################",
	"     #..............##",
	"     #..............#.#",
	"     #..............#..#",
	"     #..............#...#",
	"     #..............#....#",
	"     #..............######",
	"     #...................#",
	"     #...................#",
	"     #...................#",
	"     #...................#",
	"     #...................#",
	"     #...................#",
	"     #...................#",
	"     #...................#",
	"     #...................#",
	"     #...................#",
	"     #...................#",
	"     #...................#",
	"     #...................#",
	"     #...................#",
	"     #...................#",
	"     #...................#",
	"     #...................#",
	"     #...................#",
	"     #####################",
	NULL
};

static const char *pic_app[] = {
	"",
	"",
	"               #",
	"              #.#",
	"             #...#",
	"            #.....#",
	"           #.......#",
	"          #.........#",
	"         #...........#",
	"        #......#......#",
	"       #......###......#",
	"      #......#####......#",
	"     #......#######......#",
	"    #......#########......#",
	"   #...........#...........#",
	"    #..........#..........#",
	"     #.........#.........#",
	"      #........#........#",
	"       #...............#",
	"        #.............#",
	"         #...........#",
	"          #.........#",
	"           #.......#",
	"            #.....#",
	"             #...#",
	"              #.#",
	"               #",
	NULL
};

static const char *pic_folder16[] = {
	"",
	"",
	" ####",
	"#....#",
	"##############",
	"#............#",
	"#............#",
	"#............#",
	"#............#",
	"#............#",
	"#............#",
	"#............#",
	"##############",
	NULL
};

static const char *pic_doc16[] = {
	"  ########",
	"  #......##",
	"  #......#.#",
	"  #......####",
	"  #.........#",
	"  #.........#",
	"  #.........#",
	"  #.........#",
	"  #.........#",
	"  #.........#",
	"  #.........#",
	"  #.........#",
	"  #.........#",
	"  ###########",
	NULL
};

static const char *pic_app16[] = {
	"",
	"       #",
	"      #.#",
	"     #...#",
	"    #..#..#",
	"   #..###..#",
	"  #..#####..#",
	" #.....#.....#",
	"  #....#....#",
	"   #.......#",
	"    #.....#",
	"     #...#",
	"      #.#",
	"       #",
	NULL
};

static const char *pic_link[] = {
	"#######",
	"#.....#",
	"#..####",
	"#.#.#.#",
	"#.##..#",
	"#.....#",
	"#######",
	NULL
};

typedef struct {
	Pixmap black, mask;
	int w, h;
} Pic;

static Pic p_folder, p_doc, p_app, p_folder16, p_doc16, p_app16, p_link;

/* ---------- data ---------- */

typedef struct {
	char *name;		/* raw bytes */
	char *disp;		/* Latin-1 for display */
	off_t size;
	time_t mtime;
	mode_t mode;
	uid_t uid;
	gid_t gid;
	int isdir, isexe, islink;
	int mark;		/* part of a multiple selection */
} Ent;

typedef struct {
	char path[PATH_MAX];
	Ent *e;
	int n;
	int view;
	int sel;
	int scroll;
	int sortcol, sortrev;	/* 0 name 1 size 2 date 3 kind */
	time_t dirmtime;
	int x, y, w, h;		/* whole pane */
	int lx, ly, lw, lh;	/* item area (without scroll bar) */
	int lastidx;
	long lastclick;
} Pane;

typedef struct Node {
	char *path;
	char *disp;
	int open, loaded;
	struct Node **kid;
	int nk;
} Node;

typedef struct {
	Node *n;
	int depth;
} Row;

static Display *dpy;
static int scr;
static Window win, root;
static Pixmap bb;
static int W = 780, H = 520, bbw, bbh;
static GC gc;
static XFontStruct *font, *nfont, *sfont;
static unsigned long c_black, c_white, c_gray, c_light, c_dark;
static Pixmap graypat;
static Cursor cur_arrow, cur_watch, cur_text;
static Atom a_protocols, a_delete;

static Pane pane[2];
static int dual, act;
static int show_hidden;
static int tree_w = 190;

static Node *troot;
static Row *rows;
static int nrows, rows_cap, tree_scroll;

static char addr[PATH_MAX];
static int addr_len, addr_cur, addr_focus, addr_all;	/* addr_all: whole text selected */

static int drag_kind, drag_pane, drag_off;	/* 1 pane thumb, 2 tree thumb, 3 splitter,
						   4 click on an item, 5 dragging items, 6 selection rectangle */
static int drag_x0, drag_y0, drag_cx, drag_cy, drag_idx, drag_add;
static char drop_dest[PATH_MAX];		/* folder under the pointer while dragging items */
static int drop_x, drop_y, drop_w, drop_h;	/* its outline */
static int running = 1;

static char *cfg_rootname = "NetBSD HD";
static char *cfg_term = "pbterm";
static char *cfg_default = "pbterm -T %n -e less %s";
static char *cfg_text = "pbedit %s";
static char *cfg_prog = "pbterm -T %n -e sh -c '%s; echo; echo Fertig.; read x'";
static struct { char *ext; char *cmd; } cfg_open[64];
static int cfg_nopen;
static char trashdir[PATH_MAX];

/* actions that can be bound to keys (taste ... = name in ~/.pbfinderrc) */
enum { A_PFAD, A_SYMBOLE, A_LISTE, A_DETAILS, A_UNSICHTBARE, A_AKTUALISIEREN, A_SCHLIESSEN,
	A_OEFFNEN, A_HOCH, A_ANDERER, A_ZWEI, A_UMBENENNEN, A_KOPIEREN, A_BEWEGEN, A_NEUER_ORDNER,
	A_TERMINAL, A_PAPIERKORB, A_INFO, A_ALLE };
static const Aktion aktionen[] = {
	{ "pfad", A_PFAD, "Pfadleiste" },
	{ "symbole", A_SYMBOLE, "Symbole" },
	{ "liste", A_LISTE, "Liste" },
	{ "details", A_DETAILS, "Details" },
	{ "unsichtbare", A_UNSICHTBARE, "Unsichtbare Dateien" },
	{ "aktualisieren", A_AKTUALISIEREN, "Aktualisieren" },
	{ "schliessen", A_SCHLIESSEN, "Fenster schließen" },
	{ "oeffnen", A_OEFFNEN, "Öffnen" },
	{ "hoch", A_HOCH, "Übergeordneter Ordner" },
	{ "anderer_bereich", A_ANDERER, "Anderer Bereich" },
	{ "zwei_bereiche", A_ZWEI, "Zwei Bereiche" },
	{ "umbenennen", A_UMBENENNEN, "Umbenennen" },
	{ "kopieren", A_KOPIEREN, "Kopieren in anderen Bereich" },
	{ "bewegen", A_BEWEGEN, "Bewegen in anderen Bereich" },
	{ "neuer_ordner", A_NEUER_ORDNER, "Neuer Ordner" },
	{ "terminal", A_TERMINAL, "Terminal hier öffnen" },
	{ "papierkorb", A_PAPIERKORB, "In den Papierkorb" },
	{ "info", A_INFO, "Information" },
	{ "alle", A_ALLE, "Alles auswählen" },
	{ NULL, 0, NULL }
};
static Binding keys[TASTEN_MAX];
static void do_action(int a);
static int nkeys;

static void
default_keys(void)
{
	static const struct { const char *k; int a; } d[] = {
		{ "Strg+L", A_PFAD }, { "Strg+1", A_SYMBOLE }, { "Strg+2", A_LISTE }, { "Strg+3", A_DETAILS },
		{ "Strg+H", A_UNSICHTBARE }, { "Strg+R", A_AKTUALISIEREN }, { "Strg+W", A_SCHLIESSEN },
		{ "Strg+Q", A_SCHLIESSEN }, { "Eingabe", A_OEFFNEN }, { "Strg+O", A_OEFFNEN },
		{ "Rücktaste", A_HOCH }, { "Tab", A_ANDERER }, { "Strg+D", A_ZWEI }, { "F2", A_UMBENENNEN },
		{ "F5", A_KOPIEREN }, { "F6", A_BEWEGEN }, { "F7", A_NEUER_ORDNER }, { "Strg+N", A_NEUER_ORDNER },
		{ "F9", A_TERMINAL }, { "Strg+T", A_TERMINAL }, { "Entf", A_PAPIERKORB }, { "Strg+I", A_INFO }, { "Strg+A", A_ALLE },
		{ NULL, 0 }
	};
	int i;

	for (i = 0; d[i].k; i++)
		tasten_vorgabe(keys, &nkeys, d[i].k, d[i].a);
}

/* text file: no NUL byte in the first 2 KB (empty files count as text) */
static int
is_text(const char *p)
{
	char b[2048];
	int fd = open(p, O_RDONLY), n;

	if (fd < 0)
		return 0;
	n = read(fd, b, sizeof b);
	close(fd);
	return n >= 0 && !memchr(b, 0, n);
}

/* ---------- drawing ---------- */

static void
fg(unsigned long c)
{
	XSetForeground(dpy, gc, c);
}

static void
fillr(int x, int y, int w, int h, unsigned long c)
{
	if (w <= 0 || h <= 0)
		return;
	fg(c);
	XFillRectangle(dpy, bb, gc, x, y, w, h);
}

static void
rectr(int x, int y, int w, int h, unsigned long c)
{
	fg(c);
	XDrawRectangle(dpy, bb, gc, x, y, w - 1, h - 1);
}

static void
line(int x1, int y1, int x2, int y2, unsigned long c)
{
	fg(c);
	XDrawLine(dpy, bb, gc, x1, y1, x2, y2);
}

static void
fillgray(int x, int y, int w, int h)
{
	if (w <= 0 || h <= 0)
		return;
	XSetFillStyle(dpy, gc, FillOpaqueStippled);
	XSetStipple(dpy, gc, graypat);
	XSetTSOrigin(dpy, gc, 0, 0);
	XSetBackground(dpy, gc, c_white);
	fg(c_black);
	XFillRectangle(dpy, bb, gc, x, y, w, h);
	XSetFillStyle(dpy, gc, FillSolid);
}

static int
tw(XFontStruct *f, const char *s)
{
	return XTextWidth(f, s, strlen(s));
}

static void
text(XFontStruct *f, int x, int y, const char *s, unsigned long c)
{
	XSetFont(dpy, gc, f->fid);
	fg(c);
	XDrawString(dpy, bb, gc, x, y, s, strlen(s));
}

/* shorten s to max pixels with "..." */
static const char *
fit(XFontStruct *f, const char *s, int max)
{
	static char buf[4][512];
	static int i;
	int n;

	i = (i + 1) % 4;
	snprintf(buf[i], sizeof buf[i], "%s", s);
	if (tw(f, buf[i]) <= max)
		return buf[i];
	n = strlen(buf[i]);
	while (n > 0) {
		buf[i][--n] = 0;
		char t[520];
		snprintf(t, sizeof t, "%s...", buf[i]);
		if (tw(f, t) <= max) {
			snprintf(buf[i], sizeof buf[i], "%s", t);
			return buf[i];
		}
	}
	return "";
}

static void
roundbox(int x, int y, int w, int h, int r, unsigned long fill, int inv)
{
	fg(inv ? c_black : fill);
	XFillRectangle(dpy, bb, gc, x + r, y, w - 2 * r, h);
	XFillRectangle(dpy, bb, gc, x, y + r, w, h - 2 * r);
	XFillArc(dpy, bb, gc, x, y, 2 * r, 2 * r, 90 * 64, 90 * 64);
	XFillArc(dpy, bb, gc, x + w - 1 - 2 * r, y, 2 * r, 2 * r, 0, 90 * 64);
	XFillArc(dpy, bb, gc, x, y + h - 1 - 2 * r, 2 * r, 2 * r, 180 * 64, 90 * 64);
	XFillArc(dpy, bb, gc, x + w - 1 - 2 * r, y + h - 1 - 2 * r, 2 * r, 2 * r, 270 * 64, 90 * 64);
	fg(c_black);
	XDrawLine(dpy, bb, gc, x + r, y, x + w - 1 - r, y);
	XDrawLine(dpy, bb, gc, x + r, y + h - 1, x + w - 1 - r, y + h - 1);
	XDrawLine(dpy, bb, gc, x, y + r, x, y + h - 1 - r);
	XDrawLine(dpy, bb, gc, x + w - 1, y + r, x + w - 1, y + h - 1 - r);
	XDrawArc(dpy, bb, gc, x, y, 2 * r, 2 * r, 90 * 64, 90 * 64);
	XDrawArc(dpy, bb, gc, x + w - 1 - 2 * r, y, 2 * r, 2 * r, 0, 90 * 64);
	XDrawArc(dpy, bb, gc, x, y + h - 1 - 2 * r, 2 * r, 2 * r, 180 * 64, 90 * 64);
	XDrawArc(dpy, bb, gc, x + w - 1 - 2 * r, y + h - 1 - 2 * r, 2 * r, 2 * r, 270 * 64, 90 * 64);
}

static void
mkpic(Pic *p, const char **rows_, int w, int h)
{
	int x, y, bpl = (w + 7) / 8;
	unsigned char *b = calloc(bpl, h), *m = calloc(bpl, h);

	for (y = 0; rows_[y] && y < h; y++)
		for (x = 0; rows_[y][x] && x < w; x++) {
			char ch = rows_[y][x];
			if (ch == '#')
				b[y * bpl + x / 8] |= 1 << (x % 8);
			if (ch == '#' || ch == '.')
				m[y * bpl + x / 8] |= 1 << (x % 8);
		}
	p->black = XCreateBitmapFromData(dpy, root, (char *)b, w, h);
	p->mask = XCreateBitmapFromData(dpy, root, (char *)m, w, h);
	p->w = w;
	p->h = h;
	free(b);
	free(m);
}

static void
drawpic(Pic *p, int x, int y, int inv)
{
	XSetClipOrigin(dpy, gc, x, y);
	XSetClipMask(dpy, gc, p->mask);
	fg(inv ? c_black : c_white);
	XFillRectangle(dpy, bb, gc, x, y, p->w, p->h);
	XSetClipMask(dpy, gc, p->black);
	fg(inv ? c_white : c_black);
	XFillRectangle(dpy, bb, gc, x, y, p->w, p->h);
	XSetClipMask(dpy, gc, None);
}

/* System 7 style scroll bar; pos/total/vis in pixels */
static void
draw_sb(int x, int y, int h, int total, int vis, int pos)
{
	int th, ty, track = h - 2 * SB;

	fillr(x, y, SB, h, c_white);
	rectr(x, y, SB, h, c_black);
	/* arrows */
	rectr(x, y, SB, SB, c_black);
	rectr(x, y + h - SB, SB, SB, c_black);
	{
		XPoint up[3] = { { x + 8, y + 4 }, { x + 3, y + 10 }, { x + 13, y + 10 } };
		XPoint dn[3] = { { x + 8, y + h - 5 }, { x + 3, y + h - 11 }, { x + 13, y + h - 11 } };
		int act_ = total > vis;
		fg(act_ ? c_black : c_gray);
		XFillPolygon(dpy, bb, gc, up, 3, Convex, CoordModeOrigin);
		XFillPolygon(dpy, bb, gc, dn, 3, Convex, CoordModeOrigin);
	}
	if (total <= vis || track < 10)
		return;
	fillgray(x + 1, y + SB, SB - 2, track);
	th = 16;
	ty = y + SB + (int)((double)pos / (total - vis) * (track - th));
	fillr(x + 1, ty, SB - 2, th, c_white);
	rectr(x, ty, SB, th, c_black);
}

/* which part of a scroll bar was hit: 1 up, 2 down, 3 page up, 4 page down, 5 thumb */
static int
sb_hit(int y0, int h, int total, int vis, int pos, int y, int *thumbtop)
{
	int track = h - 2 * SB, th = 16, ty;

	if (y < y0 + SB)
		return 1;
	if (y >= y0 + h - SB)
		return 2;
	if (total <= vis)
		return 0;
	ty = y0 + SB + (int)((double)pos / (total - vis) * (track - th));
	*thumbtop = ty;
	if (y < ty)
		return 3;
	if (y >= ty + th)
		return 4;
	return 5;
}

/* ---------- directory reading ---------- */

static int
cmp_sortcol, cmp_rev;

static int
ent_cmp(const void *a, const void *b)
{
	const Ent *x = a, *y = b;
	int r = 0;

	if (x->isdir != y->isdir)
		return y->isdir - x->isdir;	/* folders first */
	switch (cmp_sortcol) {
	case 1:
		r = (x->size > y->size) - (x->size < y->size);
		break;
	case 2:
		r = (x->mtime > y->mtime) - (x->mtime < y->mtime);
		break;
	case 3:
		r = (x->isexe - y->isexe);
		break;
	}
	if (!r)
		r = strcasecmp(x->name, y->name);
	return cmp_rev ? -r : r;
}

static void
free_ents(Pane *p)
{
	int i;

	for (i = 0; i < p->n; i++) {
		free(p->e[i].name);
		free(p->e[i].disp);
	}
	free(p->e);
	p->e = NULL;
	p->n = 0;
}

static void
sort_pane(Pane *p)
{
	char keep[NAME_MAX + 1] = "";
	int i;

	if (p->sel >= 0 && p->sel < p->n)
		snprintf(keep, sizeof keep, "%s", p->e[p->sel].name);
	cmp_sortcol = p->sortcol;
	cmp_rev = p->sortrev;
	qsort(p->e, p->n, sizeof *p->e, ent_cmp);
	p->sel = -1;
	for (i = 0; keep[0] && i < p->n; i++)
		if (!strcmp(p->e[i].name, keep))
			p->sel = i;
}

/* returns 0 on success; keeps the old content on error */
static int
load_pane(Pane *p, const char *path, const char *select)
{
	DIR *d;
	struct dirent *de;
	struct stat st, lst;
	Ent *e = NULL;
	int n = 0, cap = 0, i;
	char full[PATH_MAX], real[PATH_MAX];

	if (!realpath(path, real))
		return -1;
	if (!(d = opendir(real)))
		return -1;
	while ((de = readdir(d)) != NULL) {
		if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
			continue;
		if (!show_hidden && de->d_name[0] == '.')
			continue;
		join(full, sizeof full, real, de->d_name);
		if (lstat(full, &lst) < 0)
			continue;
		if (stat(full, &st) < 0)
			st = lst;
		if (n == cap) {
			cap = cap ? cap * 2 : 64;
			e = realloc(e, cap * sizeof *e);
		}
		memset(&e[n], 0, sizeof e[n]);
		e[n].name = strdup(de->d_name);
		e[n].disp = latin1(de->d_name);
		e[n].islink = S_ISLNK(lst.st_mode);
		e[n].isdir = S_ISDIR(st.st_mode);
		e[n].isexe = !e[n].isdir && (st.st_mode & 0111);
		e[n].size = st.st_size;
		e[n].mtime = lst.st_mtime;
		e[n].mode = st.st_mode;
		e[n].uid = st.st_uid;
		e[n].gid = st.st_gid;
		n++;
	}
	closedir(d);
	if (stat(real, &st) == 0)
		p->dirmtime = st.st_mtime;
	if (strcmp(p->path, real))
		p->scroll = 0;
	free_ents(p);
	p->e = e;
	p->n = n;
	snprintf(p->path, sizeof p->path, "%s", real);
	p->sel = -1;
	sort_pane(p);
	for (i = 0; select && i < p->n; i++)
		if (!strcmp(p->e[i].name, select))
			p->sel = i;
	return 0;
}

/* ---------- selection ---------- */

/* selected = marked, or the focus item p->sel */
static int
is_sel(Pane *p, int i)
{
	return i == p->sel || p->e[i].mark;
}

static int
nsel(Pane *p)
{
	int i, n = 0;

	for (i = 0; i < p->n; i++)
		n += is_sel(p, i);
	return n;
}

static void
clear_marks(Pane *p)
{
	int i;

	for (i = 0; i < p->n; i++)
		p->e[i].mark = 0;
}

static void
select_only(Pane *p, int idx)
{
	clear_marks(p);
	p->sel = idx;
}

/* focus item, or the first selected one */
static int
first_sel(Pane *p)
{
	int i;

	if (p->sel >= 0)
		return p->sel;
	for (i = 0; i < p->n; i++)
		if (p->e[i].mark)
			return i;
	return -1;
}

/* ---------- tree ---------- */

static Node *
new_node(const char *path, const char *disp)
{
	Node *n = calloc(1, sizeof *n);

	n->path = strdup(path);
	n->disp = latin1(disp);
	return n;
}

static int
node_cmp(const void *a, const void *b)
{
	const Node *x = *(Node * const *)a, *y = *(Node * const *)b;

	return strcasecmp(x->disp, y->disp);
}

static void
load_node(Node *n)
{
	DIR *d;
	struct dirent *de;
	struct stat st;
	char full[PATH_MAX];
	int cap = 0;

	if (n->loaded)
		return;
	n->loaded = 1;
	if (!(d = opendir(n->path)))
		return;
	while ((de = readdir(d)) != NULL) {
		if (de->d_name[0] == '.' && (!show_hidden || !strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")))
			continue;
		join(full, sizeof full, n->path, de->d_name);
		if (lstat(full, &st) < 0 || !S_ISDIR(st.st_mode))
			continue;	/* no symlinks in the tree: no loops */
		if (n->nk == cap) {
			cap = cap ? cap * 2 : 16;
			n->kid = realloc(n->kid, cap * sizeof *n->kid);
		}
		n->kid[n->nk++] = new_node(full, de->d_name);
	}
	closedir(d);
	qsort(n->kid, n->nk, sizeof *n->kid, node_cmp);
}

static void
free_node(Node *n)
{
	int i;

	for (i = 0; i < n->nk; i++)
		free_node(n->kid[i]);
	free(n->kid);
	free(n->path);
	free(n->disp);
	free(n);
}

static void
unload_node(Node *n)
{
	int i;

	for (i = 0; i < n->nk; i++)
		free_node(n->kid[i]);
	free(n->kid);
	n->kid = NULL;
	n->nk = 0;
	n->loaded = 0;
}

static void
flatten(Node *n, int depth)
{
	int i;

	if (nrows == rows_cap) {
		rows_cap = rows_cap ? rows_cap * 2 : 128;
		rows = realloc(rows, rows_cap * sizeof *rows);
	}
	rows[nrows].n = n;
	rows[nrows].depth = depth;
	nrows++;
	if (n->open) {
		load_node(n);
		for (i = 0; i < n->nk; i++)
			flatten(n->kid[i], depth + 1);
	}
}

static void
rebuild_rows(void)
{
	nrows = 0;
	flatten(troot, 0);
}

/* open the tree along path */
static void
expand_to(const char *path)
{
	Node *n = troot;
	char part[PATH_MAX];
	const char *s = path;
	int i;

	n->open = 1;
	while (*s) {
		while (*s == '/')
			s++;
		if (!*s)
			break;
		{
			const char *e = strchr(s, '/');
			size_t l = e ? (size_t)(e - s) : strlen(s);
			snprintf(part, sizeof part, "%.*s", (int)l, path);
			snprintf(part, sizeof part, "%.*s", (int)(s - path + l), path);
			s += l;
		}
		load_node(n);
		for (i = 0; i < n->nk; i++)
			if (!strcmp(n->kid[i]->path, part))
				break;
		if (i == n->nk)
			break;
		n = n->kid[i];
		if (*s)
			n->open = 1;
	}
	rebuild_rows();
}

/* ---------- layout ---------- */

static void
layout(void)
{
	int x0 = tree_w + SPLIT, y0 = TOOL_H + ADDR_H, y1 = H - STAT_H, w = W - x0, i;

	if (tree_w < 100)
		tree_w = 100;
	if (tree_w > W - 200)
		tree_w = W - 200;
	x0 = tree_w + SPLIT;
	w = W - x0;
	for (i = 0; i < 2; i++) {
		Pane *p = &pane[i];
		if (!dual && i == 1) {
			p->w = 0;
			continue;
		}
		p->y = y0;
		p->h = y1 - y0;
		if (dual) {
			p->w = (w - SPLIT) / 2;
			p->x = x0 + i * (p->w + SPLIT);
			if (i == 1)
				p->w = W - p->x;
		} else {
			p->x = x0;
			p->w = w;
		}
		p->lx = p->x;
		p->ly = p->y + HDR_H + (p->view == V_DETAILS ? COLHDR_H : 0);
		p->lw = p->w - SB;
		p->lh = y1 - p->ly;
	}
}

static int
icon_cols(Pane *p)
{
	int c = (p->lw - 4) / ICON_CW;

	return c < 1 ? 1 : c;
}

static int
content_h(Pane *p)
{
	if (p->view == V_ICONS)
		return ((p->n + icon_cols(p) - 1) / icon_cols(p)) * ICON_CH + 6;
	return p->n * ROW_H + 4;
}

static void
clamp_scroll(Pane *p)
{
	int m = content_h(p) - p->lh;

	if (m < 0)
		m = 0;
	if (p->scroll > m)
		p->scroll = m;
	if (p->scroll < 0)
		p->scroll = 0;
}

static void
clamp_tree(void)
{
	int vis = H - STAT_H - (TOOL_H + ADDR_H) - HDR_H, m = nrows * ROW_H + 4 - vis;

	if (m < 0)
		m = 0;
	if (tree_scroll > m)
		tree_scroll = m;
	if (tree_scroll < 0)
		tree_scroll = 0;
}

/* make the selected item visible */
static void
show_sel(Pane *p)
{
	int top, bot;

	if (p->sel < 0)
		return;
	if (p->view == V_ICONS) {
		top = (p->sel / icon_cols(p)) * ICON_CH;
		bot = top + ICON_CH + 6;
	} else {
		top = p->sel * ROW_H;
		bot = top + ROW_H + 4;
	}
	if (top < p->scroll)
		p->scroll = top;
	if (bot > p->scroll + p->lh)
		p->scroll = bot - p->lh;
	clamp_scroll(p);
}

/* ---------- drawing the window ---------- */

static Pic *
small_pic(Ent *e)
{
	return e->isdir ? &p_folder16 : e->isexe ? &p_app16 : &p_doc16;
}

static Pic *
big_pic(Ent *e)
{
	return e->isdir ? &p_folder : e->isexe ? &p_app : &p_doc;
}

static const char *
kind(Ent *e)
{
	if (e->islink)
		return e->isdir ? "Verweis (Ordner)" : "Verweis";
	return e->isdir ? "Ordner" : e->isexe ? "Programm" : "Dokument";
}

static const char *
human(off_t s)
{
	static char b[32];

	if (s < 1024)
		snprintf(b, sizeof b, "%lld Bytes", (long long)s);
	else if (s < 1024 * 1024)
		snprintf(b, sizeof b, "%lld KB", (long long)((s + 1023) / 1024));
	else {
		snprintf(b, sizeof b, "%.1f MB", s / 1048576.0);
		for (char *c = b; *c; c++)
			if (*c == '.')
				*c = ',';
	}
	return b;
}

static int det_size_w = 70, det_date_w = 104, det_kind_w = 90;

static void
det_cols(Pane *p, int *xn, int *xs, int *xd, int *xk, int *wn)
{
	int w = p->lw, kw = det_kind_w, dw = det_date_w, sw = det_size_w;

	if (w < 360)
		kw = 0;
	if (w < 270)
		dw = 0;
	*xn = p->lx;
	*wn = w - kw - dw - sw;
	*xs = *xn + *wn;
	*xd = *xs + sw;
	*xk = *xd + dw;
	if (!dw)
		*xd = -1;
	if (!kw)
		*xk = -1;
}

static void
draw_pane_items(Pane *p, int idx)
{
	int i, x, y, cols;
	char buf[64];

	fillr(p->lx, p->ly, p->lw, p->lh, c_white);
	if (p->view == V_ICONS) {
		cols = icon_cols(p);
		for (i = 0; i < p->n; i++) {
			Ent *e = &p->e[i];
			int sel = is_sel(p, i), lw;
			const char *lab;
			x = p->lx + 2 + (i % cols) * ICON_CW;
			y = p->ly + 4 + (i / cols) * ICON_CH - p->scroll;
			if (y + ICON_CH < p->ly || y > p->ly + p->lh)
				continue;
			drawpic(big_pic(e), x + (ICON_CW - 32) / 2, y, sel);
			if (e->islink)
				drawpic(&p_link, x + (ICON_CW - 32) / 2, y + 25, 0);
			lab = fit(sfont, e->disp, ICON_CW - 4);
			lw = tw(sfont, lab) + 4;
			if (sel)
				fillr(x + (ICON_CW - lw) / 2, y + 34, lw, sfont->ascent + sfont->descent + 2, c_black);
			text(sfont, x + (ICON_CW - lw) / 2 + 2, y + 35 + sfont->ascent, lab, sel ? c_white : c_black);
		}
	} else {
		int xn, xs, xd, xk, wn;
		det_cols(p, &xn, &xs, &xd, &xk, &wn);
		for (i = 0; i < p->n; i++) {
			Ent *e = &p->e[i];
			int sel = is_sel(p, i), base;
			unsigned long tc = sel ? c_white : c_black;
			y = p->ly + 2 + i * ROW_H - p->scroll;
			if (y + ROW_H < p->ly || y > p->ly + p->lh)
				continue;
			base = y + ROW_H - 4;
			if (sel)
				fillr(p->lx, y, p->view == V_DETAILS ? p->lw : 24 + tw(nfont, fit(nfont, e->disp, p->lw - 30)) + 6, ROW_H, c_black);
			drawpic(small_pic(e), p->lx + 4, y + 1, sel);
			if (p->view == V_LIST) {
				text(nfont, p->lx + 24, base, fit(nfont, e->disp, p->lw - 30), tc);
				continue;
			}
			text(nfont, p->lx + 24, base, fit(nfont, e->disp, wn - 28), tc);
			if (!e->isdir) {
				const char *s = human(e->size);
				text(nfont, xs + det_size_w - 8 - tw(nfont, s), base, s, tc);
			} else
				text(nfont, xs + det_size_w - 8 - tw(nfont, "--"), base, "--", tc);
			if (xd >= 0) {
				strftime(buf, sizeof buf, "%d.%m.%y %H:%M", localtime(&e->mtime));
				text(nfont, xd + 4, base, buf, tc);
			}
			if (xk >= 0)
				text(nfont, xk + 4, base, fit(nfont, kind(e), det_kind_w - 6), tc);
		}
	}
	(void)idx;
}

static void
draw_pane_frame(Pane *p, int idx)
{
	char b[PATH_MAX + 64];
	const char *name = strrchr(p->path, '/');
	int on = (idx == act), x, tx, t;

	name = (name && name[1]) ? name + 1 : cfg_rootname;
	/* header like a little title bar: stripes when active */
	fillr(p->x, p->y, p->w, HDR_H, c_white);
	if (on && dual)
		for (x = p->y + 4; x <= p->y + 14; x += 2)
			line(p->x + 4, x, p->x + p->w - 5, x, c_black);
	{
		char *d = latin1(name);
		snprintf(b, sizeof b, "%s", fit(font, d, p->w - 40));
		free(d);
	}
	t = tw(font, b);
	tx = p->x + (p->w - t) / 2;
	fillr(tx - 6, p->y + 2, t + 12, HDR_H - 4, c_white);
	text(font, tx, p->y + 14, b, on || !dual ? c_black : c_gray);
	line(p->x, p->y + HDR_H - 1, p->x + p->w, p->y + HDR_H - 1, c_black);

	if (p->view == V_DETAILS) {
		int xn, xs, xd, xk, wn, yy = p->y + HDR_H;
		const char *hd[4] = { "Name", "Größe", "Geändert", "Art" };
		int xx[4], i;
		det_cols(p, &xn, &xs, &xd, &xk, &wn);
		xx[0] = xn; (void)wn;
		xx[1] = xs;
		xx[2] = xd;
		xx[3] = xk;
		fillr(p->x, yy, p->w, COLHDR_H, c_white);
		for (i = 0; i < 4; i++) {
			const char *h = L(hd[i]);
			if (xx[i] < 0)
				continue;
			text(p->sortcol == i ? font : nfont, xx[i] + (i == 0 ? 24 : 4), yy + 12, h, c_black);
			if (p->sortcol == i) {
				int ux = xx[i] + (i == 0 ? 24 : 4), uw = tw(font, h);
				line(ux, yy + 14, ux + uw, yy + 14, c_black);
				/* direction mark */
				{
					XPoint t3[3];
					int ax = ux + uw + 6, ay = yy + 6;
					if (p->sortrev) {
						t3[0].x = ax; t3[0].y = ay + 5; t3[1].x = ax + 6; t3[1].y = ay + 5; t3[2].x = ax + 3; t3[2].y = ay;
					} else {
						t3[0].x = ax; t3[0].y = ay; t3[1].x = ax + 6; t3[1].y = ay; t3[2].x = ax + 3; t3[2].y = ay + 5;
					}
					fg(c_black);
					XFillPolygon(dpy, bb, gc, t3, 3, Convex, CoordModeOrigin);
				}
			}
			if (i > 0)
				line(xx[i], yy + 2, xx[i], yy + COLHDR_H - 3, c_gray);
		}
		line(p->x, yy + COLHDR_H - 1, p->x + p->w, yy + COLHDR_H - 1, c_black);
	}
	draw_sb(p->x + p->w - SB, p->ly - 1, p->lh + 1, content_h(p), p->lh, p->scroll);
}

static void
draw_tree(void)
{
	int y0 = TOOL_H + ADDR_H, top = y0 + HDR_H, vis = H - STAT_H - top, i;
	int tw_ = tree_w - SB;

	fillr(0, top, tw_, vis, c_white);
	for (i = 0; i < nrows; i++) {
		Node *n = rows[i].n;
		int y = top + 2 + i * ROW_H - tree_scroll, x = 4 + rows[i].depth * 12;
		int sel = !strcmp(n->path, pane[act].path);
		const char *name = (n == troot) ? cfg_rootname : n->disp;

		if (y + ROW_H < top || y > top + vis)
			continue;
		/* disclosure triangle */
		if (!n->loaded || n->nk > 0) {
			XPoint t3[3];
			if (n->open) {
				t3[0].x = x; t3[0].y = y + 5; t3[1].x = x + 8; t3[1].y = y + 5; t3[2].x = x + 4; t3[2].y = y + 10;
			} else {
				t3[0].x = x + 2; t3[0].y = y + 3; t3[1].x = x + 2; t3[1].y = y + 12; t3[2].x = x + 7; t3[2].y = y + 7;
			}
			fg(c_black);
			XFillPolygon(dpy, bb, gc, t3, 3, Convex, CoordModeOrigin);
		}
		if (sel)
			fillr(x + 11, y, 20 + tw(nfont, fit(nfont, name, tw_ - x - 34)) + 4, ROW_H, c_black);
		drawpic(&p_folder16, x + 12, y + 1, sel);
		text(nfont, x + 31, y + ROW_H - 4, fit(nfont, name, tw_ - x - 34), sel ? c_white : c_black);
	}
	/* header */
	fillr(0, y0, tree_w, HDR_H, c_white);
	text(font, 8, y0 + 14, "Ordner", c_black);
	line(0, y0 + HDR_H - 1, tree_w, y0 + HDR_H - 1, c_black);
	draw_sb(tree_w - SB, top - 1, vis + 1, nrows * ROW_H + 4, vis, tree_scroll);
}

/* toolbar: pictograms (own drawings), name shown in the status line on hover */
enum { B_UP, B_ICONS, B_LIST, B_DETAILS, B_DUAL, B_NEWDIR, B_TERM, B_N };
static struct { int x, w; } btn[B_N];
static int hover_btn = -1;
static const int btn_action[B_N] = { A_HOCH, A_SYMBOLE, A_LISTE, A_DETAILS, A_ZWEI, A_NEUER_ORDNER,
	A_TERMINAL };
static const char *pt_up[] = {
	" ############## ",
	"                ",
	"       ##       ",
	"      ####      ",
	"     ######     ",
	"    ## ## ##    ",
	"   ##  ##  ##   ",
	"       ##       ",
	"       ##       ",
	"       ##       ",
	"       ##       ",
	"       ##       ",
	"       ##       ",
	NULL };
static const char *pt_icons[] = {
	"                ",
	"  ####    ####  ",
	"  #  #    #  #  ",
	"  #  #    #  #  ",
	"  ####    ####  ",
	"                ",
	"                ",
	"                ",
	"  ####    ####  ",
	"  #  #    #  #  ",
	"  #  #    #  #  ",
	"  ####    ####  ",
	NULL };
static const char *pt_list[] = {
	"                ",
	" ##  ########## ",
	" ##             ",
	"                ",
	" ##  ########## ",
	" ##             ",
	"                ",
	" ##  ########## ",
	" ##             ",
	"                ",
	" ##  ########## ",
	" ##             ",
	NULL };
static const char *pt_details[] = {
	" ############## ",
	" ############## ",
	" #     #   #  # ",
	" ############## ",
	" #     #   #  # ",
	" ############## ",
	" #     #   #  # ",
	" ############## ",
	" #     #   #  # ",
	" ############## ",
	" #     #   #  # ",
	" ############## ",
	NULL };
static const char *pt_dual[] = {
	" ###### ######  ",
	" ###### ######  ",
	" #    # #    #  ",
	" #    # #    #  ",
	" #    # #    #  ",
	" #    # #    #  ",
	" #    # #    #  ",
	" #    # #    #  ",
	" #    # #    #  ",
	" #    # #    #  ",
	" ###### ######  ",
	NULL };
static const char *pt_newdir[] = {
	"  ###           ",
	" #   #          ",
	" ############## ",
	" #            # ",
	" #     ##     # ",
	" #     ##     # ",
	" #   ######   # ",
	" #   ######   # ",
	" #     ##     # ",
	" #     ##     # ",
	" #            # ",
	" ############## ",
	NULL };
static const char *pt_term[] = {
	"############### ",
	"#             # ",
	"# #           # ",
	"#  #          # ",
	"#   #         # ",
	"#  #          # ",
	"# #   ####    # ",
	"#             # ",
	"############### ",
	"      ###       ",
	"   #########    ",
	NULL };
static Pic p_tb[B_N];

static void
make_toolbar_pics(void)
{
	const char **src[B_N] = { pt_up, pt_icons, pt_list, pt_details, pt_dual, pt_newdir, pt_term };
	int i;

	for (i = 0; i < B_N; i++)
		mkpic(&p_tb[i], src[i], 16, 13);
}

static void
draw_toolbar(void)
{
	int x = 8, i;

	fillr(0, 0, W, TOOL_H, c_white);
	for (i = 0; i < B_N; i++) {
		int on = 0, w = 30;
		if (i == B_ICONS || i == B_DUAL || i == B_NEWDIR)
			x += 12;
		btn[i].x = x;
		btn[i].w = w;
		if (i == B_ICONS) on = pane[act].view == V_ICONS;
		if (i == B_LIST) on = pane[act].view == V_LIST;
		if (i == B_DETAILS) on = pane[act].view == V_DETAILS;
		if (i == B_DUAL) on = dual;
		roundbox(x, 3, w, 20, 4, c_white, on);
		drawpic(&p_tb[i], x + 7, 7, on);
		x += w + 3;
	}
	line(0, TOOL_H - 1, W, TOOL_H - 1, c_black);
}

static int
button_at(int x, int y)
{
	int i;

	if (y >= TOOL_H)
		return -1;
	for (i = 0; i < B_N; i++)
		if (x >= btn[i].x && x < btn[i].x + btn[i].w)
			return i;
	return -1;
}

static void
draw_addr(void)
{
	int y = TOOL_H, fx = 50, fw = W - fx - 8;
	const char *lab = "Pfad:";
	char *d;
	int scrollx = 0, cx;

	fillr(0, y, W, ADDR_H, c_white);
	text(font, 8, y + 16, lab, c_black);
	fillr(fx, y + 3, fw, ADDR_H - 6, c_white);
	rectr(fx, y + 3, fw, ADDR_H - 6, c_black);
	if (addr_focus) {
		char tmp[PATH_MAX];
		snprintf(tmp, sizeof tmp, "%.*s", addr_cur, addr);
		cx = tw(nfont, tmp);
		if (cx > fw - 12)
			scrollx = cx - (fw - 12);
		XSetClipMask(dpy, gc, None);
		{
			XRectangle r = { fx + 2, y + 4, fw - 4, ADDR_H - 8 };
			XSetClipRectangles(dpy, gc, 0, 0, &r, 1, Unsorted);
			if (addr_all && addr_len) {
				fillr(fx + 3 - scrollx, y + 5, tw(nfont, addr) + 2, ADDR_H - 10, c_black);
				text(nfont, fx + 4 - scrollx, y + 16, addr, c_white);
			} else
				text(nfont, fx + 4 - scrollx, y + 16, addr, c_black);
			if (!addr_all)
				line(fx + 4 + cx - scrollx, y + 6, fx + 4 + cx - scrollx, y + ADDR_H - 7, c_black);
			XSetClipMask(dpy, gc, None);
		}
		/* focus ring */
		rectr(fx - 2, y + 1, fw + 4, ADDR_H - 2, c_black);
	} else {
		d = latin1(pane[act].path);
		text(nfont, fx + 4, y + 16, fit(nfont, d, fw - 8), c_black);
		free(d);
	}
	line(0, y + ADDR_H - 1, W, y + ADDR_H - 1, c_black);
}

static void
draw_status(void)
{
	Pane *p = &pane[act];
	struct statvfs sv;
	char b[600], fr[48] = "";
	int y = H - STAT_H;

	if (statvfs(p->path, &sv) == 0) {
		double mb = (double)sv.f_bavail * sv.f_frsize / 1048576.0;
		snprintf(fr, sizeof fr, ", %.1f MB frei", mb);
		for (char *c = fr; *c; c++)
			if (*c == '.')
				*c = ',';
	}
	if (nsel(p) > 1)
		snprintf(b, sizeof b, L("%d von %d Objekten ausgewählt%s"), nsel(p), p->n, fr);
	else if (first_sel(p) >= 0) {
		Ent *e = &p->e[first_sel(p)];
		snprintf(b, sizeof b, "%d Objekte%s  -  %s: %s%s", p->n, fr, fit(nfont, e->disp, 260),
		    kind(e), e->isdir ? "" : "");
		if (!e->isdir) {
			size_t l = strlen(b);
			snprintf(b + l, sizeof b - l, ", %s", human(e->size));
		}
	} else
		snprintf(b, sizeof b, "%d Objekte%s", p->n, fr);
	if (hover_btn >= 0)
	{
		int a = btn_action[hover_btn], k;
		const char *kn = tasten_fuer(keys, nkeys, a);
		for (k = 0; aktionen[k].name && aktionen[k].id != a; k++)
			;
		if (*kn)
			snprintf(b, sizeof b, "%s  (%s)", L(aktionen[k].label), L(kn));
		else
			snprintf(b, sizeof b, "%s", L(aktionen[k].label));
	}
	fillr(0, y, W, STAT_H, c_white);
	line(0, y, W, y, c_black);
	text(nfont, 8, y + 13, b, c_black);
}

static void draw_drag(void);

static void
redraw(void)
{
	int i;

	if (bbw != W || bbh != H) {
		if (bb)
			XFreePixmap(dpy, bb);
		bb = XCreatePixmap(dpy, win, W, H, DefaultDepth(dpy, scr));
		bbw = W;
		bbh = H;
	}
	layout();
	for (i = 0; i < (dual ? 2 : 1); i++) {
		clamp_scroll(&pane[i]);
		draw_pane_items(&pane[i], i);
	}
	clamp_tree();
	draw_tree();
	for (i = 0; i < (dual ? 2 : 1); i++)
		draw_pane_frame(&pane[i], i);
	/* splitters */
	fillgray(tree_w, TOOL_H + ADDR_H, SPLIT, H - STAT_H - TOOL_H - ADDR_H);
	line(tree_w, TOOL_H + ADDR_H, tree_w, H - STAT_H, c_black);
	line(tree_w + SPLIT - 1, TOOL_H + ADDR_H, tree_w + SPLIT - 1, H - STAT_H, c_black);
	if (dual) {
		int sx = pane[1].x - SPLIT;
		fillgray(sx, TOOL_H + ADDR_H, SPLIT, H - STAT_H - TOOL_H - ADDR_H);
		line(sx, TOOL_H + ADDR_H, sx, H - STAT_H, c_black);
		line(sx + SPLIT - 1, TOOL_H + ADDR_H, sx + SPLIT - 1, H - STAT_H, c_black);
	}
	draw_toolbar();
	draw_addr();
	draw_status();
	if (drag_kind >= 5)
		draw_drag();
	XCopyArea(dpy, bb, win, gc, 0, 0, W, H, 0, 0);
	XFlush(dpy);
}

/* ---------- title ---------- */

static void
set_title(void)
{
	char b[PATH_MAX + 16];
	const char *n = strrchr(pane[act].path, '/');

	n = (n && n[1]) ? n + 1 : cfg_rootname;
	snprintf(b, sizeof b, "%s", n);
	{
		char *d = latin1(b);
		XStoreName(dpy, win, d);
		free(d);
	}
}

static void
navigate(int i, const char *path, const char *select)
{
	if (load_pane(&pane[i], path, select) < 0) {
		XBell(dpy, 0);
		return;
	}
	if (i == act) {
		expand_to(pane[i].path);
		set_title();
	}
}

static void
set_active(int i)
{
	if (!dual)
		i = 0;
	act = i;
	expand_to(pane[act].path);
	set_title();
}

/* ---------- processes ---------- */

static int
run_wait(char *const argv[])
{
	pid_t pid;
	int st = 0;

	XDefineCursor(dpy, win, cur_watch);
	XFlush(dpy);
	if ((pid = fork()) == 0) {
		close(ConnectionNumber(dpy));
		execv(argv[0], argv);
		_exit(127);
	}
	if (pid > 0)
		while (waitpid(pid, &st, 0) < 0 && errno == EINTR)
			;
	XDefineCursor(dpy, win, cur_arrow);
	return pid > 0 && WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static void
spawn(const char *cmd)
{
	if (fork() == 0) {
		setsid();
		close(ConnectionNumber(dpy));
		if (fork() == 0) {
			execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
			_exit(127);
		}
		_exit(0);
	}
	while (waitpid(-1, NULL, WNOHANG) > 0)
		;
	wait(NULL);
}

/* expand %s (quoted path) and %n (quoted name) */
static void
expand_cmd(char *out, size_t len, const char *tmpl, const char *path, const char *name)
{
	char q[PATH_MAX * 2];
	size_t o = 0;

	for (; *tmpl && o + 1 < len; tmpl++) {
		if (tmpl[0] == '%' && (tmpl[1] == 's' || tmpl[1] == 'n')) {
			shq(q, sizeof q, tmpl[1] == 's' ? path : name);
			snprintf(out + o, len - o, "%s", q);
			o += strlen(out + o);
			tmpl++;
		} else
			out[o++] = *tmpl;
	}
	out[o < len ? o : len - 1] = 0;
}

/* ---------- dialogs ---------- */

static Window dlg;

static void draw_dialog(int w, int h, const char **lines, int nl, char *field, int fcur,
    const char *b0, const char *b1);

/* modal dialog. field != NULL: text input (Latin-1/bytes, edited in place).
   returns 1 = OK (b1), 0 = cancel */
static int
dialog(const char **lines, char *field, size_t flen, const char *b0, const char *b1)
{
	int nl, w = 360, h, res = -1, fcur = field ? (int)strlen(field) : 0;
	int wx, wy, bw = 90, x1, x0;
	Window dw;
	XEvent ev;
	XSetWindowAttributes sa;

	for (nl = 0; lines[nl]; nl++)
		if (tw(font, lines[nl]) + 90 > w)
			w = tw(font, lines[nl]) + 90;
	if (w > W - 20 && W > 300)
		w = W - 20;
	h = 44 + nl * 16 + (field ? 30 : 0) + 40;
	XTranslateCoordinates(dpy, win, root, (W - w) / 2, H / 4, &wx, &wy, &dw);
	if (!dlg) {
		sa.override_redirect = True;
		sa.background_pixel = c_white;
		sa.event_mask = ExposureMask | ButtonPressMask | ButtonReleaseMask | KeyPressMask;
		dlg = XCreateWindow(dpy, root, 0, 0, 10, 10, 0, CopyFromParent, InputOutput,
		    CopyFromParent, CWOverrideRedirect | CWBackPixel | CWEventMask, &sa);
	}
	XMoveResizeWindow(dpy, dlg, wx, wy, w, h);
	XMapRaised(dpy, dlg);
	XGrabPointer(dpy, dlg, False, ButtonPressMask | ButtonReleaseMask, GrabModeAsync,
	    GrabModeAsync, None, cur_arrow, CurrentTime);
	XGrabKeyboard(dpy, dlg, False, GrabModeAsync, GrabModeAsync, CurrentTime);
	x1 = w - 20 - bw;
	x0 = x1 - 20 - bw;
	while (res < 0) {
		XNextEvent(dpy, &ev);
		if (ev.xany.window == dlg && ev.type == Expose) {
			if (!ev.xexpose.count)
				draw_dialog(w, h, lines, nl, field, fcur, b0, b1);
		} else if (ev.type == Expose && ev.xany.window == win) {
			if (!ev.xexpose.count)
				XCopyArea(dpy, bb, win, gc, 0, 0, W, H, 0, 0);
		} else if (ev.type == ButtonRelease && ev.xany.window == dlg) {
			int bx = ev.xbutton.x, by = ev.xbutton.y;
			if (by >= h - 40 && by < h - 18) {
				if (bx >= x1 && bx < x1 + bw)
					res = 1;
				else if (b0 && bx >= x0 && bx < x0 + bw)
					res = 0;
			}
		} else if (ev.type == KeyPress) {
			char kb[8];
			KeySym ks;
			int n = XLookupString(&ev.xkey, kb, sizeof kb, &ks, NULL);
			if (ks == XK_Return || ks == XK_KP_Enter)
				res = 1;
			else if (ks == XK_Escape)
				res = b0 ? 0 : 1;
			else if (field) {
				int len = strlen(field);
				if (ks == XK_BackSpace && fcur > 0) {
					memmove(field + fcur - 1, field + fcur, len - fcur + 1);
					fcur--;
				} else if (ks == XK_Delete && fcur < len)
					memmove(field + fcur, field + fcur + 1, len - fcur);
				else if (ks == XK_Left && fcur > 0)
					fcur--;
				else if (ks == XK_Right && fcur < len)
					fcur++;
				else if (ks == XK_Home)
					fcur = 0;
				else if (ks == XK_End)
					fcur = len;
				else if (n == 1 && (unsigned char)kb[0] >= 32 && kb[0] != 127 &&
				    (size_t)len + 1 < flen) {
					memmove(field + fcur + 1, field + fcur, len - fcur + 1);
					field[fcur++] = kb[0];
				}
				draw_dialog(w, h, lines, nl, field, fcur, b0, b1);
			}
		}
	}
	XUngrabKeyboard(dpy, CurrentTime);
	XUngrabPointer(dpy, CurrentTime);
	XUnmapWindow(dpy, dlg);
	XFlush(dpy);
	return res;
}

static void
draw_dialog(int w, int h, const char **lines, int nl, char *field, int fcur,
    const char *b0, const char *b1)
{
	Pixmap save = bb;
	Pixmap pm = XCreatePixmap(dpy, dlg, w, h, DefaultDepth(dpy, scr));
	int i, bw = 90, x1 = w - 20 - bw, x0 = x1 - 20 - bw, y;

	bb = pm;	/* reuse the drawing helpers */
	fillr(0, 0, w, h, c_white);
	rectr(0, 0, w, h, c_black);
	rectr(3, 3, w - 6, h - 6, c_black);
	rectr(4, 4, w - 8, h - 8, c_black);
	/* note sign */
	roundbox(20, 20, 30, 30, 5, c_white, 0);
	fillr(33, 25, 4, 4, c_black);
	fillr(33, 31, 4, 14, c_black);
	for (i = 0; i < nl; i++)
		text(font, 66, 34 + i * 16, lines[i], c_black);
	y = 34 + nl * 16;
	if (field) {
		char tmp[PATH_MAX];
		int fx = 66, fw = w - fx - 20, cx;
		fillr(fx, y + 2, fw, 20, c_white);
		rectr(fx, y + 2, fw, 20, c_black);
		snprintf(tmp, sizeof tmp, "%.*s", fcur, field);
		cx = tw(nfont, tmp);
		text(nfont, fx + 4, y + 16, field, c_black);
		line(fx + 4 + cx, y + 5, fx + 4 + cx, y + 19, c_black);
	}
	/* default button with the thick ring */
	roundbox(x1 - 4, h - 44, bw + 8, 30, 8, c_white, 0);
	roundbox(x1 - 3, h - 43, bw + 6, 28, 7, c_white, 0);
	roundbox(x1 - 2, h - 42, bw + 4, 26, 7, c_white, 0);
	roundbox(x1, h - 40, bw, 22, 6, c_white, 0);
	text(font, x1 + (bw - tw(font, b1)) / 2, h - 24, b1, c_black);
	if (b0) {
		roundbox(x0, h - 40, bw, 22, 6, c_white, 0);
		text(font, x0 + (bw - tw(font, b0)) / 2, h - 24, b0, c_black);
	}
	XCopyArea(dpy, pm, dlg, gc, 0, 0, w, h, 0, 0);
	XFreePixmap(dpy, pm);
	bb = save;
	XFlush(dpy);
}

static void
message(const char *l1, const char *l2)
{
	const char *lines[3] = { l1, l2, NULL };

	dialog(lines, NULL, 0, NULL, "OK");
}

/* ---------- popup menu ---------- */

enum { M_OPEN, M_INFO, M_RENAME, M_COPY, M_MOVE, M_TRASH, M_NEWDIR, M_HIDDEN, M_RELOAD, M_TERM, M_SEP };

static const int menu_action[] = { A_OEFFNEN, A_INFO, A_UMBENENNEN, A_KOPIEREN, A_BEWEGEN,
	A_PAPIERKORB, A_NEUER_ORDNER, A_UNSICHTBARE, A_AKTUALISIEREN, A_TERMINAL, -1 };

static int
popup(int rx, int ry, const int *items, int n)
{
	static const char *lab[] = { "Öffnen", "Information", "Umbenennen ...", "Kopieren in anderen Bereich",
		"Bewegen in anderen Bereich", "In den Papierkorb", "Neuer Ordner ...",
		"Unsichtbare Dateien", "Aktualisieren", "Terminal hier öffnen", "" };
	Window pw;
	XSetWindowAttributes sa;
	XEvent ev;
	int w = 0, h = 2, i, hot = -1, res = -1, released = 0;
	long t0 = now_ms();
	Pixmap save = bb, pm;

	int kw = 0;
	for (i = 0; i < n; i++) {
		if (items[i] != M_SEP && tw(nfont, L(lab[items[i]])) > w)
			w = tw(nfont, L(lab[items[i]]));
		if (items[i] != M_SEP && tw(nfont, L(tasten_fuer(keys, nkeys, menu_action[items[i]]))) > kw)
			kw = tw(nfont, L(tasten_fuer(keys, nkeys, menu_action[items[i]])));
		h += items[i] == M_SEP ? 8 : 16;
	}
	w += 40 + (kw ? kw + 20 : 0);
	h += 1;
	if (rx + w > DisplayWidth(dpy, scr))
		rx = DisplayWidth(dpy, scr) - w;
	if (ry + h > DisplayHeight(dpy, scr))
		ry = DisplayHeight(dpy, scr) - h;
	sa.override_redirect = True;
	sa.save_under = True;
	sa.event_mask = ExposureMask;
	pw = XCreateWindow(dpy, root, rx, ry, w, h, 0, CopyFromParent, InputOutput, CopyFromParent,
	    CWOverrideRedirect | CWSaveUnder | CWEventMask, &sa);
	XMapRaised(dpy, pw);
	XGrabPointer(dpy, pw, False, ButtonPressMask | ButtonReleaseMask | PointerMotionMask,
	    GrabModeAsync, GrabModeAsync, None, cur_arrow, CurrentTime);
	XGrabKeyboard(dpy, pw, False, GrabModeAsync, GrabModeAsync, CurrentTime);
	pm = XCreatePixmap(dpy, pw, w, h, DefaultDepth(dpy, scr));
	for (;;) {
		int y = 1;
		bb = pm;
		fillr(0, 0, w, h, c_white);
		rectr(0, 0, w - 1, h - 1, c_black);
		line(w - 1, 2, w - 1, h - 1, c_black);
		line(2, h - 1, w - 1, h - 1, c_black);
		for (i = 0; i < n; i++) {
			if (items[i] == M_SEP) {
				int x;
				fg(c_gray);
				for (x = 1; x < w - 2; x += 2)
					XDrawPoint(dpy, pm, gc, x, y + 3);
				y += 8;
				continue;
			}
			if (i == hot)
				fillr(1, y, w - 3, 16, c_black);
			if (items[i] == M_HIDDEN && show_hidden)
				text(nfont, 4, y + 12, "\xd7", i == hot ? c_white : c_black);
			text(nfont, 16, y + 12, L(lab[items[i]]), i == hot ? c_white : c_black);
			{
				const char *kn = L(tasten_fuer(keys, nkeys, menu_action[items[i]]));
				if (*kn)
					text(nfont, w - 10 - tw(nfont, kn), y + 12, kn, i == hot ? c_white : c_gray);
			}
			y += 16;
		}
		bb = save;
		XCopyArea(dpy, pm, pw, gc, 0, 0, w, h, 0, 0);
		XFlush(dpy);
		XNextEvent(dpy, &ev);
		if (ev.type == MotionNotify || ev.type == ButtonRelease || ev.type == ButtonPress) {
			int mx = ev.xbutton.x_root - rx, my = ev.xbutton.y_root - ry, yy = 1, k = -1;
			if (ev.type == MotionNotify) {
				mx = ev.xmotion.x_root - rx;
				my = ev.xmotion.y_root - ry;
			}
			if (mx >= 0 && mx < w)
				for (i = 0; i < n; i++) {
					int ih = items[i] == M_SEP ? 8 : 16;
					if (my >= yy && my < yy + ih && items[i] != M_SEP)
						k = i;
					yy += ih;
				}
			hot = k;
			if (ev.type == ButtonRelease) {
				if (k >= 0) {
					res = items[k];
					break;
				}
				/* quick click opens the menu and keeps it open */
				if (!released && now_ms() - t0 < 400) {
					released = 1;
					continue;
				}
				break;
			}
			if (ev.type == ButtonPress && k < 0)
				break;
		} else if (ev.type == KeyPress) {
			KeySym ks = XLookupKeysym(&ev.xkey, 0);
			if (ks == XK_Escape)
				break;
			if ((ks == XK_Return || ks == XK_KP_Enter) && hot >= 0) {
				res = items[hot];
				break;
			}
		} else if (ev.type == Expose && ev.xany.window == win)
			XCopyArea(dpy, bb, win, gc, 0, 0, W, H, 0, 0);
	}
	XUngrabKeyboard(dpy, CurrentTime);
	XUngrabPointer(dpy, CurrentTime);
	XFreePixmap(dpy, pm);
	XDestroyWindow(dpy, pw);
	XFlush(dpy);
	return res;
}

static void
collect_open(Node *n, char ***list, int *cnt)
{
	int i;

	if (!n->open)
		return;
	*list = realloc(*list, (*cnt + 1) * sizeof **list);
	(*list)[(*cnt)++] = strdup(n->path);
	for (i = 0; i < n->nk; i++)
		collect_open(n->kid[i], list, cnt);
}

/* find (loading on the way) the node for path; NULL if not in the tree */
static Node *
find_node(const char *path)
{
	Node *n = troot;
	const char *s = path;
	char part[PATH_MAX];
	int i;

	while (*s) {
		const char *e;
		size_t l;
		while (*s == '/')
			s++;
		if (!*s)
			break;
		e = strchr(s, '/');
		l = e ? (size_t)(e - s) : strlen(s);
		snprintf(part, sizeof part, "%.*s", (int)(s - path + l), path);
		s += l;
		load_node(n);
		for (i = 0; i < n->nk; i++)
			if (!strcmp(n->kid[i]->path, part))
				break;
		if (i == n->nk)
			return NULL;
		n = n->kid[i];
	}
	return n;
}

/* ---------- actions ---------- */

static void
reload_all(void)
{
	int i;
	char keep[NAME_MAX + 1];

	for (i = 0; i < 2; i++) {
		Pane *p = &pane[i];
		keep[0] = 0;
		if (p->sel >= 0 && p->sel < p->n)
			snprintf(keep, sizeof keep, "%s", p->e[p->sel].name);
		if (load_pane(p, p->path, keep[0] ? keep : NULL) < 0) {
			/* folder vanished: go up until something exists */
			char up[PATH_MAX];
			snprintf(up, sizeof up, "%s", p->path);
			while (load_pane(p, up, NULL) < 0 && strcmp(up, "/")) {
				char *s = strrchr(up, '/');
				if (s == up)
					s[1] = 0;
				else if (s)
					*s = 0;
			}
		}
	}
	/* refresh the tree, keeping the open folders open */
	{
		char **open = NULL;
		int no = 0, k;
		collect_open(troot, &open, &no);
		unload_node(troot);
		for (k = 0; k < no; k++) {
			Node *n = find_node(open[k]);
			if (n)
				n->open = 1;
			free(open[k]);
		}
		free(open);
	}
	expand_to(pane[act].path);
}

static int
type_matches(const char *name, const char *exts)
{
	char buf[256], *t, *sp;
	const char *dot = strrchr(name, '.');

	snprintf(buf, sizeof buf, "%s", exts);
	for (t = strtok_r(buf, " \t", &sp); t; t = strtok_r(NULL, " \t", &sp)) {
		if (!strcmp(t, "*"))
			return 1;
		if (dot && !strcasecmp(t, dot))
			return 1;
	}
	return 0;
}

static void
open_entry(Pane *p, int i)
{
	Ent *e;
	char full[PATH_MAX], cmd[PATH_MAX * 3];
	const char *tmpl = NULL;
	int k;

	if (i < 0 || i >= p->n)
		return;
	e = &p->e[i];
	join(full, sizeof full, p->path, e->name);
	if (e->isdir) {
		navigate(p - pane, full, NULL);
		return;
	}
	for (k = 0; k < cfg_nopen && !tmpl; k++)
		if (type_matches(e->name, cfg_open[k].ext))
			tmpl = cfg_open[k].cmd;
	if (!tmpl)
		tmpl = e->isexe ? (strstr(full, "/X11R7/") ? "%s" : cfg_prog) :
		    is_text(full) ? cfg_text : cfg_default;
	expand_cmd(cmd, sizeof cmd, tmpl, full, e->name);
	XDefineCursor(dpy, win, cur_watch);
	XFlush(dpy);
	spawn(cmd);
	usleep(250000);
	XDefineCursor(dpy, win, cur_arrow);
}

static void
do_terminal(Pane *p)
{
	char cmd[PATH_MAX * 2 + 64], q[PATH_MAX * 2];

	shq(q, sizeof q, p->path);
	snprintf(cmd, sizeof cmd, "cd %s && exec %s", q, cfg_term);
	XDefineCursor(dpy, win, cur_watch);
	XFlush(dpy);
	spawn(cmd);
	usleep(250000);
	XDefineCursor(dpy, win, cur_arrow);
}

static void
do_newdir(Pane *p)
{
	char name[NAME_MAX + 1] = "Neuer Ordner", full[PATH_MAX];
	const char *lines[] = { "Name des neuen Ordners:", NULL };

	if (dialog(lines, name, sizeof name, "Abbrechen", "Anlegen") != 1 || !name[0])
		return;
	join(full, sizeof full, p->path, name);
	if (mkdir(full, 0755) < 0) {
		message(L("Der Ordner konnte nicht angelegt werden:"), strerror(errno));
		return;
	}
	reload_all();
	load_pane(p, p->path, name);
}

static void
do_rename(Pane *p)
{
	char name[NAME_MAX + 1], from[PATH_MAX], to[PATH_MAX];
	const char *lines[] = { "Neuer Name:", NULL };
	Ent *e;

	if (first_sel(p) < 0)
		return;
	e = &p->e[first_sel(p)];
	snprintf(name, sizeof name, "%s", e->name);
	if (dialog(lines, name, sizeof name, "Abbrechen", "Umbenennen") != 1 || !name[0] ||
	    !strcmp(name, e->name))
		return;
	join(from, sizeof from, p->path, e->name);
	join(to, sizeof to, p->path, name);
	if (access(to, F_OK) == 0) {
		message(L("Es gibt schon ein Objekt mit diesem Namen."), NULL);
		return;
	}
	if (rename(from, to) < 0) {
		message(L("Umbenennen ging nicht:"), strerror(errno));
		return;
	}
	reload_all();
	load_pane(p, p->path, name);
}

/* move one entry of p into the trash; 0 on success */
static int
trash_one(Pane *p, Ent *e)
{
	char from[PATH_MAX], to[PATH_MAX];
	char *argv[5];

	join(from, sizeof from, p->path, e->name);
	mkdir(trashdir, 0700);
	join(to, sizeof to, trashdir, e->name);
	if (access(to, F_OK) == 0) {	/* name taken in the trash: add a number */
		int k;
		for (k = 2; k < 1000; k++) {
			char nm[NAME_MAX + 16];
			snprintf(nm, sizeof nm, "%s %d", e->name, k);
			join(to, sizeof to, trashdir, nm);
			if (access(to, F_OK) < 0)
				break;
		}
	}
	if (rename(from, to) == 0)
		return 0;
	if (errno != EXDEV) {
		message(L("Konnte nicht in den Papierkorb legen:"), strerror(errno));
		return -1;
	}
	argv[0] = "/bin/mv";
	argv[1] = from;
	argv[2] = to;
	argv[3] = NULL;
	if (run_wait(argv) != 0) {
		message(L("Konnte nicht in den Papierkorb legen."), NULL);
		return -1;
	}
	return 0;
}

static void
do_trash(Pane *p)
{
	int i, n = nsel(p);
	char *argv[5];

	if (n == 0)
		return;
	if (!strncmp(p->path, trashdir, strlen(trashdir))) {
		const char *lines[] = { NULL, NULL, NULL };
		char l2[300], *d = NULL;
		lines[0] = L("Endgültig löschen?");
		if (n == 1) {
			d = latin1(p->e[first_sel(p)].name);
			lines[1] = d;
		} else {
			snprintf(l2, sizeof l2, "%d Objekte", n);
			lines[1] = l2;
		}
		if (dialog(lines, NULL, 0, "Abbrechen", L("Löschen")) == 1)
			for (i = 0; i < p->n; i++)
				if (is_sel(p, i)) {
					char from[PATH_MAX];
					join(from, sizeof from, p->path, p->e[i].name);
					argv[0] = "/bin/rm";
					argv[1] = "-rf";
					argv[2] = from;
					argv[3] = NULL;
					run_wait(argv);
				}
		free(d);
		reload_all();
		return;
	}
	for (i = 0; i < p->n; i++)
		if (is_sel(p, i) && trash_one(p, &p->e[i]) < 0)
			break;
	reload_all();
}

/*
 * Copy or move the selected entries of p into the folder dest.
 * mode 0 copy, 1 move, 2 like the Finder: move on the same disk, copy to
 * another one. Returns the number of entries transferred.
 */
static int
transfer(Pane *p, const char *dest, int mode)
{
	struct stat sd, sf;
	int i, done = 0, all = 0;
	char *argv[6];

	if (!strcmp(p->path, dest) || stat(dest, &sd) < 0 || !S_ISDIR(sd.st_mode))
		return 0;
	XDefineCursor(dpy, win, cur_watch);
	XFlush(dpy);
	for (i = 0; i < p->n; i++) {
		char from[PATH_MAX], to[PATH_MAX];
		Ent *e = &p->e[i];
		int move;
		if (!is_sel(p, i))
			continue;
		join(from, sizeof from, p->path, e->name);
		join(to, sizeof to, dest, e->name);
		/* a folder cannot go into itself */
		if (!strncmp(dest, from, strlen(from)) && (dest[strlen(from)] == '/' || !dest[strlen(from)])) {
			message(L("Ein Ordner kann nicht in sich selbst gelegt werden."), NULL);
			continue;
		}
		move = mode == 1 || (mode == 2 && lstat(from, &sf) == 0 && sf.st_dev == sd.st_dev);
		if (access(to, F_OK) == 0 && !all) {
			char l1[PATH_MAX + 64];
			char *dn = latin1(e->name);
			const char *q[] = { l1, L("Ersetzen?"), NULL };
			int r;
			snprintf(l1, sizeof l1, L("Am Ziel gibt es schon \"%s\"."), dn);
			free(dn);
			r = dialog(q, NULL, 0, "Abbrechen", "Ersetzen");
			if (r != 1)
				break;
		}
		if (access(to, F_OK) == 0) {
			argv[0] = "/bin/rm";
			argv[1] = "-rf";
			argv[2] = to;
			argv[3] = NULL;
			run_wait(argv);
		}
		if (move && rename(from, to) == 0) {
			done++;
			continue;
		}
		if (move) {
			argv[0] = "/bin/mv";
			argv[1] = from;
			argv[2] = to;
			argv[3] = NULL;
		} else {
			argv[0] = "/bin/cp";
			argv[1] = "-Rp";
			argv[2] = from;
			argv[3] = to;
			argv[4] = NULL;
		}
		if (run_wait(argv) != 0) {
			message(move ? L("Bewegen ist fehlgeschlagen.") : L("Kopieren ist fehlgeschlagen."), NULL);
			break;
		}
		done++;
	}
	XDefineCursor(dpy, win, cur_arrow);
	reload_all();
	return done;
}

static void
do_copymove(Pane *p, int move)
{
	Pane *o = &pane[1 - (p - pane)];
	char l1[PATH_MAX + 64], l2[PATH_MAX + 16];
	const char *lines[3];
	char *dd;
	int n = nsel(p);

	if (!dual || n == 0)
		return;
	if (!strcmp(p->path, o->path)) {
		message(L("Beide Bereiche zeigen denselben Ordner."), NULL);
		return;
	}
	if (n == 1) {
		char *dn = latin1(p->e[first_sel(p)].name);
		snprintf(l1, sizeof l1, "%s \"%s\"", move ? L("Bewegen:") : L("Kopieren:"), dn);
		free(dn);
	} else
		snprintf(l1, sizeof l1, "%s %d Objekte", move ? L("Bewegen:") : L("Kopieren:"), n);
	dd = latin1(o->path);
	snprintf(l2, sizeof l2, "nach %s", dd);
	free(dd);
	lines[0] = l1;
	lines[1] = l2;
	lines[2] = NULL;
	if (dialog(lines, NULL, 0, "Abbrechen", move ? "Bewegen" : "Kopieren") != 1)
		return;
	transfer(p, o->path, move);
}

static void
do_info(Pane *p)
{
	Ent *e;
	char l[5][300], full[PATH_MAX], tb[64];
	const char *lines[6];
	struct passwd *pw;
	struct group *gr;
	char *d;

	if (first_sel(p) < 0)
		return;
	e = &p->e[first_sel(p)];
	join(full, sizeof full, p->path, e->name);
	d = latin1(e->name);
	snprintf(l[0], sizeof l[0], "%.120s  (%s)", d, kind(e));
	free(d);
	if (e->isdir)
		snprintf(l[1], sizeof l[1], "%s", L("Größe: --"));
	else
		snprintf(l[1], sizeof l[1], L("Größe: %s (%lld Bytes)"), human(e->size), (long long)e->size);
	strftime(tb, sizeof tb, "%d.%m.%Y %H:%M:%S", localtime(&e->mtime));
	snprintf(l[2], sizeof l[2], L("Geändert: %s"), tb);
	pw = getpwuid(e->uid);
	gr = getgrgid(e->gid);
	snprintf(l[3], sizeof l[3], "Besitzer: %s / %s, Rechte %04o", pw ? pw->pw_name : "?",
	    gr ? gr->gr_name : "?", (unsigned)(e->mode & 07777));
	if (e->islink) {
		char t[PATH_MAX];
		ssize_t n = readlink(full, t, sizeof t - 1);
		t[n > 0 ? n : 0] = 0;
		d = latin1(t);
		snprintf(l[4], sizeof l[4], "Verweis auf: %.200s", d);
		free(d);
	} else {
		d = latin1(p->path);
		snprintf(l[4], sizeof l[4], "Ort: %.200s", d);
		free(d);
	}
	for (int k = 0; k < 5; k++)
		lines[k] = l[k];
	lines[5] = NULL;
	dialog(lines, NULL, 0, NULL, "OK");
}

/* ---------- input ---------- */

static int
item_at(Pane *p, int x, int y)
{
	int i;

	if (x < p->lx || x >= p->lx + p->lw || y < p->ly || y >= p->ly + p->lh)
		return -2;	/* outside */
	if (p->view == V_ICONS) {
		int cols = icon_cols(p), c = (x - p->lx - 2) / ICON_CW, r = (y - p->ly - 4 + p->scroll) / ICON_CH;
		if (c >= cols || y - p->ly - 4 + p->scroll < 0)
			return -1;
		i = r * cols + c;
	} else {
		if (y - p->ly - 2 + p->scroll < 0)
			return -1;
		i = (y - p->ly - 2 + p->scroll) / ROW_H;
	}
	return i < p->n ? i : -1;
}

static int
pane_at(int x, int y)
{
	int i;

	for (i = 0; i < (dual ? 2 : 1); i++)
		if (x >= pane[i].x && x < pane[i].x + pane[i].w && y >= pane[i].y && y < pane[i].y + pane[i].h)
			return i;
	return -1;
}

static void
addr_start(void)
{
	addr_focus = 1;
	snprintf(addr, sizeof addr, "%s", pane[act].path);
	addr_len = strlen(addr);
	addr_cur = addr_len;
	addr_all = 1;
}

static void
addr_commit(void)
{
	char path[PATH_MAX];
	struct stat st;

	addr_focus = 0;
	if (addr[0] == '~') {
		const char *h = getenv("HOME");
		snprintf(path, sizeof path, "%s%s", h ? h : "/", addr + 1);
	} else if (addr[0] != '/')
		join(path, sizeof path, pane[act].path, addr);
	else
		snprintf(path, sizeof path, "%s", addr);
	if (stat(path, &st) < 0) {
		message(L("Dieser Pfad existiert nicht:"), addr);
		return;
	}
	if (S_ISDIR(st.st_mode))
		navigate(act, path, NULL);
	else {
		/* a file: show its folder with the file selected, then open it */
		char dir[PATH_MAX], *s;
		snprintf(dir, sizeof dir, "%s", path);
		s = strrchr(dir, '/');
		if (s) {
			const char *name = s + 1;
			char nm[NAME_MAX + 1];
			snprintf(nm, sizeof nm, "%s", name);
			if (s == dir)
				s[1] = 0;
			else
				*s = 0;
			navigate(act, dir, nm);
			open_entry(&pane[act], pane[act].sel);
		}
	}
}

static void
go_up(int i)
{
	char up[PATH_MAX], *s, name[NAME_MAX + 1] = "";

	snprintf(up, sizeof up, "%s", pane[i].path);
	if (!strcmp(up, "/"))
		return;
	s = strrchr(up, '/');
	snprintf(name, sizeof name, "%s", s + 1);
	if (s == up)
		s[1] = 0;
	else
		*s = 0;
	navigate(i, up, name);
	show_sel(&pane[i]);
}

static void
set_view(int v)
{
	pane[act].view = v;
	layout();
	show_sel(&pane[act]);
}

static void
context_menu(int i, int idx, int rx, int ry)
{
	int items[16], n = 0, r;
	Pane *p = &pane[i];

	if (idx >= 0) {
		if (!is_sel(p, idx))
			select_only(p, idx);
		redraw();
		items[n++] = M_OPEN;
		items[n++] = M_INFO;
		items[n++] = M_SEP;
		items[n++] = M_RENAME;
		if (dual) {
			items[n++] = M_COPY;
			items[n++] = M_MOVE;
		}
		items[n++] = M_SEP;
		items[n++] = M_TRASH;
	} else {
		select_only(p, -1);
		redraw();
		items[n++] = M_NEWDIR;
		items[n++] = M_TERM;
		items[n++] = M_SEP;
		items[n++] = M_HIDDEN;
		items[n++] = M_RELOAD;
	}
	r = popup(rx, ry, items, n);
	switch (r) {
	case M_OPEN: open_entry(p, p->sel); break;
	case M_INFO: do_info(p); break;
	case M_RENAME: do_rename(p); break;
	case M_COPY: do_copymove(p, 0); break;
	case M_MOVE: do_copymove(p, 1); break;
	case M_TRASH: do_trash(p); break;
	case M_NEWDIR: do_newdir(p); break;
	case M_HIDDEN: show_hidden = !show_hidden; reload_all(); break;
	case M_RELOAD: reload_all(); break;
	case M_TERM: do_terminal(p); break;
	}
}

static void
scroll_by(int which, int dy)	/* which: 0/1 pane, 2 tree */
{
	if (which == 2) {
		tree_scroll += dy;
		clamp_tree();
	} else {
		pane[which].scroll += dy;
		clamp_scroll(&pane[which]);
	}
}

static void
button_press(XButtonEvent *e)
{
	int x = e->x, y = e->y, i, idx, part, tt = 0;
	int y0 = TOOL_H + ADDR_H;

	if (addr_focus && !(y >= TOOL_H && y < TOOL_H + ADDR_H))
		addr_focus = 0;
	/* mouse wheel */
	if (e->button == Button4 || e->button == Button5) {
		int d = e->button == Button4 ? -3 * ROW_H : 3 * ROW_H;
		if (x < tree_w)
			scroll_by(2, d);
		else if ((i = pane_at(x, y)) >= 0)
			scroll_by(i, d);
		return;
	}
	/* toolbar */
	if (y < TOOL_H) {
		for (i = 0; i < B_N; i++)
			if (x >= btn[i].x && x < btn[i].x + btn[i].w && e->button == Button1) {
				do_action(btn_action[i]);
			}
		return;
	}
	/* path bar */
	if (y < y0) {
		if (!addr_focus)
			addr_start();
		else {	/* place the cursor */
			int fx = 54, k;
			addr_all = 0;
			char tmp[PATH_MAX];
			for (k = 0; k <= addr_len; k++) {
				snprintf(tmp, sizeof tmp, "%.*s", k, addr);
				if (fx + tw(nfont, tmp) > x)
					break;
			}
			addr_cur = k > 0 ? k - 1 : 0;
			if (k > addr_len)
				addr_cur = addr_len;
		}
		return;
	}
	if (y >= H - STAT_H)
		return;
	/* splitters */
	if (x >= tree_w && x < tree_w + SPLIT) {
		drag_kind = 3;
		return;
	}
	/* tree */
	if (x < tree_w) {
		int top = y0 + HDR_H, vis = H - STAT_H - top;
		if (y < top)
			return;
		if (x >= tree_w - SB) {
			part = sb_hit(top - 1, vis + 1, nrows * ROW_H + 4, vis, tree_scroll, y, &tt);
			if (part == 1) scroll_by(2, -ROW_H);
			else if (part == 2) scroll_by(2, ROW_H);
			else if (part == 3) scroll_by(2, -vis);
			else if (part == 4) scroll_by(2, vis);
			else if (part == 5) { drag_kind = 2; drag_off = y - tt; }
			return;
		}
		i = (y - top - 2 + tree_scroll) / ROW_H;
		if (i >= 0 && i < nrows) {
			Node *n = rows[i].n;
			int tx = 4 + rows[i].depth * 12;
			if (x >= tx - 2 && x < tx + 10) {
				n->open = !n->open;
				if (!n->open)
					unload_node(n);
				rebuild_rows();
			} else {
				navigate(act, n->path, NULL);
				if ((e->button == Button3 || (e->state & ControlMask)) && dual)	/* right or Ctrl+click: other pane */
					navigate(1 - act, n->path, NULL);
			}
		}
		return;
	}
	/* panes */
	if ((i = pane_at(x, y)) < 0)
		return;
	if (i != act)
		set_active(i);
	{
		Pane *p = &pane[i];
		if (p->view == V_DETAILS && y >= p->y + HDR_H && y < p->ly) {
			/* column header: sort */
			int xn, xs, xd, xk, wn, c = 0;
			det_cols(p, &xn, &xs, &xd, &xk, &wn);
			if (x >= xs) c = 1;
			if (xd >= 0 && x >= xd) c = 2;
			if (xk >= 0 && x >= xk) c = 3;
			if (p->sortcol == c)
				p->sortrev = !p->sortrev;
			else {
				p->sortcol = c;
				p->sortrev = (c == 1 || c == 2);	/* biggest / newest first */
			}
			sort_pane(p);
			return;
		}
		if (y < p->ly)
			return;
		if (x >= p->x + p->w - SB) {
			part = sb_hit(p->ly - 1, p->lh + 1, content_h(p), p->lh, p->scroll, y, &tt);
			if (part == 1) scroll_by(i, -ROW_H);
			else if (part == 2) scroll_by(i, ROW_H);
			else if (part == 3) scroll_by(i, -p->lh + ROW_H);
			else if (part == 4) scroll_by(i, p->lh - ROW_H);
			else if (part == 5) { drag_kind = 1; drag_pane = i; drag_off = y - tt; }
			return;
		}
		idx = item_at(p, x, y);
		if (e->button == Button3 || (e->button == Button1 && (e->state & ControlMask))) {
			context_menu(i, idx, e->x_root, e->y_root);
			return;
		}
		if (e->button != Button1)
			return;
		if (idx >= 0 && idx == p->lastidx && e->time - p->lastclick < DBL_MS) {
			p->lastclick = 0;
			open_entry(p, idx);
			return;
		}
		p->lastidx = idx;
		p->lastclick = e->time;
		drag_pane = i;
		drag_x0 = drag_cx = x;
		drag_y0 = drag_cy = y;
		drag_idx = idx;
		drag_add = (e->state & (ShiftMask | Mod4Mask)) != 0;
		if (idx < 0) {			/* empty area: selection rectangle */
			if (!drag_add)
				select_only(p, -1);
			else if (p->sel >= 0) {	/* keep the focus item as a mark */
				p->e[p->sel].mark = 1;
				p->sel = -1;
			}
			for (int k = 0; k < p->n; k++)	/* remember the marks before */
				p->e[k].mark = p->e[k].mark ? 2 : 0;
			drag_kind = 6;
			return;
		}
		if (drag_add) {			/* Shift/Command: toggle this item */
			if (is_sel(p, idx)) {
				if (idx == p->sel)
					p->sel = -1;
				p->e[idx].mark = 0;
				return;
			}
			p->e[idx].mark = 1;
		} else if (!is_sel(p, idx))
			select_only(p, idx);
		drag_kind = 4;
	}
}

/* outline of item i in the window, 0 if it is not drawn */
static int
item_rect(Pane *p, int i, int *x, int *y, int *w, int *h)
{
	if (p->view == V_ICONS) {
		int cols = icon_cols(p);
		*x = p->lx + 2 + (i % cols) * ICON_CW + 4;
		*y = p->ly + 4 + (i / cols) * ICON_CH - p->scroll;
		*w = ICON_CW - 8;
		*h = ICON_CH - 6;
	} else {
		*x = p->lx + 2;
		*y = p->ly + 2 + i * ROW_H - p->scroll;
		*w = p->view == V_DETAILS ? p->lw - 4 : 24 + tw(nfont, fit(nfont, p->e[i].disp, p->lw - 30)) + 6;
		*h = ROW_H;
	}
	return *y + *h > p->ly && *y < p->ly + p->lh;
}

/* folder under the pointer while dragging items into drop_dest */
static void
find_drop(int x, int y)
{
	Pane *src = &pane[drag_pane];
	int i, idx;

	drop_dest[0] = 0;
	if (x < tree_w) {
		int top = TOOL_H + ADDR_H + HDR_H;
		i = (y - top - 2 + tree_scroll) / ROW_H;
		if (y >= top && i >= 0 && i < nrows) {
			snprintf(drop_dest, sizeof drop_dest, "%s", rows[i].n->path);
			drop_x = 2;
			drop_y = top + 2 + i * ROW_H - tree_scroll;
			drop_w = tree_w - SB - 4;
			drop_h = ROW_H;
		}
	} else if ((i = pane_at(x, y)) >= 0) {
		Pane *p = &pane[i];
		idx = item_at(p, x, y);
		if (idx >= 0 && p->e[idx].isdir && !(p == src && is_sel(p, idx))) {
			join(drop_dest, sizeof drop_dest, p->path, p->e[idx].name);
			item_rect(p, idx, &drop_x, &drop_y, &drop_w, &drop_h);
		} else if (idx != -2 && p != src) {
			snprintf(drop_dest, sizeof drop_dest, "%s", p->path);
			drop_x = p->lx;
			drop_y = p->ly;
			drop_w = p->lw;
			drop_h = p->lh;
		}
	}
	if (drop_dest[0] && !strcmp(drop_dest, src->path))
		drop_dest[0] = 0;
}

static void
dashed_rect(int x, int y, int w, int h)
{
	XSetForeground(dpy, gc, c_black);
	XSetLineAttributes(dpy, gc, 1, LineOnOffDash, CapButt, JoinMiter);
	XDrawRectangle(dpy, bb, gc, x, y, w - 1, h - 1);
	XSetLineAttributes(dpy, gc, 0, LineSolid, CapButt, JoinMiter);
}

/* rectangle, item outlines and drop target, drawn over the window */
static void
draw_drag(void)
{
	Pane *p = &pane[drag_pane];
	int i, x, y, w, h;

	if (drag_kind == 6)
		dashed_rect(drag_x0 < drag_cx ? drag_x0 : drag_cx, drag_y0 < drag_cy ? drag_y0 : drag_cy,
		    abs(drag_cx - drag_x0) + 1, abs(drag_cy - drag_y0) + 1);
	if (drag_kind != 5)
		return;
	XSetClipRectangles(dpy, gc, 0, 0, &(XRectangle){ 0, TOOL_H + ADDR_H, W, H - STAT_H - TOOL_H - ADDR_H }, 1, Unsorted);
	for (i = 0; i < p->n; i++)
		if (is_sel(p, i) && item_rect(p, i, &x, &y, &w, &h))
			dashed_rect(x + drag_cx - drag_x0, y + drag_cy - drag_y0, w, h);
	if (drop_dest[0]) {
		XSetForeground(dpy, gc, c_black);
		XSetLineAttributes(dpy, gc, 2, LineSolid, CapButt, JoinMiter);
		XDrawRectangle(dpy, bb, gc, drop_x + 1, drop_y + 1, drop_w - 2, drop_h - 2);
		XSetLineAttributes(dpy, gc, 0, LineSolid, CapButt, JoinMiter);
	}
	XSetClipMask(dpy, gc, None);
}

static void
button_release(XButtonEvent *e)
{
	Pane *p = &pane[drag_pane];
	int k = drag_kind;

	drag_kind = 0;
	if (k == 4 && !drag_add && drag_idx >= 0 && nsel(p) > 1)
		select_only(p, drag_idx);	/* plain click inside a selection */
	else if (k == 6)
		for (int i = 0; i < p->n; i++)
			p->e[i].mark = p->e[i].mark != 0;
	else if (k == 5) {
		find_drop(e->x, e->y);
		if (drop_dest[0]) {
			char dest[PATH_MAX];
			snprintf(dest, sizeof dest, "%s", drop_dest);
			drop_dest[0] = 0;
			/* Option (Alt) or Ctrl held at release copies, otherwise like the
			   Finder: move on the same disk (Alt+press is the window manager move) */
			transfer(p, dest, (e->state & (Mod1Mask | ControlMask)) ? 0 : 2);
		}
	}
	drop_dest[0] = 0;
}

static void
motion(XMotionEvent *e)
{
	if (drag_kind == 1) {
		Pane *p = &pane[drag_pane];
		int track = p->lh + 1 - 2 * SB - 16, tot = content_h(p) - p->lh;
		if (track > 0 && tot > 0) {
			p->scroll = (int)((double)(e->y - drag_off - (p->ly - 1) - SB) / track * tot);
			clamp_scroll(p);
		}
	} else if (drag_kind == 2) {
		int top = TOOL_H + ADDR_H + HDR_H, vis = H - STAT_H - top;
		int track = vis + 1 - 2 * SB - 16, tot = nrows * ROW_H + 4 - vis;
		if (track > 0 && tot > 0) {
			tree_scroll = (int)((double)(e->y - drag_off - (top - 1) - SB) / track * tot);
			clamp_tree();
		}
	} else if (drag_kind == 3) {
		tree_w = e->x;
		layout();
	} else if (drag_kind == 4 || drag_kind == 5) {
		drag_cx = e->x;
		drag_cy = e->y;
		if (drag_kind == 4 && abs(drag_cx - drag_x0) + abs(drag_cy - drag_y0) > 4)
			drag_kind = 5;
		if (drag_kind == 5)
			find_drop(e->x, e->y);
	} else if (drag_kind == 6) {
		Pane *p = &pane[drag_pane];
		int i, x, y, w, h, x0, y0, x1, y1;
		drag_cx = e->x;
		drag_cy = e->y;
		x0 = drag_x0 < drag_cx ? drag_x0 : drag_cx;
		x1 = drag_x0 < drag_cx ? drag_cx : drag_x0;
		y0 = drag_y0 < drag_cy ? drag_y0 : drag_cy;
		y1 = drag_y0 < drag_cy ? drag_cy : drag_y0;
		for (i = 0; i < p->n; i++) {
			int in;
			item_rect(p, i, &x, &y, &w, &h);
			in = x < x1 && x + w > x0 && y < y1 && y + h > y0;
			if (p->e[i].mark != 2)	/* 2: marked before (Shift adds) */
				p->e[i].mark = in;
		}
	}
}

static void
move_sel(int d)
{
	Pane *p = &pane[act];
	int s = p->sel < 0 ? 0 : p->sel + d;

	if (p->n == 0)
		return;
	if (s < 0) s = 0;
	if (s >= p->n) s = p->n - 1;
	select_only(p, s);
	show_sel(p);
}

static void
do_action(int a)
{
	Pane *p = &pane[act];

	switch (a) {
	case A_PFAD: addr_start(); break;
	case A_SYMBOLE: set_view(V_ICONS); break;
	case A_LISTE: set_view(V_LIST); break;
	case A_DETAILS: set_view(V_DETAILS); break;
	case A_UNSICHTBARE: show_hidden = !show_hidden; reload_all(); break;
	case A_AKTUALISIEREN: reload_all(); break;
	case A_SCHLIESSEN: running = 0; break;
	case A_OEFFNEN: open_entry(p, p->sel); break;
	case A_HOCH: go_up(act); break;
	case A_ANDERER: if (dual) set_active(1 - act); break;
	case A_ZWEI:
		dual = !dual;
		if (dual && !pane[1].e)
			load_pane(&pane[1], pane[0].path, NULL);
		if (!dual)
			set_active(0);
		break;
	case A_UMBENENNEN: do_rename(p); break;
	case A_KOPIEREN: do_copymove(p, 0); break;
	case A_BEWEGEN: do_copymove(p, 1); break;
	case A_NEUER_ORDNER: do_newdir(p); break;
	case A_TERMINAL: do_terminal(p); break;
	case A_PAPIERKORB: do_trash(p); break;
	case A_INFO: do_info(p); break;
	case A_ALLE:
		for (int k = 0; k < p->n; k++)
			p->e[k].mark = 1;
		break;
	}
}

static void
key_press(XKeyEvent *e)
{
	char kb[16];
	KeySym ks;
	int n = XLookupString(e, kb, sizeof kb, &ks, NULL);
	Pane *p = &pane[act];
	int ctrl = e->state & ControlMask, k;

	if (addr_focus) {
		if (addr_all) {
			addr_all = 0;
			if ((n == 1 && (unsigned char)kb[0] >= 32 && kb[0] != 127) || ks == XK_BackSpace || ks == XK_Delete) {
				addr[0] = 0;
				addr_len = addr_cur = 0;
				if (ks == XK_BackSpace || ks == XK_Delete)
					return;
			} else if (ks == XK_Left || ks == XK_Home)
				addr_cur = ks == XK_Home ? 0 : addr_cur;
			if (ctrl && ks == XK_a) {
				addr_all = 1;
				return;
			}
		}
		if (ctrl && ks == XK_a) {
			addr_all = 1;
			return;
		}
		if (ks == XK_Return || ks == XK_KP_Enter)
			addr_commit();
		else if (ks == XK_Escape)
			addr_focus = 0;
		else if (ks == XK_BackSpace && addr_cur > 0) {
			memmove(addr + addr_cur - 1, addr + addr_cur, addr_len - addr_cur + 1);
			addr_cur--;
			addr_len--;
		} else if (ks == XK_Delete && addr_cur < addr_len) {
			memmove(addr + addr_cur, addr + addr_cur + 1, addr_len - addr_cur);
			addr_len--;
		} else if (ks == XK_Left && addr_cur > 0)
			addr_cur--;
		else if (ks == XK_Right && addr_cur < addr_len)
			addr_cur++;
		else if (ks == XK_Home)
			addr_cur = 0;
		else if (ks == XK_End || (ctrl && ks == XK_e))
			addr_cur = addr_len;
		else if (ks == XK_Tab) {
			/* simple completion of the last path component */
			char dir[PATH_MAX], *s, pre[NAME_MAX + 1], hit[NAME_MAX + 1] = "";
			DIR *d;
			struct dirent *de;
			int cnt = 0;
			snprintf(dir, sizeof dir, "%.*s", addr_cur, addr);
			s = strrchr(dir, '/');
			if (!s)
				return;
			snprintf(pre, sizeof pre, "%s", s + 1);
			if (s == dir) s[1] = 0; else *s = 0;
			if ((d = opendir(dir)) != NULL) {
				while ((de = readdir(d)) != NULL)
					if (!strncmp(de->d_name, pre, strlen(pre)) && strcmp(de->d_name, ".") &&
					    strcmp(de->d_name, "..") && (pre[0] == '.' || de->d_name[0] != '.')) {
						if (!cnt++)
							snprintf(hit, sizeof hit, "%s", de->d_name);
						else {	/* common prefix */
							int k = 0;
							while (hit[k] && hit[k] == de->d_name[k])
								k++;
							hit[k] = 0;
						}
					}
				closedir(d);
			}
			if (cnt && strlen(hit) > strlen(pre)) {
				char rest[PATH_MAX];
				const char *add = hit + strlen(pre);
				snprintf(rest, sizeof rest, "%s", addr + addr_cur);
				if ((size_t)addr_len + strlen(add) + 2 < sizeof addr) {
					snprintf(addr + addr_cur, sizeof addr - addr_cur, "%s%s", add, rest);
					addr_cur += strlen(add);
					addr_len = strlen(addr);
				}
			}
			if (cnt == 1) {	/* unique folder: add the slash */
				char full[PATH_MAX];
				struct stat st;
				snprintf(full, sizeof full, "%.*s", addr_cur, addr);
				if (stat(full, &st) == 0 && S_ISDIR(st.st_mode) && addr[addr_cur] != '/' &&
				    (size_t)addr_len + 2 < sizeof addr) {
					memmove(addr + addr_cur + 1, addr + addr_cur, addr_len - addr_cur + 1);
					addr[addr_cur++] = '/';
					addr_len++;
				}
			}
		} else if (n == 1 && (unsigned char)kb[0] >= 32 && kb[0] != 127 && addr_len + 1 < (int)sizeof addr - 1) {
			memmove(addr + addr_cur + 1, addr + addr_cur, addr_len - addr_cur + 1);
			addr[addr_cur++] = kb[0];
			addr_len++;
		}
		return;
	}
	if ((k = tasten_finden(keys, nkeys, e)) >= 0) {
		do_action(keys[k].action);
		return;
	}
	if (ctrl)
		return;
	switch (ks) {
	case XK_Up:
		move_sel(p->view == V_ICONS ? -icon_cols(p) : -1);
		break;
	case XK_Down:
		move_sel(p->view == V_ICONS ? icon_cols(p) : 1);
		break;
	case XK_Left:
		if (p->view == V_ICONS)
			move_sel(-1);
		else
			go_up(act);
		break;
	case XK_Right:
		if (p->view == V_ICONS)
			move_sel(1);
		else if (p->sel >= 0 && p->e[p->sel].isdir)
			open_entry(p, p->sel);
		break;
	case XK_Home: select_only(p, 0); show_sel(p); break;
	case XK_End: select_only(p, p->n - 1); show_sel(p); break;
	case XK_Prior: move_sel(-(p->lh / ROW_H)); break;
	case XK_Next: move_sel(p->lh / ROW_H); break;
	default:
		/* type-to-select: first item starting with the letter */
		if (n == 1 && kb[0] > 32) {
			int k, s = p->sel;
			for (k = 1; k <= p->n; k++) {
				int j = (s + k + p->n) % p->n;
				if (tolower((unsigned char)p->e[j].name[0]) == tolower((unsigned char)kb[0])) {
					p->sel = j;
					show_sel(p);
					break;
				}
			}
		}
	}
}

/* ---------- config ---------- */

static void
readconfig(void)
{
	char path[PATH_MAX], line_[1024];
	const char *home = getenv("HOME");
	FILE *f;

	snprintf(trashdir, sizeof trashdir, "%s/.Papierkorb", home ? home : "/tmp");
	snprintf(path, sizeof path, "%s/.pbfinderrc", home ? home : "/");
	if (!(f = fopen(path, "r")))
		return;
	while (fgets(line_, sizeof line_, f)) {
		char *l = trim(line_), *eq, *k, *v;
		if (!*l || *l == '#')
			continue;
		if (!strncmp(l, "taste", 5) && (l[5] == ' ' || l[5] == '\t')) {
			if (tasten_zeile(keys, &nkeys, aktionen, l + 6) < 0)
				fprintf(stderr, "pbfinder: unverständliche Zeile: taste %s\n", l + 6);
			continue;
		}
		if (!(eq = strchr(l, '=')))
			continue;
		*eq = 0;
		k = trim(l);
		v = strdup(trim(eq + 1));
		if (!strncmp(k, "oeffne", 6) && cfg_nopen < 64) {
			cfg_open[cfg_nopen].ext = strdup(trim(k + 6));
			cfg_open[cfg_nopen++].cmd = v;
		} else if (!strcmp(k, "standard"))
			cfg_default = v;
		else if (!strcmp(k, "text"))
			cfg_text = v;
		else if (!strcmp(k, "terminal"))
			cfg_term = v;
		else if (!strcmp(k, "programm"))
			cfg_prog = v;
		else if (!strcmp(k, "plattenname"))
			cfg_rootname = v;
		else if (!strcmp(k, "unsichtbare"))
			show_hidden = !strcmp(v, "ja");
		else if (!strcmp(k, "ansicht"))
			pane[0].view = pane[1].view = !strcmp(v, "liste") ? V_LIST :
			    !strcmp(v, "details") ? V_DETAILS : V_ICONS;
		else if (!strcmp(k, "zwei"))
			dual = !strcmp(v, "ja");
	}
	fclose(f);
}

/* ---------- main ---------- */

static XFontStruct *
loadfont(const char **names)
{
	XFontStruct *f;

	for (; *names; names++)
		if ((f = XLoadQueryFont(dpy, *names)) != NULL)
			return f;
	return XLoadQueryFont(dpy, "fixed");
}

static unsigned long
color(const char *name, unsigned long fb)
{
	XColor c, e;

	if (DefaultDepth(dpy, scr) > 1 && XAllocNamedColor(dpy, DefaultColormap(dpy, scr), name, &c, &e))
		return c.pixel;
	return fb;
}

int
main(int argc, char **argv)
{
	static const char *bold[] = { "-*-helvetica-bold-r-normal--12-*-*-*-*-*-*-*",
		"-misc-fixed-bold-r-normal--13-*-*-*-*-*-*-*", NULL };
	static const char *norm[] = { "-*-helvetica-medium-r-normal--12-*-*-*-*-*-*-*",
		"-misc-fixed-medium-r-normal--13-*-*-*-*-*-*-*", NULL };
	static const char *small[] = { "-*-helvetica-medium-r-normal--10-*-*-*-*-*-*-*",
		"-misc-fixed-medium-r-normal--10-*-*-*-*-*-*-*", NULL };
	static const char gray_bits[] = { 0x55, 0xaa, 0x55, 0xaa, 0x55, 0xaa, 0x55, 0xaa };
	XSetWindowAttributes sa;
	XSizeHints sh;
	XClassHint ch = { "pbfinder", "Finder" };
	XEvent ev;
	const char *start = argc > 1 ? argv[1] : (getenv("HOME") ? getenv("HOME") : "/");
	time_t last_check = 0;
	struct sigaction sact;

	if (!(dpy = XOpenDisplay(NULL))) {
		fprintf(stderr, "pbfinder: kein X-Server erreichbar. Zuerst die Oberfläche starten: pbwm-start\n");
		return 1;
	}
	memset(&sact, 0, sizeof sact);
	sact.sa_handler = SIG_DFL;
	sigaction(SIGCHLD, &sact, NULL);
	scr = DefaultScreen(dpy);
	root = RootWindow(dpy, scr);
	c_black = BlackPixel(dpy, scr);
	c_white = WhitePixel(dpy, scr);
	c_gray = color("#808080", c_black);
	c_light = color("#dddddd", c_white);
	c_dark = color("#555555", c_black);
	font = loadfont(bold);
	nfont = loadfont(norm);
	sfont = loadfont(small);
	cur_arrow = XCreateFontCursor(dpy, XC_left_ptr);
	cur_watch = XCreateFontCursor(dpy, XC_watch);
	cur_text = XCreateFontCursor(dpy, XC_xterm);
	graypat = XCreateBitmapFromData(dpy, root, gray_bits, 8, 8);
	a_protocols = XInternAtom(dpy, "WM_PROTOCOLS", False);
	a_delete = XInternAtom(dpy, "WM_DELETE_WINDOW", False);

	default_keys();
	readconfig();
	{
		int sw = DisplayWidth(dpy, scr), shh = DisplayHeight(dpy, scr);
		if (W > sw - 100) W = sw - 100;
		if (H > shh - 80) H = shh - 80;
	}

	sa.background_pixel = c_white;
	sa.event_mask = ExposureMask | ButtonPressMask | ButtonReleaseMask | PointerMotionMask | LeaveWindowMask |
	    KeyPressMask | StructureNotifyMask;
	sa.cursor = cur_arrow;
	win = XCreateWindow(dpy, root, 30, 50, W, H, 0, CopyFromParent, InputOutput, CopyFromParent,
	    CWBackPixel | CWEventMask | CWCursor, &sa);
	gc = XCreateGC(dpy, win, 0, NULL);
	XSetGraphicsExposures(dpy, gc, False);
	sh.flags = PMinSize;
	sh.min_width = 380;
	sh.min_height = 220;
	XSetWMNormalHints(dpy, win, &sh);
	XSetClassHint(dpy, win, &ch);
	XSetWMProtocols(dpy, win, &a_delete, 1);

	mkpic(&p_folder, pic_folder, 32, 32);
	mkpic(&p_doc, pic_doc, 32, 32);
	mkpic(&p_app, pic_app, 32, 32);
	mkpic(&p_folder16, pic_folder16, 16, 14);
	mkpic(&p_doc16, pic_doc16, 16, 14);
	mkpic(&p_app16, pic_app16, 16, 14);
	mkpic(&p_link, pic_link, 7, 7);
	make_toolbar_pics();

	troot = new_node("/", "/");
	if (load_pane(&pane[0], start, NULL) < 0 && load_pane(&pane[0], "/", NULL) < 0) {
		fprintf(stderr, "pbfinder: %s: %s\n", start, strerror(errno));
		return 1;
	}
	if (argc > 2) {
		dual = 1;
		if (load_pane(&pane[1], argv[2], NULL) < 0)
			load_pane(&pane[1], pane[0].path, NULL);
	} else
		load_pane(&pane[1], pane[0].path, NULL);
	expand_to(pane[0].path);
	set_title();
	XMapWindow(dpy, win);

	while (running) {
		if (!XPending(dpy)) {
			fd_set fds;
			struct timeval tv = { 1, 0 };
			int fd = ConnectionNumber(dpy);

			FD_ZERO(&fds);
			FD_SET(fd, &fds);
			if (select(fd + 1, &fds, NULL, NULL, &tv) == 0) {
				/* folder changed on disk? */
				time_t t = time(NULL);
				if (t - last_check >= 2) {
					int i, ch_ = 0;
					struct stat st;
					last_check = t;
					for (i = 0; i < (dual ? 2 : 1); i++)
						if (stat(pane[i].path, &st) == 0 && st.st_mtime != pane[i].dirmtime)
							ch_ = 1;
					if (ch_) {
						reload_all();
						redraw();
					}
				}
				continue;
			}
		}
		XNextEvent(dpy, &ev);
		switch (ev.type) {
		case Expose:
			if (!ev.xexpose.count)
				redraw();
			break;
		case ConfigureNotify:
			if (ev.xconfigure.width != W || ev.xconfigure.height != H) {
				W = ev.xconfigure.width;
				H = ev.xconfigure.height;
				redraw();
			}
			break;
		case ButtonPress:
			XSetInputFocus(dpy, win, RevertToParent, CurrentTime);
			button_press(&ev.xbutton);
			redraw();
			break;
		case ButtonRelease:
			if (drag_kind >= 4) {
				button_release(&ev.xbutton);
				redraw();
			}
			drag_kind = 0;
			break;
		case MotionNotify:
			while (XCheckTypedWindowEvent(dpy, win, MotionNotify, &ev))
				;
			if (drag_kind) {
				motion(&ev.xmotion);
				redraw();
			} else {
				int hb = button_at(ev.xmotion.x, ev.xmotion.y);
				if (hb != hover_btn) {
					hover_btn = hb;
					draw_status();
					XCopyArea(dpy, bb, win, gc, 0, H - STAT_H, W, STAT_H, 0, H - STAT_H);
				}
			}
			break;
		case LeaveNotify:
			if (hover_btn >= 0) {
				hover_btn = -1;
				redraw();
			}
			break;
		case KeyPress:
			key_press(&ev.xkey);
			if (running)
				redraw();
			break;
		case ClientMessage:
			if ((Atom)ev.xclient.data.l[0] == a_delete)
				running = 0;
			break;
		}
	}
	XCloseDisplay(dpy);
	return 0;
}
