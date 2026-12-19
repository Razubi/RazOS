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
//   Manta     file manager (drawn by this process)
//   Mico      text editor, spawned as a child on its own terminal session
//   Terminal  the shell, hosted as a child over pipes
// Each terminal app owns its own terminal state (Term), so both can be open
// and visible at the same time.
//
// Design language blends macOS (menubar, traffic lights), Windows 11 (window
// controls, taskbar) and Parrot OS (dark theme, green accent). The terminal
// uses a dark background so bright ANSI colors stay legible, and desktop
// icons show a filled green highlight on hover/selection.

#include <stdio.h>
#include <unistd.h>
#include <syscall.h>
#include <string.h>
#include <signal.h>

// ---------------------------------------------------------------------------
// Layout
// ---------------------------------------------------------------------------
#define SCREEN_W     80
#define SCREEN_ROWS  22      // rows presented at 1280x720 (2x scale)
#define MENUBAR_Y    0
#define DESK_TOP     1
#define DESK_BOT     20
#define TASKBAR_Y    21

// Default terminal attribute: light gray on black. The desktop uses a dark
// theme with a green accent; a light-gray console background made the shell's
// bright-cyan/green ANSI colors unreadable and clashed with Manta's dark list.
#define TERM_DEFAULT_ATTR 0x0F

// Terminal windows: TERM_W text columns + 1 scrollbar column, inside borders.
#define TERM_W        64
#define TERM_VIEW     16     // default viewport rows
#define TERM_WIN_W    (TERM_W + 3)          // borders + text + scrollbar
#define TERM_WIN_H    (TERM_VIEW + 2)       // title bar + viewport + bottom
#define TERM_MAX_LINES 200

// Manta window default size.
#define MANTA_WIN_W   64
#define MANTA_WIN_H   16

// Taskbar button zones (row TASKBAR_Y).
#define DOCK_MANTA_X0 9
#define DOCK_MANTA_X1 15
#define DOCK_MICO_X0  17
#define DOCK_MICO_X1  22
#define DOCK_TERM_X0  24
#define DOCK_TERM_X1  33

// ---------------------------------------------------------------------------
// Terminal model (one instance per terminal app)
// ---------------------------------------------------------------------------
typedef struct {
    char ch;
    unsigned char attr; // VGA attribute byte
} TermCell;

typedef struct {
    TermCell cells[TERM_MAX_LINES][TERM_W];
    int lines;          // lines in use (>= 1)
    int curRow, curCol;
    unsigned char curAttr;
    // ANSI parser state.
    int escState, csiParams[4], csiCount, csiCur, csiHave;
    int scrollBack;     // lines scrolled up from the bottom
} Term;

static Term g_ShellTerm;
static Term g_MicoTerm;

static void term_put_cell(Term* t, int row, int col, char c, unsigned char attr)
{
    if (row < 0 || row >= TERM_MAX_LINES || col < 0 || col >= TERM_W)
        return;
    t->cells[row][col].ch = c;
    t->cells[row][col].attr = attr;
}

static void term_new_line(Term* t)
{
    if (t->lines >= TERM_MAX_LINES)
    {
        // Drop the oldest line.
        memmove(&t->cells[0][0], &t->cells[1][0],
                (size_t)(TERM_MAX_LINES - 1) * TERM_W * sizeof(TermCell));
        t->lines = TERM_MAX_LINES - 1;
        if (t->curRow > 0)
            t->curRow--;
    }
    if (t->curRow + 1 >= t->lines)
        t->lines = t->curRow + 2;
    t->curRow++;
    if (t->curRow >= TERM_MAX_LINES)
        t->curRow = TERM_MAX_LINES - 1;
    for (int i = 0; i < TERM_W; i++)
        term_put_cell(t, t->curRow, i, ' ', TERM_DEFAULT_ATTR);
}

static void term_clear(Term* t)
{
    for (int r = 0; r < TERM_MAX_LINES; r++)
        for (int c = 0; c < TERM_W; c++)
            term_put_cell(t, r, c, ' ', TERM_DEFAULT_ATTR);
    t->lines = 1;
    t->curRow = 0;
    t->curCol = 0;
    t->curAttr = TERM_DEFAULT_ATTR;
    t->escState = 0;
    t->csiParams[0] = t->csiParams[1] = t->csiParams[2] = t->csiParams[3] = -1;
    t->csiCount = 0;
    t->csiCur = 0;
    t->csiHave = 0;
    t->scrollBack = 0;
}

static void term_putc(Term* t, char c)
{
    if (c == '\n')
    {
        t->curCol = 0;
        term_new_line(t);
        return;
    }
    if (c == '\r')
    {
        t->curCol = 0;
        return;
    }
    if (c == '\b')
    {
        if (t->curCol > 0)
            t->curCol--;
        return;
    }
    if (c == '\t')
    {
        while (t->curCol % 4 != 0)
            term_putc(t, ' ');
        return;
    }
    if (c < 32 || c == 127)
        return;

    if (t->curCol >= TERM_W)
    {
        t->curCol = 0;
        term_new_line(t);
    }
    term_put_cell(t, t->curRow, t->curCol, c, t->curAttr);
    t->curCol++;
}

static const unsigned char kAnsiToVga[8] = {0, 4, 2, 6, 1, 5, 3, 7};

static void term_sgr(Term* t)
{
    int n = t->csiCount;
    if (n <= 0 || (n == 1 && t->csiParams[0] < 0))
    {
        t->curAttr = TERM_DEFAULT_ATTR;
        return;
    }
    for (int i = 0; i < n && i < 4; i++)
    {
        int p = t->csiParams[i] < 0 ? 0 : t->csiParams[i];
        if (p == 0)
            t->curAttr = TERM_DEFAULT_ATTR;
        else if (p == 1)
            t->curAttr |= 0x08;
        else if (p == 7 || p == 27)
            t->curAttr = (unsigned char)(((t->curAttr & 0x0F) << 4) | ((t->curAttr >> 4) & 0x0F));
        else if (p >= 30 && p <= 37)
            t->curAttr = (unsigned char)((t->curAttr & 0xF0) | kAnsiToVga[p - 30]);
        else if (p == 39)
            t->curAttr = (unsigned char)((t->curAttr & 0xF0) | (TERM_DEFAULT_ATTR & 0x0F));
        else if (p >= 40 && p <= 47)
            t->curAttr = (unsigned char)((t->curAttr & 0x0F) | (kAnsiToVga[p - 40] << 4));
        else if (p == 49)
            t->curAttr = (unsigned char)(t->curAttr & 0x0F);
        else if (p >= 90 && p <= 97)
            t->curAttr = (unsigned char)((t->curAttr & 0xF0) | (kAnsiToVga[p - 90] + 8));
        else if (p >= 100 && p <= 107)
            t->curAttr = (unsigned char)((t->curAttr & 0x0F) | (((kAnsiToVga[p - 100] + 8) << 4) & 0xF0));
    }
}

static void term_csi_final(Term* t, char fin)
{
    int p0 = t->csiCount > 0 ? t->csiParams[0] : -1;

    switch (fin)
    {
        case 'H':
        case 'f':
            t->curRow = p0 > 0 ? p0 - 1 : 0;
            t->curCol = t->csiCount > 1 && t->csiParams[1] > 0 ? t->csiParams[1] - 1 : 0;
            if (t->curRow >= t->lines)
                t->curRow = t->lines - 1;
            if (t->curRow < 0)
                t->curRow = 0;
            if (t->curCol < 0)
                t->curCol = 0;
            if (t->curCol >= TERM_W)
                t->curCol = TERM_W - 1;
            break;
        case 'A':
            t->curRow -= p0 > 0 ? p0 : 1;
            if (t->curRow < 0) t->curRow = 0;
            break;
        case 'B':
            t->curRow += p0 > 0 ? p0 : 1;
            if (t->curRow >= t->lines)
            {
                t->curRow = t->lines - 1;
                term_new_line(t);
            }
            break;
        case 'C':
            t->curCol += p0 > 0 ? p0 : 1;
            if (t->curCol >= TERM_W) t->curCol = TERM_W - 1;
            break;
        case 'D':
            t->curCol -= p0 > 0 ? p0 : 1;
            if (t->curCol < 0) t->curCol = 0;
            break;
        case 'J':
            if (p0 == 2)
            {
                term_clear(t);
            }
            else
            {
                for (int c = t->curCol; c < TERM_W; c++)
                    term_put_cell(t, t->curRow, c, ' ', t->curAttr);
                t->lines = t->curRow + 1;
            }
            break;
        case 'K':
            for (int c = t->curCol; c < TERM_W; c++)
                term_put_cell(t, t->curRow, c, ' ', t->curAttr);
            break;
        case 'm':
            term_sgr(t);
            break;
        default:
            break;
    }
}

