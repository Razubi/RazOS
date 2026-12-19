// gui - the RazOS desktop.
//
// A small windowing desktop drawn in an 80x22 text grid (rendered into the
// 1280x720 framebuffer at 2x). It provides:
//   - a menubar (top) with clickable menus for the focused window,
//   - desktop icons that launch the three apps,
//   - movable, overlapping windows with clickable controls (traffic lights,
//     [X] close, title-bar dragging, taskbar buttons),
//   - a taskbar (bottom) showing every app's state.
//
// Apps:
//   Manta     file manager (manta.c)
//   Mico      text editor, spawned as a child on its own terminal session
//   Terminal  the shell, hosted as a child over pipes
// Each terminal app owns its own terminal state (Term), so both can be open
// and visible at the same time.
//
// Modules:
//   theme.h   shared layout metrics, attributes, ScreenCell, frame helpers
//   term.c    terminal model, ANSI parser, SGR, scrollback
//   wm.c      window manager, z-order, menubar, taskbar, dropdowns
//   manta.c   file manager state, navigation, actions, rendering
//   session.c shell/Mico child processes and pipe plumbing
//   input.c   mouse/keyboard dispatch and hit-testing
//   gui.c     frame composition, presentation/fallbacks and the main loop

#include <stdio.h>
#include <unistd.h>
#include <syscall.h>
#include <string.h>
#include <signal.h>

#include "theme.h"
#include "term.h"
#include "wm.h"
#include "manta.h"
#include "session.h"
#include "input.h"

// ---------------------------------------------------------------------------
// Frame buffers and presentation state
// ---------------------------------------------------------------------------

static ScreenCell g_Shadow[25][80];
static ScreenCell g_Frame[25][80];
static int g_ShadowValid = 0;
static SyscallFrame g_SysFrame;

static int g_FbMode = 0;
static int g_FbTextUnavailable = 0;
static int g_PresentUnavailable = 0;

// ---------------------------------------------------------------------------
// ARGB back buffer for the pixel-backed compositor (Stage 0).
// 1280x720x32 = ~3.7 MB; lives in the GUI process heap (48 MB total).
// Presented via SYS_FB_BLIT; falls back to SYS_FB_TEXT / ANSI.
// ---------------------------------------------------------------------------

static uint32_t g_ArgbBuf[1280 * 720];

// 8x16 VGA font fetched from the kernel after fb_enable() (fb_get_font):
// 256 glyphs, glyph c row r at g_Font[c * 32 + r]. Same font the kernel's
// text renderer uses, so ARGB output matches text-mode output exactly.
static uint8_t g_Font[256 * 32];
static int g_FontLoaded = 0;

// ---------------------------------------------------------------------------
// Output helpers (ANSI fallback when SYS_PRESENT_FRAME is unavailable)
// ---------------------------------------------------------------------------

static char g_OutBuf[4096];
static int g_OutLen = 0;

static void out_flush(void)
{
    if (g_OutLen > 0)
    {
        write(FD_STDOUT, g_OutBuf, (size_t)g_OutLen);
        g_OutLen = 0;
    }
}

static void out_ch(char c)
{
    if (g_OutLen >= (int)sizeof(g_OutBuf))
        out_flush();
    g_OutBuf[g_OutLen++] = c;
}

static void out_str(const char* s)
{
    while (*s)
        out_ch(*s++);
}

static void out_uint(unsigned int v)
{
    char tmp[12];
    int n = 0;
    if (v == 0)
    {
        out_ch('0');
        return;
    }
    while (v > 0 && n < (int)sizeof(tmp))
    {
        tmp[n++] = (char)('0' + (v % 10));
        v /= 10;
    }
    while (n-- > 0)
        out_ch(tmp[n]);
}

static void out_cup(int row0, int col0)
{
    out_ch('\x1b');
    out_ch('[');
    out_uint((unsigned int)(row0 + 1));
    out_ch(';');
    out_uint((unsigned int)(col0 + 1));
    out_ch('H');
}

