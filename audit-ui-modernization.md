# RazOS UI / Graphics Audit & Modernization Plan

**Date:** Wed Dec 16 2026
**Scope:** The desktop GUI (`src/userland/gui/gui.c`), the graphics/display path
(`src/kernel/drivers/framebuffer.c`, `docs/update-a-0-1.md`), and the apps the
desktop hosts (Manta, Mico, Terminal/shell).
**Method:** Read-only code review; build + smoke tests were already verified
in this session (10/10).

---

## 1. Where the UI is today

| Layer | Current state |
|-------|---------------|
| Presentation | 80x22 grid of VGA text cells (`ScreenCell`), composed in userland, pushed with `SYS_FB_TEXT`; kernel renders each cell with the saved 8x16 VGA font at **2x scale** into 1280x720x32 VBE. Text-mode fallback via `SYS_PRESENT_FRAME`. |
| Color | 16 VGA attribute colors. In graphics mode `framebuffer.c` maps them through a **hardcoded classic EGA palette** (`0x000000, 0x0000AA, 0x00AA00, ...`). Text mode uses the BIOS DAC palette (never reprogrammed). |
| Typography | One font: 8x16 VGA, 2x, CP437 only. No bold/italic, no UTF-8, no variable width. |
| Chrome | Box-drawing borders, title bar with 3 colored dots + `[X]`, menubar, taskbar. |
| Windows | 3 fixed-size apps, drag, z-order, focus, minimize/maximize/close. No resize, no snapping. |
| Pointer | A single text cell (`0x10`) drawn into the grid. No sprite, no hotspot shaping. |
| Apps | Manta (file manager), Mico (editor over a pipe), Terminal (shell over a pipe). |

**What is already good:** the architecture is clean for a hobby OS - the GUI
owns composition, input is a unified queue, the kernel only presents, and the
text-mode fallback keeps it debuggable. The dark/green design language is
coherent. The desktop boots reliably.

---

## 2. Concrete findings (with root cause)

### 2.1 Color is locked to the 1990s EGA palette
`framebuffer.c:53-57` hardcodes the standard VGA 16 colors. Every "theme" in
`gui.c` is really just picking indices from that palette, so the desktop can
never look modern no matter how the attributes are arranged. The text-mode path
does not program the VGA DAC either, so the two modes can diverge.
**This is the single highest-impact visual fix.**

### 2.2 One font, one scale, CP437 only
- `fb_present_text` takes a single `scale` for the whole frame; the GUI passes 2.
- At 2x, a row is 32 px, so only **22 of 25 rows fit** in 720p (`SCREEN_ROWS 22`).
  The layout silently wastes 3 rows in text mode and clips 3 rows in VBE mode.
- No UTF-8: any non-ASCII file name or editor content renders as CP437 garbage.

### 2.3 Window chrome is text-art, not a UI
- Fixed geometry per app (`MANTA_WIN_W/H`, `TERM_WIN_W/H`); resize is impossible.
- Maximize stores restore geometry but the `maximized` flag survives close/reopen.
- Hit zones are hardcoded label offsets (`DOCK_*_X0/X1`, traffic lights at
  `x+2/x+4/x+6`) - every label or layout edit risks desyncing clicks from pixels.
- No shadows with real alpha, no rounded corners (impossible in a cell grid).

### 2.4 Missing interaction basics
- No double-click (open relies on "select, then click again").
- No right-click / context menus anywhere.
- Menus are mouse-only: no arrow-key navigation, no `Esc`-to-close from within
  the dropdown, no mnemonics, no `F10`.
- No `Alt+F4` / `Ctrl+W` close; shortcuts are only Ctrl+Q, Alt+Tab,
  Alt+Shift+Tab, PgUp/PgDn.
- Menubar hint text (`Tab:apps`) is wrong for Terminal/Mico, where Tab is
  forwarded to the child process.
- No tooltips, dialogs, or notifications - every message goes to a status line.

### 2.5 No text clipboard
Manta's clipboard is a single file path. Terminal output and Mico text cannot be
selected or copied. A cross-app clipboard needs one kernel syscall (or a shared
file) plus selection rendering.

### 2.6 Terminal is a minimal ANSI subset
- `SGR 27` is handled like `SGR 7` (reverse) instead of reset.
- CSI parameter accumulation can overflow `int` on long digit runs.
- No scroll regions, save/restore cursor, erase-line variants, or 256/true color.
- Scrollback is fixed at 200 lines with a full `memmove` per line; no search.
- No cursor blink, no selection, no bell.

### 2.7 Monolithic UI source
`gui.c` is ~2,465 lines mixing theme constants, terminal emulation, window
manager, two apps, hit-testing, and the event loop. Every feature touches the
same file, and magic numbers (dock zones, icon widths, sidebar width) are
duplicated between drawing and hit-testing code.

