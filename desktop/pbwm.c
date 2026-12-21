/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * pbwm - a small X11 window manager in the style of a 1990s desktop
 * (System 7 look) for NetBSD on the PowerBook 1400.
 *
 * Xlib + Xext (Shape) only, no toolkit. Pictures are drawn as ASCII art
 * in this file. Strings in the source are UTF-8 and converted to Latin-1
 * at run time for the X core fonts.
 *
 * Configuration: ~/.pbwmrc (see pbwmrc.beispiel).
 */
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/Xatom.h>
#include <X11/cursorfont.h>
#include <X11/keysym.h>
#include <X11/extensions/shape.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#ifdef __NetBSD__
#include <dev/wscons/wsconsio.h>
#endif

#include "tasten.h"

#define MENUBAR_H 20
#define TB 20		/* client y offset in the frame: border + 18 title + line */
#define GROW 15
#define MAXITEMS 40
#define MAXMENUS 6
#define DBLCLICK_MS 450

/* ---------- small helpers ---------- */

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
			/* 3/4 byte sequences: not in Latin-1 */
			u++;
			while ((*u & 0xc0) == 0x80)
				u++;
			*p++ = '?';
		} else		/* not UTF-8: already Latin-1 (ICCCM STRING) */
			*p++ = *u++;
	}
	*p = 0;
	return o;
}

static long
now_ms(void)
{
	struct timeval tv;

	gettimeofday(&tv, NULL);
	return tv.tv_sec * 1000L + tv.tv_usec / 1000;
}

/* ---------- pictures (own pixel art) ---------- */
/* '#' black, '.' white, ' ' transparent */

static const char *pic_apple[] = {
	"        ##    ",
	"       ##     ",
	"   ### # ###  ",
	"  ########### ",
	" #############",
	" ############ ",
	" ###########  ",
	" ###########  ",
	" ###########  ",
	" ############ ",
	" #############",
	"  ########### ",
	"   ####  #### ",
	NULL
};

static const char *pic_disk[] = {
	"", "", "", "", "", "", "", "", "", "", "", "", "", "",
	"      ##########################",
	"     #........................##",
	"    #........................#.#",
	"   #........................#..#",
	"  ##########################...#",
	"  #........................#...#",
	"  #........................#...#",
	"  #........................#...#",
	"  #........................#...#",
	"  #..####..................#..# ",
	"  #........................#.#  ",
	"  #........................##   ",
	"  ##########################    ",
	NULL
};

static const char *pic_trash[] = {
	"", "", "", "", "", "", "", "",
	"              ####",
	"             #....#",
	"     ##################",
	"    #..................#",
	"    ####################",
	"     #................#",
	"     #..#..#..#..#..#.#",
	"     #..#..#..#..#..#.#",
	"     #..#..#..#..#..#.#",
	"     #..#..#..#..#..#.#",
	"     #..#..#..#..#..#.#",
	"     #..#..#..#..#..#.#",
	"     #..#..#..#..#..#.#",
	"     #..#..#..#..#..#.#",
	"     #..#..#..#..#..#.#",
	"     #..#..#..#..#..#.#",
	"     #..#..#..#..#..#.#",
	"     #..#..#..#..#..#.#",
	"     #................#",
	"      ################",
	NULL
};

typedef struct {
	Pixmap black, mask;	/* depth-1 bitmaps */
	int w, h;
} Pic;

/* ---------- state ---------- */

typedef struct Client {
	Window win, frame, grow;
	int x, y;		/* frame position */
	int w, h;		/* client size */
	int zx, zy, zw, zh, zoomed;
	int del, fixed, ignore_unmap;
	char *name;		/* Latin-1 */
	char cls[64];
	struct Client *next;
} Client;

enum { A_NONE, A_EXEC, A_ABOUT, A_NEWTERM, A_CLOSE, A_REBOOT, A_HALT,
	A_QUIT, A_SEP, A_ACTIVATE, A_FINDER, A_ZOOM, A_NEXT, A_KEYS, A_APPLEMENU, A_BEFEHL,
	A_HELLER, A_DUNKLER, A_HELLIGKEIT, A_HARDWARE };

typedef struct {
	char *label;		/* Latin-1 */
	char *cmd;
	int action, disabled, checked;
	Client *client;
} Item;

typedef struct {
	char *title;		/* Latin-1; NULL = apple picture */
	int x, w;		/* title position in the menu bar */
	Item it[MAXITEMS];
	int n;
} Menu;

typedef struct {
	char *label;
	char *cmd;
	Pic *pic;
	Window win;
	int x, y, w, h, sel;
	long last;
} Icon;

static Display *dpy;
static int scr, sw, sh;
static Window root, menubar, menuwin, dialog;
static GC gc;
static XFontStruct *font, *smallfont;
static unsigned long c_black, c_white, c_gray, c_light;
static Atom a_protocols, a_delete, a_wmstate;
static Cursor cur_arrow, cur_watch;
static Client *clients, *active;
static Menu menus[MAXMENUS];
static int nmenus;
static int open_menu = -1, hot_item = -1, menu_sticky;
static Pic p_apple, p_disk, p_trash;
static Icon icons[2];
static int nicons;
static int place_n;
static char clockstr[32];
static int running = 1;

/* global keys (taste ... = name in ~/.pbwmrc) */
static const Aktion aktionen[] = {
	{ "finder", A_FINDER, "Neues Finder-Fenster" },
	{ "terminal", A_NEWTERM, "Neues Terminal" },
	{ "schliessen", A_CLOSE, "Fenster schließen" },
	{ "zoom", A_ZOOM, "Fenster zoomen" },
	{ "naechstes_fenster", A_NEXT, "Nächstes Fenster" },
	{ "ueber", A_ABOUT, "Über diesen Computer" },
	{ "apfelmenue", A_APPLEMENU, "Apfelmenü öffnen" },
	{ "tastenkuerzel", A_KEYS, "Tastenkürzel anzeigen" },
	{ "neustart", A_REBOOT, "Neustart" },
	{ "ausschalten", A_HALT, "Ausschalten" },
	{ "abmelden", A_QUIT, "Abmelden" },
	{ "befehl", A_BEFEHL, "Befehl" },
	{ "heller", A_HELLER, "Bildschirm heller" },
	{ "dunkler", A_DUNKLER, "Bildschirm dunkler" },
	{ "helligkeit", A_HELLIGKEIT, "Helligkeit einstellen" },
	{ "hardware", A_HARDWARE, "Hardware anzeigen" },
	{ NULL, 0, NULL }
};
static Binding keys[TASTEN_MAX];
static int nkeys;
static int grab_server = 1;	/* PBWM_KEIN_GRAB=1 switches it off (tests with xdotool) */

/* configuration */
static char *cfg_term = "pbterm";
/* fonts loaded and kept once pbwm is idle, so xterm finds them in the server
   (first xterm 4.9 -> 1.9 s, later ones 2.9 -> 1.9 s on the PowerBook) */
static char *cfg_preload = "-misc-fixed-medium-r-semicondensed--13-*-*-*-*-*-iso10646-1,"
    "-misc-fixed-bold-r-semicondensed--13-*-*-*-*-*-iso10646-1";
static char *cfg_disk = "pbfinder /";
static char *cfg_finder = "pbfinder";
static char *cfg_trash = "mkdir -p $HOME/.Papierkorb && pbfinder $HOME/.Papierkorb";
static char *cfg_reboot = "/sbin/shutdown -r now";
static char *cfg_halt = "/sbin/shutdown -p now";
static char *cfg_pattern = "grau";
static char *cfg_diskname = "NetBSD HD";
static struct { char *label, *cmd; } cfg_apple[MAXITEMS];
static int cfg_napple;

/* ---------- drawing helpers ---------- */

static void
fg(unsigned long c)
{
	XSetForeground(dpy, gc, c);
}

static void
text(Drawable d, XFontStruct *f, int x, int y, const char *s, unsigned long c)
{
	XSetFont(dpy, gc, f->fid);
	fg(c);
	XDrawString(dpy, d, gc, x, y, s, strlen(s));
}

static int
tw(XFontStruct *f, const char *s)
{
	return XTextWidth(f, s, strlen(s));
}

static void
fillr(Drawable d, int x, int y, int w, int h, unsigned long c)
{
	fg(c);
	XFillRectangle(dpy, d, gc, x, y, w, h);
}

static void
rectr(Drawable d, int x, int y, int w, int h, unsigned long c)
{
	fg(c);
	XDrawRectangle(dpy, d, gc, x, y, w - 1, h - 1);
}

static void
roundrect(Drawable d, int x, int y, int w, int h, int r, int lw)
{
	int i;

	fg(c_black);
	for (i = 0; i < lw; i++, x++, y++, w -= 2, h -= 2) {
		XDrawLine(dpy, d, gc, x + r, y, x + w - 1 - r, y);
		XDrawLine(dpy, d, gc, x + r, y + h - 1, x + w - 1 - r, y + h - 1);
		XDrawLine(dpy, d, gc, x, y + r, x, y + h - 1 - r);
		XDrawLine(dpy, d, gc, x + w - 1, y + r, x + w - 1, y + h - 1 - r);
		XDrawArc(dpy, d, gc, x, y, 2 * r, 2 * r, 90 * 64, 90 * 64);
		XDrawArc(dpy, d, gc, x + w - 1 - 2 * r, y, 2 * r, 2 * r, 0, 90 * 64);
		XDrawArc(dpy, d, gc, x, y + h - 1 - 2 * r, 2 * r, 2 * r, 180 * 64, 90 * 64);
		XDrawArc(dpy, d, gc, x + w - 1 - 2 * r, y + h - 1 - 2 * r, 2 * r, 2 * r, 270 * 64, 90 * 64);
	}
}