static void term_feed(Term* t, const char* data, int len)
{
    for (int i = 0; i < len; i++)
    {
        char c = data[i];
        if (t->escState == 1)
        {
            t->escState = (c == '[') ? 2 : 0;
            if (t->escState == 2)
            {
                t->csiParams[0] = t->csiParams[1] = t->csiParams[2] = t->csiParams[3] = -1;
                t->csiCount = 1;
                t->csiCur = 0;
                t->csiHave = 0;
            }
            continue;
        }
        if (t->escState == 2)
        {
            if (c >= '0' && c <= '9')
            {
                t->csiCur = t->csiCur * 10 + (c - '0');
                if (t->csiCur > 10000) t->csiCur = 10000;
                t->csiHave = 1;
                continue;
            }
            if (c == ';')
            {
                if (t->csiCount <= 4)
                    t->csiParams[t->csiCount - 1] = t->csiHave ? t->csiCur : -1;
                t->csiCount++;
                t->csiCur = 0;
                t->csiHave = 0;
                continue;
            }
            if (c >= 0x3C && c <= 0x3F)
                continue;
            if (c >= 0x40 && c <= 0x7E)
            {
                if (t->csiCount >= 1 && t->csiCount <= 4)
                    t->csiParams[t->csiCount - 1] = t->csiHave ? t->csiCur : -1;
                t->escState = 0;
                term_csi_final(t, c);
                continue;
            }
            t->escState = 0;
            continue;
        }
        if (c == 0x1B)
        {
            t->escState = 1;
            continue;
        }
        term_putc(t, c);
    }
}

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
// Text frame helpers
// ---------------------------------------------------------------------------
typedef struct {
    char ch;
    unsigned char attr;
} ScreenCell;

static ScreenCell g_Shadow[25][80];
static ScreenCell g_Frame[25][80];
static int g_ShadowValid = 0;
static SyscallFrame g_SysFrame;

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

// ---------------------------------------------------------------------------
// Apps and windows
// ---------------------------------------------------------------------------
#define APP_MANTA 0
#define APP_MICO  1
#define APP_SHELL 2
#define NUM_APPS  3

typedef struct {
    int open;
    int minimized;
    int maximized;
    int x, y, w, h;     // outer rect, border included
    int px, py, pw, ph; // restore rect while maximized
    int z;             // z-order, higher = front
} AppWindow;

static AppWindow g_Win[NUM_APPS];
static int g_Focus = -1;   // focused app, -1 = desktop
static int g_NextZ = 1;
static int g_DragApp = -1; // window being dragged
static int g_DragDX = 0;
static int g_DragDY = 0;
static int g_DragScroll = -1; // terminal app whose scrollbar is dragged

static int g_FbMode = 0;
static int g_FbTextUnavailable = 0;
static int g_PresentUnavailable = 0;

static int g_MouseX = 40;
static int g_MouseY = 10;

static const char* app_title(int app)
{
    switch (app)
    {
        case APP_MANTA: return "Manta";
        case APP_MICO:  return "Mico";
        default:        return "RazOS Terminal";
    }
}

static Term* term_for(int app)
{
    return app == APP_MICO ? &g_MicoTerm : &g_ShellTerm;
}

static int term_view_rows(int app)
{
    int rows = g_Win[app].h - 2;
    return rows > 0 ? rows : 1;
}

static int term_view_top(Term* t, int rows)
{
    int top = t->lines - rows - t->scrollBack;
    return top > 0 ? top : 0;
}

static int term_max_scroll(Term* t, int rows)
{
    int m = t->lines - rows;
    return m > 0 ? m : 0;
}

static void term_clamp_scroll(Term* t, int rows)
{
    if (t->scrollBack < 0)
        t->scrollBack = 0;
    if (t->scrollBack > term_max_scroll(t, rows))
        t->scrollBack = term_max_scroll(t, rows);
}

// ---------------------------------------------------------------------------
// Sessions: the shell and the Mico editor
// ---------------------------------------------------------------------------
static int g_ShellIn = -1, g_ShellOut = -1, g_ShellPid = -1, g_ShellDead = 0;
static int g_MicoIn = -1, g_MicoOut = -1, g_MicoPid = -1, g_MicoDead = 1;

static int start_session(const char* path, char* const* argv, int* inFd, int* outFd, const char* name)
{
    (void)name;
    int inPipe[2];
    int outPipe[2];
    if (pipe(inPipe) != 0)
        return -1;
    if (pipe(outPipe) != 0)
    {
        close(inPipe[0]);
        close(inPipe[1]);
        return -1;
    }

    int savedIn = dup(0);
    int savedOut = dup(1);
    int savedErr = dup(2);

    (void)terminal_session(inPipe[1], outPipe[0], TERM_W, TERM_VIEW);

    dup2(inPipe[0], 0);
    dup2(outPipe[1], 1);
    if (savedErr >= 0)
        dup2(outPipe[1], 2); // the app's stderr shows in its terminal too
    close(inPipe[0]);
    close(outPipe[1]);

    int pid = spawn(path, argv, (char* const*)0);

    if (savedIn >= 0) { dup2(savedIn, 0); close(savedIn); }
    if (savedOut >= 0) { dup2(savedOut, 1); close(savedOut); }
    if (savedErr >= 0) { dup2(savedErr, 2); close(savedErr); }

    if (pid < 0)
    {
        close(inPipe[1]);
        close(outPipe[0]);
        return -1;
    }
    *inFd = inPipe[1];
    *outFd = outPipe[0];
    return pid;
}

static int start_shell(void)
{
    char* argv[2];
    argv[0] = "shell";
    argv[1] = 0;
    int pid = start_session("/bin/shell.elf", argv, &g_ShellIn, &g_ShellOut, "shell");
    if (pid < 0)
        return -1;
    g_ShellPid = pid;
    g_ShellDead = 0;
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
    }
    if (g_ShellIn >= 0) { close(g_ShellIn); g_ShellIn = -1; }
    if (g_ShellOut >= 0) { close(g_ShellOut); g_ShellOut = -1; }
}

// ---------------------------------------------------------------------------
// Manta: file manager state
// ---------------------------------------------------------------------------
#define MANTA_MAX_ENTRIES 160

typedef struct {
    char name[64];
    unsigned int size;
    unsigned char isDir;
} MantaEntry;

static const char* const g_MantaPlaceNames[] = { "Home", "bin", "usr", "boot", "RazOS" };
static const char* const g_MantaPlacePaths[] = { "/", "/bin", "/usr", "/boot", "/" };
#define MANTA_PLACE_COUNT 5

static char g_MantaPath[128] = "/";
static MantaEntry g_MantaEntries[MANTA_MAX_ENTRIES];
static int g_MantaCount = 0;
static int g_MantaSel = 0;
static int g_MantaTop = 0;
static int g_MantaSideSel = 0;
static char g_MantaMsg[96];

#define MP_NONE    0
#define MP_NEWDIR  1
#define MP_RENAME  2
#define MP_GOTO    3
#define MP_DELETE  4
#define MP_FILTER  5
static int g_MantaPrompt = MP_NONE;
static char g_MantaInput[64];
static int g_MantaInputLen = 0;

// View options: name filter and sort order (dirs always first).
// 0 = name asc, 1 = name desc, 2 = size asc, 3 = size desc.
static char g_MantaFilter[64];
static int g_MantaSort = 0;

// Clipboard: a copied (or cut) path pasted into the current directory.
static char g_MantaClip[160];
static int g_MantaClipCut = 0;

// One-level trash undo: the last delete moved <from> to <to>.
static char g_MantaTrashFrom[160];
static char g_MantaTrashTo[160];
static int g_MantaTrashValid = 0;