static void out_sgr_for_attr(unsigned char attr)
{
    int fgV = attr & 0x0F;
    int bgV = (attr >> 4) & 0x0F;
    int fgCode = (fgV >= 8) ? 90 + kAnsiToVga[fgV & 7] : 30 + kAnsiToVga[fgV & 7];
    int bgCode = (bgV >= 8) ? 100 + kAnsiToVga[bgV & 7] : 40 + kAnsiToVga[bgV & 7];
    out_ch('\x1b');
    out_ch('[');
    out_uint((unsigned int)fgCode);
    out_ch(';');
    out_uint((unsigned int)bgCode);
    out_ch('m');
}

// ---------------------------------------------------------------------------
// Render the composed 80x25 ScreenCell grid into the ARGB back buffer at 2x
// scale (16x32 px per cell), using the VGA 8x16 font. Each cell's attr gives
// foreground (low nibble) and background (high nibble) palette indices; the
// alpha channel is set to 0xFF (opaque). The cursor cell swaps fg/bg colors.
// ---------------------------------------------------------------------------

// Standard VGA 16-color palette as 0x00RRGGBB (matches the kernel renderer).
static const uint32_t kPalette[16] = {
    0x000000, 0x0000AA, 0x00AA00, 0x00AAAA,
    0xAA0000, 0xAA00AA, 0xAA5500, 0xAAAAAA,
    0x555555, 0x5555FF, 0x55FF55, 0x55FFFF,
    0xFF5555, 0xFF55FF, 0xFFFF55, 0xFFFFFF,
};

static void render_argb_buffer(ScreenCell frame[25][80], uint32_t* buf,
                                int cursorCol, int cursorRow)
{
    for (int i = 0; i < 1280 * 720; i++)
        buf[i] = 0xFF000000u;

    for (int cy = 0; cy < 25; cy++)
    {
        for (int cx = 0; cx < 80; cx++)
        {
            ScreenCell* cell = &frame[cy][cx];
            unsigned char attr = cell->attr;
            unsigned char fg = attr & 0x0F;
            unsigned char bg = (attr >> 4) & 0x0F;
            if (cursorCol >= 0 && cursorRow >= 0 && cx == cursorCol && cy == cursorRow)
            {
                unsigned char t = fg;
                fg = bg;
                bg = t;
            }
            uint32_t fgColor = 0xFF000000u | kPalette[fg];
            uint32_t bgColor = 0xFF000000u | kPalette[bg];

            int baseRow = cy * 32;
            int baseCol = cx * 16;

            // Background: the full 16x32 cell.
            for (int y = 0; y < 32; y++)
            {
                int py = baseRow + y;
                if (py >= 720)
                    break;
                uint32_t* line = &buf[py * 1280];
                for (int x = 0; x < 16; x++)
                {
                    int px = baseCol + x;
                    if (px < 1280)
                        line[px] = bgColor;
                }
            }

            // Glyph: each font bit becomes a 2x2 pixel block.
            unsigned char ch = (unsigned char)cell->ch;
            for (int fy = 0; fy < 16; fy++)
            {
                uint8_t bits = g_Font[ch * 32 + fy];
                if (bits == 0)
                    continue;
                int py = baseRow + fy * 2;
                if (py + 1 >= 720)
                    break;
                for (int fx = 0; fx < 8; fx++)
                {
                    if (!(bits & (0x80 >> fx)))
                        continue;
                    int px = baseCol + fx * 2;
                    if (px + 1 >= 1280)
                        break;
                    buf[py * 1280 + px] = fgColor;
                    buf[py * 1280 + px + 1] = fgColor;
                    buf[(py + 1) * 1280 + px] = fgColor;
                    buf[(py + 1) * 1280 + px + 1] = fgColor;
                }
            }
        }
    }
}

// Emit the whole frame via the text-mode shadow diff (fallback when
// present_frame() is unavailable).
static void emit_ansi_fallback(ScreenCell frame[25][80])
{
    unsigned char curAttr = 0xFF;
    int lastRow = -1, lastCol = -1;
    for (int y = 0; y < 25; y++)
    {
        for (int x = 0; x < 80; x++)
        {
            ScreenCell* n = &frame[y][x];
            ScreenCell* o = &g_Shadow[y][x];
            if (g_ShadowValid && o->ch == n->ch && o->attr == n->attr)
                continue;
            if (lastRow != y || lastCol != x)
                out_cup(y, x);
            if (n->attr != curAttr)
            {
                out_sgr_for_attr(n->attr);
                curAttr = n->attr;
            }
            out_ch(n->ch ? n->ch : ' ');
            lastRow = y;
            lastCol = x + 1;
        }
    }
    out_str("\x1b[0m");
    out_flush();

    for (int y = 0; y < 25; y++)
        for (int x = 0; x < 80; x++)
            g_Shadow[y][x] = frame[y][x];
    g_ShadowValid = 1;
}

