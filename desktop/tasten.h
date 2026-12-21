/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * tasten.h - key bindings shared by pbwm, pbfinder and pbedit (header-only).
 *
 * Syntax of a key: modifiers joined with '+', then the key:
 *   Strg+L   Strg+Alt+T   Umschalt+F5   Entf   Super+E   Alt+Tab
 * Modifiers: Strg/Ctrl, Alt, Umschalt/Shift, Super/Befehl/Cmd (Mod4).
 * Keys: X keysym names (F1, Tab, Return, a, 1 ...) or the German names below.
 */
#ifndef TASTEN_H
#define TASTEN_H

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define TASTEN_MODS (ControlMask | Mod1Mask | ShiftMask | Mod4Mask)
#define TASTEN_MAX 96

typedef struct {
	KeySym ks;
	unsigned mods;
	int action;
	char *cmd;		/* for actions that run a command (pbwm "befehl") */
} Binding;

typedef struct {
	const char *name;	/* name in the configuration */
	int id;
	const char *label;	/* readable name (UTF-8) */
} Aktion;

static const struct { const char *name; KeySym ks; } tasten_namen[] = {
	{ "Entf", XK_Delete }, { "Rücktaste", XK_BackSpace }, { "Rueck", XK_BackSpace },
	{ "Eingabe", XK_Return }, { "Esc", XK_Escape }, { "Leer", XK_space },
	{ "Tab", XK_Tab }, { "Pos1", XK_Home }, { "Ende", XK_End }, { "BildAuf", XK_Prior },
	{ "BildAb", XK_Next }, { "Einfg", XK_Insert }, { "Hoch", XK_Up }, { "Runter", XK_Down },
	{ "Links", XK_Left }, { "Rechts", XK_Right }, { NULL, 0 }
};

static KeySym
tasten_norm(KeySym ks)
{
	KeySym lo, up;

	XConvertCase(ks, &lo, &up);
	if (ks == XK_KP_Enter)
		return XK_Return;
	if (ks == XK_ISO_Left_Tab)
		return XK_Tab;
	return lo;
}

/* returns 0 on success */
static int
tasten_parse(const char *spec, KeySym *ks, unsigned *mods)
{
	char buf[128], *t, *sp, *last = NULL;
	int i;

	snprintf(buf, sizeof buf, "%s", spec);
	*mods = 0;
	*ks = NoSymbol;
	for (t = strtok_r(buf, "+", &sp); t; t = strtok_r(NULL, "+", &sp)) {
		while (*t == ' ')
			t++;
		if (last) {
			if (!strcasecmp(last, "strg") || !strcasecmp(last, "ctrl"))
				*mods |= ControlMask;
			else if (!strcasecmp(last, "alt"))
				*mods |= Mod1Mask;
			else if (!strcasecmp(last, "umschalt") || !strcasecmp(last, "shift"))
				*mods |= ShiftMask;
			else if (!strcasecmp(last, "super") || !strcasecmp(last, "befehl") || !strcasecmp(last, "cmd"))
				*mods |= Mod4Mask;
			else
				return -1;
		}
		last = t;
	}
	if (!last || !*last)
		return -1;
	{	/* trailing blanks */
		char *e = last + strlen(last);
		while (e > last && e[-1] == ' ')
			*--e = 0;
	}
	for (i = 0; tasten_namen[i].name; i++)
		if (!strcasecmp(last, tasten_namen[i].name)) {
			*ks = tasten_namen[i].ks;
			return 0;
		}
	*ks = XStringToKeysym(last);
	if (*ks == NoSymbol && strlen(last) == 1)
		*ks = (unsigned char)last[0];
	if (*ks == NoSymbol)
		return -1;
	*ks = tasten_norm(*ks);
	return 0;
}