static int manta_stricmp(const char* a, const char* b)
{
    while (*a && *b)
    {
        char ca = *a, cb = *b;
        if (ca >= 'A' && ca <= 'Z') ca = (char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (char)(cb - 'A' + 'a');
        if (ca != cb)
            return (unsigned char)ca - (unsigned char)cb;
        a++;
        b++;
    }
    return (unsigned char)*a - (unsigned char)*b;
}

static void manta_set_msg(const char* msg)
{
    snprintf(g_MantaMsg, sizeof(g_MantaMsg), "%s", msg ? msg : "");
}

// Case-insensitive substring test (for the name filter).
static int contains_ci(const char* hay, const char* needle)
{
    if (!needle[0])
        return 1;
    for (int i = 0; hay[i]; i++)
    {
        int j = 0;
        while (needle[j] && hay[i + j])
        {
            char a = hay[i + j], b = needle[j];
            if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
            if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
            if (a != b)
                break;
            j++;
        }
        if (!needle[j])
            return 1;
    }
    return 0;
}

// True when `a` sorts before `b` under the current sort order. Directories
// always come first; the size keys only reorder files.
static int manta_before(const MantaEntry* a, const MantaEntry* b)
{
    if (a->isDir != b->isDir)
        return a->isDir;
    int cmp;
    if (g_MantaSort == 0 || g_MantaSort == 1)
        cmp = manta_stricmp(a->name, b->name);
    else
        cmp = (a->size < b->size) ? -1 : (a->size > b->size);
    if (g_MantaSort == 1 || g_MantaSort == 3)
        cmp = -cmp;
    return cmp <= 0;
}

static void manta_load(const char* path)
{
    int fd = opendir(path);
    if (fd < 0)
    {
        manta_set_msg("Cannot open directory");
        return;
    }

    g_MantaCount = 0;
    SyscallDirent ent;
    while (g_MantaCount < MANTA_MAX_ENTRIES && readdir_fd(fd, &ent) == 1)
    {
        if (g_MantaFilter[0] && !contains_ci(ent.name, g_MantaFilter))
            continue;
        MantaEntry* e = &g_MantaEntries[g_MantaCount++];
        snprintf(e->name, sizeof(e->name), "%s", ent.name);
        e->isDir = ent.isDir;
        e->size = ent.size;
    }
    close(fd);

    // Insertion sort with the current sort order.
    for (int i = 1; i < g_MantaCount; i++)
    {
        MantaEntry tmp = g_MantaEntries[i];
        int j = i - 1;
        while (j >= 0 && !manta_before(&g_MantaEntries[j], &tmp))
        {
            g_MantaEntries[j + 1] = g_MantaEntries[j];
            j--;
        }
        g_MantaEntries[j + 1] = tmp;
    }

    snprintf(g_MantaPath, sizeof(g_MantaPath), "%s", path);
    g_MantaSel = 0;
    g_MantaTop = 0;
    g_MantaMsg[0] = '\0';
}

static void manta_child_path(char* out, unsigned int cap, const char* name)
{
    if (g_MantaPath[0] == '/' && g_MantaPath[1] == '\0')
        snprintf(out, cap, "/%s", name);
    else
        snprintf(out, cap, "%s/%s", g_MantaPath, name);
}

static void manta_parent_path(char* out, unsigned int cap)
{
    snprintf(out, cap, "%s", g_MantaPath);
    int len = (int)strlen(out);
    if (len <= 1)
    {
        snprintf(out, cap, "/");
        return;
    }
    // Drop any trailing slash first ("/usr/" -> "/usr") so the parent of
    // "/usr/local/" is "/usr", not "/usr/".
    while (len > 1 && out[len - 1] == '/')
        out[--len] = '\0';
    // Find the last '/' and truncate the path there.
    while (len > 1 && out[len - 1] != '/')
        len--;
    if (len > 1)
        len--; // drop the separating slash
    out[len] = '\0';
    if (out[0] == '\0')
        snprintf(out, cap, "/");
}

static MantaEntry* manta_selected(void)
{
    if (g_MantaSel < 0 || g_MantaSel >= g_MantaCount)
        return 0;
    return &g_MantaEntries[g_MantaSel];
}

// Defined with the input handling below; also used by the menus.
static void manta_open_selected(void);
static void manta_copy_selected(int cut);
static void manta_paste(void);
static void manta_undo_trash(void);

static int manta_rows(void)
{
    int rows = g_Win[APP_MANTA].h - 4; // minus borders, toolbar and status
    return rows > 0 ? rows : 1;
}

static void manta_clamp(void)
{
    int rows = manta_rows();
    if (g_MantaSel < 0)
        g_MantaSel = 0;
    if (g_MantaSel >= g_MantaCount)
        g_MantaSel = g_MantaCount > 0 ? g_MantaCount - 1 : 0;
    if (g_MantaSel < g_MantaTop)
        g_MantaTop = g_MantaSel;
    if (g_MantaSel >= g_MantaTop + rows)
        g_MantaTop = g_MantaSel - rows + 1;
    if (g_MantaTop < 0)
        g_MantaTop = 0;
}

static int has_suffix(const char* s, const char* suffix)
{
    int ls = (int)strlen(s), lf = (int)strlen(suffix);
    if (lf > ls)
        return 0;
    return strcmp(s + ls - lf, suffix) == 0;
}

// ---------------------------------------------------------------------------
// Window management
// ---------------------------------------------------------------------------
static void win_focus(int app);

static void win_init(void)
{
    memset(g_Win, 0, sizeof(g_Win));

    g_Win[APP_MANTA].x = 13; g_Win[APP_MANTA].y = 2;
    g_Win[APP_MANTA].w = MANTA_WIN_W; g_Win[APP_MANTA].h = MANTA_WIN_H;

    g_Win[APP_MICO].x = 10; g_Win[APP_MICO].y = 3;
    g_Win[APP_MICO].w = TERM_WIN_W; g_Win[APP_MICO].h = TERM_WIN_H;

    g_Win[APP_SHELL].x = 12; g_Win[APP_SHELL].y = 2;
    g_Win[APP_SHELL].w = TERM_WIN_W; g_Win[APP_SHELL].h = TERM_WIN_H;
}

static int win_top_app(void)
{
    int best = -1, bestZ = -1;
    for (int a = 0; a < NUM_APPS; a++)
    {
        if (g_Win[a].open && !g_Win[a].minimized && g_Win[a].z > bestZ)
        {
            bestZ = g_Win[a].z;
            best = a;
        }
    }
    return best;
}

static void win_focus(int app)
{
    if (app < 0 || !g_Win[app].open)
        return;
    g_Win[app].minimized = 0;
    g_Win[app].z = g_NextZ++;
    g_Focus = app;
}

static void win_minimize(int app)
{
    g_Win[app].minimized = 1;
    if (g_Focus == app)
        g_Focus = win_top_app();
}

static void win_maximize(int app)
{
    AppWindow* w = &g_Win[app];
    if (!w->maximized)
    {
        w->px = w->x; w->py = w->y; w->pw = w->w; w->ph = w->h;
        w->x = 0;
        w->y = DESK_TOP;
        w->w = SCREEN_W;
        w->h = DESK_BOT - DESK_TOP + 1;
        w->maximized = 1;
    }
    else
    {
        w->x = w->px; w->y = w->py; w->w = w->pw; w->h = w->ph;
        w->maximized = 0;
    }
    win_focus(app);
}

static void mico_session_end(void);

static void win_close(int app)
{
    if (!g_Win[app].open)
        return;
    g_Win[app].open = 0;
    g_Win[app].minimized = 0;

    if (app == APP_MICO)
    {
        if (g_MicoPid > 0)
        {
            kill(g_MicoPid, SIGTERM);
            int st = 0;
            waitpid(g_MicoPid, &st, 0); // reap so the child does not zombie
        }
        if (g_MicoIn >= 0) { close(g_MicoIn); g_MicoIn = -1; }
        if (g_MicoOut >= 0) { close(g_MicoOut); g_MicoOut = -1; }
        g_MicoPid = -1;
        g_MicoDead = 1;
        term_clear(&g_MicoTerm);
    }

    if (g_Focus == app)
        g_Focus = win_top_app();
}

static void manta_write_shell(const char* cmd)
{
    if (g_ShellIn < 0 || g_ShellDead)
        return;
    char line[192];
    snprintf(line, sizeof(line), "%s\n", cmd);
    int len = (int)strlen(line);
    int done = 0;
    while (done < len)
    {
        int w = write_raw(g_ShellIn, line + done, (size_t)(len - done));
        if (w > 0)
            done += w;
        else if (w == -11)
            yield();
        else
            break;
    }
}

// Spawn the editor (optionally on `file`) if it is not running.
static void mico_launch(const char* file)
{
    if (!g_MicoDead && g_MicoPid > 0)
        return;

    char* argv[3];
    argv[0] = "mico";
    argv[1] = (char*)file; // NULL means "no file"
    argv[2] = 0;

    int pid = start_session("/bin/mico.elf", argv, &g_MicoIn, &g_MicoOut, "mico");
    if (pid < 0)
        return;
    g_MicoPid = pid;
    g_MicoDead = 0;
    term_clear(&g_MicoTerm);
}

// Called when the Mico child's output hits EOF.
static void mico_session_end(void)
{
    if (g_MicoOut >= 0) { close(g_MicoOut); g_MicoOut = -1; }
    if (g_MicoIn >= 0) { close(g_MicoIn); g_MicoIn = -1; }
    g_MicoPid = -1;
    g_MicoDead = 1;
    win_close(APP_MICO);
}

static void win_open(int app)
{
    AppWindow* w = &g_Win[app];
    w->open = 1;
    w->minimized = 0;
    if (app == APP_MICO && (g_MicoDead || g_MicoPid <= 0))
        mico_launch(0);
    win_focus(app);
}

static int window_at(int mx, int my)
{
    int best = -1, bestZ = -1;
    for (int a = 0; a < NUM_APPS; a++)
    {
        AppWindow* w = &g_Win[a];
        if (!w->open || w->minimized)
            continue;
        if (mx >= w->x && mx < w->x + w->w && my >= w->y && my < w->y + w->h && w->z > bestZ)
        {
            bestZ = w->z;
            best = a;
        }
    }
    return best;
}

static void focus_cycle(int dir)
{
    int order[3] = { APP_MANTA, APP_MICO, APP_SHELL };
    int cur = -1;
    for (int i = 0; i < 3; i++)
        if (order[i] == g_Focus)
            cur = i;
    for (int n = 1; n <= 3; n++)
    {
        int app = order[(cur + n * dir + 9) % 3];
        if (g_Win[app].open)
        {
            win_focus(app);
            return;
        }
    }
    win_open(APP_SHELL);
}

// ---------------------------------------------------------------------------
// Menus
// ---------------------------------------------------------------------------
#define ACT_NONE       0
#define ACT_CLOSE      1
#define ACT_MINIMIZE   2
#define ACT_MAXIMIZE   3
#define ACT_NEWFOLDER  4
#define ACT_RENAME     5
#define ACT_DELETE     6
#define ACT_REFRESH    7
#define ACT_HOME       8
#define ACT_CLEAR      9
#define ACT_SAVE       10
#define ACT_OPEN       11
#define ACT_COPY       12
#define ACT_CUT        13
#define ACT_PASTE      14
#define ACT_UNDO       15
#define ACT_SORT       16
#define ACT_FILTER     17

typedef struct {
    const char* label;
    int action;
} MenuItem;

typedef struct {
    const char* title;
    const MenuItem* items;
} MenuDef;

static const MenuItem k_MantaFile[] = {
    { "Open", ACT_OPEN }, { "New Folder", ACT_NEWFOLDER }, { "Rename", ACT_RENAME },
    { "Delete (to trash)", ACT_DELETE }, { "Copy", ACT_COPY }, { "Cut", ACT_CUT },
    { "Paste", ACT_PASTE }, { "Undo Delete", ACT_UNDO }, { "Close Window", ACT_CLOSE },
    { 0, 0 }
};
static const MenuItem k_MantaView[] = {
    { "Refresh", ACT_REFRESH }, { "Home", ACT_HOME }, { "Sort", ACT_SORT },
    { "Filter...", ACT_FILTER }, { 0, 0 }
};
static const MenuItem k_TermFile[] = {
    { "Close Window", ACT_CLOSE }, { 0, 0 }
};
static const MenuItem k_TermEdit[] = {
    { "Clear", ACT_CLEAR }, { 0, 0 }
};
static const MenuItem k_MicoFile[] = {
    { "Close Window", ACT_CLOSE }, { 0, 0 }
};
static const MenuItem k_MicoEdit[] = {
    { "Save (Ctrl+S)", ACT_SAVE }, { "Clear", ACT_CLEAR }, { 0, 0 }
};

static const MenuDef k_MantaMenus[] = { { "File", k_MantaFile }, { "View", k_MantaView } };
static const MenuDef k_TermMenus[] = { { "File", k_TermFile }, { "Edit", k_TermEdit } };
static const MenuDef k_MicoMenus[] = { { "File", k_MicoFile }, { "Edit", k_MicoEdit } };

#define MENU_MAX_TITLES 4
static const MenuDef* g_MenuDefs = 0;
static int g_MenuTitleCount = 0;
static int g_MenuTitleX[MENU_MAX_TITLES];
static int g_MenuOpen = -1; // index of the open dropdown, -1 = none
static int g_MenuX = 0;     // dropdown left edge

static const MenuDef* menus_for(int app)
{
    if (app == APP_MANTA)
    {
        g_MenuTitleCount = 2;
        return k_MantaMenus;
    }
    if (app == APP_MICO)
    {
        g_MenuTitleCount = 2;
        return k_MicoMenus;
    }
    if (app == APP_SHELL)
    {
        g_MenuTitleCount = 2;
        return k_TermMenus;
    }
    g_MenuTitleCount = 0;
    return 0;
}

static void menu_action(int act)
{
    int app = g_Focus;
    if (app < 0)
        return;
    switch (act)
    {
        case ACT_CLOSE: win_close(app); break;
        case ACT_MINIMIZE: win_minimize(app); break;
        case ACT_MAXIMIZE: win_maximize(app); break;
        case ACT_NEWFOLDER:
            if (app == APP_MANTA) { g_MantaPrompt = MP_NEWDIR; g_MantaInput[0] = 0; g_MantaInputLen = 0; }
            break;
        case ACT_RENAME:
            if (app == APP_MANTA)
            {
                MantaEntry* e = manta_selected();
                if (e)
                {
                    g_MantaPrompt = MP_RENAME;
                    snprintf(g_MantaInput, sizeof(g_MantaInput), "%s", e->name);
                    g_MantaInputLen = (int)strlen(g_MantaInput);
                }
            }
            break;
        case ACT_DELETE:
            if (app == APP_MANTA)
            {
                MantaEntry* e = manta_selected();
                if (e)
                {
                    char msg[96];
                    snprintf(msg, sizeof(msg), "Delete %s%s? (y/n)", e->name, e->isDir ? "/" : "");
                    manta_set_msg(msg);
                    g_MantaPrompt = MP_DELETE;
                }
            }
            break;
        case ACT_REFRESH:
            if (app == APP_MANTA) manta_load(g_MantaPath);
            break;
        case ACT_HOME:
            if (app == APP_MANTA) manta_load("/");
            break;
        case ACT_CLEAR:
            if (app != APP_MANTA) term_clear(term_for(app));
            break;
        case ACT_SAVE:
            if (app == APP_MICO && g_MicoIn >= 0)
            {
                unsigned char ctrlS = 0x13;
                (void)write_raw(g_MicoIn, &ctrlS, 1);
            }
            break;
        case ACT_OPEN:
            if (app == APP_MANTA) manta_open_selected();
            break;
        case ACT_COPY:
            if (app == APP_MANTA) manta_copy_selected(0);
            break;
        case ACT_CUT:
            if (app == APP_MANTA) manta_copy_selected(1);
            break;
        case ACT_PASTE:
            if (app == APP_MANTA) manta_paste();
            break;
        case ACT_UNDO:
            if (app == APP_MANTA) manta_undo_trash();
            break;
        case ACT_SORT:
            if (app == APP_MANTA)
            {
                g_MantaSort = (g_MantaSort + 1) % 4;
                manta_load(g_MantaPath);
            }
            break;
        case ACT_FILTER:
            if (app == APP_MANTA)
            {
                g_MantaPrompt = MP_FILTER;
                snprintf(g_MantaInput, sizeof(g_MantaInput), "%s", g_MantaFilter);
                g_MantaInputLen = (int)strlen(g_MantaInput);
            }
            break;
        default:
            break;
    }
}

// ---------------------------------------------------------------------------
// Composition: desktop, windows, menubar, taskbar, menus
// ---------------------------------------------------------------------------
static int g_DesktopSel = -1; // keyboard-selected desktop icon
static const char* const g_DesktopLabels[3] = { "Manta", "Mico", "Terminal" };

static int icon_at(int mx, int my); // defined with input handling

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
        int attr = selected ? 0x2F : colors[i];
        frame_put(frame, row, 2, (char)0xDB, attr);
        frame_put(frame, row, 3, (char)0xDB, attr);
        frame_put(frame, row, 4, (char)0xDB, attr);
        frame_puts(frame, row + 1, 2, g_DesktopLabels[i], selected ? 0x2F : 0x0F);
    }
}

