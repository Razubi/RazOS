// gui - basic windowed desktop for RazOS.
//
// The GUI is the default (embedded) program. It hosts the shell as a child
// process connected by pipes: shell output is rendered into a scrollable
// terminal viewport (mouse wheel / scrollbar drag / PgUp/PgDn scroll the
// scrollback), and keyboard input is forwarded to the shell's stdin.
// Click the red [X] or press Ctrl+Q to quit (the shell child is terminated).

#include <stdio.h>
#include <unistd.h>
#include <syscall.h>
#include <string.h>
#include <signal.h>

// Layout: an 80x22 text grid presented at 2x (16x32 px per cell) on the
// 1280x720 framebuffer. Design blends macOS (top menubar, traffic lights,
// dock), Windows 11 (centered title, right-side close, taskbar) and
// Parrot OS (dark hacker theme, green accent).
#define WIN_X0 0
#define WIN_X1 79
#define WIN_TOP 1
#define WIN_BOT 20
#define VIEW_TOP 2
#define VIEW_BOT 18
#define VIEW_ROWS (VIEW_BOT - VIEW_TOP + 1)
#define STATUS_Y 19
#define SB_X 76
#define CLOSE_X0 76
#define CLOSE_X1 78
#define TERM_W (SB_X - 1 - (WIN_X0 + 2) + 1)
#define TERM_MAX_LINES 200
#define SCREEN_ROWS 22

typedef struct {
    char ch;
    unsigned char attr; // VGA attribute byte
} TermCell;

static TermCell g_Term[TERM_MAX_LINES][79];
static int g_TermLines = 1;
static int g_CurRow = 0;
static int g_CurCol = 0;
static unsigned char g_CurAttr = 0x07;
static int g_ScrollBack = 0; // lines scrolled up from the bottom

// --- damage tracking ---
// draw() only recomposes/presents regions whose source data changed.
//   dirty_terminal: shell output fed the terminal model (term_feed)
//   dirty_scroll:   viewport offset actually changed (wheel/drag/PgUp/PgDn,
//                   guarded by a before/after comparison at each site)
//   (mouse position is tracked for hit-testing only; there is no pointer
//    highlight/overlay in text mode)
//   dirty_chrome:   window frame/title/close button (forces dependents)
//   dirty_status:   status line text (shell starting/dead/running)
typedef struct {
    int dirty_terminal;
    int dirty_scroll;
    int dirty_chrome;
    int dirty_status;
} DamageFlags;

static DamageFlags g_Damage;

static void damage_clear(void)
{
    memset(&g_Damage, 0, sizeof(g_Damage));
}

static void damage_all(void)
{
    g_Damage.dirty_terminal = 1;
    g_Damage.dirty_scroll = 1;
    g_Damage.dirty_chrome = 1;
    g_Damage.dirty_status = 1;
}

static int damage_any(void)
{
    return g_Damage.dirty_terminal || g_Damage.dirty_scroll ||
           g_Damage.dirty_chrome || g_Damage.dirty_status;
}

static int g_MouseX = 40;
static int g_MouseY = 10;

// Framebuffer presentation: when g_FbMode is set the GUI renders its text
// grid as pixels at 1280x720 (2x scale) instead of the VGA text console.
static int g_FbMode = 0;
static int g_FbTextUnavailable = 0;

static int g_ShellPid = -1;
static int g_ShellDead = 0;
static int g_ShellStatus = 0;
static int g_InWrite = -1;  // pipe write end -> shell stdin
static int g_OutRead = -1;  // pipe read end <- shell stdout

// --- terminal model ---

static void term_put_cell(int row, int col, char c, unsigned char attr)
{
    if (row < 0 || row >= TERM_MAX_LINES || col < 0 || col >= TERM_W)
        return;
    g_Term[row][col].ch = c;
    g_Term[row][col].attr = attr;
}

static void term_new_line(void)
{
    if (g_TermLines >= TERM_MAX_LINES)
    {
        // Drop the oldest line.
        memmove(&g_Term[0][0], &g_Term[1][0],
                (size_t)(TERM_MAX_LINES - 1) * TERM_W * sizeof(TermCell));
        g_TermLines = TERM_MAX_LINES - 1;
        if (g_CurRow > 0)
            g_CurRow--;
    }
    if (g_CurRow + 1 >= g_TermLines)
        g_TermLines = g_CurRow + 2;
    g_CurRow++;
    if (g_CurRow >= TERM_MAX_LINES)
        g_CurRow = TERM_MAX_LINES - 1;
    for (int i = 0; i < TERM_W; i++)
        term_put_cell(g_CurRow, i, ' ', 0x07);
}