static void
mkpic(Pic *p, const char **rows)
{
	int w = 0, h = 0, x, y, bpl;
	unsigned char *b, *m;

	for (h = 0; rows[h]; h++)
		if ((int)strlen(rows[h]) > w)
			w = strlen(rows[h]);
	if (rows != pic_apple) {
		w = 32;
		h = 32;
	}
	bpl = (w + 7) / 8;
	b = calloc(bpl, h);
	m = calloc(bpl, h);
	for (y = 0; rows[y] && y < h; y++)
		for (x = 0; rows[y][x] && x < w; x++) {
			char ch = rows[y][x];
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

/* draw picture: mask area white (or black if inverted), black pixels black (or white) */
static void
drawpic(Drawable d, Pic *p, int x, int y, int inv)
{
	XSetClipOrigin(dpy, gc, x, y);
	XSetClipMask(dpy, gc, p->mask);
	fillr(d, x, y, p->w, p->h, inv ? c_black : c_white);
	XSetClipMask(dpy, gc, p->black);
	fillr(d, x, y, p->w, p->h, inv ? c_white : c_black);
	XSetClipMask(dpy, gc, None);
}

/* ---------- processes ---------- */

static void
spawn(const char *cmd)
{
	if (!cmd || !*cmd)
		return;
	if (fork() == 0) {
		setsid();
		if (dpy)
			close(ConnectionNumber(dpy));
		execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
		_exit(127);
	}
}

static void
sigchld(int s)
{
	int e = errno;

	(void)s;
	while (waitpid(-1, NULL, WNOHANG) > 0)
		;
	errno = e;
}

/* ---------- configuration ---------- */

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
readconfig(void)
{
	char path[512], line[1024];
	const char *home = getenv("HOME");
	FILE *f;

	static const struct { const char *k; int a; } d[] = {
		{ "Strg+Alt+T", A_NEWTERM }, { "Strg+Alt+F", A_FINDER }, { "Strg+Alt+W", A_CLOSE },
		{ "Strg+Alt+M", A_ZOOM }, { "Alt+Tab", A_NEXT }, { "Alt+F1", A_APPLEMENU },
		{ "Strg+Alt+K", A_KEYS }, { "Strg+Alt+Hoch", A_HELLER }, { "Strg+Alt+Runter", A_DUNKLER },
		{ NULL, 0 }
	};
	int di;

	for (di = 0; d[di].k; di++)
		tasten_vorgabe(keys, &nkeys, d[di].k, d[di].a);
	snprintf(path, sizeof path, "%s/.pbwmrc", home ? home : "/");
	if ((f = fopen(path, "r")) != NULL) {
		while (fgets(line, sizeof line, f)) {
			char *l = trim(line), *eq, *key, *val;

			if (!*l || *l == '#')
				continue;
			if (!strncmp(l, "taste", 5) && (l[5] == ' ' || l[5] == '\t')) {
				if (tasten_zeile(keys, &nkeys, aktionen, l + 6) < 0)
					fprintf(stderr, "pbwm: unverständliche Zeile: taste %s\n", l + 6);
				continue;
			}
			if (!strncmp(l, "apfel", 5) && (l[5] == ' ' || l[5] == '\t')) {
				l = trim(l + 5);
				if (cfg_napple >= MAXITEMS)
					continue;
				if (!strcmp(l, "-")) {
					cfg_apple[cfg_napple].label = NULL;
					cfg_apple[cfg_napple++].cmd = NULL;
					continue;
				}
				if (!(eq = strchr(l, '=')))
					continue;
				*eq = 0;
				cfg_apple[cfg_napple].label = latin1(trim(l));
				cfg_apple[cfg_napple++].cmd = strdup(trim(eq + 1));
				continue;
			}
			if (!(eq = strchr(l, '=')))
				continue;
			*eq = 0;
			key = trim(l);
			val = strdup(trim(eq + 1));
			if (!strcmp(key, "terminal"))
				cfg_term = val;
			else if (!strcmp(key, "vorladen"))
				cfg_preload = val;
			else if (!strcmp(key, "platte"))
				cfg_disk = val;
			else if (!strcmp(key, "finder"))
				cfg_finder = val;
			else if (!strcmp(key, "papierkorb"))
				cfg_trash = val;
			else if (!strcmp(key, "plattenname"))
				cfg_diskname = val;
			else if (!strcmp(key, "neustart"))
				cfg_reboot = val;
			else if (!strcmp(key, "ausschalten"))
				cfg_halt = val;
			else if (!strcmp(key, "muster"))
				cfg_pattern = val;
		}
		fclose(f);
	}
	if (cfg_napple == 0) {
		cfg_apple[0].label = latin1("Finder");
		cfg_apple[0].cmd = "pbfinder";
		cfg_apple[1].label = latin1("Texteditor");
		cfg_apple[1].cmd = "pbedit";
		cfg_apple[2].label = latin1("Terminal");
		cfg_apple[2].cmd = "pbterm";
		cfg_apple[3].label = latin1("Uhr");
		cfg_apple[3].cmd = "xclock";
		cfg_apple[4].label = latin1("Rechner");
		cfg_apple[4].cmd = "xcalc";
		cfg_napple = 5;
	}
}

/* ---------- menus ---------- */

static Menu *
addmenu(const char *title)
{
	Menu *m = &menus[nmenus++];

	memset(m, 0, sizeof *m);
	m->title = title ? latin1(title) : NULL;
	return m;
}

static Item *
additem(Menu *m, const char *label, int action, const char *cmd)
{
	Item *it = &m->it[m->n++];

	memset(it, 0, sizeof *it);
	it->label = label ? latin1(label) : NULL;
	it->action = action;
	it->cmd = cmd ? strdup(cmd) : NULL;
	return it;
}

static void
build_menus(void)
{
	Menu *m;
	Item *it;
	int i, x;

	nmenus = 0;
	m = addmenu(NULL);
	additem(m, "Über diesen Computer ...", A_ABOUT, NULL);
	additem(m, "Tastenkürzel ...", A_KEYS, NULL);
	additem(m, "Helligkeit ...", A_HELLIGKEIT, NULL);
	additem(m, NULL, A_SEP, NULL);
	for (i = 0; i < cfg_napple; i++) {
		if (!cfg_apple[i].label) {
			additem(m, NULL, A_SEP, NULL);
			continue;
		}
		it = additem(m, NULL, A_EXEC, cfg_apple[i].cmd);
		it->label = strdup(cfg_apple[i].label);
	}

	m = addmenu("Ablage");
	additem(m, "Neues Finder-Fenster", A_FINDER, NULL);
	additem(m, "Neues Terminal", A_NEWTERM, NULL);
	additem(m, "Öffnen", A_NONE, NULL)->disabled = 1;
	additem(m, NULL, A_SEP, NULL);
	additem(m, "Fenster schließen", A_CLOSE, NULL);
	additem(m, "Fenster zoomen", A_ZOOM, NULL);

	m = addmenu("Bearbeiten");
	additem(m, "Widerrufen", A_NONE, NULL)->disabled = 1;
	additem(m, NULL, A_SEP, NULL);
	additem(m, "Ausschneiden", A_NONE, NULL)->disabled = 1;
	additem(m, "Kopieren", A_NONE, NULL)->disabled = 1;
	additem(m, "Einsetzen", A_NONE, NULL)->disabled = 1;
	additem(m, "Löschen", A_NONE, NULL)->disabled = 1;

	m = addmenu("Spezial");
	additem(m, "Papierkorb entleeren ...", A_NONE, NULL)->disabled = 1;
	additem(m, NULL, A_SEP, NULL);
	additem(m, "Neustart", A_REBOOT, NULL);
	additem(m, "Ausschalten", A_HALT, NULL);
	additem(m, NULL, A_SEP, NULL);
	additem(m, "Abmelden", A_QUIT, NULL);

	/* the window list ("application menu") at the right end */
	addmenu("Programme");

	x = 10;
	for (i = 0; i < nmenus - 1; i++) {
		menus[i].x = x;
		menus[i].w = menus[i].title ? tw(font, menus[i].title) + 16 : p_apple.w + 16;
		x += menus[i].w;
	}
}

/* rebuild the window list menu (last menu) */
static void
build_winmenu(void)
{
	Menu *m = &menus[nmenus - 1];
	Client *c;
	Item *it;

	m->n = 0;
	for (c = clients; c && m->n < MAXITEMS - 2; c = c->next) {
		it = additem(m, NULL, A_ACTIVATE, NULL);
		it->label = strdup(c->name ? c->name : "?");
		it->client = c;
		it->checked = (c == active);
	}
	if (m->n == 0)
		additem(m, "Keine Fenster", A_NONE, NULL)->disabled = 1;
}

static const char *
winmenu_title(void)
{
	static char t[64];

	if (!active)
		return "Schreibtisch";
	snprintf(t, sizeof t, "%s", active->cls[0] ? active->cls : (active->name ? active->name : "?"));
	return t;
}

static void
layout_winmenu(void)
{
	Menu *m = &menus[nmenus - 1];
	int cw = tw(font, clockstr);

	m->w = tw(font, winmenu_title()) + 16;
	m->x = sw - 10 - m->w;
	(void)cw;
}

static void
draw_menubar(void)
{
	int i, cx;

	layout_winmenu();
	fillr(menubar, 0, 0, sw, MENUBAR_H - 1, c_white);
	fg(c_black);
	XDrawLine(dpy, menubar, gc, 0, MENUBAR_H - 1, sw, MENUBAR_H - 1);
	for (i = 0; i < nmenus; i++) {
		Menu *m = &menus[i];
		const char *t = (i == nmenus - 1) ? winmenu_title() : m->title;
		int inv = (i == open_menu);

		if (inv)
			fillr(menubar, m->x, 1, m->w, MENUBAR_H - 3, c_black);
		if (!t)
			drawpic(menubar, &p_apple, m->x + 8, (MENUBAR_H - 1 - p_apple.h) / 2, inv);
		else
			text(menubar, font, m->x + 8, 14, t, inv ? c_white : c_black);
	}
	/* clock left of the window menu, with a thin separator like the real thing */
	cx = menus[nmenus - 1].x - 12 - tw(font, clockstr);
	text(menubar, font, cx, 14, clockstr, c_black);
	fg(c_gray);
	XDrawLine(dpy, menubar, gc, menus[nmenus - 1].x - 5, 3, menus[nmenus - 1].x - 5, MENUBAR_H - 5);
	/* rounded screen corners at the top, like the old screens */
	{
		static const int r[5] = { 5, 3, 2, 1, 1 };
		int k;
		fg(c_black);
		for (k = 0; k < 5; k++) {
			XDrawLine(dpy, menubar, gc, 0, k, r[k] - 1, k);
			XDrawLine(dpy, menubar, gc, sw - r[k], k, sw - 1, k);
		}
	}
}

static int menu_iw, menu_ih, menu_x;

/* key shown next to a menu item (Latin-1) */
static const char *
item_key(Item *it)
{
	int i;

	if (it->action == A_SEP || it->action == A_NONE || it->action == A_ACTIVATE)
		return "";
	if (it->action == A_EXEC) {
		static char buf[48];
		for (i = 0; i < nkeys; i++)
			if (keys[i].action == A_BEFEHL && keys[i].cmd && it->cmd && !strcmp(keys[i].cmd, it->cmd)) {
				tasten_name(keys[i].ks, keys[i].mods, buf, sizeof buf);
				return latin1(buf);
			}
		return "";
	}
	return latin1(tasten_fuer(keys, nkeys, it->action));
}

static int
item_h(Item *it)
{
	return it->action == A_SEP ? 8 : 16;
}

static void
draw_menuwin(void)
{
	Menu *m;
	int i, y = 1;

	if (open_menu < 0)
		return;
	m = &menus[open_menu];
	fillr(menuwin, 0, 0, menu_iw, menu_ih, c_white);
	rectr(menuwin, 0, 0, menu_iw - 1, menu_ih - 1, c_black);
	fg(c_black);	/* shadow */
	XDrawLine(dpy, menuwin, gc, menu_iw - 1, 2, menu_iw - 1, menu_ih - 1);
	XDrawLine(dpy, menuwin, gc, 2, menu_ih - 1, menu_iw - 1, menu_ih - 1);
	for (i = 0; i < m->n; i++) {
		Item *it = &m->it[i];
		int h = item_h(it);

		if (it->action == A_SEP) {
			int x;
			fg(c_gray);
			for (x = 1; x < menu_iw - 2; x += 2)
				XDrawPoint(dpy, menuwin, gc, x, y + 3);
		} else {
			int hot = (i == hot_item && !it->disabled);
			if (hot)
				fillr(menuwin, 1, y, menu_iw - 3, h, c_black);
			if (it->checked)
				text(menuwin, font, 4, y + 12, "\xd7", hot ? c_white : c_black);
			text(menuwin, font, 16, y + 12, it->label,
			    it->disabled ? c_gray : hot ? c_white : c_black);
			{
				const char *kn = item_key(it);
				if (*kn)
					text(menuwin, font, menu_iw - 10 - tw(font, kn), y + 12, kn,
					    it->disabled ? c_gray : hot ? c_white : c_black);
			}
		}
		y += h;
	}
}

static void
open_menu_at(int i)
{
	Menu *m;
	int j, w = 0, h = 2;

	if (i == nmenus - 1)
		build_winmenu();
	open_menu = i;
	hot_item = -1;
	m = &menus[i];
	int kw = 0;
	for (j = 0; j < m->n; j++) {
		if (m->it[j].label && tw(font, m->it[j].label) > w)
			w = tw(font, m->it[j].label);
		if (*item_key(&m->it[j]) && tw(font, item_key(&m->it[j])) > kw)
			kw = tw(font, item_key(&m->it[j]));
		h += item_h(&m->it[j]);
	}
	menu_iw = w + 36 + (kw ? kw + 16 : 0);
	menu_ih = h + 1;
	menu_x = m->x;
	if (menu_x + menu_iw > sw)
		menu_x = sw - menu_iw;
	XMoveResizeWindow(dpy, menuwin, menu_x, MENUBAR_H - 1, menu_iw, menu_ih);
	XMapRaised(dpy, menuwin);
	XGrabKeyboard(dpy, menubar, False, GrabModeAsync, GrabModeAsync, CurrentTime);
	draw_menubar();
	draw_menuwin();
}

static void
close_menu(void)
{
	open_menu = -1;
	hot_item = -1;
	menu_sticky = 0;
	XUnmapWindow(dpy, menuwin);
	XUngrabPointer(dpy, CurrentTime);
	XUngrabKeyboard(dpy, CurrentTime);
	draw_menubar();
}

static int
menu_at_x(int x)
{
	int i;

	for (i = 0; i < nmenus; i++)
		if (x >= menus[i].x && x < menus[i].x + menus[i].w)
			return i;
	return -1;
}

static int
item_at(int rx, int ry)
{
	Menu *m;
	int i, y = MENUBAR_H;

	if (open_menu < 0 || rx < menu_x || rx >= menu_x + menu_iw - 1)
		return -1;
	m = &menus[open_menu];
	for (i = 0; i < m->n; i++) {
		int h = item_h(&m->it[i]);
		if (ry >= y && ry < y + h)
			return m->it[i].action == A_SEP || m->it[i].disabled ? -1 : i;
		y += h;
	}
	return -1;
}

/* ---------- clients ---------- */

static Client *
find_client(Window w)
{
	Client *c;

	for (c = clients; c; c = c->next)
		if (c->win == w || c->frame == w || c->grow == w)
			return c;
	return NULL;
}

static int fw(Client *c) { return c->w + 3; }
static int fh(Client *c) { return c->h + TB + 2; }

static void
shape_frame(Client *c)
{
	XRectangle r[3];

	r[0].x = 0; r[0].y = 0; r[0].width = fw(c) - 1; r[0].height = fh(c) - 1;
	r[1].x = fw(c) - 1; r[1].y = 1; r[1].width = 1; r[1].height = fh(c) - 1;
	r[2].x = 1; r[2].y = fh(c) - 1; r[2].width = fw(c) - 1; r[2].height = 1;
	XShapeCombineRectangles(dpy, c->frame, ShapeBounding, 0, 0, r, 3, ShapeSet, Unsorted);
}

static void
draw_frame(Client *c)
{
	int W = fw(c), H = fh(c), on = (c == active), i;
	const char *t = c->name ? c->name : "";
	int twid = tw(font, t), tx = (W - 3 - twid) / 2 + 1;
	int zx = W - 3 - 8 - 11;

	fillr(c->frame, 0, 0, W, TB, c_white);
	rectr(c->frame, 0, 0, W - 1, H - 1, c_black);
	fg(c_black);
	XDrawLine(dpy, c->frame, gc, W - 1, 1, W - 1, H - 1);
	XDrawLine(dpy, c->frame, gc, 1, H - 1, W - 1, H - 1);
	XDrawLine(dpy, c->frame, gc, 0, TB - 1, W - 2, TB - 1);
	if (on) {
		for (i = 4; i <= 14; i += 2)
			XDrawLine(dpy, c->frame, gc, 3, i, W - 5, i);
		fillr(c->frame, 7, 3, 13, 13, c_white);
		rectr(c->frame, 8, 4, 11, 11, c_black);
		if (!c->fixed) {
			fillr(c->frame, zx - 1, 3, 13, 13, c_white);
			rectr(c->frame, zx, 4, 11, 11, c_black);
			rectr(c->frame, zx, 4, 7, 7, c_black);
		}
	}
	if (tx < 24)
		tx = 24;
	fillr(c->frame, tx - 6, 2, twid + 12, 15, c_white);
	text(c->frame, font, tx, 14, t, on ? c_black : c_gray);
}

static void
draw_grow(Client *c)
{
	if (!c->grow)
		return;
	fillr(c->grow, 0, 0, GROW, GROW, c_white);
	fg(c_black);
	XDrawLine(dpy, c->grow, gc, 0, 0, GROW - 1, 0);
	XDrawLine(dpy, c->grow, gc, 0, 0, 0, GROW - 1);
	if (c == active) {
		rectr(c->grow, 5, 5, 8, 8, c_black);
		fillr(c->grow, 3, 3, 6, 6, c_white);
		rectr(c->grow, 3, 3, 6, 6, c_black);
	}
}

static void
send_configure(Client *c)
{
	XConfigureEvent ce;

	memset(&ce, 0, sizeof ce);
	ce.type = ConfigureNotify;
	ce.display = dpy;
	ce.event = c->win;
	ce.window = c->win;
	ce.x = c->x + 1;
	ce.y = c->y + TB;
	ce.width = c->w;
	ce.height = c->h;
	ce.override_redirect = False;
	XSendEvent(dpy, c->win, False, StructureNotifyMask, (XEvent *)&ce);
}

static void
apply_geometry(Client *c)
{
	if (c->w < 60) c->w = 60;
	if (c->h < 20) c->h = 20;
	if (c->y < MENUBAR_H - 1) c->y = MENUBAR_H - 1;
	XMoveResizeWindow(dpy, c->frame, c->x, c->y, fw(c), fh(c));
	XMoveResizeWindow(dpy, c->win, 1, TB, c->w, c->h);
	if (c->grow)
		XMoveWindow(dpy, c->grow, 1 + c->w - GROW, TB + c->h - GROW);
	shape_frame(c);
	send_configure(c);
}

static void
grab_buttons(Client *c)
{
	XUngrabButton(dpy, AnyButton, AnyModifier, c->frame);
	if (c != active)
		XGrabButton(dpy, AnyButton, AnyModifier, c->frame, False,
		    ButtonPressMask, GrabModeSync, GrabModeAsync, None, None);
	/* Alt + button 1 moves the window from anywhere */
	XGrabButton(dpy, Button1, Mod1Mask, c->frame, False,
	    ButtonPressMask | ButtonReleaseMask | PointerMotionMask,
	    GrabModeAsync, GrabModeAsync, None, None);
}

static void
activate(Client *c)
{
	Client *old = active;

	active = c;
	if (old && old != c) {
		grab_buttons(old);
		draw_frame(old);
		draw_grow(old);
	}
	if (c) {
		XRaiseWindow(dpy, c->frame);
		XRaiseWindow(dpy, menubar);
		XSetInputFocus(dpy, c->win, RevertToPointerRoot, CurrentTime);
		grab_buttons(c);
		draw_frame(c);
		draw_grow(c);
	} else
		XSetInputFocus(dpy, PointerRoot, RevertToPointerRoot, CurrentTime);
	draw_menubar();
}

static void
fetch_name(Client *c)
{
	char *n = NULL;
	XClassHint ch;

	free(c->name);
	c->name = NULL;
	if (XFetchName(dpy, c->win, &n) && n) {
		c->name = latin1(n);
		XFree(n);
	} else
		c->name = strdup("");
	c->cls[0] = 0;
	if (XGetClassHint(dpy, c->win, &ch)) {
		snprintf(c->cls, sizeof c->cls, "%s", ch.res_class ? ch.res_class : "");
		if (ch.res_name) XFree(ch.res_name);
		if (ch.res_class) XFree(ch.res_class);
	}
}

static void
set_wmstate(Window w, long state)
{
	long data[2] = { state, None };

	XChangeProperty(dpy, w, a_wmstate, a_wmstate, 32, PropModeReplace,
	    (unsigned char *)data, 2);
}

static void
manage(Window w, XWindowAttributes *wa)
{
	Client *c = calloc(1, sizeof *c);
	XSizeHints hints;
	long supplied;
	Atom *protos;
	int n, i;
	Window trans = None;
	XSetWindowAttributes sa;

	c->win = w;
	c->w = wa->width;
	c->h = wa->height;
	c->x = wa->x - 1;
	c->y = wa->y - TB;
	fetch_name(c);
	if (XGetWMProtocols(dpy, w, &protos, &n)) {
		for (i = 0; i < n; i++)
			if (protos[i] == a_delete)
				c->del = 1;
		XFree(protos);
	}
	if (XGetWMNormalHints(dpy, w, &hints, &supplied)) {
		if ((hints.flags & PMinSize) && (hints.flags & PMaxSize) &&
		    hints.min_width == hints.max_width && hints.min_height == hints.max_height)
			c->fixed = 1;
		if (!(hints.flags & (USPosition | PPosition)) || (wa->x == 0 && wa->y == 0)) {
			c->x = 20 + (place_n % 8) * 20;
			c->y = MENUBAR_H + 10 + (place_n % 8) * 20;
			place_n++;
		}
	} else if (wa->x == 0 && wa->y == 0) {
		c->x = 20 + (place_n % 8) * 20;
		c->y = MENUBAR_H + 10 + (place_n % 8) * 20;
		place_n++;
	}
	if (XGetTransientForHint(dpy, w, &trans) && trans != None) {
		Client *p = find_client(trans);
		c->fixed = 1;
		if (p) {
			c->x = p->x + (fw(p) - fw(c)) / 2;
			c->y = p->y + 30;
		}
	}
	if (c->x + fw(c) > sw) c->x = sw - fw(c);
	if (c->y + fh(c) > sh) c->y = sh - fh(c);
	if (c->x < 0) c->x = 0;
	if (c->y < MENUBAR_H - 1) c->y = MENUBAR_H - 1;

	sa.background_pixel = c_white;
	sa.event_mask = SubstructureRedirectMask | SubstructureNotifyMask |
	    ButtonPressMask | ButtonReleaseMask | ExposureMask;
	sa.cursor = cur_arrow;
	c->frame = XCreateWindow(dpy, root, c->x, c->y, fw(c), fh(c), 0,
	    CopyFromParent, InputOutput, CopyFromParent,
	    CWBackPixel | CWEventMask | CWCursor, &sa);
	XAddToSaveSet(dpy, w);
	XSetWindowBorderWidth(dpy, w, 0);
	if (wa->map_state == IsViewable)
		c->ignore_unmap++;
	XReparentWindow(dpy, w, c->frame, 1, TB);
	XSelectInput(dpy, w, PropertyChangeMask | StructureNotifyMask);
	if (!c->fixed) {
		sa.event_mask = ButtonPressMask | ButtonReleaseMask | ExposureMask;
		c->grow = XCreateWindow(dpy, c->frame, 1 + c->w - GROW, TB + c->h - GROW,
		    GROW, GROW, 0, CopyFromParent, InputOutput, CopyFromParent,
		    CWBackPixel | CWEventMask | CWCursor, &sa);
	}
	shape_frame(c);
	c->next = clients;
	clients = c;
	XMapWindow(dpy, w);
	if (c->grow)
		XMapRaised(dpy, c->grow);
	XMapWindow(dpy, c->frame);
	set_wmstate(w, NormalState);
	send_configure(c);
	activate(c);
}

static void
unmanage(Client *c, int destroyed)
{
	Client **pp;

	for (pp = &clients; *pp; pp = &(*pp)->next)
		if (*pp == c) {
			*pp = c->next;
			break;
		}
	XGrabServer(dpy);
	if (!destroyed) {
		XUngrabButton(dpy, AnyButton, AnyModifier, c->frame);
		XReparentWindow(dpy, c->win, root, c->x + 1, c->y + TB);
		XRemoveFromSaveSet(dpy, c->win);
		set_wmstate(c->win, WithdrawnState);
	}
	XDestroyWindow(dpy, c->frame);
	XSync(dpy, False);
	XUngrabServer(dpy);
	if (active == c) {
		active = NULL;
		activate(clients);
	}
	free(c->name);
	free(c);
	draw_menubar();
}

static Window aboutwin;
static void draw_about(void);

static void
close_client(Client *c)
{
	if (!c)
		return;
	if (c->win == aboutwin) {
		Window w = aboutwin;
		aboutwin = None;
		unmanage(c, 0);
		XDestroyWindow(dpy, w);
		return;
	}
	if (c->del) {
		XEvent ev;

		memset(&ev, 0, sizeof ev);
		ev.type = ClientMessage;
		ev.xclient.window = c->win;
		ev.xclient.message_type = a_protocols;
		ev.xclient.format = 32;
		ev.xclient.data.l[0] = a_delete;
		ev.xclient.data.l[1] = CurrentTime;
		XSendEvent(dpy, c->win, False, NoEventMask, &ev);
	} else
		XKillClient(dpy, c->win);
}

static void
zoom(Client *c)
{
	if (c->zoomed) {
		c->x = c->zx; c->y = c->zy; c->w = c->zw; c->h = c->zh;
		c->zoomed = 0;
	} else {
		c->zx = c->x; c->zy = c->y; c->zw = c->w; c->zh = c->h;
		c->x = 2;
		c->y = MENUBAR_H + 2;
		c->w = sw - 3 - 4 - 84;	/* leave the desktop icons visible */
		c->h = sh - c->y - TB - 2 - 2;
		c->zoomed = 1;
	}
	apply_geometry(c);
	draw_frame(c);
}

/* ---------- rubber band (move / resize) ---------- */

static GC xorgc;

static void
outline(int x, int y, int w, int h)
{
	XDrawRectangle(dpy, root, xorgc, x, y, w - 1, h - 1);
	XDrawLine(dpy, root, xorgc, x + 1, y + TB - 1, x + w - 2, y + TB - 1);
}

/* mode 0: move, 1: resize. returns after button release */
static void
drag(Client *c, int mode, int px, int py)
{
	XEvent ev;
	int ox = c->x, oy = c->y, ow = fw(c) - 1, oh = fh(c) - 1;
	int nx = ox, ny = oy, nw = ow, nh = oh, drawn = 0;

	if (XGrabPointer(dpy, root, False, ButtonReleaseMask | PointerMotionMask,
	    GrabModeAsync, GrabModeAsync, None, cur_arrow, CurrentTime) != GrabSuccess)
		return;
	if (grab_server)
		XGrabServer(dpy);
	for (;;) {
		XMaskEvent(dpy, ButtonReleaseMask | PointerMotionMask, &ev);
		if (ev.type == MotionNotify) {
			while (XCheckTypedEvent(dpy, MotionNotify, &ev))
				;
			if (drawn)
				outline(nx, ny, nw, nh);
			if (mode == 0) {
				nx = ox + ev.xmotion.x_root - px;
				ny = oy + ev.xmotion.y_root - py;
				if (ny < MENUBAR_H - 1)
					ny = MENUBAR_H - 1;
			} else {
				nw = ow + ev.xmotion.x_root - px;
				nh = oh + ev.xmotion.y_root - py;
				if (nw < 80) nw = 80;
				if (nh < TB + 30) nh = TB + 30;
			}
			outline(nx, ny, nw, nh);
			drawn = 1;
		} else
			break;
	}
	if (drawn)
		outline(nx, ny, nw, nh);
	if (grab_server)
		XUngrabServer(dpy);
	XUngrabPointer(dpy, CurrentTime);
	if (!drawn)
		return;
	c->x = nx;
	c->y = ny;
	if (mode == 1) {
		c->w = nw + 1 - 3;
		c->h = nh + 1 - TB - 2;
		c->zoomed = 0;
	}
	apply_geometry(c);
	draw_frame(c);
	draw_grow(c);
}

/* track a box (close/zoom) while the button is held; returns 1 if released inside */
static int
track_box(Client *c, int bx)
{
	XEvent ev;
	int inside = 1, was = -1;

	XGrabPointer(dpy, c->frame, False, ButtonReleaseMask | PointerMotionMask,
	    GrabModeAsync, GrabModeAsync, None, None, CurrentTime);
	for (;;) {
		if (inside != was) {
			fillr(c->frame, bx + 1, 5, 9, 9, inside ? c_black : c_white);
			if (!inside && bx != 8)
				rectr(c->frame, bx, 4, 7, 7, c_black);
			was = inside;
		}
		XMaskEvent(dpy, ButtonReleaseMask | PointerMotionMask, &ev);
		if (ev.type == ButtonRelease)
			break;
		inside = ev.xmotion.x >= bx && ev.xmotion.x < bx + 11 &&
		    ev.xmotion.y >= 4 && ev.xmotion.y < 15;
	}
	XUngrabPointer(dpy, CurrentTime);
	inside = ev.xbutton.x >= bx && ev.xbutton.x < bx + 11 &&
	    ev.xbutton.y >= 4 && ev.xbutton.y < 15;
	draw_frame(c);
	return inside;
}

/* ---------- dialog (alert) ---------- */

static void handle_expose(XEvent *);

/* lines: Latin-1, NULL-terminated. buttons: b1 = default (right), b0 = cancel or NULL.
   returns 1 for the default button, 0 for cancel */
static int
alert(const char **lines, const char *b0, const char *b1)
{
	int W = 340, H, n, i, bw = 86, bh = 20, x1, x0, res = -1, col = 0;
	XEvent ev;

	/* a tab splits a line into two columns; the second starts after the widest first one */
	for (n = 0; lines[n]; n++) {
		const char *t = strchr(lines[n], '\t');
		if (t) {
			char a[128];
			snprintf(a, sizeof a, "%.*s", (int)(t - lines[n]), lines[n]);
			if (tw(font, a) + 16 > col)
				col = tw(font, a) + 16;
		}
	}
	for (n = 0; lines[n]; n++) {
		const char *t = strchr(lines[n], '\t');
		int lw = t ? col + tw(font, t + 1) : tw(font, lines[n]);
		if (lw + 100 > W)
			W = lw + 100;
	}
	if (W > sw - 20)
		W = sw - 20;
	H = 40 + n * 16 + 50;
	if (H < 110) H = 110;
	XMoveResizeWindow(dpy, dialog, (sw - W) / 2, sh / 4, W, H);
	XMapRaised(dpy, dialog);
	XGrabPointer(dpy, dialog, False, ButtonPressMask | ButtonReleaseMask,
	    GrabModeAsync, GrabModeAsync, dialog, cur_arrow, CurrentTime);
	XGrabKeyboard(dpy, dialog, False, GrabModeAsync, GrabModeAsync, CurrentTime);
	x1 = W - 20 - bw;
	x0 = x1 - 24 - bw;
	while (res < 0) {
		XNextEvent(dpy, &ev);
		if (ev.type == Expose && ev.xexpose.window == dialog && ev.xexpose.count == 0) {
			fillr(dialog, 0, 0, W, H, c_white);
			rectr(dialog, 0, 0, W, H, c_black);
			fg(c_black);
			XSetLineAttributes(dpy, gc, 2, LineSolid, CapButt, JoinMiter);
			XDrawRectangle(dpy, dialog, gc, 4, 4, W - 9, H - 9);
			XSetLineAttributes(dpy, gc, 0, LineSolid, CapButt, JoinMiter);
			/* a simple "note" sign: rounded box with an i */
			roundrect(dialog, 22, 24, 32, 32, 6, 1);
			fillr(dialog, 36, 30, 4, 4, c_black);
			fillr(dialog, 36, 37, 4, 14, c_black);
			for (i = 0; i < n; i++)
			{	/* a tab splits a line into two columns */
				const char *t = strchr(lines[i], '\t');
				if (t) {
					char a[128];
					snprintf(a, sizeof a, "%.*s", (int)(t - lines[i]), lines[i]);
					text(dialog, font, 74, 38 + i * 16, a, c_black);
					text(dialog, font, 74 + col, 38 + i * 16, t + 1, c_black);
				} else
					text(dialog, font, 74, 38 + i * 16, lines[i], c_black);
			}
			roundrect(dialog, x1 - 4, H - 20 - bh - 4, bw + 8, bh + 8, 8, 3);
			roundrect(dialog, x1, H - 20 - bh, bw, bh, 6, 1);
			text(dialog, font, x1 + (bw - tw(font, b1)) / 2, H - 20 - 6, b1, c_black);
			if (b0) {
				roundrect(dialog, x0, H - 20 - bh, bw, bh, 6, 1);
				text(dialog, font, x0 + (bw - tw(font, b0)) / 2, H - 20 - 6, b0, c_black);
			}
		} else if (ev.type == ButtonRelease) {
			int x = ev.xbutton.x, y = ev.xbutton.y;
			if (y >= H - 20 - bh && y < H - 20) {
				if (x >= x1 && x < x1 + bw)
					res = 1;
				else if (b0 && x >= x0 && x < x0 + bw)
					res = 0;
			}
		} else if (ev.type == KeyPress) {
			KeySym k = XLookupKeysym(&ev.xkey, 0);
			if (k == XK_Return || k == XK_KP_Enter)
				res = 1;
			else if (k == XK_Escape)
				res = b0 ? 0 : 1;
		} else if (ev.type == Expose)
			handle_expose(&ev);
	}
	XUngrabKeyboard(dpy, CurrentTime);
	XUngrabPointer(dpy, CurrentTime);
	XUnmapWindow(dpy, dialog);
	return res == 1;
}

/* ---------- "about this computer" window ---------- */

/* own pixel drawing of the NetBSD flag: '#' black, 'o' orange; drawn at 2x */
static const char *pic_netbsd[] = {
	"  ##                    ",
	"  ##ooo         ooo     ",
	"  ##ooooooo   oooooooo  ",
	"  ##ooooooooooooooooooo ",
	"   ##oooooooooooooooooo ",
	"   ##oooooooooooooooooo ",
	"   ##ooooooooooooooooo  ",
	"   ##oooooooooooooooo   ",
	"    ##ooooooooooooooo   ",
	"    ##oooo   oooooooo   ",
	"    ##o         oooo    ",
	"    ##                  ",
	"     ##                 ",
	"     ##                 ",
	"     ##                 ",
	"     ##                 ",
	"      ##                ",
	"      ##                ",
	"      ##                ",
	"      ##                ",
	NULL
};

static int about_w = 380, about_h = 210;
static unsigned long c_orange;

/* value of "key : value" from /proc/cpuinfo (NetBSD: procfs with our md_procfs_cpuinfo) */
static int
cpuinfo(const char *key, char *out, size_t len)
{
	FILE *f = fopen("/proc/cpuinfo", "r");
	char line[256];
	size_t kl = strlen(key);
	int found = 0;

	if (!f)
		return 0;
	while (fgets(line, sizeof line, f)) {
		char *c = strchr(line, ':');
		char *q;
		if (!c || strncmp(line, key, kl))
			continue;
		for (q = line + kl; *q == ' ' || *q == '\t'; q++)
			;
		if (q != c)
			continue;	/* "cpu family" is not "cpu" */
		snprintf(out, len, "%s", trim(c + 1));
		found = 1;
		break;
	}
	fclose(f);
	return found;
}

/* free memory in KB; -1 if unknown */
static long
free_kb(void)
{
	FILE *f;
	char line[256];
	long v = -1, x;

	/* NetBSD and Linux both have /proc/meminfo with procfs */
	if ((f = fopen("/proc/meminfo", "r")) != NULL) {
		while (fgets(line, sizeof line, f))
			if (sscanf(line, "MemFree: %ld", &x) == 1)
				v = x;
		fclose(f);
	}
	return v;
}

static void
draw_about(void)
{
	char model[128] = "", cpu[64] = "", rev[64] = "", clk[64] = "", l1[96] = "", b[256];
	struct utsname u;
	long pages = sysconf(_SC_PHYS_PAGES), psz = sysconf(_SC_PAGESIZE);
	long total = pages > 0 ? pages * (psz / 1024) : 0, fr = free_kb();
	int x, y, i, lx = 20, vx = 140, bw;
	char *p;

	uname(&u);
	cpuinfo("model", model, sizeof model);
	if ((p = strstr(model, " (Gestalt")))
		*p = 0;
	if (!model[0])
		snprintf(model, sizeof model, "%s", u.machine);
	cpuinfo("cpu", cpu, sizeof cpu);
	cpuinfo("revision", rev, sizeof rev);
	if ((p = strchr(rev, ' ')))
		*p = 0;
	cpuinfo("clock", clk, sizeof clk);
	cpuinfo("L1 cache", l1, sizeof l1);

	fillr(aboutwin, 0, 0, about_w, about_h, c_white);
	/* logo */
	for (y = 0; pic_netbsd[y]; y++)
		for (x = 0; pic_netbsd[y][x]; x++) {
			char ch = pic_netbsd[y][x];
			if (ch == '#')
				fillr(aboutwin, 18 + 2 * x, 12 + 2 * y, 2, 2, c_black);
			else if (ch == 'o')
				fillr(aboutwin, 18 + 2 * x, 12 + 2 * y, 2, 2, c_orange);
		}
	snprintf(b, sizeof b, "%.20s %.30s", u.sysname, u.release);
	text(aboutwin, font, 80, 26, b, c_black);
	snprintf(b, sizeof b, "auf %.100s", model);
	text(aboutwin, smallfont, 80, 42, latin1(b), c_black);
	fg(c_black);
	XDrawLine(dpy, aboutwin, gc, 12, 62, about_w - 12, 62);

	y = 82;
	text(aboutwin, font, lx, y, "Prozessor:", c_black);
	if (cpu[0]) {
		double mhz = atof(clk);
		snprintf(b, sizeof b, "PowerPC %.20s%s%.10s%s", cpu, rev[0] ? " (Rev. " : "", rev, rev[0] ? ")" : "");
		text(aboutwin, font, vx, y, b, c_black);
		if (mhz > 0) {
			y += 16;
			snprintf(b, sizeof b, "%.0f MHz", mhz);
			text(aboutwin, font, vx, y, b, c_black);
		}
	} else
		text(aboutwin, font, vx, y, u.machine, c_black);
	if (l1[0]) {
		y += 16;
		text(aboutwin, font, lx, y, "Cache:", c_black);
		if ((p = strstr(l1, ", line")))
			*p = 0;
		/* "16 KB instructions + 16 KB data" */
		{
			int ki = 0, kd = 0;
			if (sscanf(l1, "%d KB instructions + %d KB data", &ki, &kd) == 2)
				snprintf(b, sizeof b, "%d KB Befehle + %d KB Daten", ki, kd);
			else
				snprintf(b, sizeof b, "%.80s", l1);
		}
		text(aboutwin, font, vx, y, b, c_black);
	}
	y += 16;
	text(aboutwin, font, lx, y, "Gesamtspeicher:", c_black);
	snprintf(b, sizeof b, "%ld MB", (total + 512) / 1024);
	text(aboutwin, font, vx, y, b, c_black);
	if (fr >= 0 && total > 0) {
		y += 16;
		text(aboutwin, font, lx, y, "Frei:", c_black);
		snprintf(b, sizeof b, "%.1f MB", fr / 1024.0);
		text(aboutwin, font, vx, y, b, c_black);
		/* usage bar like the old memory display: filled = used */
		bw = about_w - vx - 90;
		i = (int)((double)(total - fr) / total * (bw - 2));
		rectr(aboutwin, vx + 70, y - 10, bw, 12, c_black);
		fillr(aboutwin, vx + 71, y - 9, i, 10, c_gray);
	}
	snprintf(b, sizeof b, "Fenstermanager pbwm");
	text(aboutwin, smallfont, lx, about_h - 10, b, c_gray);
	/* button "Hardware ..." */
	roundrect(aboutwin, about_w - 112, about_h - 30, 96, 20, 6, 1);
	text(aboutwin, font, about_w - 112 + (96 - tw(font, "Hardware ...")) / 2, about_h - 15, "Hardware ...", c_black);
}

static void
about(void)
{
	XSetWindowAttributes sa;
	XWindowAttributes wa;
	Client *c;

	if (aboutwin && (c = find_client(aboutwin))) {
		activate(c);
		return;
	}
	sa.background_pixel = c_white;
	sa.event_mask = ExposureMask;
	aboutwin = XCreateWindow(dpy, root, (sw - about_w) / 2, MENUBAR_H + 60, about_w, about_h, 0,
	    CopyFromParent, InputOutput, CopyFromParent, CWBackPixel | CWEventMask, &sa);
	XStoreName(dpy, aboutwin, latin1("Über diesen Computer"));
	{
		XSizeHints h;
		h.flags = PMinSize | PMaxSize | USPosition;
		h.min_width = h.max_width = about_w;
		h.min_height = h.max_height = about_h;
		XSetWMNormalHints(dpy, aboutwin, &h);
	}
	{
		XClassHint ch = { "about", "Finder" };
		XSetClassHint(dpy, aboutwin, &ch);
	}
	XGetWindowAttributes(dpy, aboutwin, &wa);
	wa.map_state = IsUnmapped;
	manage(aboutwin, &wa);
	/* manage() sets its own event mask on the client window */
	XSelectInput(dpy, aboutwin, ExposureMask | PropertyChangeMask | StructureNotifyMask | ButtonPressMask);
	draw_about();	/* the first Expose came before the mask was set */
}

/* ---------- brightness (wsdisplay through wsconsctl) and hardware list ---------- */

static Window osdwin;
static long osd_until;

/*
 * wsdisplay brightness 0-255.  On NetBSD straight through the ioctl on the
 * console (what wsconsctl -d does, but without starting two processes per key
 * press: that took seconds on the PowerBook); elsewhere wsconsctl as fallback.
 */
static int
hell_ioctl(int set, int *v)
{
#ifdef __NetBSD__
	static int fd = -2;
	struct wsdisplay_param dp;

	if (fd == -2)
		fd = open("/dev/ttyE0", O_RDWR | O_CLOEXEC);
	if (fd < 0)
		return -1;
	memset(&dp, 0, sizeof dp);
	dp.param = WSDISPLAYIO_PARAM_BRIGHTNESS;
	if (set) {
		dp.curval = *v;
		return ioctl(fd, WSDISPLAYIO_SETPARAM, &dp);
	}
	if (ioctl(fd, WSDISPLAYIO_GETPARAM, &dp) < 0)
		return -1;
	*v = dp.curval;
	return 0;
#else
	(void)set;
	(void)v;
	return -1;
#endif
}

/* current brightness 0-255, -1 if it cannot be read */
static int
hell_get(void)
{
	FILE *f;
	int v = -1;

	if (hell_ioctl(0, &v) == 0)
		return v;
	if ((f = popen("PATH=/sbin:/usr/sbin:$PATH wsconsctl -d -n brightness 2>/dev/null", "r"))) {
		if (fscanf(f, "%d", &v) != 1)
			v = -1;
		pclose(f);
	}
	return v;
}

static void
hell_set(int v)
{
	char cmd[128];

	if (v < 0) v = 0;
	if (v > 255) v = 255;
	if (hell_ioctl(1, &v) == 0)
		return;
	snprintf(cmd, sizeof cmd, "PATH=/sbin:/usr/sbin:$PATH wsconsctl -d -w brightness=%d >/dev/null 2>&1", v);
	if (system(cmd) != 0)
		fprintf(stderr, "pbwm: Helligkeit setzen fehlgeschlagen (%s)\n", cmd);
}

/* sun pictogram: circle of diameter r with 8 rays */
static void
draw_sun(Drawable d, int cx, int cy, int r, unsigned long c)
{
	static const int ux[8] = { 0, 71, 100, 71, 0, -71, -100, -71 }, uy[8] = { -100, -71, 0, 71, 100, 71, 0, -71 };
	int k, r0 = r / 2 + 2 + r / 10, r1 = r0 + r / 4 + 1;

	fg(c);
	XSetLineAttributes(dpy, gc, r > 16 ? 2 : 1, LineSolid, CapRound, JoinRound);
	XDrawArc(dpy, d, gc, cx - r / 2, cy - r / 2, r, r, 0, 360 * 64);
	for (k = 0; k < 8; k++)
		XDrawLine(dpy, d, gc, cx + ux[k] * r0 / 100, cy + uy[k] * r0 / 100, cx + ux[k] * r1 / 100,
		    cy + uy[k] * r1 / 100);
	XSetLineAttributes(dpy, gc, 0, LineSolid, CapButt, JoinMiter);
}

/* on-screen display like Mac OS: sun and 16 segments, hides after 1.5 s */
static void
osd_show(int v)
{
	int W = 160, H = 150, k, seg = 16, sx, n = (v * seg + 254) / 255;

	if (!osdwin) {
		XSetWindowAttributes sa;
		sa.override_redirect = True;
		sa.background_pixel = c_white;
		osdwin = XCreateWindow(dpy, root, (sw - W) / 2, sh * 3 / 5 - H / 2, W, H, 0, CopyFromParent,
		    InputOutput, CopyFromParent, CWOverrideRedirect | CWBackPixel, &sa);
	}
	XMapRaised(dpy, osdwin);
	fillr(osdwin, 0, 0, W, H, c_white);
	roundrect(osdwin, 0, 0, W, H, 14, 2);
	draw_sun(osdwin, W / 2, 56, 36, c_black);
	sx = (W - seg * 8) / 2;
	for (k = 0; k < seg; k++) {
		if (k < n)
			fillr(osdwin, sx + k * 8, 112, 6, 14, c_black);
		else
			rectr(osdwin, sx + k * 8, 112, 6, 14, c_gray);
	}
	XFlush(dpy);
	osd_until = now_ms() + 1500;
}

static void
osd_check(void)
{
	if (osd_until && now_ms() >= osd_until) {
		XUnmapWindow(dpy, osdwin);
		osd_until = 0;
	}
}

static void
hell_step(int d)
{
	int v = hell_get();

	if (v < 0)
		return;
	v += d * 16;
	if (v > 255) v = 255;
	if (v < 16) v = 16;	/* the keys never switch the light off */
	hell_set(v);
	osd_show(v);
}

/* control panel "Helligkeit": slider, live, OK keeps, Abbrechen/Esc restores */
static void
helligkeit(void)
{
	int old = hell_get(), v = old, W = 320, H = 130, res = -1, drag = 0;
	int tx = 60, tw_ = 200, ty = 52, bw = 86, bh = 20, x1 = W - 20 - bw, x0 = x1 - 24 - bw;
	Window w;
	XSetWindowAttributes sa;
	XEvent ev;

	if (old < 0) {
		const char *l[] = { latin1("Die Helligkeit lässt sich hier nicht einstellen."),
			"(wsconsctl -d brightness, nur als root)", NULL };
		alert(l, NULL, "OK");
		return;
	}
	sa.override_redirect = True;
	sa.background_pixel = c_white;
	sa.event_mask = ExposureMask | ButtonPressMask | ButtonReleaseMask | PointerMotionMask | KeyPressMask;
	w = XCreateWindow(dpy, root, (sw - W) / 2, sh / 4, W, H, 0, CopyFromParent, InputOutput, CopyFromParent,
	    CWOverrideRedirect | CWBackPixel | CWEventMask, &sa);
	XMapRaised(dpy, w);
	XGrabPointer(dpy, w, False, ButtonPressMask | ButtonReleaseMask | PointerMotionMask, GrabModeAsync,
	    GrabModeAsync, None, cur_arrow, CurrentTime);
	XGrabKeyboard(dpy, w, False, GrabModeAsync, GrabModeAsync, CurrentTime);
	while (res < 0) {
		int kx = tx + v * (tw_ - 12) / 255;
		XNextEvent(dpy, &ev);
		if (ev.type == Expose && ev.xexpose.window != w) {
			handle_expose(&ev);
			continue;
		}
		if (ev.type == ButtonPress && ev.xbutton.y >= ty - 12 && ev.xbutton.y < ty + 16 &&
		    ev.xbutton.x >= tx - 6 && ev.xbutton.x < tx + tw_ + 6)
			drag = 1;
		if ((ev.type == ButtonPress && drag) || (ev.type == MotionNotify && drag)) {
			int x = ev.type == ButtonPress ? ev.xbutton.x : ev.xmotion.x, nv;
			while (ev.type == MotionNotify && XCheckTypedWindowEvent(dpy, w, MotionNotify, &ev))
				x = ev.xmotion.x;
			nv = (x - tx - 6) * 255 / (tw_ - 12);
			if (nv < 16) nv = 16;
			if (nv > 255) nv = 255;
			if (nv != v) {
				v = nv;
				hell_set(v);
			}
		} else if (ev.type == ButtonRelease) {
			int x = ev.xbutton.x, y = ev.xbutton.y;
			if (!drag && y >= H - 20 - bh && y < H - 20) {
				if (x >= x1 && x < x1 + bw)
					res = 1;
				else if (x >= x0 && x < x0 + bw)
					res = 0;
			}
			drag = 0;
		} else if (ev.type == KeyPress) {
			KeySym k = XLookupKeysym(&ev.xkey, 0);
			if (k == XK_Return || k == XK_KP_Enter)
				res = 1;
			else if (k == XK_Escape)
				res = 0;
			else if (k == XK_Left || k == XK_Right || k == XK_Up || k == XK_Down) {
				v += (k == XK_Right || k == XK_Up) ? 16 : -16;
				if (v < 16) v = 16;
				if (v > 255) v = 255;
				hell_set(v);
			}
		}
		/* draw */
		kx = tx + v * (tw_ - 12) / 255;
		fillr(w, 0, 0, W, H, c_white);
		rectr(w, 0, 0, W, H, c_black);
		fg(c_black);
		XSetLineAttributes(dpy, gc, 2, LineSolid, CapButt, JoinMiter);
		XDrawRectangle(dpy, w, gc, 4, 4, W - 9, H - 9);
		XSetLineAttributes(dpy, gc, 0, LineSolid, CapButt, JoinMiter);
		text(w, font, 20, 26, "Helligkeit", c_black);
		draw_sun(w, tx - 24, ty + 2, 8, c_black);
		draw_sun(w, tx + tw_ + 26, ty + 2, 16, c_black);
		fillr(w, tx, ty - 1, tw_, 5, c_gray);
		rectr(w, tx, ty - 1, tw_, 5, c_black);
		fillr(w, tx, ty, kx - tx + 6, 3, c_black);
		/* knob: small pointer box like the System 7 control panels */
		fillr(w, kx, ty - 9, 12, 20, c_white);
		rectr(w, kx, ty - 9, 12, 20, c_black);
		XDrawLine(dpy, w, gc, kx + 3, ty - 4, kx + 8, ty - 4);
		XDrawLine(dpy, w, gc, kx + 3, ty + 1, kx + 8, ty + 1);
		XDrawLine(dpy, w, gc, kx + 3, ty + 6, kx + 8, ty + 6);
		roundrect(w, x1 - 4, H - 20 - bh - 4, bw + 8, bh + 8, 8, 3);
		roundrect(w, x1, H - 20 - bh, bw, bh, 6, 1);
		text(w, font, x1 + (bw - tw(font, "OK")) / 2, H - 20 - 6, "OK", c_black);
		roundrect(w, x0, H - 20 - bh, bw, bh, 6, 1);
		text(w, font, x0 + (bw - tw(font, "Abbrechen")) / 2, H - 20 - 6, "Abbrechen", c_black);
		XFlush(dpy);
	}
	if (res == 0 && v != old)
		hell_set(old);
	XUngrabKeyboard(dpy, CurrentTime);
	XUngrabPointer(dpy, CurrentTime);
	XDestroyWindow(dpy, w);
}

/* list from the helper script pbwm-hardware ("label<TAB>value" lines) */
static void
hardware(void)
{
	const char *l[32];
	char line[256];
	int n = 0;
	FILE *f = popen("PATH=/usr/local/bin:/sbin:/usr/sbin:$PATH pbwm-hardware 2>/dev/null", "r");

	l[n++] = latin1("Hardware dieses Computers:");
	l[n++] = "";
	if (f) {
		while (n < 31 && fgets(line, sizeof line, f)) {
			line[strcspn(line, "\n")] = 0;
			if (line[0])
				l[n++] = latin1(line);
		}
		pclose(f);
	}
	if (n == 2)
		l[n++] = latin1("(pbwm-hardware nicht gefunden)");
	l[n] = NULL;
	alert(l, NULL, "OK");
}

static void
grab_keys(void)
{
	static const unsigned extra[] = { 0, LockMask, Mod2Mask, LockMask | Mod2Mask };
	int i, j;

	XUngrabKey(dpy, AnyKey, AnyModifier, root);
	for (i = 0; i < nkeys; i++) {
		KeyCode kc = XKeysymToKeycode(dpy, keys[i].ks);
		if (!kc)
			continue;
		for (j = 0; j < 4; j++)
			XGrabKey(dpy, kc, keys[i].mods | extra[j], root, True, GrabModeAsync, GrabModeAsync);
	}
}

static void
do_item(Item *it)
{
	const char *q[3];

	switch (it->action) {
	case A_EXEC:
		spawn(it->cmd);
		break;
	case A_NEWTERM:
		spawn(cfg_term);
		break;
	case A_ABOUT:
		about();
		break;
	case A_HELLER:
		hell_step(1);
		break;
	case A_DUNKLER:
		hell_step(-1);
		break;
	case A_HELLIGKEIT:
		helligkeit();
		break;
	case A_HARDWARE:
		hardware();
		break;
	case A_CLOSE:
		close_client(active);
		break;
	case A_ACTIVATE:
		activate(it->client);
		break;
	case A_FINDER:
		spawn(cfg_finder);
		break;
	case A_ZOOM:
		if (active && active->win != aboutwin)
			zoom(active);
		break;
	case A_NEXT: {
		Client *n = active && active->next ? active->next : clients;
		if (n)
			activate(n);
		break;
	}
	case A_APPLEMENU:
		XGrabPointer(dpy, menubar, False,
		    ButtonPressMask | ButtonReleaseMask | PointerMotionMask,
		    GrabModeAsync, GrabModeAsync, None, cur_arrow, CurrentTime);
		menu_sticky = 1;
		open_menu_at(0);
		break;
	case A_KEYS: {
		static char buf[TASTEN_MAX][96];
		const char *l[TASTEN_MAX + 3];
		int i, k, n = 0;
		l[n++] = latin1("Tastenkürzel (ändern in ~/.pbwmrc, Zeile \"taste ...\"):");
		l[n++] = "";
		for (i = 0; i < nkeys && n < TASTEN_MAX + 1; i++) {
			char kn[48];
			tasten_name(keys[i].ks, keys[i].mods, kn, sizeof kn);
			for (k = 0; aktionen[k].name && aktionen[k].id != keys[i].action; k++)
				;
			if (keys[i].action == A_BEFEHL)
				snprintf(buf[i], sizeof buf[i], "%s\t%s", kn, keys[i].cmd ? keys[i].cmd : "");
			else
				snprintf(buf[i], sizeof buf[i], "%s\t%s", kn, aktionen[k].label);
			l[n++] = latin1(buf[i]);
		}
		l[n] = NULL;
		alert(l, NULL, "OK");
		break;
	}
	case A_REBOOT:
		q[0] = latin1("Soll der Computer neu gestartet werden?");
		q[1] = NULL;
		if (alert(q, latin1("Abbrechen"), "Neustart"))
			spawn(cfg_reboot);
		break;
	case A_HALT:
		q[0] = latin1("Soll der Computer ausgeschaltet werden?");
		q[1] = NULL;
		if (alert(q, latin1("Abbrechen"), "Ausschalten"))
			spawn(cfg_halt);
		break;
	case A_QUIT:
		q[0] = latin1("Soll die Oberfläche beendet werden?");
		q[1] = NULL;
		if (alert(q, latin1("Abbrechen"), "Abmelden"))
			running = 0;
		break;
	}
}

/* ---------- desktop ---------- */

static void
make_icon(Icon *ic, const char *label, const char *cmd, Pic *p, int x, int y)
{
	XSetWindowAttributes sa;
	Pixmap shape;
	GC sg;
	int lw;

	ic->label = latin1(label);
	ic->cmd = cmd ? strdup(cmd) : NULL;
	ic->pic = p;
	lw = tw(smallfont, ic->label) + 4;
	ic->w = lw > 34 ? lw : 34;
	ic->h = 32 + smallfont->ascent + smallfont->descent + 3;
	ic->x = x - ic->w / 2;
	ic->y = y;
	sa.background_pixmap = ParentRelative;
	sa.event_mask = ButtonPressMask | ExposureMask;
	sa.override_redirect = True;
	ic->win = XCreateWindow(dpy, root, ic->x, ic->y, ic->w, ic->h, 0, CopyFromParent,
	    InputOutput, CopyFromParent, CWBackPixmap | CWEventMask | CWOverrideRedirect, &sa);
	shape = XCreatePixmap(dpy, ic->win, ic->w, ic->h, 1);
	sg = XCreateGC(dpy, shape, 0, NULL);
	XSetForeground(dpy, sg, 0);
	XFillRectangle(dpy, shape, sg, 0, 0, ic->w, ic->h);
	XSetForeground(dpy, sg, 1);
	XFillRectangle(dpy, shape, sg, (ic->w - lw) / 2, 33, lw, ic->h - 33);
	XSetFunction(dpy, sg, GXor);
	XCopyArea(dpy, p->mask, shape, sg, 0, 0, 32, 32, (ic->w - 32) / 2, 0);
	XShapeCombineMask(dpy, ic->win, ShapeBounding, 0, 0, shape, ShapeSet);
	XFreePixmap(dpy, shape);
	XFreeGC(dpy, sg);
	XMapWindow(dpy, ic->win);
	XLowerWindow(dpy, ic->win);
}

static void
draw_icon(Icon *ic)
{
	int lw = tw(smallfont, ic->label) + 4;

	drawpic(ic->win, ic->pic, (ic->w - 32) / 2, 0, ic->sel);
	fillr(ic->win, (ic->w - lw) / 2, 33, lw, ic->h - 33, ic->sel ? c_black : c_white);
	text(ic->win, smallfont, (ic->w - lw) / 2 + 2, 33 + smallfont->ascent + 1, ic->label,
	    ic->sel ? c_white : c_black);
}

static void
select_icon(Icon *s)
{
	int i;

	for (i = 0; i < nicons; i++) {
		int want = (&icons[i] == s);
		if (icons[i].sel != want) {
			icons[i].sel = want;
			draw_icon(&icons[i]);
		}
	}
}

static Pixmap
make_pattern(void)
{
	Pixmap p = XCreatePixmap(dpy, root, 8, 8, DefaultDepth(dpy, scr));
	int x, y;

	if (!strncmp(cfg_pattern, "farbe", 5)) {
		XColor col, ex;
		const char *n = trim(cfg_pattern + 5);
		unsigned long px = c_gray;

		if (XAllocNamedColor(dpy, DefaultColormap(dpy, scr), n, &col, &ex))
			px = col.pixel;
		fillr(p, 0, 0, 8, 8, px);
		return p;
	}
	fillr(p, 0, 0, 8, 8, c_white);
	fg(c_black);
	for (y = 0; y < 8; y++)
		for (x = 0; x < 8; x++) {
			int on;
			if (!strcmp(cfg_pattern, "hell"))
				on = (x % 4 == 0 && y % 4 == 0) || (x % 4 == 2 && y % 4 == 2);
			else
				on = (x + y) % 2 == 0;	/* classic 50 % grey */
			if (on)
				XDrawPoint(dpy, p, gc, x, y);
		}
	return p;
}

/* ---------- event handling ---------- */

static void
handle_expose(XEvent *ev)
{
	Client *c;
	int i;

	if (ev->xexpose.count)
		return;
	if (ev->xexpose.window == menubar)
		draw_menubar();
	else if (ev->xexpose.window == menuwin)
		draw_menuwin();
	else if (aboutwin && ev->xexpose.window == aboutwin)
		draw_about();
	else if ((c = find_client(ev->xexpose.window))) {
		if (ev->xexpose.window == c->frame)
			draw_frame(c);
		else
			draw_grow(c);
	} else
		for (i = 0; i < nicons; i++)
			if (ev->xexpose.window == icons[i].win)
				draw_icon(&icons[i]);
}


static void
update_clock(int force)
{
	char buf[32];
	time_t t = time(NULL);
	struct tm *tm = localtime(&t);

	snprintf(buf, sizeof buf, "%d:%02d Uhr", tm->tm_hour, tm->tm_min);
	if (force || strcmp(buf, clockstr)) {
		strcpy(clockstr, buf);
		draw_menubar();
	}
}

static void
menu_track_event(XEvent *ev)
{
	int rx, ry, i;

	if (ev->type == MotionNotify) {
		rx = ev->xmotion.x_root;
		ry = ev->xmotion.y_root;
	} else {
		rx = ev->xbutton.x_root;
		ry = ev->xbutton.y_root;
	}
	if (ry < MENUBAR_H && (i = menu_at_x(rx)) >= 0) {
		if (ev->type == ButtonPress && menu_sticky && i == open_menu) {
			close_menu();
			return;
		}
		if (i != open_menu)
			open_menu_at(i);
		else if (hot_item != -1) {
			hot_item = -1;
			draw_menuwin();
		}
		if (ev->type == ButtonRelease && !menu_sticky)
			menu_sticky = 1;	/* clicked: keep it open */
		return;
	}
	i = item_at(rx, ry);
	if (ev->type == MotionNotify) {
		if (i != hot_item) {
			hot_item = i;
			draw_menuwin();
		}
		return;
	}
	if (ev->type == ButtonPress) {
		if (i < 0)
			close_menu();
		return;
	}
	/* ButtonRelease over an item: blink and run it */
	if (i >= 0) {
		Item it = menus[open_menu].it[i];
		int k;
		for (k = 0; k < 3; k++) {
			hot_item = (k % 2) ? i : -1;
			draw_menuwin();
			XSync(dpy, False);
			usleep(35000);
		}
		close_menu();
		do_item(&it);
	} else if (menu_sticky)
		;	/* released outside after a click: keep open */
	else
		close_menu();
}

static void
button_press(XButtonEvent *e)
{
	Client *c;
	int i;

	if (aboutwin && e->window == aboutwin) {	/* button "Hardware ..." */
		if (e->x >= about_w - 112 && e->x < about_w - 16 && e->y >= about_h - 30 && e->y < about_h - 10)
			hardware();
		return;
	}
	if (open_menu >= 0) {
		XEvent ev;
		ev.xbutton = *e;
		menu_track_event(&ev);
		return;
	}
	if (e->window == menubar) {
		if ((i = menu_at_x(e->x)) >= 0) {
			XGrabPointer(dpy, menubar, False,
			    ButtonPressMask | ButtonReleaseMask | PointerMotionMask,
			    GrabModeAsync, GrabModeAsync, None, cur_arrow, CurrentTime);
			menu_sticky = 0;
			open_menu_at(i);
		}
		return;
	}
	for (i = 0; i < nicons; i++)
		if (e->window == icons[i].win) {
			Icon *ic = &icons[i];
			long t = now_ms();
			select_icon(ic);
			if (t - ic->last < DBLCLICK_MS) {
				ic->last = 0;
				if (ic->cmd) {
					XDefineCursor(dpy, root, cur_watch);
					XFlush(dpy);
					spawn(ic->cmd);
					usleep(300000);
					XDefineCursor(dpy, root, cur_arrow);
				}
			} else
				ic->last = t;
			return;
		}
	if (e->window == root) {
		select_icon(NULL);
		return;
	}
	if (!(c = find_client(e->window)))
		return;
	if (c != active) {
		/* the passive grab froze the pointer: activate, then let the X server
		   deliver the same press again (to the program or, for the title bar,
		   to us - then the window is active and we handle it below) */
		activate(c);
		XAllowEvents(dpy, ReplayPointer, e->time);
		return;
	}
	if (e->window == c->grow) {
		drag(c, 1, e->x_root, e->y_root);
		return;
	}
	if (e->window != c->frame)
		return;
	if (e->state & Mod1Mask) {
		drag(c, 0, e->x_root, e->y_root);
		return;
	}
	if (e->y < TB - 1) {
		int zx = fw(c) - 3 - 8 - 11;
		if (e->x >= 8 && e->x < 19 && e->y >= 4 && e->y < 15) {
			if (track_box(c, 8))
				close_client(c);
		} else if (!c->fixed && e->x >= zx && e->x < zx + 11 && e->y >= 4 && e->y < 15) {
			if (track_box(c, zx))
				zoom(c);
		} else
			drag(c, 0, e->x_root, e->y_root);
	}
}

static int
xerror(Display *d, XErrorEvent *e)
{
	(void)d;
	if (e->error_code == BadWindow || e->error_code == BadMatch ||
	    e->error_code == BadDrawable || e->request_code == 38 /* QueryPointer */)
		return 0;
	fprintf(stderr, "pbwm: X-Fehler %d (Anfrage %d)\n", e->error_code, e->request_code);
	return 0;
}

static int other_wm;
static int
xerror_start(Display *d, XErrorEvent *e)
{
	(void)d;
	(void)e;
	other_wm = 1;
	return 0;
}

static unsigned long
color(const char *name, unsigned long fallback)
{
	XColor c, e;

	if (DefaultDepth(dpy, scr) > 1 &&
	    XAllocNamedColor(dpy, DefaultColormap(dpy, scr), name, &c, &e))
		return c.pixel;
	return fallback;
}

static XFontStruct *
loadfont(const char **names)
{
	XFontStruct *f;

	for (; *names; names++)
		if ((f = XLoadQueryFont(dpy, *names)) != NULL)
			return f;
	return XLoadQueryFont(dpy, "fixed");
}

/* PBWM_ZEITEN=1: start-up timing on stderr */
static long zeit0;
static void
zeit(const char *was)
{
	if (zeit0)
		fprintf(stderr, "pbwm: %5ld ms %s\n", now_ms() - zeit0, was);
}

int
main(int argc, char **argv)
{
	static const char *fonts[] = {
		"-*-helvetica-bold-r-normal--12-*-*-*-*-*-*-*",
		"-*-helvetica-bold-r-normal--*-120-*-*-*-*-*-*",
		"-misc-fixed-bold-r-normal--13-*-*-*-*-*-*-*",
		NULL
	};
	static const char *sfonts[] = {
		"-*-helvetica-medium-r-normal--10-*-*-*-*-*-*-*",
		"-*-helvetica-medium-r-normal--11-*-*-*-*-*-*-*",
		"-misc-fixed-medium-r-normal--10-*-*-*-*-*-*-*",
		NULL
	};
	XSetWindowAttributes sa;
	XGCValues gv;
	Window dw, *kids;
	unsigned int nk, i;
	struct sigaction sact;

	(void)argc;
	(void)argv;
	if (getenv("PBWM_ZEITEN"))
		zeit0 = now_ms();
	if (!(dpy = XOpenDisplay(NULL))) {
		/* started on the console: bring up X first (pbwm-start runs pbwm inside it) */
		if (!getenv("DISPLAY") && !getenv("PBWM_START")) {
			setenv("PBWM_START", "1", 1);
			execlp("pbwm-start", "pbwm-start", (char *)NULL);
			execl("/usr/local/bin/pbwm-start", "pbwm-start", (char *)NULL);
		}
		fprintf(stderr, "pbwm: kein X-Server erreichbar (DISPLAY=%s).\n"
		    "Die Oberfläche startet mit: pbwm-start\n", getenv("DISPLAY") ? getenv("DISPLAY") : "");
		return 1;
	}
	zeit("XOpenDisplay");
	scr = DefaultScreen(dpy);
	root = RootWindow(dpy, scr);
	sw = DisplayWidth(dpy, scr);
	sh = DisplayHeight(dpy, scr);

	XSetErrorHandler(xerror_start);
	XSelectInput(dpy, root, SubstructureRedirectMask | SubstructureNotifyMask |
	    ButtonPressMask);
	XSync(dpy, False);
	if (other_wm) {
		fprintf(stderr, "pbwm: es läuft schon ein Fenstermanager\n");
		return 1;
	}
	XSetErrorHandler(xerror);

	memset(&sact, 0, sizeof sact);
	sact.sa_handler = sigchld;
	sact.sa_flags = SA_RESTART | SA_NOCLDSTOP;
	sigaction(SIGCHLD, &sact, NULL);

	zeit("bis Konfiguration");
	readconfig();
	zeit("Konfiguration");
	if (getenv("PBWM_KEIN_GRAB"))
		grab_server = 0;
	a_protocols = XInternAtom(dpy, "WM_PROTOCOLS", False);
	a_delete = XInternAtom(dpy, "WM_DELETE_WINDOW", False);
	a_wmstate = XInternAtom(dpy, "WM_STATE", False);
	c_black = BlackPixel(dpy, scr);
	c_white = WhitePixel(dpy, scr);
	c_gray = color("#808080", c_black);
	c_light = color("#cccccc", c_white);
	c_orange = color("#f26711", c_black);
	zeit("Atome, Farben");
	font = loadfont(fonts);
	smallfont = loadfont(sfonts);
	zeit("Schriften");
	gv.foreground = c_black;
	gv.graphics_exposures = False;
	gc = XCreateGC(dpy, root, GCForeground | GCGraphicsExposures, &gv);
	gv.function = GXxor;
	gv.foreground = c_black ^ c_white;
	gv.subwindow_mode = IncludeInferiors;
	gv.line_style = LineOnOffDash;
	gv.dashes = 1;
	xorgc = XCreateGC(dpy, root, GCFunction | GCForeground | GCSubwindowMode |
	    GCLineStyle | GCDashList, &gv);
	cur_arrow = XCreateFontCursor(dpy, XC_left_ptr);
	cur_watch = XCreateFontCursor(dpy, XC_watch);
	XDefineCursor(dpy, root, cur_arrow);

	mkpic(&p_apple, pic_apple);
	mkpic(&p_disk, pic_disk);
	mkpic(&p_trash, pic_trash);

	zeit("Cursor, Bilder");
	XSetWindowBackgroundPixmap(dpy, root, make_pattern());
	XClearWindow(dpy, root);
	zeit("Hintergrund");

	build_menus();
	zeit("Menues");
	grab_keys();
	zeit("Tasten");
	sa.override_redirect = True;
	sa.background_pixel = c_white;
	sa.event_mask = ButtonPressMask | ButtonReleaseMask | ExposureMask;
	sa.cursor = cur_arrow;
	menubar = XCreateWindow(dpy, root, 0, 0, sw, MENUBAR_H, 0, CopyFromParent,
	    InputOutput, CopyFromParent,
	    CWOverrideRedirect | CWBackPixel | CWEventMask | CWCursor, &sa);
	sa.event_mask = ExposureMask;
	menuwin = XCreateWindow(dpy, root, 0, MENUBAR_H, 10, 10, 0, CopyFromParent,
	    InputOutput, CopyFromParent,
	    CWOverrideRedirect | CWBackPixel | CWEventMask | CWCursor, &sa);
	sa.event_mask = ExposureMask | ButtonPressMask | ButtonReleaseMask | KeyPressMask;
	dialog = XCreateWindow(dpy, root, 0, 0, 10, 10, 0, CopyFromParent,
	    InputOutput, CopyFromParent,
	    CWOverrideRedirect | CWBackPixel | CWEventMask | CWCursor, &sa);
	XMapRaised(dpy, menubar);

	make_icon(&icons[nicons++], cfg_diskname, cfg_disk, &p_disk, sw - 40, MENUBAR_H + 14);
	make_icon(&icons[nicons++], "Papierkorb", cfg_trash, &p_trash, sw - 40, sh - 60);

	zeit("Fenster, Symbole");
	/* take over windows that already exist */
	if (XQueryTree(dpy, root, &dw, &dw, &kids, &nk)) {
		for (i = 0; i < nk; i++) {
			XWindowAttributes wa;
			int j, ours = (kids[i] == menubar || kids[i] == menuwin || kids[i] == dialog);
			for (j = 0; j < nicons; j++)
				if (kids[i] == icons[j].win)
					ours = 1;
			if (ours || !XGetWindowAttributes(dpy, kids[i], &wa))
				continue;
			if (wa.override_redirect || wa.map_state != IsViewable)
				continue;
			manage(kids[i], &wa);
		}
		if (kids)
			XFree(kids);
	}
	update_clock(1);
	XSync(dpy, False);
	zeit("Uhr, bereit");

	while (running) {
		XEvent ev;
		Client *c;

		osd_check();
		if (!XPending(dpy)) {
			fd_set fds;
			struct timeval tv = { 2, 0 };
			if (osd_until) {
				tv.tv_sec = 0;
				tv.tv_usec = 200000;
			}
			int fd = ConnectionNumber(dpy);

			FD_ZERO(&fds);
			FD_SET(fd, &fds);
			if (select(fd + 1, &fds, NULL, NULL, &tv) == 0) {
				static int preloaded;
				if (!preloaded) {	/* first idle moment: load and keep the terminal fonts */
					char *list = strdup(cfg_preload), *f, *save = NULL;
					preloaded = 1;
					for (f = strtok_r(list, ",", &save); f; f = strtok_r(NULL, ",", &save))
						if (*trim(f))
							XLoadFont(dpy, trim(f));	/* errors go to xerror */
					XFlush(dpy);
					free(list);
				}
				update_clock(0);
				if (aboutwin)
					draw_about();
				continue;
			}
			if (!XPending(dpy))
				continue;
		}
		XNextEvent(dpy, &ev);
		switch (ev.type) {
		case MapRequest: {
			XWindowAttributes wa;
			if (find_client(ev.xmaprequest.window))
				break;
			if (!XGetWindowAttributes(dpy, ev.xmaprequest.window, &wa) ||
			    wa.override_redirect)
				break;
			manage(ev.xmaprequest.window, &wa);
			break;
		}
		case ConfigureRequest: {
			XConfigureRequestEvent *r = &ev.xconfigurerequest;
			if ((c = find_client(r->window)) && r->window == c->win) {
				if (r->value_mask & CWWidth) c->w = r->width;
				if (r->value_mask & CWHeight) c->h = r->height;
				if (r->value_mask & CWX) c->x = r->x - 1;
				if (r->value_mask & CWY) c->y = r->y - TB;
				apply_geometry(c);
				draw_frame(c);
				draw_grow(c);
			} else {
				XWindowChanges wc;
				wc.x = r->x; wc.y = r->y; wc.width = r->width; wc.height = r->height;
				wc.border_width = r->border_width; wc.sibling = r->above;
				wc.stack_mode = r->detail;
				XConfigureWindow(dpy, r->window, r->value_mask, &wc);
			}
			break;
		}
		case UnmapNotify:
			if ((c = find_client(ev.xunmap.window)) && ev.xunmap.window == c->win) {
				if (c->ignore_unmap > 0)
					c->ignore_unmap--;
				else
					unmanage(c, 0);
			}
			break;
		case DestroyNotify:
			if ((c = find_client(ev.xdestroywindow.window)) &&
			    ev.xdestroywindow.window == c->win)
				unmanage(c, 1);
			break;
		case PropertyNotify:
			if ((c = find_client(ev.xproperty.window)) && ev.xproperty.atom == XA_WM_NAME) {
				fetch_name(c);
				draw_frame(c);
				if (c == active)
					draw_menubar();
			}
			break;
		case Expose:
			handle_expose(&ev);
			break;
		case KeyPress: {
			int k = tasten_finden(keys, nkeys, &ev.xkey);
			if (k >= 0) {
				if (keys[k].action == A_BEFEHL) {
					if (keys[k].cmd)
						spawn(keys[k].cmd);
				} else {
					Item it;
					memset(&it, 0, sizeof it);
					it.action = keys[k].action;
					if (open_menu >= 0 && it.action != A_APPLEMENU)
						close_menu();
					do_item(&it);
				}
			} else if (open_menu >= 0 && XLookupKeysym(&ev.xkey, 0) == XK_Escape)
				close_menu();
			break;
		}
		case ButtonPress:
			button_press(&ev.xbutton);
			break;
		case ButtonRelease:
		case MotionNotify:
			if (open_menu >= 0)
				menu_track_event(&ev);
			break;
		}
	}

	/* give the windows back on exit */
	while (clients)
		unmanage(clients, 0);
	XSetInputFocus(dpy, PointerRoot, RevertToPointerRoot, CurrentTime);
	XCloseDisplay(dpy);
	return 0;
}
