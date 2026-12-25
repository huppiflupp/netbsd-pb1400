/* SPDX-License-Identifier: BSD-2-Clause
 * Graphical boot menu of the PowerBook 1400: 68k code, called from the boot blocks before Mac OS starts. Draws straight into the frame
 * buffer (8 or 16 bits per pixel), reads a boot file through the boot driver and enters stage 2, which shows its findings below the pictures.
 * No global variables, no library. */
typedef unsigned char u8; typedef unsigned short u16; typedef unsigned long u32; typedef short s16; typedef long s32;
#define L(a) (*(volatile u32 *)(a))
#define W(a) (*(volatile u16 *)(a))
#define TICKS L(0x16a)
struct entry { u32 off, len; u8 pic, key, digit, pad; };
struct head { u16 bra[2]; u32 magic, gfx, font1, font2, stage2; s16 def, secs, n, pad; struct entry e[8]; };
struct scr { u8 *fb; s32 row, w, h, depth; u8 *clut; u16 pal[256], bg, hl, line, white, orange, green; u16 text[3][16]; const u8 *pic[10]; const u8 *base; };
enum { BGI = 254, TILEW = 108, TILEH = 128, TILEY = 128, MSGY = 284, BARY = 316, GRIDX = 24, GRIDY = 372, COLW = 152, ROWH = 20 };
enum { NORMAL, DIM, WARM };
void go_ppc(void *buffer);

