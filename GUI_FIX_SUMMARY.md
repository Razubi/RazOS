# RazOS GUI Fixes Summary

**Date:** Wed Dec 16 2026
**File:** `src/userland/gui/gui.c`
**Verified:** builds with `scripts/build_linux.sh`; `scripts/smoke_test.sh` 10/10 pass; the `scripts/gui_capture.sh` frame is byte-identical to the pre-change capture (these fixes change logic/hit-testing only, not rendering).

## Fixes applied

### 1. `copy_file` treated EAGAIN as EOF (silent truncated copies)
RazOS VFS reads are non-blocking and can return `-11` (EAGAIN). The copy loop
treated any `n <= 0` as end-of-file, so a copy could stop early and still report
`"Copied"`. The loop now yields and retries on `-11` for both `read` and `write`,
and reports failure on other negative results.

### 2. Sidebar place list: last entry unclickable (off-by-one)
`manta_click` hit-tests sidebar rows against `listTop + MANTA_PLACE_COUNT`, but
row `listTop` is the `" Places"` header, so place entries occupy
`listTop+1 .. listTop+MANTA_PLACE_COUNT`. The bound is now inclusive
(`row <= listTop + MANTA_PLACE_COUNT`), making the last place (RazOS) clickable.

### 3. `manta_parent_path` path handling
The original code was correct for `/bin` (a previous audit claim that it returned
`/b` was a false positive). A rewrite in between did introduce a trailing-slash
regression (`/usr/local` -> `/usr/`). The final version strips trailing slashes
first, then truncates at the last separator:
`/` -> `/`, `/bin` -> `/`, `/usr/local` -> `/usr`, `/usr/local/` -> `/usr`.

### 4. Unreaped Mico child (zombie)
Closing the Mico window killed the child (`SIGTERM`) but never called
`waitpid`, leaving a zombie for the rest of the desktop session. `win_close`
now reaps the child after killing it.

### 5. `start_session` pipe leak
If the second `pipe()` failed, the first pipe's two fds leaked. They are now
closed before returning.

### 6. Desktop icon hit area matches the highlight bar
Icon labels are now a single shared table (`g_DesktopLabels`) used by both the
renderer and `icon_at`, and the hit area is exactly the drawn highlight bar
(`col 1 .. strlen(label) + 2`) per icon instead of one fixed width for all.

## Already applied earlier (see `GUI_MODERNIZATION.md`)
- Terminal default attribute `0x07` -> `0x0F` for readable text on the dark theme.
- Desktop icon hover/selection draws a filled highlight bar (state is not color-only).
- Window title clamped between the traffic lights and `[X]` instead of overlapping.