static void term_clear_all(void)
{
    for (int r = 0; r < TERM_MAX_LINES; r++)
        for (int c = 0; c < TERM_W; c++)
            term_put_cell(r, c, ' ', 0x07);
    g_TermLines = 1;
    g_CurRow = 0;
    g_CurCol = 0;
}

static void term_putc(char c)
{
    if (c == '\n')
    {
        g_CurCol = 0;
        term_new_line();
        return;
    }
    if (c == '\r')
    {
        g_CurCol = 0;
        return;
    }
    if (c == '\b')
    {
        if (g_CurCol > 0)
            g_CurCol--;
        return;
    }
    if (c == '\t')
    {
        while (g_CurCol % 4 != 0)
            term_putc(' ');
        return;
    }
    if (c < 32 || c == 127)
        return;

    if (g_CurCol >= TERM_W)
    {
        g_CurCol = 0;
        term_new_line();
    }
    term_put_cell(g_CurRow, g_CurCol, c, g_CurAttr);
    g_CurCol++;
}

// ANSI parser state (subset, mirroring the kernel VGA parser).
static int g_EscState = 0;
static int g_CsiParams[4];
static int g_CsiCount = 0;
static int g_CsiCur = 0;
static int g_CsiHave = 0;

static const unsigned char kAnsiToVga[8] = {0, 4, 2, 6, 1, 5, 3, 7};

static void term_sgr(void)
{
    int n = g_CsiCount;
    if (n <= 0 || (n == 1 && g_CsiParams[0] < 0))
    {
        g_CurAttr = 0x07;
        return;
    }
    for (int i = 0; i < n && i < 4; i++)
    {
        int p = g_CsiParams[i] < 0 ? 0 : g_CsiParams[i];
        if (p == 0)
            g_CurAttr = 0x07;
        else if (p == 1)
            g_CurAttr |= 0x08;
        else if (p == 7 || p == 27)
            g_CurAttr = (unsigned char)(((g_CurAttr & 0x0F) << 4) | ((g_CurAttr >> 4) & 0x0F));
        else if (p >= 30 && p <= 37)
            g_CurAttr = (unsigned char)((g_CurAttr & 0xF0) | kAnsiToVga[p - 30]);
        else if (p == 39)
            g_CurAttr = (unsigned char)((g_CurAttr & 0xF0) | 0x07);
        else if (p >= 40 && p <= 47)
            g_CurAttr = (unsigned char)((g_CurAttr & 0x0F) | (kAnsiToVga[p - 40] << 4));
        else if (p == 49)
            g_CurAttr = (unsigned char)(g_CurAttr & 0x0F);
        else if (p >= 90 && p <= 97)
            g_CurAttr = (unsigned char)((g_CurAttr & 0xF0) | (kAnsiToVga[p - 90] + 8));
        else if (p >= 100 && p <= 107)
            g_CurAttr = (unsigned char)((g_CurAttr & 0x0F) | (((kAnsiToVga[p - 100] + 8) << 4) & 0xF0));
    }
}

static void term_csi_final(char fin)
{
    int p0 = g_CsiCount > 0 ? g_CsiParams[0] : -1;
    int p1 = g_CsiCount > 1 ? g_CsiParams[1] : -1;

    switch (fin)
    {
        case 'H':
        case 'f':
            // Screen-relative in practice (shell only homes after clear).
            g_CurRow = p0 > 0 ? p0 - 1 : 0;
            g_CurCol = p1 > 0 ? p1 - 1 : 0;
            if (g_CurRow >= g_TermLines)
                g_CurRow = g_TermLines - 1;
            if (g_CurRow < 0)
                g_CurRow = 0;
            if (g_CurCol < 0)
                g_CurCol = 0;
            if (g_CurCol >= TERM_W)
                g_CurCol = TERM_W - 1;
            break;
        case 'A':
            g_CurRow -= p0 > 0 ? p0 : 1;
            if (g_CurRow < 0) g_CurRow = 0;
            break;
        case 'B':
            g_CurRow += p0 > 0 ? p0 : 1;
            if (g_CurRow >= g_TermLines)
            {
                g_CurRow = g_TermLines - 1;
                term_new_line();
            }
            break;
        case 'C':
            g_CurCol += p0 > 0 ? p0 : 1;
            if (g_CurCol >= TERM_W) g_CurCol = TERM_W - 1;
            break;
        case 'D':
            g_CurCol -= p0 > 0 ? p0 : 1;
            if (g_CurCol < 0) g_CurCol = 0;
            break;
        case 'J':
            if (p0 == 2)
            {
                term_clear_all();
            }
            else
            {
                for (int c = g_CurCol; c < TERM_W; c++)
                    term_put_cell(g_CurRow, c, ' ', g_CurAttr);
                g_TermLines = g_CurRow + 1;
            }
            break;
        case 'K':
            for (int c = g_CurCol; c < TERM_W; c++)
                term_put_cell(g_CurRow, c, ' ', g_CurAttr);
            break;
        case 'm':
            term_sgr();
            break;
        default:
            break;
    }
}