static void compose_terminal_content(ScreenCell frame[25][80], int app, int ix, int iy, int iw, int ih)
{
    Term* t = term_for(app);

    for (int y = 0; y < ih; y++)
        frame_fill(frame, iy + y, ix, iw, ' ', TERM_DEFAULT_ATTR);

    int rows = ih;
    term_clamp_scroll(t, rows);
    int viewTop = term_view_top(t, rows);
    for (int r = 0; r < rows; r++)
    {
        int idx = viewTop + r;
        if (idx >= t->lines)
            continue;
        for (int c = 0; c < TERM_W && c < iw - 1; c++)
        {
            TermCell* cell = &t->cells[idx][c];
            frame_put(frame, iy + r, ix + c, cell->ch ? cell->ch : ' ', cell->attr);
        }
    }

    // Scrollbar in the last interior column.
    int sx = ix + iw - 1;
    int total = t->lines > 0 ? t->lines : 1;
    int thumb = (rows * rows) / total;
    if (thumb < 1) thumb = 1;
    if (thumb > rows) thumb = rows;
    int ms = term_max_scroll(t, rows);
    int start = 0;
    if (ms > 0)
        start = ((ms - t->scrollBack) * (rows - thumb)) / ms;
    for (int r = 0; r < rows; r++)
    {
        if (r >= start && r < start + thumb)
            frame_put(frame, iy + r, sx, (char)0xDB, 0x2F); // thumb
        else
            frame_put(frame, iy + r, sx, (char)0xB0, 0x08); // track
    }
}