// ---------------------------------------------------------------------------
// Present the ARGB back buffer via fb_blit, with fb_text / ANSI fallbacks.
// The VGA text buffer is kept in sync on success (cheap) so debuggers and the
// smoke test can still read the screen as text.
// ---------------------------------------------------------------------------

static void present_argb_buffer(uint32_t* buf, int cursorCol, int cursorRow)
{
    // Pixel-backed presentation first, when a graphics mode is active.
    if (g_FbMode && g_FontLoaded)
    {
        SyscallFbBlit blit;
        blit.w = 1280;
        blit.h = 720;
        blit.x = 0;
        blit.y = 0;
        blit.pixels = buf;

        if (fb_blit(&blit) == 0)
        {
            (void)present_frame(&g_SysFrame); // keep 0xB8000 text memory current
            for (int y = 0; y < 25; y++)
                for (int x = 0; x < 80; x++)
                    g_Shadow[y][x] = g_Frame[y][x];
            g_ShadowValid = 1;
            return;
        }
    }

    // Fall back to SYS_FB_TEXT (renders the grid via kernel VGA font at 2x).
    if (g_FbMode && !g_FbTextUnavailable)
    {
        SyscallFbText t;
        t.cells = g_SysFrame.cells;
        t.cols = 80;
        t.rows = SCREEN_ROWS;
        t.scale = 2;
        t.cursor_x = (cursorCol >= 0) ? cursorCol : 0;
        t.cursor_y = (cursorRow >= 0) ? cursorRow : 0;
        t.cursor_visible = (cursorCol >= 0 && cursorRow >= 0);

        if (fb_text(&t) == 0)
        {
            if (!g_PresentUnavailable && present_frame(&g_SysFrame) < 0)
                g_PresentUnavailable = 1;
            for (int y = 0; y < 25; y++)
                for (int x = 0; x < 80; x++)
                    g_Shadow[y][x] = g_Frame[y][x];
            g_ShadowValid = 1;
            return;
        }
        g_FbTextUnavailable = 1;
    }

    // Text-cell presentation (VGA memory) when no graphics mode is active.
    if (!g_PresentUnavailable)
    {
        if (present_frame(&g_SysFrame) >= 0)
        {
            for (int y = 0; y < 25; y++)
                for (int x = 0; x < 80; x++)
                    g_Shadow[y][x] = g_Frame[y][x];
            g_ShadowValid = 1;
            return;
        }
        g_PresentUnavailable = 1;
    }

    emit_ansi_fallback(g_Frame);
}

// ---------------------------------------------------------------------------
// Composition: desktop
// ---------------------------------------------------------------------------

static void compose_desktop(ScreenCell frame[25][80])
{
    for (int y = 0; y < 25; y++)
        for (int x = 0; x < 80; x++)
        {
            frame[y][x].ch = ' ';
            frame[y][x].attr = 0x00;
        }

    // Faint wallpaper watermark (windows draw over it).
    frame_puts(frame, 10, 37, "RazOS", 0x08);
    frame_puts(frame, 11, 31, "desktop - 1280x720", 0x01);

    // Desktop icons: a colored block with a label underneath. Hover and
    // keyboard selection paint a filled highlight behind both rows so the
    // interactive state is obvious (color alone is not an affordance).
    static const unsigned char colors[3] = { 0x2F, 0x1F, 0x8F }; // green/blue/gray
    for (int i = 0; i < 3; i++)
    {
        int row = 2 + i * 3;
        int hovered = (icon_at(g_MouseX, g_MouseY) == i);
        int selected = (g_DesktopSel == i || hovered);
        if (selected)
        {
            int w = (int)strlen(g_DesktopLabels[i]);
            frame_fill(frame, row, 1, w + 2, ' ', 0x2A);     // green highlight bar
            frame_fill(frame, row + 1, 1, w + 2, ' ', 0x2A);
        }
        if (g_DesktopSel == i)
            frame_put(frame, row, 0, '>', 0x2F);              // selected glyph marker
        int attr = selected ? 0x2F : colors[i];
        frame_put(frame, row, 2, (char)0xDB, attr);
        frame_put(frame, row, 3, (char)0xDB, attr);
        frame_put(frame, row, 4, (char)0xDB, attr);
        frame_puts(frame, row + 1, 2, g_DesktopLabels[i], selected ? 0x2F : 0x0F);
    }
}