### 2.8 Accessibility
- Several cues are color-only (file-type colors, focused vs unfocused borders).
- Low-contrast text uses `0x08` (dark gray) on black in the menubar/status.
- No keyboard path to every action (menus, sidebar, scrollbar).

---

## 3. Modernization roadmap

Ordered by impact/effort. Each phase is independently shippable.

### Phase 0 - Quick wins (hours, no architecture change)

1. **Theme palette.** Centralize a curated 16-color palette in the kernel
   (e.g. background `#0B0F14`, surface `#161B22`, accent `#00C853`, text
   `#E6EDF3`, muted `#7D8590`, warning `#FFB000`, error `#FF5F56`) and use it
   both in `fb_draw_cell`'s mapping and by programming the VGA DAC
   (ports `0x3C8/0x3C9`) in text mode. One table, instant visual upgrade.
2. **Window controls.** Replace the dots/`[X]` with a consistent set and hover
   glyphs; add `Alt+F4`/`Ctrl+W` close and double-click-title maximize.
3. **Taskbar clock.** Show `up H:MM` from `get_ticks()` now; switch to wall time
   once an RTC driver exists.
4. **Menu keyboard navigation.** Up/Down/Enter/Esc while a dropdown is open;
   `F10` to focus the menubar.
5. **Accurate hints & contrast.** Fix `Tab:apps`, raise dim text to `0x0F`/`0x07`
   where it carries information.
6. **Pointer polish.** Use a proper arrow glyph with a distinct attribute and
   keep the cell underneath recoverable (it already is: full recompose).

### Phase 1 - Structure and terminal depth (days)

7. **Split `gui.c`** into `theme.[ch]`, `term.[ch]`, `wm.[ch]`, `manta.[ch]`,
   `mico.[ch]`, `input.[ch]`. Put layout metrics in one header so drawing and
   hit-testing share them (kills the `DOCK_*`/icon-width duplication).
8. **Theme struct** (`fg/bg/accent/muted`, border styles) instead of scattered
   attribute bytes; add a light theme for testing contrast.
9. **Terminal upgrades:** correct SGR reset, 256-color SGR mapped to the
   palette, erase-line/cursor save-restore, cursor blink, ring-buffer history.
10. **Text selection + clipboard syscall** (`SYS_CLIP_GET/SET` or a clipboard
    file service), used by Terminal, Mico and Manta.
11. **UTF-8 decoder** with CP437 fallback at the cell-writing boundary.

### Phase 2 - Real pixel compositor (the big bet)

12. **Compose into an ARGB back buffer** (1280x720x32 = 3.7 MB; the user heap
    window is 48 MB, so a double buffer fits) and present with `SYS_FB_BLIT`.
    The text path stays as fallback.
    Unlocks: anti-aliased fonts, real icon sprites, rounded corners, alpha
    shadows, gradients, per-region font scales (e.g. 1x terminal = 80x45 lines,
    2x chrome), a true sprite cursor with hotspot, animations, 24-bit terminals.
13. **Own font + icon assets** in userland (bitmap or tiny vector), so the GUI
    stops depending on the kernel's VGA font.
14. **Damage-rectangle redraw** (the text path already has damage-scoped
    redraws; keep that discipline for the pixel path to stay fast on real
    hardware).
15. **Resizable windows** with drag handles and edge snapping once geometry is
    no longer tied to cell counts.

### Phase 3 - Desktop features

16. Context menus, dialogs, toasts; workspaces; window snapping/animation.
17. Manta: multi-select, breadcrumb path bar, icon/list toggle, real trash
    folder with browse + restore.
18. Mico: save-on-close prompt, one instance with "open in existing window".
19. Shell: tab completion, history recall, aliases (these also modernize the
    Terminal experience far more than any pixel).

### Phase 4 - Platform features that unlock UI

20. **RTC driver** -> real clock in the taskbar and timestamps.
21. **USB HID polling** -> UI works on real hardware, not just PS/2.
22. **Networking** -> later; enables a network status widget, package install.
23. **Audio** -> UI sounds/bell.

---

## 4. Quick scorecard

| Area | Score today | After Phase 0-1 | After Phase 2 |
|------|-------------|-----------------|---------------|
| Color/theme | 1/5 (EGA palette) | 4/5 | 5/5 |
| Typography | 1/5 | 2/5 | 4/5 |
| Window UX | 2/5 | 3/5 | 4/5 |
| Terminal | 2/5 | 4/5 | 5/5 |
| Code structure | 2/5 | 4/5 | 4/5 |
| Accessibility | 2/5 | 3/5 | 4/5 |

## 5. Recommended first step

**Phase 0 item 1 (theme palette)** - it is a few dozen lines, touches only the
color tables, is verifiable with the existing GUI capture, and changes how the
entire OS looks more than any other single change. It can then be followed by
the `gui.c` split (Phase 1) before attempting the pixel compositor.