static void term_feed(const char* data, int len)
{
    if (len > 0)
        g_Damage.dirty_terminal = 1;
    for (int i = 0; i < len; i++)
    {
        char c = data[i];
        if (g_EscState == 1)
        {
            g_EscState = (c == '[') ? 2 : 0;
            if (g_EscState == 2)
            {
                g_CsiParams[0] = g_CsiParams[1] = g_CsiParams[2] = g_CsiParams[3] = -1;
                g_CsiCount = 1;
                g_CsiCur = 0;
                g_CsiHave = 0;
            }
            continue;
        }
        if (g_EscState == 2)
        {
            if (c >= '0' && c <= '9')
            {
                g_CsiCur = g_CsiCur * 10 + (c - '0');
                if (g_CsiCur > 10000) g_CsiCur = 10000;
                g_CsiHave = 1;
                continue;
            }
            if (c == ';')
            {
                if (g_CsiCount <= 4)
                    g_CsiParams[g_CsiCount - 1] = g_CsiHave ? g_CsiCur : -1;
                g_CsiCount++;
                g_CsiCur = 0;
                g_CsiHave = 0;
                continue;
            }
            if (c >= 0x3C && c <= 0x3F)
                continue;
            if (c >= 0x40 && c <= 0x7E)
            {
                if (g_CsiCount >= 1 && g_CsiCount <= 4)
                    g_CsiParams[g_CsiCount - 1] = g_CsiHave ? g_CsiCur : -1;
                g_EscState = 0;
                term_csi_final(c);
                continue;
            }
            g_EscState = 0;
            continue;
        }
        if (c == 0x1B)
        {
            g_EscState = 1;
            continue;
        }
        term_putc(c);
    }
}

// --- drawing ---

static void cup(int row0, int col0)
{
    printf("\x1b[%d;%dH", row0 + 1, col0 + 1);
}

static int max_scroll_back(void)
{
    int m = g_TermLines - VIEW_ROWS;
    return m > 0 ? m : 0;
}

static void clamp_scroll(void)
{
    if (g_ScrollBack < 0)
        g_ScrollBack = 0;
    if (g_ScrollBack > max_scroll_back())
        g_ScrollBack = max_scroll_back();
}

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

// Shadow frame for differential rendering (eliminates full-screen flicker).
typedef struct {
    char ch;
    unsigned char attr;
} ScreenCell;

static ScreenCell g_Shadow[25][80];
static ScreenCell g_Frame[25][80];
static int g_ShadowValid = 0;

static void frame_put(ScreenCell frame[25][80], int row, int col, char ch, unsigned char attr)
{
    if (row < 0 || row >= 25 || col < 0 || col >= 80)
        return;
    frame[row][col].ch = ch;
    frame[row][col].attr = attr;
}

static void frame_fill(ScreenCell frame[25][80], int row, int col, int count, char ch, unsigned char attr)
{
    for (int i = 0; i < count; i++)
        frame_put(frame, row, col + i, ch, attr);
}

static void frame_puts(ScreenCell frame[25][80], int row, int col, const char* s, unsigned char attr)
{
    for (int i = 0; s[i] && col + i < 80; i++)
        frame_put(frame, row, col + i, s[i], attr);
}

// --- frame composition ---
// g_Frame is a persistent composed frame: regions not damaged keep their
// previous cells, so a pointer-only present only touches the old/new pointer
// cells. g_FrameValid is cleared until the first successful compose+present.