static void compose_manta_content(ScreenCell frame[25][80], int ix, int iy, int iw, int ih)
{
    int listTop = iy + 1;             // below the toolbar
    int statusY = iy + ih - 1;
    int rows = ih - 2;
    if (rows < 1) rows = 1;
    int sideW = 15;
    int sepX = ix + sideW;
    int listX = sepX + 2;
    int listX1 = ix + iw - 1;
    int sizeX = listX1 - 7;

    manta_clamp();

    // --- toolbar: path on the left, view state on the right ---
    frame_fill(frame, iy, ix, iw, ' ', 0x00);
    frame_put(frame, iy, ix, (char)0x10, 0x0A);
    frame_puts(frame, iy, ix + 2, g_MantaPath, 0x0F);
    {
        static const char* const sortNames[4] = { "name^", "name v", "size^", "size v" };
        char info[64];
        snprintf(info, sizeof(info), "%s%s%s %s%s",
                 g_MantaFilter[0] ? "[" : "", g_MantaFilter,
                 g_MantaFilter[0] ? "] " : "",
                 sortNames[g_MantaSort],
                 g_MantaClip[0] ? (g_MantaClipCut ? " cut" : " copy") : "");
        int infx = ix + iw - (int)strlen(info);
        if (infx > ix + 2 + (int)strlen(g_MantaPath) + 1)
            frame_puts(frame, iy, infx, info, 0x08);
    }

    // --- sidebar ---
    for (int y = listTop; y <= statusY - 1; y++)
    {
        frame_fill(frame, y, ix, sideW, ' ', 0x00);
        frame_put(frame, y, sepX, (char)0xB3, 0x08);
    }
    int sy = listTop;
    frame_puts(frame, sy++, ix, " Places", 0x08);
    for (int i = 0; i < MANTA_PLACE_COUNT && sy < statusY; i++, sy++)
    {
        unsigned char attr = (i == g_MantaSideSel) ? 0x2F : 0x0F;
        frame_fill(frame, sy, ix, sideW, ' ', attr);
        frame_put(frame, sy, ix + 1, (char)(i == MANTA_PLACE_COUNT - 1 ? 0x02 : 0x10),
                  (i == g_MantaSideSel) ? 0x2F : 0x0A);
        frame_puts(frame, sy, ix + 3, g_MantaPlaceNames[i], attr);
    }

    // --- file list ---
    for (int r = 0; r < rows; r++)
    {
        int idx = g_MantaTop + r;
        int y = listTop + r;
        int selected = (idx == g_MantaSel && idx < g_MantaCount);
        unsigned char base = selected ? 0x2F : 0x00;

        frame_fill(frame, y, listX, listX1 - listX + 1, ' ', base);
        if (idx >= g_MantaCount)
            continue;

        MantaEntry* e = &g_MantaEntries[idx];
        unsigned char nameAttr;
        if (e->isDir)
            nameAttr = selected ? 0x2F : 0x0B;
        else if (has_suffix(e->name, ".elf"))
            nameAttr = selected ? 0x2F : 0x0C;
        else if (has_suffix(e->name, ".c") || has_suffix(e->name, ".h"))
            nameAttr = selected ? 0x2F : 0x0E;
        else if (has_suffix(e->name, ".txt") || has_suffix(e->name, ".md"))
            nameAttr = selected ? 0x2F : 0x0F;
        else
            nameAttr = selected ? 0x2F : 0x07;

        frame_put(frame, y, listX, e->isDir ? (char)0x10 : (char)0xFA,
                  selected ? 0x2F : (e->isDir ? 0x0A : 0x08));
        frame_puts(frame, y, listX + 2, e->name, nameAttr);
        if (e->isDir)
        {
            int nl = (int)strlen(e->name);
            if (listX + 2 + nl < sizeX)
                frame_put(frame, y, listX + 2 + nl, '/', nameAttr);
        }

        char sz[16];
        if (e->isDir)
            snprintf(sz, sizeof(sz), "<DIR>");
        else
            snprintf(sz, sizeof(sz), "%u", e->size);
        int sl = (int)strlen(sz);
        frame_puts(frame, y, sizeX + 8 - sl, sz, selected ? 0x2F : 0x08);
    }

    // --- status / prompt ---
    frame_fill(frame, statusY, ix, iw, ' ', 0x00);
    if (g_MantaPrompt != MP_NONE)
    {
        const char* label = g_MantaPrompt == MP_NEWDIR ? "New folder: "
                          : g_MantaPrompt == MP_RENAME ? "Rename to: "
                          : g_MantaPrompt == MP_GOTO ? "Go to: "
                          : "Confirm: ";
        int x = ix + 1;
        frame_puts(frame, statusY, x, label, 0x0A);
        x += (int)strlen(label);
        if (g_MantaPrompt == MP_DELETE)
        {
            frame_puts(frame, statusY, x, g_MantaMsg, 0x0E);
        }
        else
        {
            frame_puts(frame, statusY, x, g_MantaInput, 0x0F);
            frame_put(frame, statusY, x + g_MantaInputLen, '_', 0x0F);
        }
        return;
    }

    char line[96];
    MantaEntry* e = manta_selected();
    if (g_MantaMsg[0])
        snprintf(line, sizeof(line), "%s", g_MantaMsg);
    else if (e)
        snprintf(line, sizeof(line), "%d items   %s%s", g_MantaCount, e->name, e->isDir ? "/" : "");
    else
        snprintf(line, sizeof(line), "%d items", g_MantaCount);
    frame_puts(frame, statusY, ix + 1, line, 0x0A);
}

static void compose_window(ScreenCell frame[25][80], int app)
{
    AppWindow* w = &g_Win[app];
    int focused = (g_Focus == app);
    unsigned char border = focused ? 0x0A : 0x08;
    unsigned char titleBg = focused ? 0x8F : 0x80;

    // Drop shadow: one cell right and below, dimming whatever is behind.
    if (w->x + w->w < 80)
        for (int y = w->y + 1; y <= w->y + w->h && y <= DESK_BOT; y++)
            frame_put(frame, y, w->x + w->w, ' ', 0x08);
    if (w->y + w->h <= DESK_BOT)
        for (int x = w->x + 2; x <= w->x + w->w && x < 80; x++)
            frame_put(frame, w->y + w->h, x, ' ', 0x08);

    // Title bar.
    for (int x = w->x; x < w->x + w->w; x++)
        frame_put(frame, w->y, x, ' ', titleBg);
    frame_put(frame, w->y, w->x, (char)0xDA, border);
    frame_put(frame, w->y, w->x + w->w - 1, (char)0xBF, border);
    {
        // Traffic lights; hovering fills the dot with its color.
        int hov = (g_MouseY == w->y);
        frame_put(frame, w->y, w->x + 2, (char)0x07, (hov && g_MouseX == w->x + 2) ? 0xCF : 0x8C);
        frame_put(frame, w->y, w->x + 4, (char)0x07, (hov && g_MouseX == w->x + 4) ? 0xE0 : 0x8E);
        frame_put(frame, w->y, w->x + 6, (char)0x07, (hov && g_MouseX == w->x + 6) ? 0xA0 : 0x8A);
    }
    const char* title = app_title(app);
    int titleLen = (int)strlen(title);
    int tx = w->x + (w->w - titleLen) / 2;
    // Keep the title clear of the traffic lights on the left and [X] on the
    // right: clamp it to the free span and truncate rather than overlap.
    int lo = w->x + 8;
    int hi = w->x + w->w - 5;
    if (tx < lo) tx = lo;
    if (tx + titleLen > hi)
    {
        if (hi - lo < 1)
            tx = lo; // clamp instead of -1; truncation logic will handle it
        else
            tx = hi - titleLen;
    }
    if (tx >= w->x)
    {
        int maxLen = hi - tx;
        if (maxLen > titleLen) maxLen = titleLen;
        if (maxLen > 0)
        {
            for (int i = 0; i < maxLen; i++)
                frame_put(frame, w->y, tx + i, title[i], titleBg);
        }
    }
    {
        int closeHover = (g_MouseY == w->y && g_MouseX >= w->x + w->w - 4 &&
                          g_MouseX <= w->x + w->w - 2);
        frame_puts(frame, w->y, w->x + w->w - 4, "[X]",
                   closeHover ? 0xCF : (focused ? 0x4F : 0x80));
    }

    // Interior.
    for (int y = w->y + 1; y <= w->y + w->h - 2; y++)
    {
        frame_put(frame, y, w->x, (char)0xB3, border);
        frame_put(frame, y, w->x + w->w - 1, (char)0xB3, border);
        for (int x = w->x + 1; x < w->x + w->w - 1; x++)
            frame_put(frame, y, x, ' ', 0x00);
    }

    // Bottom border.
    frame_put(frame, w->y + w->h - 1, w->x, (char)0xC0, border);
    for (int x = w->x + 1; x < w->x + w->w - 1; x++)
        frame_put(frame, w->y + w->h - 1, x, (char)0xC4, border);
    frame_put(frame, w->y + w->h - 1, w->x + w->w - 1, (char)0xD9, border);

    // Content.
    int ix = w->x + 1, iy = w->y + 1, iw = w->w - 2, ih = w->h - 2;
    if (app == APP_MANTA)
        compose_manta_content(frame, ix, iy, iw, ih);
    else
        compose_terminal_content(frame, app, ix, iy, iw, ih);
}