static u16 pixel(struct scr *s, s32 r, s32 g, s32 b)
{
	s32 i, n, best = 0, d, m = 0x7fffffff, x;
	u8 *c = s->clut;
	if (s->depth == 16) return (r >> 3) << 10 | (g >> 3) << 5 | b >> 3;
	n = *(u16 *)(c + 6);
	if (n > 255) n = 255;
	for (i = 0; i <= n; i++) {
		x = c[8 + i * 8 + 2] - r; d = x * x * 3; x = c[8 + i * 8 + 4] - g; d += x * x * 6; x = c[8 + i * 8 + 6] - b; d += x * x;
		if (d < m) { m = d; best = i; }
	}
	return best << 8 | best;	/* doubled, so that it also works as a half word */
}
static void put(struct scr *s, u8 *p, s32 x, u16 v) { if (s->depth == 16) ((volatile u16 *)p)[x] = v; else ((volatile u8 *)p)[x] = v; }
static void rect(struct scr *s, s32 x, s32 y, s32 w, s32 h, u16 v)
{
	s32 i; u8 *p = s->fb + y * s->row;
	for (; h > 0; h--, p += s->row) for (i = x; i < x + w; i++) put(s, p, i, v);
}
static void image(struct scr *s, const u8 *p, s32 x, s32 y, u16 bg)
{
	s32 w = *(u16 *)p, h = *(u16 *)(p + 2), i; u8 *d = s->fb + y * s->row;
	for (p += 4; h > 0; h--, d += s->row) for (i = 0; i < w; i++, p++) put(s, d, x + i, *p == BGI ? bg : s->pal[*p]);
}
static s32 width(const u8 *f, const char *t) { s32 n = 0; for (; *t; t++) n += f[2 + *t - 32]; return n; }
static s32 text(struct scr *s, const u8 *f, s32 x, s32 y, const char *t, s32 colour)
{
	s32 h = f[0], w, i, j; const u8 *p; u8 *d;
	for (; *t; t++) {
		w = f[2 + *t - 32]; p = f + *(u32 *)(f + 98 + (*t - 32) * 4); d = s->fb + y * s->row;
		for (j = 0; j < h; j++, d += s->row) for (i = 0; i < w; i++) put(s, d, x + i, s->text[colour][*p++]);
		x += w;
	}
	return x;
}
static char *add(char *p, const char *t) { while (*t) *p++ = *t++; *p = 0; return p; }
static char *num(char *p, u32 v) { char b[12]; s32 n = 0; do b[n++] = '0' + v % 10; while (v /= 10); while (n) *p++ = b[--n]; *p = 0; return p; }
static void centre(struct scr *s, const u8 *f, s32 y, const char *t, s32 colour)
{
	s32 w = width(f, t), x = (s->w - w) / 2;
	rect(s, 40, y, x - 40, f[0], s->bg); rect(s, x + w, y, s->w - 40 - x - w, f[0], s->bg);
	text(s, f, x, y, t, colour);
}
static const char *name(s32 pic)
{
	switch (pic) {
	case 1: return "Mac OS"; case 2: return "NetBSD"; case 3: return "BeOS"; case 4: return "Rhapsody"; case 5: return "AROS";
	case 6: return "Windows NT"; case 7: return "OS/2 Warp"; default: return "?";
	}
}
static s32 tilex(struct scr *s, const struct head *h, s32 i) { s32 p = (s->w - 40) / h->n; if (p > 132) p = 132; return (s->w - p * h->n) / 2 + p * i + (p - TILEW) / 2; }
static void tile(struct scr *s, const struct head *h, s32 i, s32 on)
{
	s32 x = tilex(s, h, i), k; u16 v = on ? s->orange : s->bg;
	image(s, s->pic[h->e[i].pic], x, TILEY, on ? s->hl : s->bg);
	for (k = 0; k < 2; k++) {	/* frame */
		rect(s, x - 1 - k, TILEY - 2, 1, TILEH + 4, v); rect(s, x + TILEW + k, TILEY - 2, 1, TILEH + 4, v);
		rect(s, x - 2, TILEY - 1 - k, TILEW + 4, 1, v); rect(s, x - 2, TILEY + TILEH + k, TILEW + 4, 1, v);
	}
}
static s32 down(s32 key) { return ((volatile u8 *)0x174)[key >> 3] >> (key & 7) & 1; }
static s16 trap_read(u8 *pb)
{
	register u8 *a __asm__("a0") = pb; register s32 d __asm__("d0");
	__asm__ volatile(".short 0xa002" : "=d"(d), "+a"(a) : : "d1", "d2", "a1", "cc", "memory");
	return d;
}
static void lock(u8 *p, u32 n)	/* LockMemoryContiguous: matters only with virtual memory */
{
	register u8 *a __asm__("a0") = p; register u32 b __asm__("a1") = n; register s32 d __asm__("d0") = 4;
	__asm__ volatile(".short 0xa05c" : "+d"(d), "+a"(a), "+a"(b) : : "d1", "d2", "cc", "memory");
}
/* The power manager may remember a dark screen; NetBSD sets the brightness itself, the ROM does not. 1..12 is brightest, 0 and 100+ are dark. */
static void bright(void)
{
	u32 pb[3]; u8 v[4]; register u32 *a __asm__("a0") = pb; register s32 d __asm__("d0");
	v[0] = 8; v[1] = 0; pb[0] = 0x410001; pb[1] = pb[2] = (u32)v;	/* pmCommand, pmLength, pmSBuffer, pmRBuffer */
	__asm__ volatile(".short 0xa085" : "=d"(d), "+a"(a) : : "d1", "d2", "a1", "cc", "memory");	/* _PMgrOp */
}
static s16 readat(u8 *to, u32 off, u32 n)
{
	u32 pb[16]; s32 i; u8 *p = (u8 *)pb;
	for (i = 0; i < 16; i++) pb[i] = 0;
	*(u16 *)(p + 22) = W(0x210); *(u16 *)(p + 24) = W(0xb34); *(u8 **)(p + 32) = to; *(u32 *)(p + 36) = n; *(u16 *)(p + 44) = 1; *(u32 *)(p + 46) = off;
	return trap_read(p);
}
static void labels(struct scr *s, const u8 *f)
{
	static const char T[] = "start\0MSR\0SDR1\0DBAT0U\0DBAT0L\0DBAT1U\0DBAT1L\0DBAT2U\0DBAT2L\0DBAT3U\0DBAT3L\0buffer\0 physical\0screen\0 physical\0RAM size\0"
		"RAM 1 at\0 size\0RAM 2 at\0 size\0RAM 3 at\0 size\0RAM 4 at\0 size\0RAM 5 at\0 size\0RAM 6 at\0 size\0RAM 7 at\0 size\0RAM 8 at\0 size\0result\0";
	const char *t = T; s32 i;
	for (i = 0; i < 33; i++) {
		text(s, f, GRIDX + (i >> 3) * COLW, GRIDY + (i & 7) * ROWH, t, DIM);
		while (*t++);
	}
	text(s, f, GRIDX + 4 * COLW, GRIDY + 2 * ROWH, "memory checked", DIM);
	text(s, f, GRIDX + 4 * COLW, GRIDY + 3 * ROWH, "system in place", DIM);
	text(s, f, GRIDX + 4 * COLW, GRIDY + 4 * ROWH, "jump", DIM);
}
/* returns only if it fails */
static void start(struct scr *s, const struct head *h, s32 n, u8 *top, s32 slow)
{
	const struct entry *e = &h->e[n]; const u8 *f1 = s->base + h->font1, *f2 = s->base + h->font2, *st = s->base + h->stage2;
	u8 *b = (u8 *)((u32)(top - e->len) & 0xffff0000); u32 done, c, i, by = s->depth >> 3; char t[80]; volatile u32 sum = 0;
	if ((u32)b < 0x800000 || (u32)b >= (u32)top) return;
	add(add(add(t, "Loading "), name(e->pic)), " ..."); centre(s, f1, MSGY, t, NORMAL);
	rect(s, 200, BARY, s->w - 400, 6, s->line);
	lock(b, e->len);
	for (done = 0; done < e->len; done += c) {
		c = e->len - done; if (c > 0x20000) c = 0x20000;
		if (readat(b + done, e->off + done, c)) return;
		if (!done) {	/* our stage 2 in front of the kernel; its command line (0x840) stays */
			if (*(u32 *)(b + 0x800) != 0x50423134 || *(u32 *)(b + 0x1000) != 0x7f454c46) return;
			for (i = 0; i < 0x1000; i += 4) if (i < 0x840 || i >= 0x900) *(u32 *)(b + i) = *(const u32 *)(st + i);
		}
		i = (s->w - 400) * ((done + c) >> 9) / (e->len >> 9); rect(s, 200, BARY, i > s->w - 400 ? s->w - 400 : i, 6, s->orange);
	}
	labels(s, f2);
	add(add(t, "Starting "), name(e->pic)); centre(s, f1, MSGY, t, WARM);
	/* the new stage 2 has to be in memory when the PowerPC fetches it: push it out of the data caches */
	for (i = 0; i < 0x80000; i += 32) sum += *(volatile u32 *)(b - 0x80000 + i);
	*(u32 *)(b + 0x804) = (u32)b; *(u32 *)(b + 0x808) = e->len; *(u32 *)(b + 0x80c) = L(0x108);
	*(u32 *)(b + 0x810) = (u32)s->fb; *(u32 *)(b + 0x814) = s->row; *(u32 *)(b + 0x818) = s->w; *(u32 *)(b + 0x81c) = s->h; *(u32 *)(b + 0x820) = s->depth;
	*(u32 *)(b + 0x828) = (GRIDY + 3) * s->row + (GRIDX + 66) * by; *(u32 *)(b + 0x82c) = COLW * by << 16 | ROWH;
	if (s->depth == 16) *(u32 *)(b + 0x830) = (u32)s->white << 16 | s->bg; else *(u32 *)(b + 0x830) = (u32)(s->white & 255) << 16 | (s->bg & 255);
	*(u32 *)(b + 0x834) = slow ? 83333333 : 12500000;	/* 10 s or 1.5 s */
	*(u32 *)(b + 0x838) = (GRIDY + 2 * ROWH + 3) * s->row + (GRIDX + 4 * COLW + 104) * by; *(u32 *)(b + 0x83c) = (u32)(ROWH * s->row) << 16 | s->green;
	go_ppc(b);
}
/* 1: Mac OS, 0: not possible here (stage 1 shows its text menu) */
s32 menu(const struct head *h)
{
	struct scr S, *s = &S; u8 *g = *(u8 **)L(0x8a4), *pm = *(u8 **)*(u32 *)(g + 22), *keep, *top; const u8 *base = (const u8 *)h, *p; u32 *a, *b;
	s32 i, k, sel = h->def, old, left = -1, x, was = 1, count = 1, slow = 0, key; u32 size, end; const u8 *f1 = base + h->font1, *f2 = base + h->font2; char t[80], *q;
	static const u8 C[3][3] = { { 255, 255, 255 }, { 153, 153, 204 }, { 255, 153, 51 } };
	bright();
	s->base = base; s->fb = *(u8 **)pm; s->row = *(u16 *)(pm + 4) & 0x3fff; s->w = *(s16 *)(g + 40) - *(s16 *)(g + 36); s->h = *(s16 *)(g + 38) - *(s16 *)(g + 34); s->depth = *(u16 *)(pm + 32);
	if (s->depth != 8 && s->depth != 16 || s->w < 800 || s->h < 600 || h->n < 1 || h->n > 8) return 0;
	s->clut = *(u8 **)*(u32 *)(pm + 42);
	size = (s->row * s->h + 0xffff) & 0xffff0000; keep = (u8 *)h - size; top = keep;
	if ((u32)keep < 0xc00000) return 0;
	__asm__ volatile(".short 0xa852" : : : "d0", "d1", "d2", "a0", "a1", "cc", "memory");	/* HideCursor */
	for (a = (u32 *)keep, b = (u32 *)s->fb, end = (u32)s->fb + s->row * s->h; (u32)b < end; ) *a++ = *b++;
	p = base + h->gfx; k = *(u16 *)(p + 4);
	for (i = 0; i < 256; i++) s->pal[i] = pixel(s, p[6 + i * 3], p[7 + i * 3], p[8 + i * 3]);
	s->bg = s->pal[BGI]; s->hl = pixel(s, 51, 51, 102); s->line = pixel(s, 51, 51, 102); s->white = pixel(s, 255, 255, 255); s->orange = pixel(s, 255, 153, 51); s->green = pixel(s, 51, 204, 102);
	for (k = 0; k < 3; k++) for (i = 0; i < 16; i++) s->text[k][i] = i ? pixel(s, C[k][0] * i / 15, C[k][1] * i / 15, 51 + (C[k][2] - 51) * i / 15) : s->bg;
	for (p += 6 + 768, i = 0; i < *(u16 *)(base + h->gfx + 4) && i < 10; i++) { s->pic[i] = p; p += 4 + *(u16 *)p * *(u16 *)(p + 2); }
	for (b = (u32 *)s->fb; (u32)b < end; ) *b++ = (u32)s->bg << 16 | s->bg;
	image(s, s->pic[0], (s->w - *(u16 *)s->pic[0]) / 2, 28, s->bg);
	for (i = 0; i < h->n; i++) tile(s, h, i, 0);
	tile(s, h, sel, 1);	/* last: with seven tiles the frame reaches into the neighbours */
	q = num(t, (L(0x108) + 0xfffff) >> 20); q = add(q, " MB RAM   "); q = num(q, s->w); q = add(q, " x "); q = num(q, s->h); q = add(q, ", "); q = num(q, s->depth); add(q, " bits   "
		"Arrow keys and Return, or the number   D: keep the values below for 10 seconds");
	centre(s, f2, 564, t, DIM);
again:
	end = TICKS + h->secs * 60;
	for (;;) {
		if (count) {
			s32 r = end - TICKS;
			if (r <= 0) break;
			x = (r + 59) / 60;
			if (x != left) { left = x; q = add(t, name(h->e[sel].pic)); q = add(q, " starts in "); q = num(q, x); add(q, " s"); centre(s, f1, MSGY, t, NORMAL); }
			x = (s->w - 400) * r / (h->secs * 60); rect(s, 200, BARY, x, 6, s->orange); rect(s, 200 + x, BARY, s->w - 400 - x, 6, s->line);
		}
		old = sel; key = 0; k = 0;
		if (down(0x7b) || down(0x7e)) key = 1; else if (down(0x7c) || down(0x7d) || down(0x30)) key = 2; else if (down(0x24) || down(0x4c) || down(0x34) || down(0x31)) key = 3; else if (down(2)) key = 4;
		else for (i = 0; i < h->n; i++) if (down(h->e[i].key)) { key = 5; k = i; }
		if (!key) { was = 0; continue; }
		if (was) continue;
		was = 1;
		if (key == 1) sel = sel ? sel - 1 : h->n - 1;
		if (key == 2) sel = sel + 1 < h->n ? sel + 1 : 0;
		if (key == 4) { slow = !slow; centre(s, f1, MSGY, slow ? "Values stay for 10 seconds" : "Values stay for 1.5 seconds", NORMAL); }
		if (key == 5) sel = k;
		if (count && key != 3 && key != 5) { count = 0; rect(s, 200, BARY, s->w - 400, 6, s->bg); }
		if (sel != old) { tile(s, h, old, 0); tile(s, h, sel, 1); }
		if (!count && (key == 1 || key == 2)) centre(s, f1, MSGY, name(h->e[sel].pic), NORMAL);
		if (key == 3 || key == 5) break;
	}
	if (h->e[sel].len) {
		start(s, h, sel, top, slow);
		q = add(t, "Cannot load "); q = add(q, name(h->e[sel].pic)); add(q, ". Please choose another system."); centre(s, f1, MSGY, t, WARM);
		rect(s, 200, BARY, s->w - 400, 6, s->bg); count = 0; was = 1; goto again;
	}
	for (a = (u32 *)keep, b = (u32 *)s->fb, end = (u32)s->fb + s->row * s->h; (u32)b < end; ) *b++ = *a++;
	__asm__ volatile(".short 0xa853" : : : "d0", "d1", "d2", "a0", "a1", "cc", "memory");	/* ShowCursor */
	return 1;
}