static int g_FrameValid = 0;
static int g_PresentUnavailable = 0; // latched once present_frame() returns -1
static SyscallFrame g_SysFrame;

static void compose_chrome(ScreenCell frame[25][80])
{
    // Desktop background: pure black (dark theme).
    for (int y = 0; y < 25; y++)
        for (int x = 0; x < 80; x++)
        {
            frame[y][x].ch = ' ';
            frame[y][x].attr = 0x00;
        }

    // --- Top menubar (macOS-style strip) ---
    for (int x = 0; x < 80; x++)
        frame_put(frame, 0, x, ' ', 0x0F);
    frame_puts(frame, 0, 1, "RazOS", 0x0A);  // green brand mark
    frame_puts(frame, 0, 8, "Terminal", 0x0F);
    frame_puts(frame, 0, 18, "Shell", 0x08);
    frame_puts(frame, 0, 25, "Files", 0x08);
    frame_puts(frame, 0, 32, "View", 0x08);
    frame_puts(frame, 0, 68, "Ctrl+Q quit", 0x08);

    // --- Window title bar ---
    // Dark gray strip: traffic lights (macOS, left), centered title
    // (Windows 11), close button (right).
    for (int x = WIN_X0; x <= WIN_X1; x++)
        frame_put(frame, WIN_TOP, x, ' ', 0x8F);
    frame_put(frame, WIN_TOP, WIN_X0, (char)0xDA, 0x8F); // top-left corner
    frame_put(frame, WIN_TOP, WIN_X1, (char)0xBF, 0x8F); // top-right corner
    frame_put(frame, WIN_TOP, 2, (char)0x07, 0x8C);      // red dot
    frame_put(frame, WIN_TOP, 4, (char)0x07, 0x8E);      // yellow dot
    frame_put(frame, WIN_TOP, 6, (char)0x07, 0x8A);      // green dot
    frame_puts(frame, WIN_TOP, 33, "RazOS Terminal", 0x8F);
    frame_puts(frame, WIN_TOP, CLOSE_X0, "[X]", 0x8C);

    // Side borders.
    for (int y = VIEW_TOP; y <= WIN_BOT - 1; y++)
    {
        frame_put(frame, y, WIN_X0, (char)0xB3, 0x08);
        frame_put(frame, y, WIN_X1, (char)0xB3, 0x08);
    }

    // Bottom border.
    frame_put(frame, WIN_BOT, WIN_X0, (char)0xC0, 0x08);
    for (int x = WIN_X0 + 1; x < WIN_X1; x++)
        frame_put(frame, WIN_BOT, x, (char)0xC4, 0x08);
    frame_put(frame, WIN_BOT, WIN_X1, (char)0xD9, 0x08);

    // --- Bottom dock / taskbar (Windows-style strip, Parrot green accent) ---
    for (int x = 0; x < 80; x++)
        frame_put(frame, SCREEN_ROWS - 1, x, ' ', 0x80);
    frame_puts(frame, SCREEN_ROWS - 1, 1, " RazOS ", 0x2F); // green pill
    frame_puts(frame, SCREEN_ROWS - 1, 9, "Terminal", 0x8F);
    frame_puts(frame, SCREEN_ROWS - 1, 19, "shell", 0x88);
    frame_puts(frame, SCREEN_ROWS - 1, 26, "mico", 0x88);
    frame_puts(frame, SCREEN_ROWS - 1, 32, "files", 0x88);
    frame_puts(frame, SCREEN_ROWS - 1, 68, "1280x720", 0x88);
}

static void compose_terminal(ScreenCell frame[25][80], int viewTop)
{
    // Terminal viewport background.
    for (int y = VIEW_TOP; y <= VIEW_BOT; y++)
        frame_fill(frame, y, WIN_X0 + 1, SB_X - (WIN_X0 + 1), ' ', 0x07);

    // Terminal lines.
    for (int r = 0; r < VIEW_ROWS; r++)
    {
        int idx = viewTop + r;
        if (idx >= g_TermLines)
            continue;
        for (int cix = 0; cix < TERM_W; cix++)
        {
            TermCell* cell = &g_Term[idx][cix];
            char ch = cell->ch ? cell->ch : ' ';
            frame_put(frame, VIEW_TOP + r, WIN_X0 + 2 + cix, ch, cell->attr);
        }
    }
}