static void compose_menubar(ScreenCell frame[25][80])
{
    for (int x = 0; x < 80; x++)
        frame_put(frame, MENUBAR_Y, x, ' ', 0x0F);
    frame_puts(frame, MENUBAR_Y, 1, "RazOS", 0x0A);

    g_MenuDefs = g_Focus >= 0 ? menus_for(g_Focus) : 0;
    int mx = 8;
    if (g_MenuDefs == 0)
    {
        frame_puts(frame, MENUBAR_Y, mx, "Desktop", 0x0F);
    }
    else
    {
        for (int i = 0; i < g_MenuTitleCount; i++)
        {
            g_MenuTitleX[i] = mx;
            int len = (int)strlen(g_MenuDefs[i].title);
            int hovered = (g_MouseY == MENUBAR_Y && g_MouseX >= mx && g_MouseX < mx + len);
            unsigned char attr = (g_MenuOpen == i || hovered) ? 0x2F : (i == 0 ? 0x0F : 0x08);
            frame_puts(frame, MENUBAR_Y, mx, g_MenuDefs[i].title, attr);
            mx += len + 2;
        }
    }

    const char* hint = g_Focus == APP_MANTA ? "Enter:open n:new r:rename d:del Tab:apps"
                     : g_Focus == APP_MICO  ? ":q quit  Ctrl+S save  Tab:apps"
                     : g_Focus == APP_SHELL ? "Type commands  Tab:apps"
                                            : "Click an icon or Tab";
    int hx = 80 - (int)strlen(hint) - 1;
    if (hx > mx)
        frame_puts(frame, MENUBAR_Y, hx, hint, 0x08);
}

static void compose_taskbar(ScreenCell frame[25][80])
{
    for (int x = 0; x < 80; x++)
        frame_put(frame, TASKBAR_Y, x, ' ', 0x80);
    frame_puts(frame, TASKBAR_Y, 1, " RazOS ", 0x2F);

    static const int x0[3] = { DOCK_MANTA_X0, DOCK_MICO_X0, DOCK_TERM_X0 };
    static const char* const labels[3] = { " Manta ", " Mico ", " Terminal " };
    for (int a = 0; a < 3; a++)
    {
        unsigned char attr;
        if (!g_Win[a].open)
            attr = 0x88;                    // not running
        else if (g_Win[a].minimized)
            attr = 0x87;                    // open but minimized (dim)
        else if (g_Focus == a)
            attr = 0x2F;                    // focused
        else
            attr = 0x8F;                    // open in background
        int len = (int)strlen(labels[a]);
        if (g_MouseY == TASKBAR_Y && g_MouseX >= x0[a] && g_MouseX < x0[a] + len)
            attr = 0x2F;                    // hover
        frame_puts(frame, TASKBAR_Y, x0[a], labels[a], attr);
    }

    frame_puts(frame, TASKBAR_Y, 68, "1280x720", 0x88);
}