static void draw(void)
{
    compose_desktop(g_Frame);

    // Windows back to front.
    for (int z = 0; z < win_z_count(); z++)
        for (int a = 0; a < NUM_APPS; a++)
            if (g_Win[a].open && !g_Win[a].minimized && g_Win[a].z == z)
                compose_window(g_Frame, a);

    compose_menubar(g_Frame);
    compose_taskbar(g_Frame);
    compose_menu_dropdown(g_Frame);
    compose_tooltip(g_Frame);
    compose_dialog(g_Frame);

    // Mouse pointer (text-mode arrow) on top of everything. It is part of
    // the composed frame, so it is repainted only when it moves.
    if (g_MouseX >= 0 && g_MouseX < 80 && g_MouseY >= 0 && g_MouseY < 25)
        frame_put(g_Frame, g_MouseY, g_MouseX, (char)0x10, 0x0E);

    // Cursor: terminal caret or Manta prompt position.
    int cursorVisible = 0, cursorRow = 0, cursorCol = 0;
    if (g_Focus == APP_MANTA && g_Win[APP_MANTA].open && !g_Win[APP_MANTA].minimized)
    {
        int off = manta_prompt_cursor_offset();
        if (off >= 0)
        {
            AppWindow* w = &g_Win[APP_MANTA];
            cursorVisible = 1;
            cursorRow = w->y + w->h - 2;
            cursorCol = w->x + off;
        }
    }
    else if ((g_Focus == APP_MICO || g_Focus == APP_SHELL) &&
             g_Win[g_Focus].open && !g_Win[g_Focus].minimized)
    {
        AppWindow* w = &g_Win[g_Focus];
        Term* t = term_for(g_Focus);
        int rows = term_view_rows(g_Focus);
        int viewTop = term_view_top(t, rows);
        int r = t->curRow - viewTop;
        int c = t->curCol;
        if (r >= 0 && r < rows && c >= 0 && c < TERM_W)
        {
            cursorVisible = 1;
            cursorRow = w->y + 1 + r;
            cursorCol = w->x + 1 + c;
        }
    }

    // Pack the composed grid into the text-cell frame (char | attr<<8).
    for (int y = 0; y < 25; y++)
        for (int x = 0; x < 80; x++)
            g_SysFrame.cells[y * 80 + x] = (unsigned short)(
                (unsigned char)(g_Frame[y][x].ch ? g_Frame[y][x].ch : ' ') |
                ((unsigned short)g_Frame[y][x].attr << 8));
    g_SysFrame.cursor_x = cursorVisible ? cursorCol : 0;
    g_SysFrame.cursor_y = cursorVisible ? cursorRow : 0;
    g_SysFrame.cursor_visible = cursorVisible;

    // Render the composed 80x25 grid into the ARGB back buffer at 2x scale
    // (16x32 px per cell) using the kernel VGA font. This preserves exact
    // visual parity with the text-cell mode while giving us a pixel-backed
    // buffer that SYS_FB_BLIT can present.
    if (g_FbMode && g_FontLoaded)
        render_argb_buffer(g_Frame, g_ArgbBuf, cursorVisible ? cursorCol : -1,
                           cursorVisible ? cursorRow : -1);

    // Presentation: pixel-backed blit first, then text-mode fallbacks.
    present_argb_buffer(g_ArgbBuf, cursorVisible ? cursorCol : -1,
                        cursorVisible ? cursorRow : -1);
}

// ---------------------------------------------------------------------------
// Main loop
// ---------------------------------------------------------------------------