static void compose_scrollbar(ScreenCell frame[25][80])
{
    int trackH = VIEW_ROWS;
    int thumbSize = (g_TermLines > 0) ? (VIEW_ROWS * VIEW_ROWS) / g_TermLines : VIEW_ROWS;
    if (thumbSize < 1)
        thumbSize = 1;
    if (thumbSize > trackH)
        thumbSize = trackH;
    int ms = max_scroll_back();
    int thumbStart = 0;
    if (ms > 0)
        thumbStart = ((ms - g_ScrollBack) * (trackH - thumbSize)) / ms;
    for (int r = 0; r < trackH; r++)
    {
        if (r >= thumbStart && r < thumbStart + thumbSize)
            frame_put(frame, VIEW_TOP + r, SB_X, (char)0xDB, 0x2F); // green thumb
        else
            frame_put(frame, VIEW_TOP + r, SB_X, (char)0xB0, 0x08); // dim track
    }
}

static void compose_status(ScreenCell frame[25][80])
{
    const char* msg = g_ShellPid < 0 && !g_ShellDead
        ? "Starting shell..."
        : (g_ShellDead
            ? "[shell exited]  Ctrl+Q or click [X] to quit"
            : "Wheel: scroll   Drag scrollbar   Ctrl+Q: quit");
    int width = WIN_X1 - WIN_X0 - 1;
    frame_fill(frame, STATUS_Y, WIN_X0 + 1, width, ' ', 0x00);
    for (int i = 0; i + 1 < width && msg[i]; i++)
        frame_put(frame, STATUS_Y, WIN_X0 + 2 + i, msg[i], 0x0A); // green status
}

// Fallback when SYS_PRESENT_FRAME is unavailable (present_frame() == -1,
// e.g. a kernel built before the syscall landed): the previous batched
// ANSI differential emit against g_Shadow, one write per frame.
static void emit_ansi_fallback(ScreenCell frame[25][80], int viewTop)
{
    // Text cursor placement target.
    int curScreenRow = VIEW_TOP + (g_CurRow - viewTop);
    int curScreenCol = WIN_X0 + 2 + g_CurCol;
    int cursorVisible = (!g_ShellDead && curScreenRow >= VIEW_TOP && curScreenRow <= VIEW_BOT &&
                         curScreenCol >= WIN_X0 + 2 && curScreenCol < SB_X);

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

    // Always place cursor at the logical position (or park it) so the
    // hardware cursor matches the terminal state.
    if (cursorVisible)
        out_cup(curScreenRow, curScreenCol);
    else
        out_cup(24, 79);
    out_str("\x1b[0m");
    out_flush();

    for (int y = 0; y < 25; y++)
        for (int x = 0; x < 80; x++)
            g_Shadow[y][x] = frame[y][x];
    g_ShadowValid = 1;
}

