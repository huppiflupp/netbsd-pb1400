# Desktop: pbwm, pbfinder, pbedit

A small desktop in the style of a 1990s Mac (System 7) for X11 on the PowerBook 1400. Plain Xlib,
no toolkit: the three programs together are about 190 KB, which matters with 48 MB of RAM.
The user interface texts are German.

<p>
<img src="finder-about.png" width="400" alt="pbfinder with two panes and the About window, in the emulator">
<img src="pbedit-find.png" width="400" alt="pbedit with the find and replace bar, in the emulator">
</p>

| Program | What it does |
|---|---|
| `pbwm` | window manager: menu bar with Apple menu (launcher entries), File/Edit/Special menus, window list and clock; striped title bars, close/zoom/grow boxes, outline dragging, shaped drop shadows; desktop icons for the disk and the trash; "About this Computer" window with CPU, cache and memory from `/proc/cpuinfo` and `/proc/meminfo` |
| `pbfinder` | file manager: folder tree on the left, editable path bar (Tab completion), one or two panes, icon / list / details views (sortable columns), context menu, copy/move between panes, trash folder, "open terminal here"; text files open in `pbedit` |
| `pbedit` | text editor: UTF-8 text with a fixed ISO 10646 font, find bar with replace / replace all, case and whole-word switches and all matches highlighted, grouped undo/redo, X clipboard (CLIPBOARD and PRIMARY), go to line, line numbers, block indent, auto indent |

All keyboard shortcuts can be rebound (`tasten.h`): a line `taste Strg+Alt+T = terminal` in
`~/.pbwmrc`, `~/.pbfinderrc` or `~/.pbeditrc` binds a key to an action, `= nichts` removes a default.
pbwm grabs its keys on the root window, so they work everywhere; `befehl <command>` binds any program.
Strg+Alt+K lists the pbwm keys.

The PowerBook has a one-button ADB trackpad: Ctrl+click opens the context menus (a right button
works too), Ctrl+Up/Down scrolls in pbedit. A mouse wheel is supported if one is ever attached.

For the console, GNU nano (built against NetBSD's own curses: `configure --host=powerpc--netbsd
NCURSESW_CFLAGS=" " NCURSESW_LIBS="-lcurses -lterminfo"`) is set as `EDITOR`.

Build: `TOOLDIR=... DESTDIR=... ./build.sh` (the X11 sets must be in the destdir). Start X with
`xinit /usr/local/bin/pbwm -- :0`.
