/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * pbedit - text editor in the style of a 1990s desktop for NetBSD on the
 * PowerBook 1400. Xlib only, one window per process.
 *
 *   pbedit [-z zeile] [datei]
 *
 * Text is kept as UTF-8 lines and drawn with a fixed-width ISO 10646 font.
 * Find bar with replace / replace all, case and whole-word switches, all
 * matches highlighted; undo/redo, X clipboard (CLIPBOARD and PRIMARY),
 * go to line, line numbers, auto indent. Keys can be rebound in ~/.pbeditrc
 * ("taste Strg+F = suchen", see tasten.h).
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
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "tasten.h"
#include "dateiwahl.h"

#define TOOL_H 26
#define FIND_H 50
#define STAT_H 17
#define SB 16
#define DBL_MS 450
#define FLEN 256

/* ---------- state ---------- */

typedef struct {
	char *s;
	int n, cap;
} Line;

typedef struct {
	Pixmap black, mask;
	int w, h;
} Pic;

typedef struct {		/* one-line text field */
	char s[FLEN];		/* UTF-8 */
	int n, cur, all;
} Field;

typedef struct {		/* undo record */
	int ins;		/* 1 = text was inserted at (y,x), 0 = deleted */
	int y, x;
	char *t;
	int len;
	int group;
	long id;
} Op;

static Display *dpy;
static int scr;
static Window root, win;
static GC gc;
static Pixmap bb, graypat;
static int W = 600, H = 440, bbw, bbh;
static XFontStruct *font, *nfont, *mfont;
static unsigned long c_black, c_white, c_gray, c_light;
static Cursor cur_arrow, cur_text, cur_watch;
static Atom a_protocols, a_delete, a_clipboard, a_utf8, a_targets, a_prop;
static int running = 1;
static int cw = 6, chh = 13, asc = 10;	/* mono cell */

static Line *ln;
static int nl, capl;
static int cy, cx;		/* cursor: line, byte offset */
static int ay, ax;		/* selection anchor */
static int top, left;		/* first visible line / display column */
static int want_col = -1;
static char path[PATH_MAX];
static int numbers = 0;
static int tabsize = 8;
static int autoindent = 1;

static Op *ops;
static int nops, capops, undo_pos;	/* ops[0..undo_pos) applied */
static int group_seq, typing;
static long op_id_seq, saved_id;

static int find_open, focus;	/* focus 0 text, 1 find field, 2 replace field */
static Field ffind, frepl;
static int match_case, whole_word;
static char msg[200];
static long msg_time;

static char *clip;		/* our selection contents */
static int own_clip, own_primary;

static long last_click;
static int click_count;
static int drag_kind;		/* 1 text select, 2 scroll thumb */
static int drag_off;

static char *cfg_font;

/* layout (computed in layout()) */
static int tx, ty, tw_, th_, rows, cols, gutter;

/* ---------- keys ---------- */

enum { A_NEU, A_OEFFNEN, A_SICHERN, A_SICHERN_UNTER, A_SCHLIESSEN, A_RUECKGAENGIG,
	A_WIEDERHOLEN, A_AUSSCHNEIDEN, A_KOPIEREN, A_EINFUEGEN, A_ALLES, A_SUCHEN, A_ERSETZEN,
	A_WEITER, A_ZURUECK, A_ALLE_ERSETZEN, A_GEHE_ZU, A_ZEILENNUMMERN, A_ZEILE_LOESCHEN,
	A_ZEILE_DOPPELN };
static const Aktion aktionen[] = {
	{ "neu", A_NEU, "Neues Fenster" },
	{ "oeffnen", A_OEFFNEN, "Öffnen ..." },
	{ "sichern", A_SICHERN, "Sichern" },
	{ "sichern_unter", A_SICHERN_UNTER, "Sichern unter ..." },
	{ "schliessen", A_SCHLIESSEN, "Schließen" },
	{ "rueckgaengig", A_RUECKGAENGIG, "Widerrufen" },
	{ "wiederholen", A_WIEDERHOLEN, "Wiederholen" },
	{ "ausschneiden", A_AUSSCHNEIDEN, "Ausschneiden" },
	{ "kopieren", A_KOPIEREN, "Kopieren" },
	{ "einfuegen", A_EINFUEGEN, "Einsetzen" },
	{ "alles", A_ALLES, "Alles auswählen" },
	{ "suchen", A_SUCHEN, "Suchen" },
	{ "ersetzen", A_ERSETZEN, "Suchen und Ersetzen" },
	{ "weitersuchen", A_WEITER, "Weitersuchen" },
	{ "rueckwaerts", A_ZURUECK, "Rückwärts suchen" },
	{ "alle_ersetzen", A_ALLE_ERSETZEN, "Alle ersetzen" },
	{ "gehe_zu", A_GEHE_ZU, "Gehe zu Zeile ..." },
	{ "zeilennummern", A_ZEILENNUMMERN, "Zeilennummern" },
	{ "zeile_loeschen", A_ZEILE_LOESCHEN, "Zeile löschen" },
	{ "zeile_doppeln", A_ZEILE_DOPPELN, "Zeile verdoppeln" },
	{ NULL, 0, NULL }
};
static Binding keys[TASTEN_MAX];
static int nkeys;

static void
default_keys(void)
{
	static const struct { const char *k; int a; } d[] = {
		{ "Strg+N", A_NEU }, { "Strg+O", A_OEFFNEN }, { "Strg+S", A_SICHERN },
		{ "Strg+Umschalt+S", A_SICHERN_UNTER }, { "Strg+W", A_SCHLIESSEN }, { "Strg+Q", A_SCHLIESSEN },
		{ "Strg+Z", A_RUECKGAENGIG }, { "Strg+Y", A_WIEDERHOLEN }, { "Strg+Umschalt+Z", A_WIEDERHOLEN },
		{ "Strg+X", A_AUSSCHNEIDEN }, { "Strg+C", A_KOPIEREN }, { "Strg+V", A_EINFUEGEN },
		{ "Strg+A", A_ALLES }, { "Strg+F", A_SUCHEN }, { "Strg+R", A_ERSETZEN }, { "Strg+H", A_ERSETZEN },
		{ "F3", A_WEITER }, { "Strg+G", A_WEITER }, { "Umschalt+F3", A_ZURUECK },
		{ "Strg+Umschalt+G", A_ZURUECK }, { "Strg+Umschalt+R", A_ALLE_ERSETZEN }, { "Strg+L", A_GEHE_ZU },
		{ "Alt+N", A_ZEILENNUMMERN }, { "Strg+K", A_ZEILE_LOESCHEN }, { "Strg+D", A_ZEILE_DOPPELN },
		{ NULL, 0 }
	};
	int i;

	for (i = 0; d[i].k; i++)
		tasten_vorgabe(keys, &nkeys, d[i].k, d[i].a);
}

static const char *
akt_label(int a)
{
	int k;

	for (k = 0; aktionen[k].name; k++)
		if (aktionen[k].id == a)
			return aktionen[k].label;
	return "";
}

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