static void draw(void)
{
    int scrollBefore = g_ScrollBack;
    clamp_scroll();
    if (g_ScrollBack != scrollBefore)
        g_Damage.dirty_scroll = 1;

    if (!g_FrameValid)
        damage_all();
    if (!damage_any())
        return;

    int viewTop = g_TermLines - VIEW_ROWS - g_ScrollBack;
    if (viewTop < 0)
        viewTop = 0;

    if (g_Damage.dirty_chrome)
    {
        compose_chrome(g_Frame);
        // Chrome overwrites the viewport/scrollbar/status interiors; their
        // layers must be recomposed on top of it.
        g_Damage.dirty_terminal = 1;
        g_Damage.dirty_scroll = 1;
        g_Damage.dirty_status = 1;
    }
    if (g_Damage.dirty_terminal || g_Damage.dirty_scroll)
    {
        compose_terminal(g_Frame, viewTop);
        // Thumb size/position depend on both line count and scroll offset,
        // so terminal output (which may grow the scrollback) moves it too.
        compose_scrollbar(g_Frame);
    }
    if (g_Damage.dirty_status)
        compose_status(g_Frame);

    // Text cursor: logical cell when the cursor row is in the viewport.
    int curScreenRow = VIEW_TOP + (g_CurRow - viewTop);
    int curScreenCol = WIN_X0 + 2 + g_CurCol;
    int cursorVisible = (!g_ShellDead && curScreenRow >= VIEW_TOP && curScreenRow <= VIEW_BOT &&
                         curScreenCol >= WIN_X0 + 2 && curScreenCol < SB_X);

    // Pack the composed grid into the text-cell frame (char | attr<<8).
    for (int y = 0; y < 25; y++)
        for (int x = 0; x < 80; x++)
            g_SysFrame.cells[y * 80 + x] = (unsigned short)(
                (unsigned char)(g_Frame[y][x].ch ? g_Frame[y][x].ch : ' ') |
                ((unsigned short)g_Frame[y][x].attr << 8));
    g_SysFrame.cursor_x = cursorVisible ? curScreenCol : 0;
    g_SysFrame.cursor_y = cursorVisible ? curScreenRow : 0;
    g_SysFrame.cursor_visible = cursorVisible;

    // Graphics mode: render the grid as pixels via the kernel font
    // (2x scale = 16x32 px per cell on 1280x720). The VGA text buffer is
    // kept in sync too (cheap) so debuggers and smoke tests can read it.
    if (g_FbMode && !g_FbTextUnavailable)
    {
        SyscallFbText t;
        t.cells = g_SysFrame.cells;
        t.cols = 80;
        t.rows = SCREEN_ROWS;
        t.scale = 2;
        t.cursor_x = curScreenCol;
        t.cursor_y = curScreenRow;
        t.cursor_visible = cursorVisible;

        int rc = fb_text(&t);
        if (rc == 0)
        {
            if (!g_PresentUnavailable && present_frame(&g_SysFrame) < 0)
                g_PresentUnavailable = 1;
            damage_clear();
            g_FrameValid = 1;
            return;
        }
        g_FbTextUnavailable = 1; // fall back to the text-mode presenter
    }

    if (!g_PresentUnavailable)
    {
        int rc = present_frame(&g_SysFrame);
        if (rc >= 0)
        {
            // Keep the ANSI shadow in sync so a later fallback diffs
            // against the last frame actually shown.
            for (int y = 0; y < 25; y++)
                for (int x = 0; x < 80; x++)
                    g_Shadow[y][x] = g_Frame[y][x];
            g_ShadowValid = 1;
            damage_clear();
            g_FrameValid = 1;
            return;
        }
        if (rc == -1)
            g_PresentUnavailable = 1; // absent syscall: stop retrying it
    }

    emit_ansi_fallback(g_Frame, viewTop);
    damage_clear();
    g_FrameValid = 1;
}

// --- shell child management ---

static int start_shell(void)
{
    int inPipe[2];
    int outPipe[2];
    if (pipe(inPipe) != 0 || pipe(outPipe) != 0)
        return -1;

    int savedIn = dup(0);
    int savedOut = dup(1);
    int savedErr = dup(2); // stderr is routed to the terminal as well
    if (savedIn < 0 || savedOut < 0)
    {
        // Without saved copies we cannot restore our own stdin/stdout after
        // dup2'ing the pipes over them; fail instead of silently leaving
        // fd 0/1 pointing at a pipe (typing would appear completely dead).
        if (savedIn >= 0) close(savedIn);
        if (savedOut >= 0) close(savedOut);
        close(inPipe[0]); close(inPipe[1]);
        close(outPipe[0]); close(outPipe[1]);
        return -1;
    }
    // Mark the pair as the terminal session before dup2/spawn so the shell
    // inherits slave ends with the viewport size (best-effort: the session
    // still works over plain pipes if marking fails).
    (void)terminal_session(inPipe[1], outPipe[0], TERM_W, VIEW_ROWS);

    dup2(inPipe[0], 0);
    dup2(outPipe[1], 1);
    if (savedErr >= 0)
        dup2(outPipe[1], 2); // children's stderr shows up in the terminal too
    // The slave ends now live on fd 0/1; close the originals before spawn
    // so the child does not inherit redundant open fds (the inherited
    // table is only 16 entries and shell children need room to dup/pipe).
    close(inPipe[0]);
    close(outPipe[1]);

    char* argv[2];
    argv[0] = "shell";
    argv[1] = (char*)0;
    int pid = spawn("/bin/shell.elf", argv, (char* const*)0);

    if (savedIn >= 0) { dup2(savedIn, 0); close(savedIn); }
    if (savedOut >= 0) { dup2(savedOut, 1); close(savedOut); }
    if (savedErr >= 0) { dup2(savedErr, 2); close(savedErr); }
    close(inPipe[0]);
    close(outPipe[1]);

    if (pid < 0)
        return -1;

    g_InWrite = inPipe[1];
    g_OutRead = outPipe[0];
    g_ShellPid = pid;
    g_ShellDead = 0;
    g_Damage.dirty_status = 1; // "Starting shell..." -> running help text
    return 0;
}