static void compose_menu_dropdown(ScreenCell frame[25][80])
{
    if (g_MenuOpen < 0 || g_MenuDefs == 0)
        return;
    const MenuItem* items = g_MenuDefs[g_MenuOpen].items;
    int n = 0, width = 0;
    for (; items[n].label; n++)
    {
        int len = (int)strlen(items[n].label);
        if (len > width)
            width = len;
    }
    width += 4;

    int x = g_MenuX;
    if (x + width > 80)
        x = 80 - width;

    frame_put(frame, 1, x, (char)0xDA, 0x0F);
    frame_fill(frame, 1, x + 1, width - 2, (char)0xC4, 0x0F);
    frame_put(frame, 1, x + width - 1, (char)0xBF, 0x0F);
    for (int i = 0; i < n; i++)
    {
        int y = 2 + i;
        unsigned char ia = (g_MouseY == y && g_MouseX >= x && g_MouseX < x + width) ? 0x2F : 0x0F;
        frame_put(frame, y, x, (char)0xB3, ia);
        frame_fill(frame, y, x + 1, width - 2, ' ', ia);
        frame_puts(frame, y, x + 2, items[i].label, ia);
        frame_put(frame, y, x + width - 1, (char)0xB3, ia);
    }
    int y = 2 + n;
    frame_put(frame, y, x, (char)0xC0, 0x0F);
    frame_fill(frame, y, x + 1, width - 2, (char)0xC4, 0x0F);
    frame_put(frame, y, x + width - 1, (char)0xD9, 0x0F);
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

static void draw(void)
{
    compose_desktop(g_Frame);

    // Windows back to front.
    for (int z = 0; z < g_NextZ; z++)
        for (int a = 0; a < NUM_APPS; a++)
            if (g_Win[a].open && !g_Win[a].minimized && g_Win[a].z == z)
                compose_window(g_Frame, a);

    compose_menubar(g_Frame);
    compose_taskbar(g_Frame);
    compose_menu_dropdown(g_Frame);

    // Mouse pointer (text-mode arrow) on top of everything. It is part of
    // the composed frame, so it is repainted only when it moves.
    if (g_MouseX >= 0 && g_MouseX < 80 && g_MouseY >= 0 && g_MouseY < 25)
        frame_put(g_Frame, g_MouseY, g_MouseX, (char)0x10, 0x0E);

    // Cursor: terminal caret or Manta prompt position.
    int cursorVisible = 0, cursorRow = 0, cursorCol = 0;
    if (g_Focus == APP_MANTA && g_Win[APP_MANTA].open && !g_Win[APP_MANTA].minimized &&
        g_MantaPrompt != MP_NONE && g_MantaPrompt != MP_DELETE)
    {
        AppWindow* w = &g_Win[APP_MANTA];
        int labelLen = g_MantaPrompt == MP_NEWDIR ? (int)strlen("New folder: ")
                      : g_MantaPrompt == MP_RENAME ? (int)strlen("Rename to: ")
                      : (int)strlen("Go to: ");
        cursorVisible = 1;
        cursorRow = w->y + w->h - 2;
        cursorCol = w->x + 2 + labelLen + g_MantaInputLen;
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

    // Graphics mode: render the grid as pixels via the kernel font (2x scale
    // = 16x32 px per cell on 1280x720). The VGA text buffer is kept in sync
    // too (cheap) so debuggers and smoke tests can read it.
    if (g_FbMode && !g_FbTextUnavailable)
    {
        SyscallFbText t;
        t.cells = g_SysFrame.cells;
        t.cols = 80;
        t.rows = SCREEN_ROWS;
        t.scale = 2;
        t.cursor_x = cursorCol;
        t.cursor_y = cursorRow;
        t.cursor_visible = cursorVisible;

        if (fb_text(&t) == 0)
        {
            if (!g_PresentUnavailable && present_frame(&g_SysFrame) < 0)
                g_PresentUnavailable = 1;
            return;
        }
        g_FbTextUnavailable = 1; // fall back to the text-mode presenter
    }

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
// Input handling
// ---------------------------------------------------------------------------
static void manta_move(int delta)
{
    g_MantaSel += delta;
    manta_clamp();
}

static void manta_start_prompt(int kind, const char* initial)
{
    g_MantaPrompt = kind;
    snprintf(g_MantaInput, sizeof(g_MantaInput), "%s", initial ? initial : "");
    g_MantaInputLen = (int)strlen(g_MantaInput);
}

// Copy a regular file (non-blocking reads on the RazOS VFS).
static int copy_file(const char* from, const char* to)
{
    int in = open(from);
    if (in < 0)
        return -1;
    int out = open_flags(to, O_WRONLY | O_CREAT | O_TRUNC);
    if (out < 0)
    {
        close(in);
        return -1;
    }
    char buf[512];
    int n, rc = 0;
    for (;;)
    {
        n = read(in, buf, sizeof(buf));
        if (n == -11) // EAGAIN: non-blocking VFS read, retry later
        {
            yield();
            continue;
        }
        if (n < 0) { rc = -1; break; }
        if (n == 0) break;
        int done = 0;
        while (done < n)
        {
            int w = write(out, buf + done, (size_t)(n - done));
            if (w == -11)
            {
                yield();
                continue;
            }
            if (w <= 0) { rc = -1; break; }
            done += w;
        }
        if (rc != 0)
            break;
    }
    close(in);
    close(out);
    return rc;
}

static void manta_copy_selected(int cut)
{
    MantaEntry* e = manta_selected();
    if (!e)
        return;
    manta_child_path(g_MantaClip, sizeof(g_MantaClip), e->name);
    g_MantaClipCut = cut;
    char msg[96];
    snprintf(msg, sizeof(msg), "%s %s (v to paste)", cut ? "Cut" : "Copied", e->name);
    manta_set_msg(msg);
}

static void manta_paste(void)
{
    if (!g_MantaClip[0])
    {
        manta_set_msg("Clipboard is empty (c copy / x cut)");
        return;
    }
    const char* base = g_MantaClip;
    for (const char* p = g_MantaClip; *p; p++)
        if (*p == '/')
            base = p + 1;

    char dest[192];
    manta_child_path(dest, sizeof(dest), base);
    if (strcmp(dest, g_MantaClip) == 0)
    {
        manta_set_msg("Source and destination are the same");
        return;
    }

    if (g_MantaClipCut)
    {
        if (rename(g_MantaClip, dest) == 0)
        {
            manta_set_msg("Moved");
            g_MantaClip[0] = '\0';
        }
        else
        {
            manta_set_msg("Move failed");
        }
    }
    else
    {
        manta_set_msg(copy_file(g_MantaClip, dest) == 0 ? "Copied" : "Copy failed");
    }
    manta_load(g_MantaPath);
}

// Delete moves the entry to /.trash so 'u' can restore it. Falls back to a
// permanent delete when the move fails (e.g. the VFS cannot rename it).
static void manta_delete_selected(void)
{
    MantaEntry* e = manta_selected();
    if (!e)
        return;
    char path[160];
    manta_child_path(path, sizeof(path), e->name);

    (void)mkdir("/.trash"); // already exists is fine
    char dest[192];
    snprintf(dest, sizeof(dest), "/.trash/%s", e->name);
    for (int i = 1; i < 100; i++)
    {
        SyscallStat st;
        if (stat(dest, &st) != 0)
            break;
        snprintf(dest, sizeof(dest), "/.trash/%s.%d", e->name, i);
    }

    if (rename(path, dest) == 0)
    {
        snprintf(g_MantaTrashFrom, sizeof(g_MantaTrashFrom), "%s", path);
        snprintf(g_MantaTrashTo, sizeof(g_MantaTrashTo), "%s", dest);
        g_MantaTrashValid = 1;
        manta_set_msg("Moved to trash (u to undo)");
    }
    else
    {
        int rc = e->isDir ? rmdir(path) : unlink(path);
        manta_set_msg(rc == 0 ? "Deleted permanently" : "Delete failed");
    }
    manta_load(g_MantaPath);
}

static void manta_undo_trash(void)
{
    if (!g_MantaTrashValid)
    {
        manta_set_msg("Nothing to undo");
        return;
    }
    if (rename(g_MantaTrashTo, g_MantaTrashFrom) == 0)
    {
        manta_set_msg("Restored from trash");
        g_MantaTrashValid = 0;
    }
    else
    {
        manta_set_msg("Restore failed");
    }
    manta_load(g_MantaPath);
}

static void manta_prompt_commit(void)
{
    int kind = g_MantaPrompt;
    g_MantaPrompt = MP_NONE;

    if (kind == MP_FILTER)
    {
        // An empty filter clears it.
        snprintf(g_MantaFilter, sizeof(g_MantaFilter), "%s", g_MantaInput);
        manta_load(g_MantaPath);
        return;
    }

    if (g_MantaInputLen == 0)
        return;

    if (kind == MP_NEWDIR)
    {
        char path[160];
        manta_child_path(path, sizeof(path), g_MantaInput);
        manta_set_msg(mkdir(path) == 0 ? "Folder created" : "mkdir failed");
        manta_load(g_MantaPath);
    }
    else if (kind == MP_RENAME)
    {
        MantaEntry* e = manta_selected();
        if (e)
        {
            char from[160], to[160];
            manta_child_path(from, sizeof(from), e->name);
            manta_child_path(to, sizeof(to), g_MantaInput);
            manta_set_msg(rename(from, to) == 0 ? "Renamed" : "Rename failed");
        }
        manta_load(g_MantaPath);
    }
    else if (kind == MP_GOTO)
    {
        if (g_MantaInput[0] == '/')
            manta_load(g_MantaInput);
        else
        {
            char path[192];
            snprintf(path, sizeof(path), "%s/%s", g_MantaPath, g_MantaInput);
            manta_load(path);
        }
    }
}

static void manta_open_selected(void)
{
    MantaEntry* e = manta_selected();
    if (!e)
        return;

    char path[160];
    manta_child_path(path, sizeof(path), e->name);

    if (e->isDir)
    {
        manta_load(path);
        return;
    }
    if (has_suffix(path, ".elf"))
    {
        char cmd[192];
        snprintf(cmd, sizeof(cmd), "run %s", path);
        win_focus(APP_SHELL);
        manta_write_shell(cmd);
        return;
    }
    // Text files (and anything else) open in the Mico app.
    mico_launch(path);
    win_open(APP_MICO);
}

static void manta_key(int ch)
{
    if (g_MantaPrompt == MP_DELETE)
    {
        if (ch == 'y' || ch == 'Y')
        {
            g_MantaPrompt = MP_NONE;
            manta_delete_selected();
        }
        else if (ch == 'n' || ch == 'N' || ch == 0x1B)
        {
            g_MantaPrompt = MP_NONE;
            manta_set_msg("Delete cancelled");
        }
        return;
    }
    if (g_MantaPrompt != MP_NONE)
    {
        if (ch == 0x1B)
        {
            g_MantaPrompt = MP_NONE;
            manta_set_msg("Cancelled");
        }
        else if (ch == '\n' || ch == '\r')
        {
            manta_prompt_commit();
        }
        else if (ch == '\b' || ch == 0x7F)
        {
            if (g_MantaInputLen > 0)
                g_MantaInput[--g_MantaInputLen] = '\0';
        }
        else if (ch >= 32 && ch < 127 && g_MantaInputLen < (int)sizeof(g_MantaInput) - 1)
        {
            g_MantaInput[g_MantaInputLen++] = (char)ch;
            g_MantaInput[g_MantaInputLen] = '\0';
        }
        return;
    }

    switch (ch)
    {
        case 0x81: case 'k': manta_move(-1); break;
        case 0x82: case 'j': manta_move(1); break;
        case 0x87: manta_move(-manta_rows()); break;
        case 0x88: manta_move(manta_rows()); break;
        case 0x85: manta_move(-g_MantaSel); break;
        case 0x86: manta_move(g_MantaCount - 1 - g_MantaSel); break;
        case '\n': case '\r': case 'o': case 0x83: manta_open_selected(); break;
        case '\b': case 0x84: case 'h': {
            char parent[160];
            manta_parent_path(parent, sizeof(parent));
            manta_load(parent);
            break;
        }
        case 'g': manta_start_prompt(MP_GOTO, "/"); break;
        case '/': manta_start_prompt(MP_FILTER, g_MantaFilter); break;
        case 's':
            g_MantaSort = (g_MantaSort + 1) % 4;
            manta_load(g_MantaPath);
            break;
        case 'c': manta_copy_selected(0); break;
        case 'x': manta_copy_selected(1); break;
        case 'v': manta_paste(); break;
        case 'u': manta_undo_trash(); break;
        case 'n': manta_start_prompt(MP_NEWDIR, ""); break;
        case 'r': {
            MantaEntry* e = manta_selected();
            if (e)
                manta_start_prompt(MP_RENAME, e->name);
            break;
        }
        case 'd': case 0x89: {
            MantaEntry* e = manta_selected();
            if (e)
            {
                char msg[96];
                snprintf(msg, sizeof(msg), "Delete %s%s? (y/n)", e->name, e->isDir ? "/" : "");
                manta_set_msg(msg);
                g_MantaPrompt = MP_DELETE;
            }
            break;
        }
        case '\t':
            focus_cycle(1);
            break;
        default:
            break;
    }
}

static void manta_click(int row, int col)
{
    AppWindow* w = &g_Win[APP_MANTA];
    int ix = w->x + 1, iy = w->y + 1, iw = w->w - 2, ih = w->h - 2;
    int listTop = iy + 1;
    int rows = ih - 2;
    int sideW = 15;
    int sepX = ix + sideW;
    int listX = sepX + 2;
    int listX1 = ix + iw - 1;

    // Sidebar: row listTop is the " Places" header, the entries follow it.
    if (col >= ix && col < sepX && row >= listTop && row <= listTop + MANTA_PLACE_COUNT)
    {
        int rel = row - listTop;
        if (rel >= 1 && rel <= MANTA_PLACE_COUNT)
        {
            int idx = rel - 1;
            g_MantaSideSel = idx;
            manta_load(g_MantaPlacePaths[idx]);
        }
        return;
    }
    // File list.
    if (col >= listX && col <= listX1 && row >= listTop && row < listTop + rows)
    {
        int idx = g_MantaTop + (row - listTop);
        if (idx >= 0 && idx < g_MantaCount)
        {
            if (idx == g_MantaSel)
                manta_open_selected();
            else
                g_MantaSel = idx;
        }
    }
}

static int icon_at(int mx, int my)
{
    for (int i = 0; i < 3; i++)
    {
        int row = 2 + i * 3;
        // The selection highlight bar is drawn at col 1 with width
        // strlen(label) + 2, so match that exactly per icon.
        int barEnd = (int)strlen(g_DesktopLabels[i]) + 2;
        if (my >= row && my <= row + 1 && mx >= 1 && mx <= barEnd)
            return i;
    }
    return -1;
}

static void taskbar_click(int x)
{
    int app = -1;
    if (x >= DOCK_MANTA_X0 && x <= DOCK_MANTA_X1) app = APP_MANTA;
    else if (x >= DOCK_MICO_X0 && x <= DOCK_MICO_X1) app = APP_MICO;
    else if (x >= DOCK_TERM_X0 && x <= DOCK_TERM_X1) app = APP_SHELL;
    if (app < 0)
        return;

    if (!g_Win[app].open)
        win_open(app);
    else if (g_Win[app].minimized)
        win_focus(app);
    else if (g_Focus == app)
        win_minimize(app);
    else
        win_focus(app);
}

static int menubar_click(int x)
{
    for (int i = 0; i < g_MenuTitleCount; i++)
    {
        int len = (int)strlen(g_MenuDefs[i].title);
        if (x >= g_MenuTitleX[i] && x < g_MenuTitleX[i] + len)
        {
            g_MenuOpen = (g_MenuOpen == i) ? -1 : i;
            g_MenuX = g_MenuTitleX[i];
            return 1;
        }
    }
    return 0;
}

static int menu_dropdown_click(int x, int y)
{
    if (g_MenuOpen < 0 || g_MenuDefs == 0)
        return 0;
    const MenuItem* items = g_MenuDefs[g_MenuOpen].items;
    int n = 0, width = 0;
    for (; items[n].label; n++)
    {
        int len = (int)strlen(items[n].label);
        if (len > width)
            width = len;
    }
    width += 4;
    int mx = g_MenuX;
    if (mx + width > 80)
        mx = 80 - width;

    if (x >= mx && x < mx + width && y >= 2 && y < 2 + n)
    {
        int idx = y - 2;
        g_MenuOpen = -1;
        menu_action(items[idx].action);
        return 1;
    }
    // Click outside closes the dropdown.
    g_MenuOpen = -1;
    return 0;
}

static void mouse_press(int mx, int my)
{
    int hadMenu = g_MenuOpen;
    if (hadMenu >= 0 && menu_dropdown_click(mx, my))
        return;

    if (my == MENUBAR_Y)
    {
        if (hadMenu < 0)
            (void)menubar_click(mx);
        return;
    }
    if (my == TASKBAR_Y)
    {
        taskbar_click(mx);
        return;
    }

    int app = window_at(mx, my);
    if (app >= 0)
    {
        AppWindow* w = &g_Win[app];
        win_focus(app);

        if (my == w->y) // title bar
        {
            if (mx == w->x + 2)
                win_close(app);
            else if (mx == w->x + 4)
                win_minimize(app);
            else if (mx == w->x + 6)
                win_maximize(app);
            else if (mx >= w->x + w->w - 4 && mx <= w->x + w->w - 2)
                win_close(app);
            else
            {
                g_DragApp = app;
                g_DragDX = mx - w->x;
                g_DragDY = my - w->y;
            }
            return;
        }

        // Content.
        if (app == APP_MANTA)
            manta_click(my, mx);
        else if (mx == w->x + w->w - 2) // scrollbar column
            g_DragScroll = app;
        return;
    }

    // Desktop.
    int icon = icon_at(mx, my);
    if (icon >= 0)
    {
        g_DesktopSel = icon;
        win_open(icon);
        return;
    }
    g_Focus = -1; // click on the wallpaper: unfocus
    g_DesktopSel = -1;
}

static void mouse_move(int mx, int my)
{
    if (g_DragApp >= 0)
    {
        AppWindow* w = &g_Win[g_DragApp];
        int nx = mx - g_DragDX;
        int ny = my - g_DragDY;
        if (nx < 0) nx = 0;
        if (nx > SCREEN_W - w->w) nx = SCREEN_W - w->w;
        if (ny < DESK_TOP) ny = DESK_TOP;
        if (ny > DESK_BOT - 1) ny = DESK_BOT - 1;
        w->x = nx;
        w->y = ny;
        w->maximized = 0;
        return;
    }
    if (g_DragScroll >= 0)
    {
        AppWindow* w = &g_Win[g_DragScroll];
        Term* t = term_for(g_DragScroll);
        int rows = term_view_rows(g_DragScroll);
        int rel = my - (w->y + 1);
        if (rel < 0) rel = 0;
        if (rel > rows - 1) rel = rows - 1;
        int ms = term_max_scroll(t, rows);
        t->scrollBack = ms - (ms > 0 ? (rel * ms) / (rows > 1 ? rows - 1 : 1) : 0);
        term_clamp_scroll(t, rows);
    }
}

static void mouse_release(void)
{
    g_DragApp = -1;
    g_DragScroll = -1;
}

static void keyboard_input(unsigned char ch, int* pquit)
{
    if (ch == 0x11) // Ctrl+Q quits the desktop
    {
        *pquit = 1;
        return;
    }

    // Alt+Tab / Alt+Shift+Tab app switching (sentinel from the keyboard
    // driver) works everywhere, including inside terminal apps.
    if (ch == 0x90)
    {
        focus_cycle(1);
        return;
    }
    if (ch == 0x91)
    {
        focus_cycle(-1);
        return;
    }

    if (g_MenuOpen >= 0 && ch == 0x1B)
    {
        g_MenuOpen = -1;
        return;
    }

    if (g_Focus == APP_MANTA)
    {
        manta_key(ch);
        return;
    }
    if (g_Focus < 0)
    {
        // Desktop: navigate the app icons with arrows / j k, open with Enter.
        switch (ch)
        {
            case 0x81: case 'k':
                g_DesktopSel = g_DesktopSel <= 0 ? 2 : g_DesktopSel - 1;
                break;
            case 0x82: case 'j':
                g_DesktopSel = (g_DesktopSel + 1) % 3;
                break;
            case '\n': case '\r':
                if (g_DesktopSel >= 0)
                    win_open(g_DesktopSel);
                break;
            case '\t':
                focus_cycle(1);
                break;
            default:
                break;
        }
        return;
    }

    if (ch == 0x88 || ch == 0x87) // PgDn/PgUp: scroll the focused terminal
    {
        Term* t = term_for(g_Focus);
        int rows = term_view_rows(g_Focus);
        t->scrollBack += (ch == 0x87) ? rows : -rows;
        term_clamp_scroll(t, rows);
        return;
    }
    if (ch == 0x8A || ch == 0x8B)
        return; // wheel sentinel: SYS_MOUSE delivers the real delta

    int fd = g_Focus == APP_MICO ? g_MicoIn : g_ShellIn;
    if (fd >= 0)
        (void)write_raw(fd, &ch, 1);
}

// ---------------------------------------------------------------------------
// Main
// ---------------------------------------------------------------------------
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

    term_clear(&g_ShellTerm);
    term_clear(&g_MicoTerm);
    win_init();
    manta_load("/");

    // The Terminal is open at boot so the desktop is usable immediately.
    win_open(APP_SHELL);
    draw();

    if (start_shell() != 0)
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

        // 1) Keyboard: route to the focused app (or the desktop).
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

        // 2) Shell output.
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

        // 3) Mico output (ends the app on EOF).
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
                mico_session_end();
                activity = 1;
            }
        }

        // 4) Mouse events from the unified input queue.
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
                mouse_move(mx, my);
            }

            if (ev.wheel != 0)
            {
                if (g_Focus == APP_MANTA)
                {
                    int rows = manta_rows();
                    g_MantaTop -= ev.wheel * 3;
                    if (g_MantaTop < 0) g_MantaTop = 0;
                    int maxTop = g_MantaCount - rows;
                    if (maxTop < 0) maxTop = 0;
                    if (g_MantaTop > maxTop) g_MantaTop = maxTop;
                }
                else if (g_Focus >= 0)
                {
                    Term* t = term_for(g_Focus);
                    int rows = term_view_rows(g_Focus);
                    t->scrollBack += ev.wheel * 3;
                    term_clamp_scroll(t, rows);
                }
                activity = 1;
            }

            // Edge detection: ev.pressed is authoritative when set; fall back
            // to the prevButtons edge for moves while the button is held.
            int pressed = (ev.pressed & 1) || ((ev.buttons & 1) && !(prevButtons & 1));
            if (pressed)
            {
                mouse_press(mx, my);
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

    stop_shell();
    if (!g_MicoDead && g_MicoPid > 0)
        kill(g_MicoPid, SIGTERM);
    if (g_FbMode)
        fb_enable(FB_MODE_OFF); // restore the text console
    printf("\x1b[0m\x1b[H");
    return 0;
}
