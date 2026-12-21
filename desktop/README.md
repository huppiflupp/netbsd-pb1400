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
| `pbwm` | window manager: menu bar with Apple menu (launcher entries), File/Edit/Special menus, window list and clock; striped title bars, close/zoom/grow boxes, outline dragging, shaped drop shadows; desktop icons for the disk and the trash; "About this Computer" window with CPU, cache and memory from `/proc/cpuinfo` and `/proc/meminfo`, and a "Hardware" button that lists disk, CD-ROM, PC Cards, network, sound and power (from a small `dmesg`/`drvctl`/`ifconfig`/`envstat` script); backlight brightness keys (Ctrl+Alt+Up/Down) with an on-screen display and a brightness slider in the Apple menu, both via the `WSDISPLAYIO_SETPARAM` ioctl |
| `pbfinder` | file manager: folder tree on the left, editable path bar (Tab completion), one or two panes, icon / list / details views (sortable columns), context menu, multiple selection (Shift/Cmd+click, rubber band, Ctrl+A), dragging items onto folders, the tree or the other pane (move on the same disk, copy with Alt/Ctrl held), copy/move between panes, trash folder, "open terminal here"; text files open in `pbedit` |
| `pbedit` | text editor: UTF-8 text with a fixed ISO 10646 font, find bar with replace / replace all, case and whole-word switches and all matches highlighted, grouped undo/redo, X clipboard (CLIPBOARD and PRIMARY), go to line, line numbers, block indent, auto indent; System 7 style "Standard File" dialog for open and save (`dateiwahl.h`, header-only, reusable) |

All keyboard shortcuts can be rebound (`tasten.h`): a line `taste Strg+Alt+T = terminal` in
`~/.pbwmrc`, `~/.pbfinderrc` or `~/.pbeditrc` binds a key to an action, `= nichts` removes a default.
pbwm grabs its keys on the root window, so they work everywhere; `befehl <command>` binds any program.
Strg+Alt+K lists the pbwm keys.

The PowerBook has a one-button ADB trackpad: Ctrl+click opens the context menus (a right button
works too), Ctrl+Up/Down scrolls in pbedit. A mouse wheel is supported if one is ever attached.

For the console, GNU nano (built against NetBSD's own curses: `configure --host=powerpc--netbsd
NCURSESW_CFLAGS=" " NCURSESW_LIBS="-lcurses -lterminfo"`) is set as `EDITOR`.

Terminal: `xterm` takes 2-9 s per window on the 133 MHz machine and ~6 MB each. The desktop uses
rxvt-unicode 9.31 in daemon mode instead (`urxvtd` starts with X, new windows come from `urxvtc` in
about 0.5 s; daemon with two windows 2.8 MB), built without Perl, Xft and XIM against a separately
built libptytty 2.0. `urxvt-short-reads.patch` fixes the daemon protocol: it read each message with a
single `read()` and rejected new windows ("protocol error: unexpected NEW token") when the data
arrived in pieces on the slow machine. The terminfo entry `rxvt-unicode-256color` is compiled into
`/usr/share/misc/terminfo.cdb` with `nbtic`.

X start: about 21 s for the server with the default font path, 10.6 s when the server only gets
`misc` plus four Helvetica PCF files for the UI (`-fp`). `xrdb` needs `-nocpp`, since the base
system has no `cc1` and plain `xrdb` silently loads nothing.

Build: `TOOLDIR=... DESTDIR=... ./build.sh` (the X11 sets must be in the destdir). Start X with
`xinit /usr/local/bin/pbwm -- :0`.
