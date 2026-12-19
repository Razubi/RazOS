# GUI / UI Modernization

**Date:** Wed Dec 16 2026  
**File changed:** `src/userland/gui/gui.c`  
**Verification:** full rebuild + 10/10 smoke tests passed; GUI frame captured before/after via QEMU monitor (`scripts/gui_capture.sh`).

## What changed and why

The GUI is an 80x22 text-cell desktop rendered into a 1280x720 VBE framebuffer
(2x scale) with the VGA font. Its stated design language is "dark theme, green
accent" (Parrot OS), but a few details drifted from it. These are bounded
polish fixes within the existing visual system, not a redesign.

### 1. Dark terminal theme (contrast fix — highest impact)

The terminal cells used attribute `0x07` (light-gray background, black text),
the classic DOS console look. The shell emits bright cyan (`ESC[1;36m`),
bright green (`ESC[1;32m`) and bright black/gray (`ESC[90m`) ANSI colors, which
were nearly invisible on light gray and clashed with Manta's dark file list.

- Introduced `TERM_DEFAULT_ATTR 0x0F` (light gray on black).
- Applied it in `term_new_line`, `term_clear`, `term_sgr` (reset `ESC[0m` and
  default foreground `ESC[39m`) and `compose_terminal_content`.
- SVG-verified in the real render: terminal background attributes changed from
  `07` to `0F` in the captured shadow frame; chars unchanged.

Result: shell banner and prompt colors now read correctly on a dark ground,
consistent with Manta and the desktop chrome.

### 2. Desktop icon selection affordance

Previously hover/selection only XOR-tinted the icon color and brightened the
label — color alone was the affordance, which is weak and fails the
"never use color alone to communicate state" rule.

- Hover or keyboard selection now paints a filled green highlight bar (`0x2A`)
  behind both the icon and its label.
- The glyph color becomes bright green (`0x2F`) only inside that bar.

### 3. Window title-bar collision guard

The centered window title could overlap the traffic-light controls on the left
(x+2..x+6) and the `[X]` close button on the right (x+w-4..x+w-2).

- The title is now clamped to the free span between those controls and
  truncated with `frame_put` when the window is too narrow, instead of
  drawing over them.

### 4. Documentation

- Header comment updated to describe the dark-terminal and icon-highlight
  conventions so future changes preserve them.

## Verification detail

- `./scripts/build_linux.sh -j4` — success.
- `./scripts/smoke_test.sh` — 10 passed, 0 failed (boot, help, mem, ps, uname,
  ls, cat, unknown command, filesystem roundtrip, `run /bin/date.elf`).
- `./scripts/gui_capture.sh build/i686_debug/image.img gui_modern.txt` —
  captured the real 80x25 cell grid and attribute sidecar from the kernel
  `g_ShadowCells` mirror. Diff of char grid vs baseline: no change. Diff of
  attributes: terminal cells `07` -> `0F` as intended (verified on the
  shell-banner row: background/foreground byte `07` became `0F`).

Baseline and modernized captures are saved as `gui_baseline.txt`,
`gui_baseline.txt.attr`, `gui_modern.txt`, `gui_modern.txt.attr`.

## Limitations / not changed

- No new window chrome, animations, fonts or widgets were added — those would
  be a redesign, outside this polish scope.
- The wallpaper watermark ("desktop - 1280x720") was left intact as part of the
  established visual language.
- Visual verification is via the 80x25 cell + attribute grid captured from the
  kernel, not a pixel screenshot of the VBE framebuffer. The framebuffer
  renderer maps VGA attributes to the standard 16-color palette, so attribute
  differences accurately predict the rendered colors.