static const char *
L(const char *s)
{
	static char buf[8][512];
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
set_msg(const char *m)
{
	snprintf(msg, sizeof msg, "%s", m);
	msg_time = now_ms();
}

/* UTF-8 */
static int
u8next(const char *s, int n, int i)
{
	if (i >= n)
		return n;
	i++;
	while (i < n && ((unsigned char)s[i] & 0xc0) == 0x80)
		i++;
	return i;
}

static int
u8prev(const char *s, int i)
{
	if (i <= 0)
		return 0;
	i--;
	while (i > 0 && ((unsigned char)s[i] & 0xc0) == 0x80)
		i--;
	return i;
}

/* decode one code point at s[i]; returns it and advances *i */
static unsigned
u8get(const char *s, int n, int *i)
{
	const unsigned char *u = (const unsigned char *)s + *i;
	unsigned c = u[0];
	int l = 1;

	if (c >= 0xf0 && *i + 3 < n) {
		c = ((c & 7) << 18) | ((u[1] & 63) << 12) | ((u[2] & 63) << 6) | (u[3] & 63);
		l = 4;
	} else if (c >= 0xe0 && *i + 2 < n) {
		c = ((c & 15) << 12) | ((u[1] & 63) << 6) | (u[2] & 63);
		l = 3;
	} else if (c >= 0xc0 && *i + 1 < n) {
		c = ((c & 31) << 6) | (u[1] & 63);
		l = 2;
	}
	if (*i + l > n)
		l = n - *i;
	*i += l;
	return c;
}

static int
u8put(char *o, unsigned c)
{
	if (c < 0x80) {
		o[0] = c;
		return 1;
	}
	if (c < 0x800) {
		o[0] = 0xc0 | (c >> 6);
		o[1] = 0x80 | (c & 63);
		return 2;
	}
	if (c < 0x10000) {
		o[0] = 0xe0 | (c >> 12);
		o[1] = 0x80 | ((c >> 6) & 63);
		o[2] = 0x80 | (c & 63);
		return 3;
	}
	o[0] = 0xf0 | (c >> 18);
	o[1] = 0x80 | ((c >> 12) & 63);
	o[2] = 0x80 | ((c >> 6) & 63);
	o[3] = 0x80 | (c & 63);
	return 4;
}

/* Latin-1 -> UTF-8 (for pasted STRING data) */
static char *
latin1_to_u8(const char *s, int n, int *outn)
{
	char *o = malloc(n * 2 + 1);
	int i, k = 0;

	for (i = 0; i < n; i++)
		k += u8put(o + k, (unsigned char)s[i]);
	o[k] = 0;
	*outn = k;
	return o;
}

/* display column of byte offset x in line y */
static int
col_of(int y, int x)
{
	Line *l = &ln[y];
	int i = 0, c = 0;

	while (i < x && i < l->n) {
		if (l->s[i] == '\t') {
			c = (c / tabsize + 1) * tabsize;
			i++;
		} else {
			c++;
			i = u8next(l->s, l->n, i);
		}
	}
	return c;
}

/* byte offset closest to display column col */
static int
x_of_col(int y, int col)
{
	Line *l = &ln[y];
	int i = 0, c = 0;

	while (i < l->n) {
		int nc = l->s[i] == '\t' ? (c / tabsize + 1) * tabsize : c + 1;
		if (nc > col) {
			if (col - c > nc - col)
				i = u8next(l->s, l->n, i);
			break;
		}
		c = nc;
		i = u8next(l->s, l->n, i);
	}
	return i;
}

/* ---------- buffer ---------- */

static void
line_reserve(Line *l, int n)
{
	if (n + 1 > l->cap) {
		l->cap = (n + 1) * 3 / 2 + 16;
		l->s = realloc(l->s, l->cap);
	}
}

static void
lines_insert(int at, int cnt)
{
	if (nl + cnt > capl) {
		capl = (nl + cnt) * 3 / 2 + 64;
		ln = realloc(ln, capl * sizeof *ln);
	}
	memmove(&ln[at + cnt], &ln[at], (nl - at) * sizeof *ln);
	memset(&ln[at], 0, cnt * sizeof *ln);
	nl += cnt;
}

static void
lines_remove(int at, int cnt)
{
	int i;

	for (i = at; i < at + cnt; i++)
		free(ln[i].s);
	memmove(&ln[at], &ln[at + cnt], (nl - at - cnt) * sizeof *ln);
	nl -= cnt;
}

static void
clear_buffer(void)
{
	while (nl)
		lines_remove(nl - 1, 1);
	lines_insert(0, 1);
	cy = cx = ay = ax = top = left = 0;
}

/* raw insert without undo; returns end position */
static void
raw_insert(int y, int x, const char *t, int len, int *ey, int *ex)
{
	Line *l = &ln[y];
	const char *nlp = memchr(t, '\n', len);

	if (!nlp) {
		line_reserve(l, l->n + len);
		memmove(l->s + x + len, l->s + x, l->n - x);
		memcpy(l->s + x, t, len);
		l->n += len;
		*ey = y;
		*ex = x + len;
		return;
	}
	{
		/* split: head + first part | middle lines | last part + tail */
		int taillen = l->n - x;
		char *tail = malloc(taillen + 1);
		const char *p = t, *end = t + len;
		int yy = y;

		memcpy(tail, l->s + x, taillen);
		l->n = x;
		while (p < end) {
			const char *q = memchr(p, '\n', end - p);
			int seg = q ? q - p : end - p;
			Line *cl = &ln[yy];
			line_reserve(cl, cl->n + seg);
			memcpy(cl->s + cl->n, p, seg);
			cl->n += seg;
			if (!q) {
				p = end;
				break;
			}
			p = q + 1;
			lines_insert(yy + 1, 1);
			yy++;
		}
		*ey = yy;
		*ex = ln[yy].n;
		line_reserve(&ln[yy], ln[yy].n + taillen);
		memcpy(ln[yy].s + ln[yy].n, tail, taillen);
		ln[yy].n += taillen;
		free(tail);
	}
}

static void
order(int *y1, int *x1, int *y2, int *x2)
{
	if (*y1 > *y2 || (*y1 == *y2 && *x1 > *x2)) {
		int t;
		t = *y1; *y1 = *y2; *y2 = t;
		t = *x1; *x1 = *x2; *x2 = t;
	}
}

static char *
get_text(int y1, int x1, int y2, int x2, int *outlen)
{
	int n = 0, y, k = 0;
	char *o;

	order(&y1, &x1, &y2, &x2);
	for (y = y1; y <= y2; y++)
		n += ln[y].n + 1;
	o = malloc(n + 1);
	for (y = y1; y <= y2; y++) {
		int a = y == y1 ? x1 : 0, b = y == y2 ? x2 : ln[y].n;
		memcpy(o + k, ln[y].s + a, b - a);
		k += b - a;
		if (y != y2)
			o[k++] = '\n';
	}
	o[k] = 0;
	*outlen = k;
	return o;
}

static void
raw_delete(int y1, int x1, int y2, int x2)
{
	order(&y1, &x1, &y2, &x2);
	if (y1 == y2) {
		Line *l = &ln[y1];
		memmove(l->s + x1, l->s + x2, l->n - x2);
		l->n -= x2 - x1;
		return;
	}
	{
		Line *a = &ln[y1], *b = &ln[y2];
		int tl = b->n - x2;
		line_reserve(a, x1 + tl);
		memcpy(a->s + x1, b->s + x2, tl);
		a->n = x1 + tl;
		lines_remove(y1 + 1, y2 - y1);
	}
}

/* ---------- undo ---------- */

/* position after text t inserted at (y,x) */
static void
end_pos(int y, int x, const char *t, int len, int *ey, int *ex)
{
	int i;

	for (i = 0; i < len; i++)
		if (t[i] == '\n') {
			y++;
			x = 0;
		} else
			x++;
	*ey = y;
	*ex = x;
}

static void
push_op(int ins, int y, int x, const char *t, int len)
{
	int i;

	for (i = undo_pos; i < nops; i++)
		free(ops[i].t);
	nops = undo_pos;
	/* merge plain typing into the previous insert */
	if (ins && typing && nops > 0 && ops[nops - 1].ins && ops[nops - 1].group == group_seq &&
	    !memchr(t, '\n', len) && !memchr(ops[nops - 1].t, '\n', ops[nops - 1].len) &&
	    ops[nops - 1].y == y && ops[nops - 1].x + ops[nops - 1].len == x) {
		Op *o = &ops[nops - 1];
		o->t = realloc(o->t, o->len + len + 1);
		memcpy(o->t + o->len, t, len);
		o->len += len;
		o->id = ++op_id_seq;
		return;
	}
	if (nops == capops) {
		capops = capops * 2 + 32;
		ops = realloc(ops, capops * sizeof *ops);
	}
	ops[nops].ins = ins;
	ops[nops].y = y;
	ops[nops].x = x;
	ops[nops].t = malloc(len + 1);
	memcpy(ops[nops].t, t, len);
	ops[nops].len = len;
	ops[nops].group = group_seq;
	ops[nops].id = ++op_id_seq;
	nops++;
	undo_pos = nops;
}

static long
cur_id(void)
{
	return undo_pos ? ops[undo_pos - 1].id : 0;
}

static int
modified(void)
{
	return cur_id() != saved_id;
}

static void
new_group(void)
{
	group_seq++;
	typing = 0;
}

/* editing with undo */
static void
ins_text(const char *t, int len)
{
	int ey, ex;

	if (len <= 0)
		return;
	push_op(1, cy, cx, t, len);
	raw_insert(cy, cx, t, len, &ey, &ex);
	cy = ay = ey;
	cx = ax = ex;
	want_col = -1;
}

static void
del_range(int y1, int x1, int y2, int x2)
{
	char *t;
	int n;

	order(&y1, &x1, &y2, &x2);
	if (y1 == y2 && x1 == x2)
		return;
	t = get_text(y1, x1, y2, x2, &n);
	push_op(0, y1, x1, t, n);
	free(t);
	raw_delete(y1, x1, y2, x2);
	cy = ay = y1;
	cx = ax = x1;
	want_col = -1;
}

static int
has_sel(void)
{
	return cy != ay || cx != ax;
}

static void
del_sel(void)
{
	if (has_sel())
		del_range(ay, ax, cy, cx);
}

static void
undo(int redo)
{
	int g;

	typing = 0;
	if (!redo) {
		if (!undo_pos) {
			set_msg("Nichts zu widerrufen");
			return;
		}
		g = ops[undo_pos - 1].group;
		while (undo_pos > 0 && ops[undo_pos - 1].group == g) {
			Op *o = &ops[--undo_pos];
			int ey, ex;
			if (o->ins) {
				end_pos(o->y, o->x, o->t, o->len, &ey, &ex);
				raw_delete(o->y, o->x, ey, ex);
				cy = ay = o->y;
				cx = ax = o->x;
			} else {
				raw_insert(o->y, o->x, o->t, o->len, &ey, &ex);
				ay = o->y;
				ax = o->x;
				cy = ey;
				cx = ex;
			}
		}
	} else {
		if (undo_pos == nops) {
			set_msg("Nichts zu wiederholen");
			return;
		}
		g = ops[undo_pos].group;
		while (undo_pos < nops && ops[undo_pos].group == g) {
			Op *o = &ops[undo_pos++];
			int ey, ex;
			if (o->ins) {
				raw_insert(o->y, o->x, o->t, o->len, &ey, &ex);
				cy = ay = ey;
				cx = ax = ex;
			} else {
				end_pos(o->y, o->x, o->t, o->len, &ey, &ex);
				raw_delete(o->y, o->x, ey, ex);
				cy = ay = o->y;
				cx = ax = o->x;
			}
		}
	}
	want_col = -1;
}

/* ---------- file ---------- */

static const char *
base_name(void)
{
	const char *b;

	if (!*path)
		return "Ohne Titel";
	b = strrchr(path, '/');
	return b ? b + 1 : path;
}

static void
set_title(void)
{
	char t[PATH_MAX + 16];

	snprintf(t, sizeof t, "%s%s", modified() ? "*" : "", L(base_name()));
	XStoreName(dpy, win, t);
}

static int
load_file(const char *p)
{
	int fd = open(p, O_RDONLY), n = 0, cap = 0, r, i;
	char *buf = NULL;
	struct stat st;

	if (fd < 0)
		return -1;
	if (fstat(fd, &st) == 0 && S_ISDIR(st.st_mode)) {
		close(fd);
		errno = EISDIR;
		return -1;
	}
	for (;;) {
		if (n + 65536 > cap) {
			cap = cap * 2 + 65536;
			buf = realloc(buf, cap);
		}
		r = read(fd, buf + n, cap - n);
		if (r <= 0)
			break;
		n += r;
	}
	close(fd);
	clear_buffer();
	{
		int start = 0, y = 0;
		for (i = 0; i <= n; i++)
			if (i == n || buf[i] == '\n') {
				Line *l;
				if (y > 0)
					lines_insert(y, 1);
				l = &ln[y];
				line_reserve(l, i - start);
				memcpy(l->s, buf + start, i - start);
				l->n = i - start;
				start = i + 1;
				y++;
			}
	}
	free(buf);
	for (i = 0; i < nops; i++)
		free(ops[i].t);
	nops = undo_pos = 0;
	saved_id = 0;
	if (p != path)
		snprintf(path, sizeof path, "%s", p);
	return 0;
}

static int
save_file(const char *p)
{
	char tmp[PATH_MAX + 8];
	struct stat st;
	int fd, y, ok = 1, mode = 0644;

	if (stat(p, &st) == 0)
		mode = st.st_mode & 07777;
	snprintf(tmp, sizeof tmp, "%s.pbtmp", p);
	fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, mode);
	if (fd < 0) {
		/* directory not writable: write in place */
		fd = open(p, O_WRONLY | O_CREAT | O_TRUNC, mode);
		if (fd < 0)
			return -1;
		tmp[0] = 0;
	}
	for (y = 0; y < nl && ok; y++) {
		if (ln[y].n && write(fd, ln[y].s, ln[y].n) != ln[y].n)
			ok = 0;
		if (y < nl - 1 && write(fd, "\n", 1) != 1)
			ok = 0;
	}
	if (close(fd) < 0)
		ok = 0;
	if (!ok) {
		if (tmp[0])
			unlink(tmp);
		return -1;
	}
	if (tmp[0] && rename(tmp, p) < 0) {
		unlink(tmp);
		return -1;
	}
	if (p != path)
		snprintf(path, sizeof path, "%s", p);
	saved_id = cur_id();
	return 0;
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

/* toolbar */
enum { B_NEU, B_OEFFNEN, B_SICHERN, B_UNDO, B_REDO, B_CUT, B_COPY, B_PASTE, B_FIND, B_NUM, B_N };
static const int btn_action[B_N] = { A_NEU, A_OEFFNEN, A_SICHERN, A_RUECKGAENGIG, A_WIEDERHOLEN,
	A_AUSSCHNEIDEN, A_KOPIEREN, A_EINFUEGEN, A_SUCHEN, A_ZEILENNUMMERN };
static struct { int x, w; } btn[B_N];
static int hover_btn = -1, press_btn = -1;
static Pic p_tb[B_N];
static const char *pt[B_N][14] = {
	{ " #######      ",
	  " #     ##     ",
	  " #     # #    ",
	  " #     ####   ",
	  " #        #   ",
	  " #   #    #   ",
	  " #   #    #   ",
	  " # #####  #   ",
	  " #   #    #   ",
	  " #   #    #   ",
	  " #        #   ",
	  " ##########   ", NULL },
	{ "         ###  ",
	  "  ###    # ## ",
	  " #   #     ## ",
	  " ######## ### ",
	  " #       #    ",
	  " #  ##########",
	  " # #        # ",
	  " # #       #  ",
	  " ##       #   ",
	  " ##      #    ",
	  " #########    ", NULL },
	{ " ############ ",
	  " # #      # # ",
	  " # #      # # ",
	  " # #      # # ",
	  " # ######## # ",
	  " #          # ",
	  " #  ######  # ",
	  " #  #  # #  # ",
	  " #  #  # #  # ",
	  " #  #  # #  # ",
	  "  ########### ", NULL },
	{ "              ",
	  "   #          ",
	  "  ##          ",
	  " ########     ",
	  "  ##     ##   ",
	  "   #      #   ",
	  "          #   ",
	  "          #   ",
	  "         #    ",
	  "     ####     ", NULL },
	{ "              ",
	  "          #   ",
	  "          ##  ",
	  "     ######## ",
	  "    ##     ## ",
	  "    #      #  ",
	  "    #         ",
	  "    #         ",
	  "     #        ",
	  "      ####    ", NULL },
	{ "  #       #   ",
	  "  #       #   ",
	  "   #     #    ",
	  "   #     #    ",
	  "    #   #     ",
	  "     # #      ",
	  "      #       ",
	  "    ## ##     ",
	  "  ##  #  ##   ",
	  " #  #   #  #  ",
	  " #  #   #  #  ",
	  "  ##     ##   ", NULL },
	{ " ######       ",
	  " #    #       ",
	  " # ##########  ",
	  " # #        # ",
	  " # # ###### # ",
	  " # #        # ",
	  " ### ###### # ",
	  "   #        # ",
	  "   # ###### # ",
	  "   #        # ",
	  "   ########## ", NULL },
	{ "    ####      ",
	  " ###    ###   ",
	  " # ###### #   ",
	  " #        #   ",
	  " # ###### #   ",
	  " #        #   ",
	  " # ###### #   ",
	  " #        #   ",
	  " # ####   #   ",
	  " #        #   ",
	  " ##########   ", NULL },
	{ "   ####       ",
	  "  #    #      ",
	  " #      #     ",
	  " #      #     ",
	  " #      #     ",
	  " #      #     ",
	  "  #    #      ",
	  "   #####      ",
	  "       ###    ",
	  "        ###   ",
	  "         ###  ",
	  "          ##  ", NULL },
	{ "  #           ",
	  " ##   ####### ",
	  "  #           ",
	  "  #   ####### ",
	  " ###          ",
	  "              ",
	  " ##   ####### ",
	  "   #          ",
	  "  #   ####### ",
	  " #            ",
	  " ###  ####### ", NULL },
};

static void
draw_toolbar(void)
{
	int x = 8, i;

	fillr(0, 0, W, TOOL_H, c_white);
	for (i = 0; i < B_N; i++) {
		int on = (i == B_FIND && find_open) || (i == B_NUM && numbers) || i == press_btn;
		int dis = (i == B_UNDO && !undo_pos) || (i == B_REDO && undo_pos == nops) ||
		    ((i == B_CUT || i == B_COPY) && !has_sel());
		if (i == B_UNDO || i == B_CUT || i == B_FIND)
			x += 12;
		btn[i].x = x;
		btn[i].w = 30;
		roundbox(x, 3, 30, 20, 4, c_white, on);
		drawpic(&p_tb[i], x + 8, 7, on);
		if (dis) {	/* grey out: white dither over the pictogram */
			XSetFillStyle(dpy, gc, FillStippled);
			XSetStipple(dpy, gc, graypat);
			fg(c_white);
			XFillRectangle(dpy, bb, gc, x + 6, 5, 18, 16);
			XSetFillStyle(dpy, gc, FillSolid);
		}
		x += 33;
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
layout(void)
{
	int digits = 1, n = nl;

	while (n >= 10) {
		digits++;
		n /= 10;
	}
	if (digits < 3)
		digits = 3;
	gutter = numbers ? (digits + 1) * cw + 4 : 0;
	tx = 4 + gutter;
	ty = TOOL_H + 2;
	tw_ = W - SB - tx - 2;
	th_ = H - STAT_H - ty - (find_open ? FIND_H : 0);
	rows = th_ / chh;
	if (rows < 1)
		rows = 1;
	cols = tw_ / cw;
	if (cols < 1)
		cols = 1;
}

/* cursor visible */
static void
scroll_to_cursor(void)
{
	int c;

	layout();
	if (cy < top)
		top = cy;
	if (cy >= top + rows)
		top = cy - rows + 1;
	c = col_of(cy, cx);
	if (c < left)
		left = c > 8 ? c - 8 : 0;
	if (c >= left + cols)
		left = c - cols + 8;
	if (left < 0)
		left = 0;
}

static void
clamp_top(void)
{
	layout();
	if (top > nl - rows)
		top = nl - rows;
	if (top < 0)
		top = 0;
}

/* search helpers */
static int
is_word(unsigned char c)
{
	return isalnum(c) || c == '_' || c >= 0x80;
}

/* does the pattern (UTF-8) match at s[i]? */
static int
match_at(const char *s, int n, int i, const char *pat, int pn)
{
	int k;

	if (i + pn > n)
		return 0;
	if (match_case) {
		if (memcmp(s + i, pat, pn))
			return 0;
	} else
		for (k = 0; k < pn; k++)
			if (tolower((unsigned char)s[i + k]) != tolower((unsigned char)pat[k]))
				return 0;
	if (whole_word) {
		if (i > 0 && is_word(s[i - 1]) && is_word(pat[0]))
			return 0;
		if (i + pn < n && is_word(s[i + pn]) && is_word(pat[pn - 1]))
			return 0;
	}
	return 1;
}

static int mark[4096];

/* draw one text line at screen row r */
static void
draw_line(int y, int r)
{
	Line *l = &ln[y];
	static XChar2b ch[1024];
	int py = ty + r * chh, i = 0, c = 0, sy1 = ay, sx1 = ax, sy2 = cy, sx2 = cx, k;
	int ncell = cols + 1 > 1000 ? 1000 : cols + 1;
	int selfrom = -1, selto = -1;	/* display columns */

	order(&sy1, &sx1, &sy2, &sx2);
	/* matches of the find text in this line */
	memset(mark, 0, sizeof(int) * (ncell + 1));
	if (find_open && ffind.n > 0) {
		int j;
		for (j = 0; j + ffind.n <= l->n; j++)
			if (match_at(l->s, l->n, j, ffind.s, ffind.n)) {
				int a = col_of(y, j) - left, b = col_of(y, j + ffind.n) - left, q;
				for (q = a < 0 ? 0 : a; q < b && q <= ncell; q++)
					mark[q] = 1;
				j += ffind.n - 1;
			}
	}
	if (has_sel() && y >= sy1 && y <= sy2) {
		selfrom = y == sy1 ? col_of(y, sx1) : 0;
		selto = y == sy2 ? col_of(y, sx2) : 1 << 20;
		if (y != sy2)
			selto = col_of(y, l->n) + 1;	/* include the line end */
	}
	/* cells */
	for (k = 0; k < ncell; k++) {
		ch[k].byte1 = 0;
		ch[k].byte2 = ' ';
	}
	while (i < l->n && c < left + ncell) {
		if (l->s[i] == '\t') {
			int nc = (c / tabsize + 1) * tabsize;
			i++;
			c = nc;
		} else {
			unsigned u = u8get(l->s, l->n, &i);
			if (c >= left) {
				if (u < 0x20)
					u = '?';
				ch[c - left].byte1 = u > 0xffff ? 0 : u >> 8;
				ch[c - left].byte2 = u > 0xffff ? '?' : u & 0xff;
			}
			c++;
		}
	}
	XSetFont(dpy, gc, mfont->fid);
	/* runs: 0 plain, 1 match, 2 selected */
	k = 0;
	while (k < ncell) {
		int col = left + k, st, e = k;
		st = (col >= selfrom && col < selto) ? 2 : mark[k] ? 1 : 0;
		while (e < ncell) {
			int c2 = left + e, s2 = (c2 >= selfrom && c2 < selto) ? 2 : mark[e] ? 1 : 0;
			if (s2 != st)
				break;
			e++;
		}
		if (st == 2)
			fillr(tx + k * cw, py, (e - k) * cw, chh, c_black);
		else if (st == 1)
			fillr(tx + k * cw, py, (e - k) * cw, chh, c_light);
		fg(st == 2 ? c_white : c_black);
		XDrawString16(dpy, bb, gc, tx + k * cw, py + asc, ch + k, e - k);
		k = e;
	}
	/* cursor */
	if (y == cy && focus == 0) {
		int cc = col_of(cy, cx) - left;
		if (cc >= 0 && cc <= cols) {
			int inside = (left + cc >= selfrom && left + cc < selto);
			fillr(tx + cc * cw - 1, py, 2, chh, inside ? c_white : c_black);
		}
	}
	if (numbers) {
		char b[16];
		snprintf(b, sizeof b, "%*d", gutter / cw - 1, y + 1);
		XSetFont(dpy, gc, mfont->fid);
		fg(y == cy ? c_black : c_gray);
		XDrawString(dpy, bb, gc, 2, py + asc, b, strlen(b));
	}
}

static void
draw_sb(int x, int y, int h, int total, int vis, int pos)
{
	int th, tyy, track = h - 2 * SB;

	fillr(x, y, SB, h, c_white);
	rectr(x, y, SB, h, c_black);
	rectr(x, y, SB, SB, c_black);
	rectr(x, y + h - SB, SB, SB, c_black);
	{
		XPoint up[3] = { { x + 8, y + 4 }, { x + 3, y + 10 }, { x + 13, y + 10 } };
		XPoint dn[3] = { { x + 8, y + h - 5 }, { x + 3, y + h - 11 }, { x + 13, y + h - 11 } };
		fg(total > vis ? c_black : c_gray);
		XFillPolygon(dpy, bb, gc, up, 3, Convex, CoordModeOrigin);
		XFillPolygon(dpy, bb, gc, dn, 3, Convex, CoordModeOrigin);
	}
	if (total <= vis || track < 10)
		return;
	fillgray(x + 1, y + SB, SB - 2, track);
	th = 16;
	tyy = y + SB + (int)((double)pos / (total - vis) * (track - th));
	fillr(x + 1, tyy, SB - 2, th, c_white);
	rectr(x, tyy, SB, th, c_black);
}

/* find bar geometry */
#define FB_LABW 64
static int fb_fx, fb_fw, fb_prev, fb_next, fb_case, fb_word, fb_repl, fb_all, fb_close;

static void
draw_field(Field *f, int x, int y, int w, int active)
{
	char *t, *lat;
	int curx;

	fillr(x, y, w, 18, c_white);
	rectr(x, y, w, 18, c_black);
	if (active)
		rectr(x + 1, y + 1, w - 2, 16, c_black);
	lat = latin1(f->s);
	t = lat;
	/* keep the cursor visible: drop characters from the left */
	{
		char *cur = latin1(f->s);
		{
			char save = f->s[f->cur];
			f->s[f->cur] = 0;
			free(cur);
			cur = latin1(f->s);
			f->s[f->cur] = save;
		}
		curx = tw(nfont, cur);
		while (curx > w - 12 && *t) {
			curx -= XTextWidth(nfont, t, 1);
			t++;
		}
		free(cur);
	}
	if (active && f->all && f->n) {
		fillr(x + 4, y + 3, tw(nfont, t) + 1, 13, c_black);
		text(nfont, x + 4, y + 14, t, c_white);
	} else
		text(nfont, x + 4, y + 14, t, c_black);
	if (active && !f->all)
		line(x + 4 + curx, y + 3, x + 4 + curx, y + 15, c_black);
	free(lat);
}

static void
checkbox(int x, int y, int on, const char *label)
{
	fillr(x, y, 12, 12, c_white);
	rectr(x, y, 12, 12, c_black);
	if (on) {
		line(x + 2, y + 2, x + 9, y + 9, c_black);
		line(x + 9, y + 2, x + 2, y + 9, c_black);
	}
	text(nfont, x + 17, y + 11, L(label), c_black);
}

static void
draw_findbar(void)
{
	int y = H - STAT_H - FIND_H, x;
	const char *b;

	fillr(0, y, W, FIND_H, c_white);
	line(0, y, W, y, c_black);
	line(0, y + 1, W, y + 1, c_black);
	text(font, 8, y + 18, "Suchen:", c_black);
	text(font, 8, y + 41, "Ersetzen:", c_black);
	fb_fx = FB_LABW + 8;
	fb_fw = W / 3;
	if (fb_fw < 140)
		fb_fw = 140;
	draw_field(&ffind, fb_fx, y + 5, fb_fw, focus == 1);
	draw_field(&frepl, fb_fx, y + 28, fb_fw, focus == 2);
	x = fb_fx + fb_fw + 8;
	fb_prev = x;
	roundbox(x, y + 5, 24, 18, 4, c_white, 0);
	{
		XPoint a[3] = { { x + 8, y + 14 }, { x + 15, y + 9 }, { x + 15, y + 19 } };
		fg(c_black);
		XFillPolygon(dpy, bb, gc, a, 3, Convex, CoordModeOrigin);
	}
	x += 28;
	fb_next = x;
	roundbox(x, y + 5, 24, 18, 4, c_white, 0);
	{
		XPoint a[3] = { { x + 16, y + 14 }, { x + 9, y + 9 }, { x + 9, y + 19 } };
		fg(c_black);
		XFillPolygon(dpy, bb, gc, a, 3, Convex, CoordModeOrigin);
	}
	x += 34;
	fb_case = x;
	checkbox(x, y + 8, match_case, "Groß/klein");
	x += 17 + tw(nfont, L("Groß/klein")) + 14;
	fb_word = x;
	checkbox(x, y + 8, whole_word, "Ganzes Wort");
	/* replace buttons */
	x = fb_fx + fb_fw + 8;
	fb_repl = x;
	b = "Ersetzen";
	roundbox(x, y + 28, tw(nfont, b) + 16, 18, 4, c_white, 0);
	text(nfont, x + 8, y + 41, b, c_black);
	x += tw(nfont, b) + 22;
	fb_all = x;
	b = "Alle ersetzen";
	roundbox(x, y + 28, tw(nfont, b) + 16, 18, 4, c_white, 0);
	text(nfont, x + 8, y + 41, b, c_black);
	/* close box */
	fb_close = W - 20;
	rectr(fb_close, y + 6, 12, 12, c_black);
	line(fb_close + 3, y + 9, fb_close + 8, y + 14, c_black);
	line(fb_close + 8, y + 9, fb_close + 3, y + 14, c_black);
}

static void
draw_status(void)
{
	int y = H - STAT_H;
	char b[300], r[100];

	fillr(0, y, W, STAT_H, c_white);
	line(0, y, W, y, c_black);
	if (hover_btn >= 0) {
		const char *kn = tasten_fuer(keys, nkeys, btn_action[hover_btn]);
		if (*kn)
			snprintf(b, sizeof b, "%s  (%s)", L(akt_label(btn_action[hover_btn])), L(kn));
		else
			snprintf(b, sizeof b, "%s", L(akt_label(btn_action[hover_btn])));
	} else if (*msg && now_ms() - msg_time < 4000)
		snprintf(b, sizeof b, "%s", L(msg));
	else
		snprintf(b, sizeof b, "%s", L(*path ? path : "Ohne Titel"));
	text(nfont, 8, y + 13, b, c_black);
	snprintf(r, sizeof r, "%sZeile %d, Spalte %d   %d Zeilen", modified() ? L("geändert   ") : "",
	    cy + 1, col_of(cy, cx) + 1, nl);
	fillr(W - tw(nfont, r) - 30, y + 1, tw(nfont, r) + 30, STAT_H - 1, c_white);
	text(nfont, W - tw(nfont, r) - 22, y + 13, r, c_black);
	/* grow box area */
	rectr(W - SB, y, SB, STAT_H, c_black);
}

static void
redraw(void)
{
	int r;

	if (W != bbw || H != bbh) {
		if (bb)
			XFreePixmap(dpy, bb);
		bb = XCreatePixmap(dpy, win, W, H, DefaultDepth(dpy, scr));
		bbw = W;
		bbh = H;
	}
	layout();
	fillr(0, 0, W, H, c_white);
	for (r = 0; r < rows && top + r < nl; r++)
		draw_line(top + r, r);
	if (numbers)
		line(gutter, ty - 2, gutter, ty + th_, c_gray);
	draw_toolbar();
	draw_sb(W - SB, TOOL_H - 1, H - STAT_H - TOOL_H + 1 - (find_open ? FIND_H : 0), nl, rows, top);
	if (find_open)
		draw_findbar();
	draw_status();
	XCopyArea(dpy, bb, win, gc, 0, 0, W, H, 0, 0);
	set_title();
}

/* ---------- clipboard ---------- */

static void
own_selection(Atom which)
{
	int n;

	if (!has_sel())
		return;
	free(clip);
	clip = get_text(ay, ax, cy, cx, &n);
	XSetSelectionOwner(dpy, which, win, CurrentTime);
	if (which == a_clipboard)
		own_clip = 1;
	else
		own_primary = 1;
}

static void
selection_request(XSelectionRequestEvent *r)
{
	XSelectionEvent ev;

	memset(&ev, 0, sizeof ev);
	ev.type = SelectionNotify;
	ev.requestor = r->requestor;
	ev.selection = r->selection;
	ev.target = r->target;
	ev.time = r->time;
	ev.property = None;
	if (clip) {
		Atom prop = r->property != None ? r->property : r->target;
		if (r->target == a_targets) {
			Atom t[3] = { a_targets, a_utf8, XA_STRING };
			XChangeProperty(dpy, r->requestor, prop, XA_ATOM, 32, PropModeReplace,
			    (unsigned char *)t, 3);
			ev.property = prop;
		} else if (r->target == a_utf8) {
			XChangeProperty(dpy, r->requestor, prop, a_utf8, 8, PropModeReplace,
			    (unsigned char *)clip, strlen(clip));
			ev.property = prop;
		} else if (r->target == XA_STRING) {
			char *l = latin1(clip);
			XChangeProperty(dpy, r->requestor, prop, XA_STRING, 8, PropModeReplace,
			    (unsigned char *)l, strlen(l));
			free(l);
			ev.property = prop;
		}
	}
	XSendEvent(dpy, r->requestor, False, 0, (XEvent *)&ev);
}

static void redraw(void);

/* fetch a selection and insert it at the cursor */
static void
paste(Atom which)
{
	XEvent ev;
	long t0 = now_ms();
	Atom type, target = a_utf8;
	int fmt, tries;
	unsigned long nitems, after;
	unsigned char *data = NULL;

	if (which == a_clipboard ? own_clip : own_primary) {
		if (clip) {
			new_group();
			del_sel();
			ins_text(clip, strlen(clip));
			new_group();
		}
		return;
	}
	for (tries = 0; tries < 2; tries++) {
		XConvertSelection(dpy, which, target, a_prop, win, CurrentTime);
		for (;;) {
			if (XCheckTypedWindowEvent(dpy, win, SelectionNotify, &ev))
				break;
			if (now_ms() - t0 > 1500)
				return;
			usleep(10000);
		}
		if (ev.xselection.property != None)
			break;
		target = XA_STRING;
	}
	if (ev.xselection.property == None)
		return;
	if (XGetWindowProperty(dpy, win, a_prop, 0, 1 << 22, True, AnyPropertyType, &type, &fmt,
	    &nitems, &after, &data) != Success || !data)
		return;
	if (fmt == 8 && nitems) {
		char *t = (char *)data, *conv = NULL;
		int n = nitems, i, k = 0;
		if (type == XA_STRING) {
			conv = latin1_to_u8(t, n, &n);
			t = conv;
		}
		/* drop CR of CRLF */
		for (i = 0; i < n; i++)
			if (t[i] != '\r')
				t[k++] = t[i];
		new_group();
		del_sel();
		ins_text(t, k);
		new_group();
		free(conv);
	}
	XFree(data);
}

/* ---------- modal dialog ---------- */

/* returns pressed button (0..nb-1, default = nb-1), -1 = Esc. field may be NULL. */
static int
dialog(const char *msgtxt, Field *field, int complete_path, const char **btns, int nb)
{
	Window dw;
	XSetWindowAttributes sa;
	XEvent ev;
	int w = 380, h = field ? 110 : 96, res = -2, i, bx[4], bw[4];
	Pixmap save = bb;

	if (tw(font, L(msgtxt)) + 80 > w)
		w = tw(font, L(msgtxt)) + 80;
	sa.override_redirect = True;
	sa.background_pixel = c_white;
	sa.event_mask = ExposureMask | ButtonPressMask | KeyPressMask;
	{
		Window ch;
		int rx, ry;
		XTranslateCoordinates(dpy, win, root, 0, 0, &rx, &ry, &ch);
		dw = XCreateWindow(dpy, root, rx + (W - w) / 2, ry + 60, w, h, 0, CopyFromParent,
		    InputOutput, CopyFromParent, CWOverrideRedirect | CWBackPixel | CWEventMask, &sa);
	}
	XMapRaised(dpy, dw);
	bb = XCreatePixmap(dpy, dw, w, h, DefaultDepth(dpy, scr));
	XGrabKeyboard(dpy, dw, False, GrabModeAsync, GrabModeAsync, CurrentTime);
	XGrabPointer(dpy, dw, False, ButtonPressMask, GrabModeAsync, GrabModeAsync, None, cur_arrow, CurrentTime);
	if (field) {
		field->cur = field->n = strlen(field->s);
		field->all = 1;
	}
	{
		int x = w - 16;
		for (i = nb - 1; i >= 0; i--) {
			bw[i] = tw(nfont, L(btns[i])) + 24;
			if (bw[i] < 76)
				bw[i] = 76;
			x -= bw[i];
			bx[i] = x;
			x -= 12;
		}
	}
	while (res == -2) {
		/* draw */
		fillr(0, 0, w, h, c_white);
		rectr(0, 0, w, h, c_black);
		rectr(3, 3, w - 6, h - 6, c_black);
		rectr(4, 4, w - 8, h - 8, c_black);
		/* note sign */
		roundbox(16, 16, 28, 28, 4, c_white, 0);
		fillr(28, 21, 4, 4, c_black);
		fillr(28, 27, 4, 12, c_black);
		text(font, 56, 28, L(msgtxt), c_black);
		if (field)
			draw_field(field, 56, 40, w - 72, 1);
		for (i = 0; i < nb; i++) {
			int by = h - 34;
			roundbox(bx[i], by, bw[i], 20, 5, c_white, 0);
			if (i == nb - 1) {
				XSetLineAttributes(dpy, gc, 3, LineSolid, CapButt, JoinMiter);
				fg(c_black);
				XDrawArc(dpy, bb, gc, bx[i] - 4, by - 4, 14, 14, 90 * 64, 90 * 64);
				XDrawArc(dpy, bb, gc, bx[i] + bw[i] - 11, by - 4, 14, 14, 0, 90 * 64);
				XDrawArc(dpy, bb, gc, bx[i] - 4, by + 9, 14, 14, 180 * 64, 90 * 64);
				XDrawArc(dpy, bb, gc, bx[i] + bw[i] - 11, by + 9, 14, 14, 270 * 64, 90 * 64);
				XDrawLine(dpy, bb, gc, bx[i] + 3, by - 4, bx[i] + bw[i] - 4, by - 4);
				XDrawLine(dpy, bb, gc, bx[i] + 3, by + 23, bx[i] + bw[i] - 4, by + 23);
				XDrawLine(dpy, bb, gc, bx[i] - 4, by + 3, bx[i] - 4, by + 16);
				XDrawLine(dpy, bb, gc, bx[i] + bw[i] + 3, by + 3, bx[i] + bw[i] + 3, by + 16);
				XSetLineAttributes(dpy, gc, 0, LineSolid, CapButt, JoinMiter);
			}
			text(nfont, bx[i] + (bw[i] - tw(nfont, L(btns[i]))) / 2, by + 14, L(btns[i]), c_black);
		}
		XCopyArea(dpy, bb, dw, gc, 0, 0, w, h, 0, 0);
		XNextEvent(dpy, &ev);
		if (ev.type == Expose && ev.xany.window != dw) {
			if (ev.xany.window == win) {
				Pixmap t = bb;
				bb = save;
				XCopyArea(dpy, bb, win, gc, 0, 0, W, H, 0, 0);
				bb = t;
			}
		} else if (ev.type == ButtonPress && ev.xbutton.window == dw) {
			for (i = 0; i < nb; i++)
				if (ev.xbutton.x >= bx[i] && ev.xbutton.x < bx[i] + bw[i] &&
				    ev.xbutton.y >= h - 34 && ev.xbutton.y < h - 14)
					res = i;
		} else if (ev.type == KeyPress) {
			char kb[16];
			KeySym ks;
			int n = XLookupString(&ev.xkey, kb, sizeof kb, &ks, NULL);
			if (ks == XK_Escape)
				res = -1;
			else if (ks == XK_Return || ks == XK_KP_Enter)
				res = nb - 1;
			else if (field) {
				if (field->all && ((n == 1 && (unsigned char)kb[0] >= 32 && kb[0] != 127) ||
				    ks == XK_BackSpace || ks == XK_Delete)) {
					field->s[0] = 0;
					field->n = field->cur = 0;
					field->all = 0;
					if (ks == XK_BackSpace || ks == XK_Delete)
						continue;
				}
				field->all = 0;
				if (ks == XK_BackSpace && field->cur > 0) {
					int p = u8prev(field->s, field->cur);
					memmove(field->s + p, field->s + field->cur, field->n - field->cur + 1);
					field->n -= field->cur - p;
					field->cur = p;
				} else if (ks == XK_Delete && field->cur < field->n) {
					int p = u8next(field->s, field->n, field->cur);
					memmove(field->s + field->cur, field->s + p, field->n - p + 1);
					field->n -= p - field->cur;
				} else if (ks == XK_Left)
					field->cur = u8prev(field->s, field->cur);
				else if (ks == XK_Right)
					field->cur = u8next(field->s, field->n, field->cur);
				else if (ks == XK_Home)
					field->cur = 0;
				else if (ks == XK_End)
					field->cur = field->n;
				else if (ks == XK_Tab && complete_path) {
					/* complete the last path component */
					char dir[PATH_MAX], pre[NAME_MAX + 1], best[NAME_MAX + 1] = "";
					char *sl = strrchr(field->s, '/');
					DIR *d;
					struct dirent *de;
					int cnt = 0;
					if (sl) {
						snprintf(dir, sizeof dir, "%.*s", (int)(sl - field->s + 1), field->s);
						snprintf(pre, sizeof pre, "%s", sl + 1);
					} else {
						snprintf(dir, sizeof dir, ".");
						snprintf(pre, sizeof pre, "%s", field->s);
					}
					if ((d = opendir(dir))) {
						while ((de = readdir(d))) {
							if (strncmp(de->d_name, pre, strlen(pre)) || !strcmp(de->d_name, ".") ||
							    !strcmp(de->d_name, ".."))
								continue;
							if (!cnt++)
								snprintf(best, sizeof best, "%s", de->d_name);
							else {
								int q = 0;
								while (best[q] && best[q] == de->d_name[q])
									q++;
								best[q] = 0;
							}
						}
						closedir(d);
					}
					if (cnt) {
						char full[PATH_MAX];
						struct stat st;
						snprintf(full, sizeof full, "%s%s", sl ? dir : "", best);
						if (cnt == 1 && stat(full, &st) == 0 && S_ISDIR(st.st_mode))
							strncat(full, "/", sizeof full - strlen(full) - 1);
						snprintf(field->s, FLEN, "%s", full);
						field->n = field->cur = strlen(field->s);
					}
				} else if (n > 0 && (unsigned char)kb[0] >= 32 && kb[0] != 127 && !(ev.xkey.state & ControlMask)) {
					char u[8];
					int ul = 0, k;
					for (k = 0; k < n; k++)
						ul += u8put(u + ul, (unsigned char)kb[k]);
					if (field->n + ul < FLEN - 1) {
						memmove(field->s + field->cur + ul, field->s + field->cur, field->n - field->cur + 1);
						memcpy(field->s + field->cur, u, ul);
						field->n += ul;
						field->cur += ul;
					}
				}
			}
		}
	}
	XUngrabKeyboard(dpy, CurrentTime);
	XUngrabPointer(dpy, CurrentTime);
	XFreePixmap(dpy, bb);
	bb = save;
	XDestroyWindow(dpy, dw);
	XSync(dpy, False);
	return res;
}

static void
error_box(const char *what, const char *p)
{
	char m[PATH_MAX + 128];
	const char *ok[] = { "OK" };

	snprintf(m, sizeof m, "%s %s: %s", what, p, strerror(errno));
	dialog(m, NULL, 0, ok, 1);
}

/* ---------- actions ---------- */

static int do_save(int ask);
static int choose_file(int save, const char *name, char *out, size_t len);

/* returns 1 if it is fine to throw the text away */
static int
confirm_discard(void)
{
	char m[PATH_MAX + 64];
	const char *b[] = { "Nicht sichern", "Abbrechen", "Sichern" };
	int r;

	if (!modified())
		return 1;
	snprintf(m, sizeof m, "Änderungen an »%s« sichern?", base_name());
	r = dialog(m, NULL, 0, b, 3);
	if (r == 0)
		return 1;
	if (r == 2)
		return do_save(0) == 0;
	return 0;
}

static int
do_save(int ask)
{
	if (ask || !*path) {
		char fs[PATH_MAX];

		if (!choose_file(1, *path ? base_name() : "Ohne Titel.txt", fs, sizeof fs))
			return -1;
		if (access(fs, F_OK) == 0 && strcmp(fs, path)) {
			char m[PATH_MAX + 64];
			const char *b2[] = { "Abbrechen", "Ersetzen" };
			snprintf(m, sizeof m, "»%s« gibt es schon. Ersetzen?", fs);
			if (dialog(m, NULL, 0, b2, 2) != 1)
				return -1;
		}
		if (save_file(fs) < 0) {
			error_box("Sichern von", fs);
			return -1;
		}
	} else if (save_file(path) < 0) {
		error_box("Sichern von", path);
		return -1;
	}
	set_msg("Gesichert");
	return 0;
}

/* ---------- file chooser ---------- */

static void
chooser_expose(XEvent *ev)
{
	if (ev->xany.window == win)
		XCopyArea(dpy, bb, win, gc, 0, 0, W, H, 0, 0);
}

/* graphical chooser (gemeinsam/dateiwahl.h); start in the folder of the
   current file, or the working directory. 1 = chosen */
static int
choose_file(int save, const char *name, char *out, size_t len)
{
	DwUmgebung u = { dpy, win, font, nfont, c_black, c_white, c_gray, cur_arrow, chooser_expose };
	char dir[PATH_MAX], cwd[PATH_MAX];

	if (*path) {
		char *sl;
		snprintf(dir, sizeof dir, "%s", path);
		if ((sl = strrchr(dir, '/')))
			*(sl == dir ? sl + 1 : sl) = 0;
		else
			snprintf(dir, sizeof dir, "%s", getcwd(cwd, sizeof cwd) ? cwd : ".");
	} else
		snprintf(dir, sizeof dir, "%s", getcwd(cwd, sizeof cwd) ? cwd : ".");
	return dateiwahl(&u, save, dir, name, out, len);
}

static void
spawn_self(const char *arg)
{
	if (fork() == 0) {
		setsid();
		if (fork() == 0) {
			if (arg)
				execlp("pbedit", "pbedit", arg, (char *)NULL);
			else
				execlp("pbedit", "pbedit", (char *)NULL);
			_exit(127);
		}
		_exit(0);
	}
	while (waitpid(-1, NULL, WNOHANG) > 0)
		;
}

static void
do_open(void)
{
	char fs[PATH_MAX];

	if (!choose_file(0, *path ? base_name() : NULL, fs, sizeof fs))
		return;
	if (*path || modified() || nl > 1 || ln[0].n) {
		spawn_self(fs);	/* this window already has a text: new window */
		return;
	}
	if (load_file(fs) < 0) {
		if (errno == ENOENT) {
			snprintf(path, sizeof path, "%s", fs);
			set_msg("Neue Datei");
		} else
			error_box("Öffnen von", fs);
	}
}

static int
find(int dir, int wrap_msg)
{
	int y1 = ay, x1 = ax, y2 = cy, x2 = cx, y, x, k;

	if (!ffind.n)
		return 0;
	order(&y1, &x1, &y2, &x2);
	/* forward: from the selection end, backward: before the selection start */
	y = dir > 0 ? y2 : y1;
	x = dir > 0 ? x2 : x1 - 1;
	for (k = 0; k <= nl; k++) {
		Line *l = &ln[y];
		int j;
		if (dir > 0) {
			for (j = x; j + ffind.n <= l->n; j++)
				if (match_at(l->s, l->n, j, ffind.s, ffind.n))
					goto found;
		} else {
			for (j = x > l->n - ffind.n ? l->n - ffind.n : x; j >= 0; j--)
				if (match_at(l->s, l->n, j, ffind.s, ffind.n))
					goto found;
		}
		if (dir > 0) {
			y = y + 1 < nl ? y + 1 : 0;
			x = 0;
			if (y == 0 && wrap_msg)
				set_msg("Am Anfang fortgesetzt");
		} else {
			y = y > 0 ? y - 1 : nl - 1;
			x = ln[y].n;
			if (y == nl - 1 && wrap_msg)
				set_msg("Am Ende fortgesetzt");
		}
		continue;
found:
		if (dir > 0) {
			ay = y; ax = j; cy = y; cx = j + ffind.n;
		} else {
			ay = y; ax = j + ffind.n; cy = y; cx = j;
		}
		return 1;
	}
	set_msg("Nicht gefunden");
	return 0;
}

static int
sel_is_match(void)
{
	int y1 = ay, x1 = ax, y2 = cy, x2 = cx;

	if (!has_sel() || !ffind.n)
		return 0;
	order(&y1, &x1, &y2, &x2);
	return y1 == y2 && x2 - x1 == ffind.n && match_at(ln[y1].s, ln[y1].n, x1, ffind.s, ffind.n);
}

static void
replace_one(void)
{
	if (!sel_is_match()) {
		find(1, 1);
		return;
	}
	new_group();
	del_sel();
	ins_text(frepl.s, frepl.n);
	new_group();
	find(1, 1);
}

static void
replace_all(void)
{
	int y, cnt = 0;
	char m[64];

	if (!ffind.n)
		return;
	new_group();
	for (y = 0; y < nl; y++) {
		int j = 0;
		while (j + ffind.n <= ln[y].n) {
			if (match_at(ln[y].s, ln[y].n, j, ffind.s, ffind.n)) {
				cy = ay = y;
				ax = j;
				cx = j + ffind.n;
				del_sel();
				ins_text(frepl.s, frepl.n);
				j = cx;
				cnt++;
			} else
				j++;
		}
	}
	new_group();
	snprintf(m, sizeof m, cnt == 1 ? "1 Stelle ersetzt" : "%d Stellen ersetzt", cnt);
	set_msg(m);
}

static void
open_find(int replace)
{
	find_open = 1;
	focus = replace && ffind.n ? 2 : 1;
	/* selected text on one line becomes the search text */
	if (has_sel() && ay == cy && !replace) {
		int y1 = ay, x1 = ax, y2 = cy, x2 = cx, n;
		char *t;
		order(&y1, &x1, &y2, &x2);
		t = get_text(y1, x1, y2, x2, &n);
		if (n < FLEN - 1) {
			memcpy(ffind.s, t, n + 1);
			ffind.n = n;
		}
		free(t);
	}
	ffind.cur = ffind.n;
	ffind.all = 1;
	frepl.cur = frepl.n;
	frepl.all = 1;
}

static void
goto_line(void)
{
	Field f;
	const char *b[] = { "Abbrechen", "Gehe zu" };
	int n;

	memset(&f, 0, sizeof f);
	snprintf(f.s, FLEN, "%d", cy + 1);
	if (dialog("Gehe zu Zeile:", &f, 0, b, 2) != 1)
		return;
	n = atoi(f.s);
	if (n < 1)
		n = 1;
	if (n > nl)
		n = nl;
	cy = ay = n - 1;
	cx = ax = 0;
	top = cy - rows / 3;
	if (top < 0)
		top = 0;
}

static void
do_action(int a)
{
	int n;
	char *t;

	if (a != A_EINFUEGEN)
		typing = 0;
	switch (a) {
	case A_NEU: spawn_self(NULL); break;
	case A_OEFFNEN: do_open(); break;
	case A_SICHERN: do_save(0); break;
	case A_SICHERN_UNTER: do_save(1); break;
	case A_SCHLIESSEN:
		if (confirm_discard())
			running = 0;
		break;
	case A_RUECKGAENGIG: undo(0); break;
	case A_WIEDERHOLEN: undo(1); break;
	case A_AUSSCHNEIDEN:
		if (has_sel()) {
			own_selection(a_clipboard);
			new_group();
			del_sel();
			new_group();
		}
		break;
	case A_KOPIEREN:
		own_selection(a_clipboard);
		break;
	case A_EINFUEGEN: paste(a_clipboard); break;
	case A_ALLES:
		ay = ax = 0;
		cy = nl - 1;
		cx = ln[cy].n;
		own_selection(XA_PRIMARY);
		break;
	case A_SUCHEN:
		if (find_open && focus == 1)
			find_open = 0, focus = 0;
		else
			open_find(0);
		break;
	case A_ERSETZEN: open_find(1); break;
	case A_WEITER:
		if (!ffind.n)
			open_find(0);
		else
			find(1, 1);
		break;
	case A_ZURUECK: find(-1, 1); break;
	case A_ALLE_ERSETZEN: replace_all(); break;
	case A_GEHE_ZU: goto_line(); break;
	case A_ZEILENNUMMERN: numbers = !numbers; break;
	case A_ZEILE_LOESCHEN:
		new_group();
		if (cy < nl - 1)
			del_range(cy, 0, cy + 1, 0);
		else if (cy > 0)
			del_range(cy - 1, ln[cy - 1].n, cy, ln[cy].n);
		else
			del_range(0, 0, 0, ln[0].n);
		new_group();
		break;
	case A_ZEILE_DOPPELN:
		t = get_text(cy, 0, cy, ln[cy].n, &n);
		new_group();
		{
			int oy = cy, ox = cx;
			cx = ax = ln[cy].n;
			ay = cy;
			ins_text("\n", 1);
			ins_text(t, n);
			cy = ay = oy + 1;
			cx = ax = ox;
		}
		new_group();
		free(t);
		break;
	}
	if (a != A_ZEILENNUMMERN && a != A_SUCHEN && a != A_ERSETZEN && a != A_GEHE_ZU)
		scroll_to_cursor();
	else if (a == A_GEHE_ZU)
		clamp_top();
}

/* ---------- context menu (Ctrl+click or right button) ---------- */

static int
item_off(int a)
{
	return ((a == A_AUSSCHNEIDEN || a == A_KOPIEREN) && !has_sel()) ||
	    (a == A_RUECKGAENGIG && !undo_pos) || (a == A_WIEDERHOLEN && undo_pos == nops);
}

static int
popup(int rx, int ry, const int *items, int n)
{
	Window pw;
	XSetWindowAttributes sa;
	XEvent ev;
	int w = 0, h = 2, i, hot = -1, res = -1, released = 0;
	long t0 = now_ms();
	Pixmap save = bb, pm;

	int kw = 0;
	for (i = 0; i < n; i++) {
		if (items[i] != -1 && tw(nfont, L(akt_label(items[i]))) > w)
			w = tw(nfont, L(akt_label(items[i])));
		if (items[i] != -1 && tw(nfont, L(tasten_fuer(keys, nkeys, items[i]))) > kw)
			kw = tw(nfont, L(tasten_fuer(keys, nkeys, items[i])));
		h += items[i] == -1 ? 8 : 16;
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
			if (items[i] == -1) {
				int x;
				fg(c_gray);
				for (x = 1; x < w - 2; x += 2)
					XDrawPoint(dpy, pm, gc, x, y + 3);
				y += 8;
				continue;
			}
			if (i == hot && !item_off(items[i]))
				fillr(1, y, w - 3, 16, c_black);
			if (items[i] == A_ZEILENNUMMERN && numbers)
				text(nfont, 4, y + 12, "\xd7", i == hot ? c_white : c_black);
			text(nfont, 16, y + 12, L(akt_label(items[i])), item_off(items[i]) ? c_gray : i == hot ? c_white : c_black);
			{
				const char *kn = L(tasten_fuer(keys, nkeys, items[i]));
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
					int ih = items[i] == -1 ? 8 : 16;
					if (my >= yy && my < yy + ih && items[i] != -1 && !item_off(items[i]))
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

static void do_action(int a);

static void
context_menu(int rx, int ry)
{
	static const int items[] = { A_RUECKGAENGIG, A_WIEDERHOLEN, -1, A_AUSSCHNEIDEN, A_KOPIEREN,
		A_EINFUEGEN, A_ALLES, -1, A_SUCHEN, A_ERSETZEN, A_GEHE_ZU, -1, A_ZEILENNUMMERN, A_SICHERN };
	int a = popup(rx, ry, items, sizeof items / sizeof items[0]);

	if (a >= 0)
		do_action(a);
}

/* ---------- input ---------- */

static void
field_key(Field *f, KeySym ks, const char *kb, int n, unsigned state)
{
	if (f->all && ((n == 1 && (unsigned char)kb[0] >= 32 && kb[0] != 127) || ks == XK_BackSpace ||
	    ks == XK_Delete)) {
		f->s[0] = 0;
		f->n = f->cur = 0;
		f->all = 0;
		if (ks == XK_BackSpace || ks == XK_Delete)
			return;
	}
	if (ks != XK_Shift_L && ks != XK_Shift_R && ks != XK_Control_L && ks != XK_Control_R)
		f->all = 0;
	if (ks == XK_BackSpace && f->cur > 0) {
		int p = u8prev(f->s, f->cur);
		memmove(f->s + p, f->s + f->cur, f->n - f->cur + 1);
		f->n -= f->cur - p;
		f->cur = p;
	} else if (ks == XK_Delete && f->cur < f->n) {
		int p = u8next(f->s, f->n, f->cur);
		memmove(f->s + f->cur, f->s + p, f->n - p + 1);
		f->n -= p - f->cur;
	} else if (ks == XK_Left)
		f->cur = u8prev(f->s, f->cur);
	else if (ks == XK_Right)
		f->cur = u8next(f->s, f->n, f->cur);
	else if (ks == XK_Home)
		f->cur = 0;
	else if (ks == XK_End)
		f->cur = f->n;
	else if (n > 0 && (unsigned char)kb[0] >= 32 && kb[0] != 127 && !(state & ControlMask)) {
		char u[8];
		int ul = 0, k;
		for (k = 0; k < n; k++)
			ul += u8put(u + ul, (unsigned char)kb[k]);
		if (f->n + ul < FLEN - 1) {
			memmove(f->s + f->cur + ul, f->s + f->cur, f->n - f->cur + 1);
			memcpy(f->s + f->cur, u, ul);
			f->n += ul;
			f->cur += ul;
		}
	}
}

/* key symbol -> Unicode code point (Latin-1 and Unicode keysyms) */
static unsigned
ks_unicode(KeySym ks, const char *kb, int n)
{
	if (ks >= 0x20 && ks <= 0xff)
		return ks;
	if ((ks & 0xff000000) == 0x01000000)
		return ks & 0xffffff;
	if (ks == XK_EuroSign)
		return 0x20ac;
	if (n == 1 && (unsigned char)kb[0] >= 32 && kb[0] != 127)
		return (unsigned char)kb[0];
	return 0;
}

static void
move_word(int dir)
{
	Line *l = &ln[cy];

	if (dir < 0) {
		if (cx == 0) {
			if (cy > 0) {
				cy--;
				cx = ln[cy].n;
			}
			return;
		}
		while (cx > 0 && !is_word(l->s[cx - 1]))
			cx--;
		while (cx > 0 && is_word(l->s[cx - 1]))
			cx--;
	} else {
		if (cx >= l->n) {
			if (cy < nl - 1) {
				cy++;
				cx = 0;
			}
			return;
		}
		while (cx < l->n && is_word(l->s[cx]))
			cx++;
		while (cx < l->n && !is_word(l->s[cx]))
			cx++;
	}
}

static void
key_press(XKeyEvent *e)
{
	char kb[16];
	KeySym ks;
	int n = XLookupString(e, kb, sizeof kb, &ks, NULL), k;
	int shift = e->state & ShiftMask, ctrl = e->state & ControlMask;
	int moved = 0, oy = cy, ox = cx;

	if ((k = tasten_finden(keys, nkeys, e)) >= 0) {
		do_action(keys[k].action);
		return;
	}
	if (focus) {	/* find bar */
		Field *f = focus == 1 ? &ffind : &frepl;
		if (ks == XK_Escape) {
			find_open = 0;
			focus = 0;
		} else if (ks == XK_Tab || ks == XK_ISO_Left_Tab)
			focus = focus == 1 ? 2 : 1;
		else if (ks == XK_Return || ks == XK_KP_Enter) {
			if (focus == 1)
				find(shift ? -1 : 1, 1);
			else
				replace_one();
			scroll_to_cursor();
		} else {
			int was = ffind.n;
			field_key(f, ks, kb, n, e->state);
			/* search while typing */
			if (focus == 1 && ffind.n && (ffind.n != was || 1)) {
				int y1 = ay, x1 = ax, y2 = cy, x2 = cx;
				order(&y1, &x1, &y2, &x2);
				cy = ay = y1;
				cx = ax = x1;
				if (find(1, 0))
					scroll_to_cursor();
			}
		}
		return;
	}
	switch (ks) {
	case XK_Escape:
		if (find_open)
			find_open = 0;
		else
			ay = cy, ax = cx;
		return;
	case XK_Left: case XK_KP_Left:
		if (has_sel() && !shift) {
			int y1 = ay, x1 = ax;
			order(&y1, &x1, &cy, &cx);
			cy = y1;
			cx = x1;
		} else if (ctrl)
			move_word(-1);
		else if (cx > 0)
			cx = u8prev(ln[cy].s, cx);
		else if (cy > 0) {
			cy--;
			cx = ln[cy].n;
		}
		moved = 1;
		want_col = -1;
		break;
	case XK_Right: case XK_KP_Right:
		if (has_sel() && !shift) {
			int y2 = ay, x2 = ax;
			order(&cy, &cx, &y2, &x2);
			cy = y2;
			cx = x2;
		} else if (ctrl)
			move_word(1);
		else if (cx < ln[cy].n)
			cx = u8next(ln[cy].s, ln[cy].n, cx);
		else if (cy < nl - 1) {
			cy++;
			cx = 0;
		}
		moved = 1;
		want_col = -1;
		break;
	case XK_Up: case XK_Down:
		if (ctrl) {	/* scroll the view, cursor stays (no wheel on the PowerBook) */
			top += ks == XK_Up ? -1 : 1;
			clamp_top();
			if (cy < top)
				cy = top;
			if (cy >= top + rows)
				cy = top + rows - 1;
			if (cy >= nl)
				cy = nl - 1;
			if (cx > ln[cy].n)
				cx = ln[cy].n;
			ay = cy;
			ax = cx;
			return;
		}
		/* fall through */
	case XK_Prior: case XK_Next:
	case XK_KP_Up: case XK_KP_Down: case XK_KP_Prior: case XK_KP_Next: {
		int d = (ks == XK_Up || ks == XK_KP_Up) ? -1 : (ks == XK_Down || ks == XK_KP_Down) ? 1 :
		    (ks == XK_Prior || ks == XK_KP_Prior) ? -(rows - 1) : rows - 1;
		if (want_col < 0)
			want_col = col_of(cy, cx);
		cy += d;
		if (cy < 0)
			cy = 0;
		if (cy >= nl)
			cy = nl - 1;
		if (d < -1 || d > 1) {
			top += d;
			clamp_top();
		}
		cx = x_of_col(cy, want_col);
		moved = 1;
		break;
	}
	case XK_Home: case XK_KP_Home:
		if (ctrl) {
			cy = 0;
			cx = 0;
		} else {
			/* first press: after the indentation, second: column 0 */
			int ind = 0;
			while (ind < ln[cy].n && (ln[cy].s[ind] == ' ' || ln[cy].s[ind] == '\t'))
				ind++;
			cx = cx == ind ? 0 : ind;
		}
		moved = 1;
		want_col = -1;
		break;
	case XK_End: case XK_KP_End:
		if (ctrl)
			cy = nl - 1;
		cx = ln[cy].n;
		moved = 1;
		want_col = -1;
		break;
	case XK_BackSpace:
		if (has_sel()) {
			new_group();
			del_sel();
			new_group();
		} else if (cx > 0 || cy > 0) {
			int py = cy, px;
			if (cx > 0)
				px = ctrl ? (move_word(-1), cx) : u8prev(ln[cy].s, cx);
			else {
				py = cy - 1;
				px = ln[py].n;
			}
			cy = oy;
			cx = ox;
			if (!typing)
				new_group();
			typing = 0;
			del_range(py, px, cy, cx);
		}
		break;
	case XK_Delete: case XK_KP_Delete:
		if (has_sel()) {
			new_group();
			del_sel();
			new_group();
		} else if (cx < ln[cy].n)
			del_range(cy, cx, cy, u8next(ln[cy].s, ln[cy].n, cx));
		else if (cy < nl - 1)
			del_range(cy, cx, cy + 1, 0);
		break;
	case XK_Return: case XK_KP_Enter: {
		char ind[256];
		int i = 0;
		new_group();
		del_sel();
		ind[0] = '\n';
		if (autoindent)
			while (i < ln[cy].n && i < cx && i < 250 && (ln[cy].s[i] == ' ' || ln[cy].s[i] == '\t')) {
				ind[i + 1] = ln[cy].s[i];
				i++;
			}
		ins_text(ind, i + 1);
		new_group();
		break;
	}
	case XK_Tab: case XK_ISO_Left_Tab:
		if (has_sel() && ay != cy) {
			/* indent / unindent the selected lines */
			int y1 = ay, x1 = ax, y2 = cy, x2 = cx, y;
			order(&y1, &x1, &y2, &x2);
			if (x2 == 0 && y2 > y1)
				y2--;
			new_group();
			for (y = y1; y <= y2; y++) {
				cy = y;
				if (shift || ks == XK_ISO_Left_Tab) {
					if (ln[y].n && ln[y].s[0] == '\t')
						del_range(y, 0, y, 1);
				} else {
					cx = 0;
					ins_text("\t", 1);
				}
			}
			new_group();
			ay = y1;
			ax = 0;
			cy = y2;
			cx = ln[y2].n;
		} else if (!shift) {
			new_group();
			del_sel();
			ins_text("\t", 1);
		}
		break;
	default: {
		unsigned u = ctrl ? 0 : ks_unicode(ks, kb, n);
		if (u) {
			char t[8];
			int l = u8put(t, u);
			if (!typing || has_sel() || u == ' ')
				new_group();
			del_sel();
			typing = 1;
			ins_text(t, l);
		}
		break;
	}
	}
	if (moved) {
		typing = 0;
		if (!shift) {
			ay = cy;
			ax = cx;
		} else
			own_selection(XA_PRIMARY);
	}
	scroll_to_cursor();
}

/* text position from window coordinates */
static void
pos_at(int x, int y, int *py, int *px)
{
	int r = (y - ty) / chh, c;

	if (y < ty)
		r = -1;
	*py = top + r;
	if (*py < 0)
		*py = 0;
	if (*py >= nl)
		*py = nl - 1;
	c = (x - tx + cw / 2) / cw + left;
	if (c < 0)
		c = 0;
	*px = x_of_col(*py, c);
}

static void
select_word(void)
{
	Line *l = &ln[cy];
	int a = cx, b = cx;

	while (a > 0 && is_word(l->s[a - 1]))
		a--;
	while (b < l->n && is_word(l->s[b]))
		b++;
	ay = cy;
	ax = a;
	cx = b;
}

static void
button_press(XButtonEvent *e)
{
	int i, fy = H - STAT_H - FIND_H;

	if (e->button == 4 || e->button == 5) {
		top += e->button == 4 ? -3 : 3;
		clamp_top();
		return;
	}
	if ((i = button_at(e->x, e->y)) >= 0) {
		if (e->button == 1) {
			press_btn = i;
			redraw();
			XFlush(dpy);
			usleep(80000);
			press_btn = -1;
			do_action(btn_action[i]);
		}
		return;
	}
	/* scroll bar */
	if (e->x >= W - SB && e->y >= TOOL_H && e->y < H - STAT_H - (find_open ? FIND_H : 0)) {
		int y0 = TOOL_H - 1, h = H - STAT_H - TOOL_H + 1 - (find_open ? FIND_H : 0);
		int track = h - 2 * SB, total = nl, tyy;
		if (e->y < y0 + SB)
			top -= 1;
		else if (e->y >= y0 + h - SB)
			top += 1;
		else if (total > rows) {
			tyy = y0 + SB + (int)((double)top / (total - rows) * (track - 16));
			if (e->y < tyy)
				top -= rows - 1;
			else if (e->y >= tyy + 16)
				top += rows - 1;
			else {
				drag_kind = 2;
				drag_off = e->y - tyy;
			}
		}
		clamp_top();
		return;
	}
	/* find bar */
	if (find_open && e->y >= fy && e->y < H - STAT_H) {
		int ry = e->y - fy;
		if (e->x >= fb_fx && e->x < fb_fx + fb_fw) {
			focus = ry < 26 ? 1 : 2;
			{
				Field *f = focus == 1 ? &ffind : &frepl;
				f->all = 0;
				f->cur = f->n;
			}
		} else if (ry < 26 && e->x >= fb_prev && e->x < fb_prev + 24)
			find(-1, 1), scroll_to_cursor();
		else if (ry < 26 && e->x >= fb_next && e->x < fb_next + 24)
			find(1, 1), scroll_to_cursor();
		else if (ry < 26 && e->x >= fb_case && e->x < fb_word - 6)
			match_case = !match_case;
		else if (ry < 26 && e->x >= fb_word && e->x < fb_close - 10)
			whole_word = !whole_word;
		else if (ry >= 26 && e->x >= fb_repl && e->x < fb_all - 4)
			replace_one(), scroll_to_cursor();
		else if (ry >= 26 && e->x >= fb_all && e->x < fb_all + tw(nfont, "Alle ersetzen") + 16)
			replace_all(), scroll_to_cursor();
		else if (ry < 26 && e->x >= fb_close && e->x < fb_close + 12)
			find_open = 0, focus = 0;
		return;
	}
	/* text */
	if (e->y >= ty && e->y < ty + th_ && e->x < W - SB) {
		int py, px;
		long t = now_ms();
		focus = 0;
		typing = 0;
		pos_at(e->x, e->y, &py, &px);
		if (e->button == 3 || (e->button == 1 && (e->state & ControlMask))) {
			/* keep a selection the click is inside of, otherwise move the cursor there */
			int y1 = ay, x1 = ax, y2 = cy, x2 = cx;
			order(&y1, &x1, &y2, &x2);
			if (!has_sel() || py < y1 || py > y2 || (py == y1 && px < x1) || (py == y2 && px > x2)) {
				cy = ay = py;
				cx = ax = px;
			}
			redraw();
			context_menu(e->x_root, e->y_root);
			return;
		}
		if (e->button == 2) {
			cy = ay = py;
			cx = ax = px;
			paste(XA_PRIMARY);
			scroll_to_cursor();
			return;
		}
		if (e->button != 1)
			return;
		click_count = (t - last_click < DBL_MS) ? click_count + 1 : 1;
		last_click = t;
		cy = py;
		cx = px;
		want_col = -1;
		if (click_count == 2)
			select_word();
		else if (click_count >= 3) {
			ay = cy;
			ax = 0;
			if (cy < nl - 1) {
				cy++;
				cx = 0;
			} else
				cx = ln[cy].n;
		} else if (!(e->state & ShiftMask)) {
			ay = cy;
			ax = cx;
		}
		if (has_sel())
			own_selection(XA_PRIMARY);
		drag_kind = 1;
	}
}

static void
motion(XMotionEvent *e)
{
	if (drag_kind == 1) {
		int py, px;
		pos_at(e->x, e->y, &py, &px);
		if (e->y < ty && top > 0)
			top--;
		if (e->y > ty + th_ && top < nl - rows)
			top++;
		cy = py;
		cx = px;
		scroll_to_cursor();
	} else if (drag_kind == 2) {
		int y0 = TOOL_H - 1, h = H - STAT_H - TOOL_H + 1 - (find_open ? FIND_H : 0);
		int track = h - 2 * SB, total = nl;
		if (track > 16 && total > rows)
			top = (int)((double)(e->y - drag_off - y0 - SB) / (track - 16) * (total - rows) + 0.5);
		clamp_top();
	}
}

/* ---------- config / main ---------- */

static void
readconfig(void)
{
	char p[PATH_MAX], line_[1024];
	const char *home = getenv("HOME");
	FILE *f;

	snprintf(p, sizeof p, "%s/.pbeditrc", home ? home : "/");
	if (!(f = fopen(p, "r")))
		return;
	while (fgets(line_, sizeof line_, f)) {
		char *l = trim(line_), *eq, *k, *v;
		if (!*l || *l == '#')
			continue;
		if (!strncmp(l, "taste", 5) && (l[5] == ' ' || l[5] == '\t')) {
			if (tasten_zeile(keys, &nkeys, aktionen, l + 6) < 0)
				fprintf(stderr, "pbedit: unverständliche Zeile: taste %s\n", l + 6);
			continue;
		}
		if (!(eq = strchr(l, '=')))
			continue;
		*eq = 0;
		k = trim(l);
		v = trim(eq + 1);
		if (!strcmp(k, "zeilennummern"))
			numbers = !strcmp(v, "ja");
		else if (!strcmp(k, "tabulator"))
			tabsize = atoi(v) > 0 && atoi(v) <= 16 ? atoi(v) : 8;
		else if (!strcmp(k, "einruecken"))
			autoindent = strcmp(v, "nein") != 0;
		else if (!strcmp(k, "schrift"))
			cfg_font = strdup(v);
		else if (!strcmp(k, "breite"))
			W = atoi(v) > 200 ? atoi(v) : W;
		else if (!strcmp(k, "hoehe"))
			H = atoi(v) > 150 ? atoi(v) : H;
	}
	fclose(f);
}

static unsigned long
color(const char *name, unsigned long fallback)
{
	XColor c, e;

	if (XAllocNamedColor(dpy, DefaultColormap(dpy, scr), name, &c, &e))
		return c.pixel;
	return fallback;
}

static XFontStruct *
loadfont(const char **names)
{
	XFontStruct *f;

	for (; *names; names++)
		if ((f = XLoadQueryFont(dpy, *names)))
			return f;
	return XLoadQueryFont(dpy, "fixed");
}

int
main(int argc, char **argv)
{
	static const char *bold[] = { "-*-helvetica-bold-r-normal--12-*-*-*-*-*-*-*",
		"-misc-fixed-bold-r-normal--13-*-*-*-*-*-*-*", NULL };
	static const char *norm[] = { "-*-helvetica-medium-r-normal--12-*-*-*-*-*-*-*",
		"-misc-fixed-medium-r-normal--13-*-*-*-*-*-*-*", NULL };
	const char *mono[] = { NULL, "-misc-fixed-medium-r-semicondensed--13-*-*-*-*-*-iso10646-1",
		"-misc-fixed-medium-r-normal--13-*-*-*-*-*-iso10646-1", "6x13", "fixed", NULL };
	static const char gray_bits[] = { 0x55, 0xaa, 0x55, 0xaa, 0x55, 0xaa, 0x55, 0xaa };
	XSetWindowAttributes sa;
	XSizeHints sh;
	XClassHint chint = { "pbedit", "PbEdit" };
	XEvent ev;
	int startline = 0, i;
	const char *file = NULL;

	for (i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "-z") && i + 1 < argc)
			startline = atoi(argv[++i]);
		else if (argv[i][0] == '+' && isdigit((unsigned char)argv[i][1]))
			startline = atoi(argv[i] + 1);
		else
			file = argv[i];
	}
	if (!(dpy = XOpenDisplay(NULL))) {
		fprintf(stderr, "pbedit: kein X-Server erreichbar. Zuerst die Oberfläche starten: pbwm-start\n");
		return 1;
	}
	signal(SIGCHLD, SIG_IGN);
	scr = DefaultScreen(dpy);
	root = RootWindow(dpy, scr);
	c_black = BlackPixel(dpy, scr);
	c_white = WhitePixel(dpy, scr);
	c_gray = color("#808080", c_black);
	c_light = color("#cccccc", c_white);
	font = loadfont(bold);
	nfont = loadfont(norm);
	default_keys();
	readconfig();
	mono[0] = cfg_font ? cfg_font : mono[1];
	mfont = loadfont(mono);
	cw = mfont->max_bounds.width > 0 ? mfont->max_bounds.width : 6;
	asc = mfont->ascent;
	chh = mfont->ascent + mfont->descent;
	cur_arrow = XCreateFontCursor(dpy, XC_left_ptr);
	cur_text = XCreateFontCursor(dpy, XC_xterm);
	cur_watch = XCreateFontCursor(dpy, XC_watch);
	graypat = XCreateBitmapFromData(dpy, root, gray_bits, 8, 8);
	a_protocols = XInternAtom(dpy, "WM_PROTOCOLS", False);
	a_delete = XInternAtom(dpy, "WM_DELETE_WINDOW", False);
	a_clipboard = XInternAtom(dpy, "CLIPBOARD", False);
	a_utf8 = XInternAtom(dpy, "UTF8_STRING", False);
	a_targets = XInternAtom(dpy, "TARGETS", False);
	a_prop = XInternAtom(dpy, "PBEDIT_SEL", False);
	{
		int sw = DisplayWidth(dpy, scr), shh = DisplayHeight(dpy, scr);
		if (W > sw - 100)
			W = sw - 100;
		if (H > shh - 60)
			H = shh - 60;
	}

	clear_buffer();
	if (file) {
		char full[PATH_MAX];
		if (file[0] != '/' && getcwd(full, sizeof full)) {
			strncat(full, "/", sizeof full - strlen(full) - 1);
			strncat(full, file, sizeof full - strlen(full) - 1);
		} else
			snprintf(full, sizeof full, "%s", file);
		if (load_file(full) < 0) {
			if (errno != ENOENT) {
				fprintf(stderr, "pbedit: %s: %s\n", full, strerror(errno));
				return 1;
			}
			snprintf(path, sizeof path, "%s", full);
			set_msg("Neue Datei");
		}
	}
	if (startline > 0) {
		cy = ay = startline - 1 < nl ? startline - 1 : nl - 1;
		top = cy > 5 ? cy - 5 : 0;
	}

	sa.background_pixel = c_white;
	sa.event_mask = ExposureMask | ButtonPressMask | ButtonReleaseMask | PointerMotionMask |
	    LeaveWindowMask | KeyPressMask | StructureNotifyMask;
	sa.cursor = cur_text;
	win = XCreateWindow(dpy, root, 60, 60, W, H, 0, CopyFromParent, InputOutput, CopyFromParent,
	    CWBackPixel | CWEventMask | CWCursor, &sa);
	gc = XCreateGC(dpy, win, 0, NULL);
	XSetGraphicsExposures(dpy, gc, False);
	sh.flags = PMinSize;
	sh.min_width = 420;
	sh.min_height = 180;
	XSetWMNormalHints(dpy, win, &sh);
	XSetClassHint(dpy, win, &chint);
	XSetWMProtocols(dpy, win, &a_delete, 1);
	for (i = 0; i < B_N; i++)
		mkpic(&p_tb[i], pt[i], 14, 12);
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
				if (*msg && now_ms() - msg_time >= 4000 && now_ms() - msg_time < 5500) {
					draw_status();
					XCopyArea(dpy, bb, win, gc, 0, H - STAT_H, W, STAT_H, 0, H - STAT_H);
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
				clamp_top();
				redraw();
			}
			break;
		case KeyPress:
			key_press(&ev.xkey);
			if (running)
				redraw();
			break;
		case ButtonPress:
			XSetInputFocus(dpy, win, RevertToParent, CurrentTime);
			button_press(&ev.xbutton);
			if (running)
				redraw();
			break;
		case ButtonRelease:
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
				XDefineCursor(dpy, win, ev.xmotion.y >= ty && ev.xmotion.y < ty + th_ &&
				    ev.xmotion.x < W - SB ? cur_text : cur_arrow);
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
		case SelectionRequest:
			selection_request(&ev.xselectionrequest);
			break;
		case SelectionClear:
			if (ev.xselectionclear.selection == a_clipboard)
				own_clip = 0;
			else if (ev.xselectionclear.selection == XA_PRIMARY)
				own_primary = 0;
			break;
		case ClientMessage:
			if (ev.xclient.message_type == a_protocols && (Atom)ev.xclient.data.l[0] == a_delete) {
				if (confirm_discard())
					running = 0;
				else
					redraw();
			}
			break;
		}
	}
	XCloseDisplay(dpy);
	return 0;
}