/* readable name (UTF-8), e.g. "Strg+Alt+T" */
static void
tasten_name(KeySym ks, unsigned mods, char *out, size_t len)
{
	const char *k = NULL;
	char one[2] = { 0, 0 };
	int i;

	for (i = 0; tasten_namen[i].name; i++)
		if (tasten_namen[i].ks == ks && strcmp(tasten_namen[i].name, "Rueck")) {
			k = tasten_namen[i].name;
			break;
		}
	if (!k) {
		k = XKeysymToString(ks);
		if (k && strlen(k) == 1) {
			one[0] = toupper((unsigned char)k[0]);
			k = one;
		}
	}
	snprintf(out, len, "%s%s%s%s%s", mods & ControlMask ? "Strg+" : "", mods & Mod4Mask ? "Super+" : "",
	    mods & Mod1Mask ? "Alt+" : "", mods & ShiftMask ? "Umschalt+" : "", k ? k : "?");
}

/* set (action >= 0) or remove (action < 0) the binding for a key */
static void
tasten_setzen(Binding *b, int *n, KeySym ks, unsigned mods, int action, const char *cmd)
{
	int i;

	for (i = 0; i < *n; i++)
		if (b[i].ks == ks && b[i].mods == mods) {
			free(b[i].cmd);
			memmove(&b[i], &b[i + 1], (*n - i - 1) * sizeof *b);
			(*n)--;
			break;
		}
	if (action < 0 || *n >= TASTEN_MAX)
		return;
	b[*n].ks = ks;
	b[*n].mods = mods;
	b[*n].action = action;
	b[*n].cmd = cmd ? strdup(cmd) : NULL;
	(*n)++;
}

static void
tasten_vorgabe(Binding *b, int *n, const char *spec, int action)
{
	KeySym ks;
	unsigned m;

	if (tasten_parse(spec, &ks, &m) == 0)
		tasten_setzen(b, n, ks, m, action, NULL);
}

/* index of the binding for a key event, -1 if none */
static int
tasten_finden(Binding *b, int n, XKeyEvent *e)
{
	KeySym ks = tasten_norm(XLookupKeysym(e, 0));
	unsigned m = e->state & TASTEN_MODS;
	int i;

	for (i = 0; i < n; i++)
		if (b[i].ks == ks && b[i].mods == m)
			return i;
	return -1;
}

/* name of the first key for an action ("" if none) */
static const char *
tasten_fuer(Binding *b, int n, int action)
{
	static char buf[4][48];
	static int r;
	int i;

	r = (r + 1) % 4;
	buf[r][0] = 0;
	for (i = 0; i < n; i++)
		if (b[i].action == action) {
			tasten_name(b[i].ks, b[i].mods, buf[r], sizeof buf[r]);
			break;
		}
	return buf[r];
}

/* config line after "taste": "<key> = <action> [command]"; returns 0 if understood */
static int
tasten_zeile(Binding *b, int *n, const Aktion *akt, char *rest)
{
	char *eq = strchr(rest, '='), *val, *arg;
	KeySym ks;
	unsigned m;
	int i;

	if (!eq)
		return -1;
	*eq = 0;
	{
		char *e = eq;
		while (e > rest && (e[-1] == ' ' || e[-1] == '\t'))
			*--e = 0;
	}
	while (*rest == ' ' || *rest == '\t')
		rest++;
	if (tasten_parse(rest, &ks, &m) < 0)
		return -1;
	val = eq + 1;
	while (*val == ' ' || *val == '\t')
		val++;
	{
		char *e = val + strlen(val);
		while (e > val && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\n' || e[-1] == '\r'))
			*--e = 0;
	}
	if (!strcmp(val, "nichts")) {
		tasten_setzen(b, n, ks, m, -1, NULL);
		return 0;
	}
	arg = strpbrk(val, " \t");
	if (arg) {
		*arg++ = 0;
		while (*arg == ' ' || *arg == '\t')
			arg++;
	}
	for (i = 0; akt[i].name; i++)
		if (!strcmp(akt[i].name, val)) {
			tasten_setzen(b, n, ks, m, akt[i].id, arg);
			return 0;
		}
	return -1;
}

#endif