int main(int argc, char** argv, char** envp)
{
    (void)argc; (void)argv; (void)envp;

    // Prefer the 1280x720 pixel framebuffer; fall back to the VGA text
    // console when the display does not support it.
    {
        SyscallFbInfo fbi;
        if (fb_info(&fbi) == 0 && fbi.fb_active &&
            fb_enable(FB_MODE_1280x720x32) == 0)
        {
            g_FbMode = 1;
            // Fetch the kernel's 8x16 VGA font for the ARGB blitter. Without
            // it the compositor falls back to the text presentation paths.
            if (fb_get_font(g_Font) == 0)
                g_FontLoaded = 1;
        }
    }

    term_clear(&g_ShellTerm);
    term_clear(&g_MicoTerm);
    win_init();
    manta_load("/");

    win_open(APP_SHELL);
    draw();

    if (session_start_shell() != 0)
    {
        const char* msg = "gui: failed to start /bin/shell.elf\n";
        term_feed(&g_ShellTerm, msg, (int)strlen(msg));
        g_ShellDead = 1;
    }

    int prevButtons = 0;
    int quit = 0;

    draw();

    while (!quit)
    {
        int activity = 0;

        for (;;)
        {
            unsigned char ch = 0;
            int nk = read_raw(FD_STDIN, &ch, 1);
            if (nk != 1)
                break;
            keyboard_input(ch, &quit);
            activity = 1;
            if (quit)
                break;
        }
        if (quit)
            break;

        if (!g_ShellDead && g_ShellOut >= 0)
        {
            char buf[256];
            int n;
            while ((n = read_raw(g_ShellOut, buf, sizeof(buf))) > 0)
            {
                term_feed(&g_ShellTerm, buf, n);
                activity = 1;
            }
            if (n == 0)
            {
                int st = 0;
                if (waitpid(g_ShellPid, &st, WNOHANG) == g_ShellPid)
                    (void)st;
                g_ShellDead = 1;
                close(g_ShellOut);
                g_ShellOut = -1;
                activity = 1;
            }
        }

        if (!g_MicoDead && g_MicoOut >= 0)
        {
            char buf[256];
            int n;
            while ((n = read_raw(g_MicoOut, buf, sizeof(buf))) > 0)
            {
                term_feed(&g_MicoTerm, buf, n);
                activity = 1;
            }
            if (n == 0)
            {
                session_mico_end();
                activity = 1;
            }
        }

        int mouseMoved = 0;
        InputEvent ev;
        while (input_next(&ev) > 0)
        {
            if (ev.type != INPUT_EVENT_MOUSE)
                continue;
            int mx = ev.x;
            int my = ev.y;
            if (mx < 0) mx = 0;
            if (mx > 79) mx = 79;
            if (my < 0) my = 0;
            if (my > 24) my = 24;
            if (mx != g_MouseX || my != g_MouseY)
            {
                g_MouseX = mx;
                g_MouseY = my;
                mouseMoved = 1;
                mouse_move(mx, my, ev.buttons);
            }

            if (ev.wheel != 0)
            {
                if (g_Focus == APP_MANTA)
                    manta_scroll(ev.wheel);
                else if (g_Focus >= 0)
                {
                    Term* t = term_for(g_Focus);
                    t->scrollBack += ev.wheel * 3;
                    term_clamp_scroll(t, term_view_rows(g_Focus));
                }
                activity = 1;
            }

            int leftPressed = (ev.pressed & 1) || ((ev.buttons & 1) && !(prevButtons & 1));
            int rightPressed = (ev.pressed & 2) || ((ev.buttons & 2) && !(prevButtons & 2));
            if (leftPressed)
            {
                mouse_press(mx, my, 1);
                activity = 1;
            }
            if (rightPressed)
            {
                mouse_press(mx, my, 2);
                activity = 1;
            }
            if ((ev.released & 1) || !(ev.buttons & 1))
                mouse_release();
            prevButtons = ev.buttons;
        }

        if (activity || mouseMoved)
            draw();
        else
            yield();
    }

    session_stop_shell();
    session_mico_terminate();
    if (g_FbMode)
        fb_enable(FB_MODE_OFF);
    printf("\x1b[0m\x1b[H");
    return 0;
}