static void stop_shell(void)
{
    if (g_ShellPid > 0 && !g_ShellDead)
    {
        kill(g_ShellPid, SIGTERM);
        int st = 0;
        waitpid(g_ShellPid, &st, 0);
        g_ShellDead = 1;
        g_ShellStatus = st;
    }
    if (g_InWrite >= 0) { close(g_InWrite); g_InWrite = -1; }
    if (g_OutRead >= 0) { close(g_OutRead); g_OutRead = -1; }
}

int main(int argc, char** argv, char** envp)
{
    (void)argc; (void)argv; (void)envp;

    // Prefer the 1280x720 pixel framebuffer; fall back to the VGA text
    // console when the display does not support it (or the syscall is
    // missing from an older kernel).
    {
        SyscallFbInfo fbi;
        if (fb_info(&fbi) == 0 && fbi.fb_active &&
            fb_enable(FB_MODE_1280x720x32) == 0)
            g_FbMode = 1;
    }

    term_clear_all();

    // Draw immediately so the screen transitions to the GUI at boot; the
    // (slow, interrupts-masked) shell spawn happens between the two draws.
    draw();

    if (start_shell() != 0)
    {
        const char* msg = "gui: failed to start /bin/shell.elf\n";
        term_feed(msg, (int)strlen(msg));
        g_ShellDead = 1;
        g_Damage.dirty_status = 1;
    }

    int dragging = 0;
    int prevButtons = 0;
    int quit = 0;
    int pendCh = -1; // keystroke waiting for pipe space (shell not draining)

    draw();

    while (!quit)
    {
        int activity = 0;

        // 1) Keyboard first: drain every pending byte so typing is never
        //    starved by mouse/pipe redraws. Forward to the shell except
        //    GUI control keys (Ctrl+Q, PgUp/PgDn viewport scroll).
        //    Forwarding uses write_raw with a pending-byte retry so a full
        //    pipe (shell busy elsewhere) can never stall the GUI loop.
        for (;;)
        {
            if (pendCh >= 0)
            {
                unsigned char pb = (unsigned char)pendCh;
                int w = write_raw(g_InWrite, &pb, 1);
                if (w == 1)
                {
                    pendCh = -1;
                    activity = 1;
                }
                else if (w == -11)
                {
                    break; // pipe full: retry next iteration
                }
                else
                {
                    // Pipe broken (shell exited): drop pending byte, stop forwarding.
                    pendCh = -1;
                    g_ShellDead = 1;
                    g_Damage.dirty_status = 1;
                }
            }

            unsigned char ch = 0;
            int nk = read_raw(FD_STDIN, &ch, 1);
            if (nk != 1)
                break;

            if (ch == 0x11) // Ctrl+Q quits the GUI
            {
                quit = 1;
                break;
            }
            else if (ch == 0x88) // PgDn sentinel: scroll viewport
            {
                int oldScroll = g_ScrollBack;
                g_ScrollBack -= VIEW_ROWS;
                clamp_scroll();
                if (g_ScrollBack != oldScroll)
                {
                    g_Damage.dirty_scroll = 1;
                    activity = 1;
                }
            }
            else if (ch == 0x87) // PgUp sentinel
            {
                int oldScroll = g_ScrollBack;
                g_ScrollBack += VIEW_ROWS;
                clamp_scroll();
                if (g_ScrollBack != oldScroll)
                {
                    g_Damage.dirty_scroll = 1;
                    activity = 1;
                }
            }
            else if (ch == 0x8A || ch == 0x8B)
            {
                // Wheel sentinel injected into keyboard ring by mouse driver.
                // SYS_MOUSE already delivers wheel deltas to the GUI; swallowing
                // here prevents double-scroll and keeps wheel from moving shell
                // history while the user is scrolling the GUI viewport.
            }
            else if (!g_ShellDead && g_InWrite >= 0)
            {
                int w = write_raw(g_InWrite, &ch, 1);
                if (w == 1)
                    activity = 1;
                else if (w == -11)
                    pendCh = ch; // pipe full: retry next iteration
            }
        }
        if (quit)
            break;

        // 2) Drain all pending shell output.
        if (!g_ShellDead && g_OutRead >= 0)
        {
            char buf[256];
            int n;
            while ((n = read_raw(g_OutRead, buf, sizeof(buf))) > 0)
            {
                term_feed(buf, n);
                activity = 1;
            }
            if (n == 0)
            {
                // EOF: shell exited and closed its stdout.
                int st = 0;
                if (waitpid(g_ShellPid, &st, WNOHANG) == g_ShellPid)
                    g_ShellStatus = st;
                g_ShellDead = 1;
                g_Damage.dirty_status = 1;
                close(g_OutRead);
                g_OutRead = -1;
                activity = 1;
            }
        }
        else if (!g_ShellDead)
        {
            int st = 0;
            if (waitpid(g_ShellPid, &st, WNOHANG) == g_ShellPid)
            {
                g_ShellDead = 1;
                g_ShellStatus = st;
                g_Damage.dirty_status = 1;
                activity = 1;
            }
        }

        // 3) Drain pending mouse events from the unified input queue
        //    (latest position wins; button transitions and wheel deltas
        //    applied per event). KEY events are drained and ignored here:
        //    keyboard bytes still arrive via the stdin path above, which
        //    forwards them to the shell. SYS_MOUSE remains for fbtest,
        //    which the kernel gates to the framebuffer owner.
        int mouseMoved = 0;
        InputEvent ev;
        while (input_next(&ev) > 0)
        {
            if (ev.type != INPUT_EVENT_MOUSE)
                continue;
            // Position authority is the kernel's absolute cell position
            // (ev.x/ev.y, accumulated there from raw counts with clamping).
            // Re-deriving position from deltas in the GUI duplicated that
            // scaling and drifted from it (highlight offset, scrollbar
            // hit-test misses at the edges).
            int newX = ev.x;
            int newY = ev.y;
            if (newX < 0) newX = 0;
            if (newX > 79) newX = 79;
            if (newY < 0) newY = 0;
            if (newY > 24) newY = 24;
            if (newX != g_MouseX || newY != g_MouseY)
            {
                g_MouseX = newX;
                g_MouseY = newY;
                mouseMoved = 1; // tracked for hit-testing; no visual pointer in text mode
            }

            if (ev.wheel != 0)
            {
                // wheel up (+): view older lines; wheel down (-): newer lines
                int oldScroll = g_ScrollBack;
                g_ScrollBack += ev.wheel * 3;
                clamp_scroll();
                if (g_ScrollBack != oldScroll)
                {
                    g_Damage.dirty_scroll = 1;
                    activity = 1;
                }
            }

            // Edge detection: ev.pressed (new) is authoritative when set;
            // fall back to the prevButtons edge when it is 0 (older kernel
            // or a plain move event while the button is held).
            int pressed = (ev.pressed & 1) || ((ev.buttons & 1) && !(prevButtons & 1));
            if (pressed)
            {
                if (g_MouseY == WIN_TOP && g_MouseX >= CLOSE_X0 && g_MouseX <= CLOSE_X1)
                    quit = 1;
                else if (g_MouseX >= SB_X - 2 && g_MouseX <= SB_X + 2 &&
                         g_MouseY >= VIEW_TOP && g_MouseY <= VIEW_BOT)
                {
                    dragging = 1;
                    activity = 1;
                }
            }

            if (dragging && ((ev.released & 1) || !(ev.buttons & 1)))
            {
                dragging = 0;
                activity = 1;
            }
            else if (dragging)
            {
                int oldScroll = g_ScrollBack;
                int ms = max_scroll_back();
                int trackH = VIEW_ROWS;
                int rel = g_MouseY - VIEW_TOP;
                if (rel < 0) rel = 0;
                if (rel > trackH - 1) rel = trackH - 1;
                g_ScrollBack = ms - (ms > 0 ? (rel * ms) / (trackH - 1) : 0);
                clamp_scroll();
                if (g_ScrollBack != oldScroll)
                {
                    g_Damage.dirty_scroll = 1;
                    activity = 1;
                }
            }

            prevButtons = ev.buttons;
            if (quit)
                break;
        }
        if (quit)
            break;

        if (activity || mouseMoved)
            draw();
        else
            yield();
    }

    stop_shell();
    if (g_FbMode)
        fb_enable(FB_MODE_OFF); // restore the text console
    printf("\x1b[0m\x1b[H");
    return 0;
}
