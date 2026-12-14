// mico - a tiny vim-inspired text editor for RazOS.
//
// Modes: NORMAL (default), INSERT (i/a/A/I/o/O), COMMAND (:), SEARCH (/).
// Rendering uses the ANSI subset understood by the VGA text driver
// (cursor positioning, clear screen, SGR reverse) on an 80x25 screen.

#include <stdio.h>
#include <unistd.h>
#include <syscall.h>
#include <stdint.h>
#include <stddef.h>

#define MAX_LINES   512
#define MAX_COLS    120
#define TAB_STOP    4

// Screen size: defaults for the bare 80x25 kernel console; main() adapts
// these from TIOCGWINSZ when running inside the GUI terminal session.
static int g_ViewRows = 23;
static int g_ScreenW = 80;

// Sentinel key codes delivered by the PS/2 driver for extended keys.
#define KEY_UP      0x81
#define KEY_DOWN    0x82
#define KEY_RIGHT   0x83
#define KEY_LEFT    0x84
#define KEY_HOME    0x85
#define KEY_END     0x86
#define KEY_PGUP    0x87
#define KEY_PGDN    0x88
#define KEY_DELETE  0x89
#define KEY_ESC     0x1B
#define KEY_CTRL_R  0x12
#define KEY_CTRL_S  0x13

typedef enum {
    MODE_NORMAL,
    MODE_INSERT,
    MODE_COMMAND,
    MODE_SEARCH
} EditorMode;

static char g_Lines[MAX_LINES][MAX_COLS + 1];

#define UNDO_LEVELS 8
static char g_UndoLines[UNDO_LEVELS][MAX_LINES][MAX_COLS + 1];
static char g_RedoLines[UNDO_LEVELS][MAX_LINES][MAX_COLS + 1];
static int g_UndoSnapCount[UNDO_LEVELS];
static int g_RedoSnapCount[UNDO_LEVELS];
static int g_UndoSnapLine[UNDO_LEVELS];
static int g_UndoSnapCol[UNDO_LEVELS];
static int g_RedoSnapLine[UNDO_LEVELS];
static int g_RedoSnapCol[UNDO_LEVELS];
static int g_UndoHead = -1;   // index of most recent undo snapshot
static int g_UndoValid = 0;
static int g_RedoHead = -1;
static int g_RedoValid = 0;

static char g_Filename[128];
static int g_HasName = 0;
static int g_LineCount = 1;
static int g_CurLine = 0;
static int g_CurCol = 0;
static int g_GoalCol = 0;
static int g_TopLine = 0;
static int g_ColScroll = 0;
static int g_Dirty = 0;
static int g_NumbersOn = 1;
static EditorMode g_Mode = MODE_NORMAL;
static int g_ShowHelp = 0;
static int g_PendingG = 0;
static int g_PendingZ = 0;
static int g_PendingD = 0;
static int g_PendingC = 0;
static int g_Count = 0;     // pending vim count prefix (0 = none)
static char g_Message[96];
static char g_CmdBuf[96];
static int g_CmdLen = 0;
static char g_SearchBuf[64];
static int g_SearchLen = 0;
static char g_LastSearch[64];

static const char* const g_Help[] = {
    "MICO - tiny vim-like editor for RazOS",
    "",
    "Modes: NORMAL (start), INSERT (i), COMMAND (:), SEARCH (/)",
    "Esc returns to NORMAL. Ctrl+S saves anywhere. Ctrl+R redoes.",
    "",
    "NORMAL mode:",
    "  h j k l / arrows    move        0 ^ $ / Home End  start/end of line",
    "  gg / G / 3G         goto line       PgUp PgDn   page move",
    "  w b e               word motions    5j 3x 2dd   counts work (e.g. 5j)",
    "  i a A I o O         insert variants x / dw / cw / D  delete",
    "  dd / D              delete line/to-EOL  u / Ctrl+R undo/redo (8 levels)",
    "  /text then n        search forward    ?           this help",
    "  ZZ save+quit        ZQ quit!          :cmd        command line",
    "",
    "COMMAND mode:",
    "  :w [file]  save     :q  quit        :wq save+quit  :q! quit force",
    "  :e <file>  edit     :set number / nonumber   :<line> go to line",
    "  :help      this help",
    "",
    "Limits: 512 lines x 120 cols. Tabs expand to 4 spaces when loading.",
    "Press any key to return to editing.",
};

// ---- small string helpers (libuser has no string.h) ----

static int xstrlen(const char* s)
{
    int n = 0;
    while (s && s[n])
        n++;
    return n;
}

static void xstrcpy(char* dst, const char* src, int dstSize)
{
    int i = 0;
    if (dstSize <= 0)
        return;
    while (src && src[i] && i < dstSize - 1)
    {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
}

static int xstrcmp(const char* a, const char* b)
{
    while (*a && *a == *b)
    {
        a++;
        b++;
    }
    return (unsigned char)*a - (unsigned char)*b;
}

static void xmemcpy(void* dst, const void* src, int n)
{
    uint8_t* d = (uint8_t*)dst;
    const uint8_t* s = (const uint8_t*)src;
    for (int i = 0; i < n; i++)
        d[i] = s[i];
}

static void xmemmove(void* dst, const void* src, int n)
{
    uint8_t* d = (uint8_t*)dst;
    const uint8_t* s = (const uint8_t*)src;
    if (d < s)
    {
        for (int i = 0; i < n; i++)
            d[i] = s[i];
    }
    else
    {
        for (int i = n - 1; i >= 0; i--)
            d[i] = s[i];
    }
}

static void set_message(const char* msg)
{
    xstrcpy(g_Message, msg ? msg : "", sizeof(g_Message));
}

static int line_len(int idx)
{
    if (idx < 0 || idx >= g_LineCount)
        return 0;
    return xstrlen(g_Lines[idx]);
}

static int first_nonblank(int idx)
{
    int len = line_len(idx);
    int i = 0;
    while (i < len && (g_Lines[idx][i] == ' ' || g_Lines[idx][i] == '\t'))
        i++;
    return i;
}

static int gutter_width(void)
{
    return g_NumbersOn ? 5 : 0;
}

static int text_width(void)
{
    int w = g_ScreenW - gutter_width();
    return w > 0 ? w : 1;
}

// ---- undo/redo snapshots ----

static void copy_lines(char dst[][MAX_COLS + 1], char src[][MAX_COLS + 1], int count)
{
    for (int i = 0; i < count; i++)
        xmemcpy(dst[i], src[i], MAX_COLS + 1);
}

static void snapshot_store(char store[][MAX_LINES][MAX_COLS + 1],
                           int* counts, int* lines, int* cols,
                           int* head, int* valid)
{
    *head = (*head + 1) % UNDO_LEVELS;
    copy_lines(store[*head], g_Lines, g_LineCount);
    counts[*head] = g_LineCount;
    lines[*head] = g_CurLine;
    cols[*head] = g_CurCol;
    if (*valid < UNDO_LEVELS)
        (*valid)++;
}

static void restore_snapshot(char store[][MAX_LINES][MAX_COLS + 1],
                             int* counts, int* lines, int* cols, int idx)
{
    copy_lines(g_Lines, store[idx], counts[idx]);
    g_LineCount = counts[idx];
    g_CurLine = lines[idx];
    g_CurCol = cols[idx];
    g_GoalCol = g_CurCol;
}

static void push_undo(void)
{
    snapshot_store(g_UndoLines, g_UndoSnapCount, g_UndoSnapLine, g_UndoSnapCol,
                   &g_UndoHead, &g_UndoValid);
    g_RedoValid = 0;
    g_RedoHead = -1;
}

static void do_undo(void)
{
    if (g_UndoValid <= 0)
    {
        set_message("Nothing to undo");
        return;
    }
    snapshot_store(g_RedoLines, g_RedoSnapCount, g_RedoSnapLine, g_RedoSnapCol,
                   &g_RedoHead, &g_RedoValid);
    int idx = g_UndoHead;
    restore_snapshot(g_UndoLines, g_UndoSnapCount, g_UndoSnapLine, g_UndoSnapCol, idx);
    g_UndoHead = (g_UndoHead + UNDO_LEVELS - 1) % UNDO_LEVELS;
    g_UndoValid--;
    g_Dirty = 1;
    set_message("Undone");
}

static void do_redo(void)
{
    if (g_RedoValid <= 0)
    {
        set_message("Nothing to redo");
        return;
    }
    snapshot_store(g_UndoLines, g_UndoSnapCount, g_UndoSnapLine, g_UndoSnapCol,
                   &g_UndoHead, &g_UndoValid);
    int idx = g_RedoHead;
    restore_snapshot(g_RedoLines, g_RedoSnapCount, g_RedoSnapLine, g_RedoSnapCol, idx);
    g_RedoHead = (g_RedoHead + UNDO_LEVELS - 1) % UNDO_LEVELS;
    g_RedoValid--;
    g_Dirty = 1;
    set_message("Redone");
}

// ---- cursor helpers ----

static void clamp_cursor(void)
{
    if (g_LineCount < 1)
        g_LineCount = 1;
    if (g_CurLine < 0)
        g_CurLine = 0;
    if (g_CurLine >= g_LineCount)
        g_CurLine = g_LineCount - 1;

    int len = line_len(g_CurLine);
    int maxCol;
    if (g_Mode == MODE_INSERT)
        maxCol = len;
    else
        maxCol = len > 0 ? len - 1 : 0;

    if (g_CurCol < 0)
        g_CurCol = 0;
    if (g_CurCol > maxCol)
        g_CurCol = maxCol;
}

static void ensure_visible(void)
{
    clamp_cursor();
    if (g_CurLine < g_TopLine)
        g_TopLine = g_CurLine;
    if (g_CurLine >= g_TopLine + g_ViewRows)
        g_TopLine = g_CurLine - g_ViewRows + 1;
    if (g_TopLine < 0)
        g_TopLine = 0;

    int tw = text_width();
    if (g_CurCol < g_ColScroll)
        g_ColScroll = g_CurCol;
    if (g_CurCol >= g_ColScroll + tw)
        g_ColScroll = g_CurCol - tw + 1;
    if (g_ColScroll < 0)
        g_ColScroll = 0;
}

static void move_left(void)
{
    if (g_CurCol > 0)
        g_CurCol--;
    g_GoalCol = g_CurCol;
}

static void move_right(void)
{
    int len = line_len(g_CurLine);
    int maxCol = (g_Mode == MODE_INSERT) ? len : (len > 0 ? len - 1 : 0);
    if (g_CurCol < maxCol)
        g_CurCol++;
    g_GoalCol = g_CurCol;
}

static void move_up(void)
{
    if (g_CurLine > 0)
        g_CurLine--;
    g_CurCol = g_GoalCol;
    clamp_cursor();
}

static void move_down(void)
{
    if (g_CurLine < g_LineCount - 1)
        g_CurLine++;
    g_CurCol = g_GoalCol;
    clamp_cursor();
}

static void goto_line(int idx)
{
    if (idx < 0)
        idx = 0;
    if (idx >= g_LineCount)
        idx = g_LineCount - 1;
    g_CurLine = idx;
    g_CurCol = g_GoalCol;
    clamp_cursor();
}

// ---- buffer editing primitives ----

static void insert_line_at(int idx)
{
    if (g_LineCount >= MAX_LINES)
        return;
    xmemmove(&g_Lines[idx + 1][0], &g_Lines[idx][0],
             (g_LineCount - idx) * (MAX_COLS + 1));
    g_LineCount++;
    g_Lines[idx][0] = '\0';
}

static int insert_char(int line, int col, char c)
{
    int len = line_len(line);
    if (len >= MAX_COLS || col < 0 || col > len)
        return -1;
    xmemmove(&g_Lines[line][col + 1], &g_Lines[line][col], len - col + 1);
    g_Lines[line][col] = c;
    return 0;
}

static void delete_char_at(int line, int col)
{
    int len = line_len(line);
    if (col < 0 || col >= len)
        return;
    xmemmove(&g_Lines[line][col], &g_Lines[line][col + 1], len - col);
}

static void backspace(void)
{
    if (g_CurCol > 0)
    {
        push_undo();
        delete_char_at(g_CurLine, g_CurCol - 1);
        g_CurCol--;
        g_GoalCol = g_CurCol;
        g_Dirty = 1;
        return;
    }
    if (g_CurLine == 0)
        return;
    int prevLen = line_len(g_CurLine - 1);
    if (prevLen + line_len(g_CurLine) > MAX_COLS)
    {
        set_message("Line too long to join");
        return;
    }
    push_undo();
    xmemcpy(&g_Lines[g_CurLine - 1][prevLen], g_Lines[g_CurLine],
            line_len(g_CurLine) + 1);
    xmemmove(&g_Lines[g_CurLine][0], &g_Lines[g_CurLine + 1][0],
             (g_LineCount - g_CurLine - 1) * (MAX_COLS + 1));
    g_LineCount--;
    g_CurLine--;
    g_CurCol = prevLen;
    g_GoalCol = g_CurCol;
    g_Dirty = 1;
}

static void insert_newline(void)
{
    if (g_LineCount >= MAX_LINES)
    {
        set_message("Too many lines (512 max)");
        return;
    }
    push_undo();

    int len = line_len(g_CurLine);
    // Auto-indent: copy leading whitespace of the current line.
    int indent = first_nonblank(g_CurLine);
    if (indent > g_CurCol)
        indent = g_CurCol;

    char right[MAX_COLS + 1];
    xmemcpy(right, &g_Lines[g_CurLine][g_CurCol], len - g_CurCol + 1);

    // Shift lines down and split.
    xmemmove(&g_Lines[g_CurLine + 1][0], &g_Lines[g_CurLine][0],
             (g_LineCount - g_CurLine) * (MAX_COLS + 1));
    g_LineCount++;
    g_Lines[g_CurLine][g_CurCol] = '\0';

    int pos = 0;
    for (int i = 0; i < indent && pos < MAX_COLS; i++)
        g_Lines[g_CurLine + 1][pos++] = ' ';
    int rlen = xstrlen(right);
    for (int i = 0; i < rlen && pos < MAX_COLS; i++)
        g_Lines[g_CurLine + 1][pos++] = right[i];
    g_Lines[g_CurLine + 1][pos] = '\0';

    g_CurLine++;
    g_CurCol = pos - rlen;
    if (g_CurCol < 0)
        g_CurCol = 0;
    g_GoalCol = g_CurCol;
    g_Dirty = 1;
}

static void open_line(int below)
{
    if (g_LineCount >= MAX_LINES)
    {
        set_message("Too many lines (512 max)");
        return;
    }
    push_undo();
    int indent = first_nonblank(g_CurLine);
    int target = below ? g_CurLine + 1 : g_CurLine;
    insert_line_at(target);
    int pos = 0;
    for (int i = 0; i < indent && pos < MAX_COLS; i++)
        g_Lines[target][pos++] = ' ';
    g_Lines[target][pos] = '\0';
    g_CurLine = target;
    g_CurCol = pos;
    g_GoalCol = g_CurCol;
    g_Dirty = 1;
    g_Mode = MODE_INSERT;
}

static void delete_line_op(void)
{
    push_undo();
    if (g_LineCount <= 1)
    {
        g_Lines[0][0] = '\0';
    }
    else
    {
        xmemmove(&g_Lines[g_CurLine][0], &g_Lines[g_CurLine + 1][0],
                 (g_LineCount - g_CurLine - 1) * (MAX_COLS + 1));
        g_LineCount--;
    }
    g_CurCol = g_GoalCol;
    g_Dirty = 1;
}

static void delete_lines_op(int n)
{
    if (n <= 1)
    {
        delete_line_op();
        return;
    }
    push_undo();
    int remove = n;
    if (remove > g_LineCount - g_CurLine)
        remove = g_LineCount - g_CurLine;
    if (g_LineCount - remove < 1)
    {
        // Deleting everything leaves one empty line.
        g_LineCount = 1;
        g_Lines[0][0] = '\0';
        g_CurLine = 0;
    }
    else
    {
        xmemmove(&g_Lines[g_CurLine][0], &g_Lines[g_CurLine + remove][0],
                 (g_LineCount - g_CurLine - remove) * (MAX_COLS + 1));
        g_LineCount -= remove;
    }
    g_CurCol = g_GoalCol;
    g_Dirty = 1;
    clamp_cursor();
}

// ---- file load/save ----

static void reset_buffer(void)
{
    for (int i = 0; i < MAX_LINES; i++)
        g_Lines[i][0] = '\0';
    g_LineCount = 1;
    g_CurLine = 0;
    g_CurCol = 0;
    g_GoalCol = 0;
    g_TopLine = 0;
    g_ColScroll = 0;
    g_Dirty = 0;
    g_UndoValid = 0;
    g_UndoHead = -1;
    g_RedoValid = 0;
    g_RedoHead = -1;
}

// Returns 0 loaded, 1 new file (did not exist), -1 error (message set).
static int load_file(const char* path)
{
    SyscallStat st;
    int exists = (stat(path, &st) == 0);
    if (exists && st.isDir)
    {
        set_message("E17: Is a directory");
        return -1;
    }

    reset_buffer();
    xstrcpy(g_Filename, path, sizeof(g_Filename));
    g_HasName = 1;

    if (!exists)
    {
        // Vim-like: editing a not-yet-existing file is fine.
        char msg[96];
        xstrcpy(msg, "\"", sizeof(msg));
        int n = xstrlen(msg);
        int i = 0;
        while (path[i] && n < (int)sizeof(msg) - 16)
            msg[n++] = path[i++];
        const char* tail = "\" [New File]";
        while (*tail && n < (int)sizeof(msg) - 1)
            msg[n++] = *tail++;
        msg[n] = '\0';
        set_message(msg);
        return 1;
    }

    int fd = open(path);
    if (fd < 0)
    {
        set_message("E212: Cannot open file for reading");
        return -1;
    }

    int line = 0;
    int col = 0;
    int truncated = 0;
    int lastChar = 0;
    char buf[256];
    int n;
    while ((n = read(fd, buf, sizeof(buf))) > 0)
    {
        for (int i = 0; i < n; i++)
        {
            unsigned char c = (unsigned char)buf[i];
            if (c == '\r')
                continue;
            lastChar = c;
            if (c == '\n')
            {
                if (line + 1 < MAX_LINES)
                {
                    line++;
                    col = 0;
                    g_Lines[line][0] = '\0';
                }
                else
                {
                    truncated = 1;
                }
                continue;
            }
            if (line >= MAX_LINES)
            {
                truncated = 1;
                continue;
            }
            if (c == '\t')
            {
                int spaces = TAB_STOP - (col % TAB_STOP);
                for (int s = 0; s < spaces; s++)
                {
                    if (col < MAX_COLS)
                        g_Lines[line][col++] = ' ';
                    else
                        truncated = 1;
                }
                g_Lines[line][col] = '\0';
                continue;
            }
            if (c < 32 || c > 126)
                c = ' ';
            if (col < MAX_COLS)
            {
                g_Lines[line][col++] = (char)c;
                g_Lines[line][col] = '\0';
            }
            else
            {
                truncated = 1;
            }
        }
    }
    close(fd);

    g_LineCount = line + 1;
    if (g_LineCount < 1)
        g_LineCount = 1;
    // A trailing newline only terminates the last line; it does not add
    // a phantom empty line after it (otherwise every load/save cycle
    // grows the file by a blank line).
    if (line > 0 && g_Lines[line][0] == '\0' && lastChar == '\n')
        g_LineCount = line;

    g_CurLine = 0;
    g_CurCol = 0;
    g_GoalCol = 0;
    g_Dirty = 0;

    if (truncated)
        set_message("Warning: file truncated to 512x120 limits");
    else
        set_message("");
    return 0;
}

static int write_all_fd(int fd, const char* data, int len)
{
    int done = 0;
    while (done < len)
    {
        int w = write(fd, data + done, (unsigned int)(len - done));
        if (w <= 0)
            return -1;
        done += w;
    }
    return 0;
}

// Save to `path` (also adopts it as the current filename). 0 ok, -1 err.
static int save_file(const char* path)
{
    int fd = open_flags(path, O_WRONLY | O_CREAT | O_TRUNC);
    if (fd < 0)
    {
        char msg[96];
        xstrcpy(msg, "E212: Cannot open \"", sizeof(msg));
        int n = xstrlen(msg);
        int i = 0;
        while (path[i] && n < (int)sizeof(msg) - 24)
            msg[n++] = path[i++];
        const char* tail = "\" for writing";
        while (*tail && n < (int)sizeof(msg) - 1)
            msg[n++] = *tail++;
        msg[n] = '\0';
        set_message(msg);
        return -1;
    }

    for (int i = 0; i < g_LineCount; i++)
    {
        if (write_all_fd(fd, g_Lines[i], line_len(i)) != 0 ||
            write_all_fd(fd, "\n", 1) != 0)
        {
            close(fd);
            set_message("E212: Write error");
            return -1;
        }
    }
    close(fd);

    xstrcpy(g_Filename, path, sizeof(g_Filename));
    g_HasName = 1;
    g_Dirty = 0;

    char msg[96];
    xstrcpy(msg, "\"", sizeof(msg));
    int n = xstrlen(msg);
    int i = 0;
    while (path[i] && n < (int)sizeof(msg) - 32)
        msg[n++] = path[i++];
    const char* tail = "\" written";
    while (*tail && n < (int)sizeof(msg) - 16)
        msg[n++] = *tail++;
    msg[n] = '\0';
    set_message(msg);
    return 0;
}

// ---- drawing ----

static void append_str(char* buf, int* len, const char* s, int cap)
{
    int i = 0;
    while (s && s[i] && *len < cap - 1)
        buf[(*len)++] = s[i++];
    buf[*len] = '\0';
}

static void append_char(char* buf, int* len, char c, int cap)
{
    if (*len < cap - 1)
    {
        buf[(*len)++] = c;
        buf[*len] = '\0';
    }
}

static void append_uint(char* buf, int* len, uint32_t v, int cap)
{
    char tmp[12];
    int t = 0;
    if (v == 0)
        tmp[t++] = '0';
    while (v > 0 && t < 11)
    {
        tmp[t++] = (char)('0' + (v % 10));
        v /= 10;
    }
    while (t > 0 && *len < cap - 1)
        buf[(*len)++] = tmp[--t];
    buf[*len] = '\0';
}

static const char* mode_name(void)
{
    if (g_ShowHelp)
        return "HELP";
    switch (g_Mode)
    {
        case MODE_INSERT: return "INSERT";
        case MODE_COMMAND: return "COMMAND";
        case MODE_SEARCH: return "SEARCH";
        default: return "NORMAL";
    }
}

static void draw(void)
{
    ensure_visible();
    int gutter = gutter_width();
    int tw = text_width();

    // No full-screen clear: rows are repainted in place (each row is padded
    // or cleared to EOL below), which avoids the flicker a 2J causes when
    // Mico runs inside the GUI terminal.
    if (g_ShowHelp)
    {
        for (int row = 0; row < g_ViewRows; row++)
        {
            printf("\x1b[%d;1H", row + 1);
            if (row == 0)
            {
                // Title bar, matching the GUI window title bar (blue/white).
                printf("\x1b[44;37;1m %s", g_Help[row]);
                printf("\x1b[K\x1b[0m");
            }
            else if (row < (int)(sizeof(g_Help) / sizeof(g_Help[0])) && g_Help[row] != 0)
            {
                printf(" %s\x1b[K", g_Help[row]);
            }
        }
    }
    else
    {
        for (int row = 0; row < g_ViewRows; row++)
        {
            printf("\x1b[%d;1H\x1b[0m", row + 1);
            int idx = g_TopLine + row;
            if (g_NumbersOn)
            {
                // Dim right-aligned line number, then a dim separator bar.
                printf("\x1b[90m");
                if (idx < g_LineCount)
                {
                    char numbuf[16];
                    int nl = 0;
                    numbuf[0] = '\0';
                    append_uint(numbuf, &nl, (uint32_t)(idx + 1), sizeof(numbuf));
                    for (int sp = nl; sp < 4; sp++)
                        putchar(' ');
                    printf("%s", numbuf);
                }
                else
                {
                    printf("    ");
                }
                putchar((char)0xB3); // vertical bar separator (gutter width 5)
                printf("\x1b[0m");
            }

            if (idx >= g_LineCount)
            {
                printf("\x1b[90m~\x1b[0m\x1b[K");
                continue;
            }

            int isCurRow = (idx == g_CurLine);
            if (isCurRow)
                printf("\x1b[44m"); // current-line highlight: blue background

            int len = line_len(idx);
            int printed = 0;
            for (int x = 0; x < tw; x++)
            {
                int p = g_ColScroll + x;
                if (p > len)
                    break;
                if (p == len)
                {
                    if (idx == g_CurLine && p == g_CurCol)
                    {
                        printf("\x1b[7m \x1b[0m");
                        if (isCurRow)
                            printf("\x1b[44m");
                        printed++;
                    }
                    break;
                }
                char c = g_Lines[idx][p];
                if (idx == g_CurLine && p == g_CurCol)
                {
                    printf("\x1b[7m%c\x1b[0m", c);
                    if (isCurRow)
                        printf("\x1b[44m");
                }
                else
                {
                    putchar(c);
                }
                printed++;
            }
            // Pad the row (in the row's background) and clear any remainder.
            for (int x = printed; x < tw; x++)
                putchar(' ');
            printf("\x1b[0m");
        }
    }

    // Status line (row 24), reverse video.
    {
        char status[110];
        int sl = 0;
        status[0] = '\0';
        append_str(status, &sl, "mico ", sizeof(status));
        append_str(status, &sl, mode_name(), sizeof(status));
        append_str(status, &sl, "  ", sizeof(status));
        append_str(status, &sl, g_HasName ? g_Filename : "[No Name]", sizeof(status));
        if (g_Dirty)
            append_str(status, &sl, " [+]", sizeof(status));
        append_str(status, &sl, "  Ln ", sizeof(status));
        append_uint(status, &sl, (uint32_t)(g_CurLine + 1), sizeof(status));
        append_str(status, &sl, ", Col ", sizeof(status));
        append_uint(status, &sl, (uint32_t)(g_CurCol + 1), sizeof(status));
        append_str(status, &sl, "  ", sizeof(status));
        uint32_t pct = g_LineCount <= 1 ? 100 : (uint32_t)(g_CurLine * 100 / (g_LineCount - 1));
        append_uint(status, &sl, pct, sizeof(status));
        append_char(status, &sl, '%', sizeof(status));

        // Status bar in the GUI title-bar palette (bold white on blue),
        // replacing the harsh full-row reverse video.
        printf("\x1b[%d;1H\x1b[44;37;1m %s", g_ViewRows + 1, status);
        for (int i = sl + 1; i < g_ScreenW; i++)
            putchar(' ');
        printf("\x1b[0m");
    }

    // Message / command line (row 25).
    printf("\x1b[%d;1H\x1b[K", g_ViewRows + 2);
    if (g_Mode == MODE_COMMAND)
    {
        printf("\x1b[36m:%s\x1b[0m", g_CmdBuf);
    }
    else if (g_Mode == MODE_SEARCH)
    {
        printf("\x1b[36m/%s\x1b[0m", g_SearchBuf);
    }
    else
    {
        printf("%s", g_Message);
    }

    // Physical cursor position.
    if (g_ShowHelp)
    {
        printf("\x1b[1;1H");
    }
    else if (g_Mode == MODE_COMMAND)
    {
        printf("\x1b[%d;%dH", g_ViewRows + 2, g_CmdLen + 2);
    }
    else if (g_Mode == MODE_SEARCH)
    {
        printf("\x1b[%d;%dH", g_ViewRows + 2, g_SearchLen + 2);
    }
    else
    {
        int row = (g_CurLine - g_TopLine) + 1;
        int col = gutter + (g_CurCol - g_ColScroll) + 1;
        if (col < 1)
            col = 1;
        if (col > g_ScreenW)
            col = g_ScreenW;
        if (row < 1)
            row = 1;
        if (row > g_ViewRows)
            row = g_ViewRows;
        printf("\x1b[%d;%dH", row, col);
    }
}

// ---- search ----

static int find_in_line(int line, const char* pat, int patLen, int startCol)
{
    int len = line_len(line);
    if (patLen <= 0 || patLen > len)
        return -1;
    for (int s = startCol; s + patLen <= len; s++)
    {
        int ok = 1;
        for (int i = 0; i < patLen; i++)
        {
            if (g_Lines[line][s + i] != pat[i])
            {
                ok = 0;
                break;
            }
        }
        if (ok)
            return s;
    }
    return -1;
}

static void do_search(const char* pat)
{
    int patLen = xstrlen(pat);
    if (patLen <= 0)
        return;

    for (int pass = 0; pass < 2; pass++)
    {
        int startLine = (pass == 0) ? g_CurLine : 0;
        int endLine = (pass == 0) ? g_LineCount - 1 : g_CurLine;
        for (int ln = startLine; ln <= endLine; ln++)
        {
            int startCol = 0;
            if (pass == 0 && ln == g_CurLine)
                startCol = g_CurCol + 1;
            int at = find_in_line(ln, pat, patLen, startCol);
            if (at >= 0)
            {
                g_CurLine = ln;
                g_CurCol = at;
                g_GoalCol = at;
                clamp_cursor();
                set_message("");
                return;
            }
        }
    }
    set_message("Pattern not found");
}

// ---- command mode ----

static void trim_spaces(char* s)
{
    // Leading trim by shifting.
    int start = 0;
    while (s[start] == ' ')
        start++;
    if (start > 0)
    {
        int i = 0;
        while (s[start + i])
        {
            s[i] = s[start + i];
            i++;
        }
        s[i] = '\0';
    }
    int len = xstrlen(s);
    while (len > 0 && s[len - 1] == ' ')
        s[--len] = '\0';
}

// Returns 1 if the editor should exit.
static int execute_command_line(char* cmd)
{
    trim_spaces(cmd);
    if (cmd[0] == '\0')
        return 0;

    // :<number> goto line
    int allDigits = 1;
    for (int i = 0; cmd[i]; i++)
    {
        if (cmd[i] < '0' || cmd[i] > '9')
            allDigits = 0;
    }
    if (allDigits)
    {
        int n = 0;
        for (int i = 0; cmd[i]; i++)
            n = n * 10 + (cmd[i] - '0');
        goto_line(n - 1);
        g_GoalCol = g_CurCol;
        return 0;
    }

    if (xstrcmp(cmd, "w") == 0)
    {
        if (!g_HasName)
        {
            set_message("E32: No file name: :w <file>");
            return 0;
        }
        save_file(g_Filename);
        return 0;
    }
    if (cmd[0] == 'w' && cmd[1] == ' ')
    {
        save_file(cmd + 2);
        return 0;
    }
    if (xstrcmp(cmd, "q") == 0)
    {
        if (g_Dirty)
        {
            set_message("E37: No write since last change (add ! to override)");
            return 0;
        }
        return 1;
    }
    if (xstrcmp(cmd, "q!") == 0)
        return 1;
    if (xstrcmp(cmd, "wq") == 0 || xstrcmp(cmd, "wq!") == 0 || xstrcmp(cmd, "x") == 0)
    {
        if (!g_HasName)
        {
            set_message("E32: No file name");
            return 0;
        }
        if (save_file(g_Filename) != 0)
            return 0;
        return 1;
    }
    if (cmd[0] == 'e' && (cmd[1] == ' ' || cmd[1] == '!' || cmd[1] == '\0'))
    {
        int force = (cmd[1] == '!');
        const char* path = 0;
        if (cmd[1] == ' ')
            path = cmd + 2;
        else if (cmd[1] == '!' && cmd[2] == ' ')
            path = cmd + 3;
        else if (cmd[1] == '\0' || (cmd[1] == '!' && cmd[2] == '\0'))
            path = g_HasName ? g_Filename : 0;

        if (path == 0 || path[0] == '\0')
        {
            set_message("E32: No file name");
            return 0;
        }
        if (g_Dirty && !force)
        {
            set_message("E37: No write since last change (add ! to override)");
            return 0;
        }
        load_file(path);
        return 0;
    }
    if (xstrcmp(cmd, "set number") == 0 || xstrcmp(cmd, "set nu") == 0)
    {
        g_NumbersOn = 1;
        set_message("");
        return 0;
    }
    if (xstrcmp(cmd, "set nonumber") == 0 || xstrcmp(cmd, "set nonu") == 0)
    {
        g_NumbersOn = 0;
        set_message("");
        return 0;
    }
    if (xstrcmp(cmd, "help") == 0)
    {
        g_ShowHelp = 1;
        return 0;
    }
    if (xstrcmp(cmd, "version") == 0)
    {
        set_message("mico 1.0 (RazOS)");
        return 0;
    }

    set_message("E492: Not an editor command");
    return 0;
}

// ---- key handling ----

// Returns 1 if editor should exit.
// ---- word motions ----

static int char_class_at(int line, int col)
{
    if (line < 0 || line >= g_LineCount)
        return 0;
    int len = line_len(line);
    if (col < 0 || col >= len)
        return 0;
    char c = g_Lines[line][col];
    if (c == ' ' || c == '\t')
        return 0;
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
        (c >= '0' && c <= '9') || c == '_')
        return 1;
    return 2;
}

// Advance one position (col may land on len = end of line).
static void pos_next(int* line, int* col)
{
    int len = line_len(*line);
    if (*col < len)
    {
        (*col)++;
        return;
    }
    if (*line < g_LineCount - 1)
    {
        (*line)++;
        *col = 0;
    }
}

// Step back one position.
static void pos_prev(int* line, int* col)
{
    if (*col > 0)
    {
        (*col)--;
        return;
    }
    if (*line > 0)
    {
        (*line)--;
        *col = line_len(*line);
    }
}

static void word_forward_pos(int* line, int* col)
{
    int cls = char_class_at(*line, *col);
    if (cls > 0)
    {
        while (char_class_at(*line, *col) == cls)
            pos_next(line, col);
    }
    while (char_class_at(*line, *col) == 0 &&
           !(*line >= g_LineCount - 1 && *col >= line_len(*line)))
    {
        pos_next(line, col);
    }
}

static void word_end_pos(int* line, int* col)
{
    int cls = char_class_at(*line, *col);
    // If on a word char but not at its end, go to that end.
    if (cls > 0 && char_class_at(*line, *col + 1) == cls)
    {
        while (char_class_at(*line, *col) == cls)
            pos_next(line, col);
        // pos_next lands one past the word end; step back onto last char.
        pos_prev(line, col);
        return;
    }
    // Skip spaces/newlines, then go to end of the next word.
    pos_next(line, col);
    while (char_class_at(*line, *col) == 0 &&
           !(*line >= g_LineCount - 1 && *col >= line_len(*line)))
    {
        pos_next(line, col);
    }
    cls = char_class_at(*line, *col);
    if (cls > 0)
    {
        while (char_class_at(*line, *col) == cls)
            pos_next(line, col);
        pos_prev(line, col);
    }
}

static void word_back_pos(int* line, int* col)
{
    if (*line == 0 && *col == 0)
        return;
    pos_prev(line, col);
    // pos_prev from col0 of a line lands on len (past last char): step onto it.
    while (char_class_at(*line, *col) == 0)
    {
        if (*line == 0 && *col == 0)
            return;
        pos_prev(line, col);
    }
    int cls = char_class_at(*line, *col);
    while (cls > 0 && char_class_at(*line, *col - 1) == cls && *col > 0)
        (*col)--;
}

static void motion_word(int kind) // 0=fwd, 1=end, 2=back
{
    int l = g_CurLine, c = g_CurCol;
    if (kind == 0)
        word_forward_pos(&l, &c);
    else if (kind == 1)
        word_end_pos(&l, &c);
    else
        word_back_pos(&l, &c);
    g_CurLine = l;
    g_CurCol = c;
    g_GoalCol = g_CurCol;
    clamp_cursor();
}

// Delete from cursor to (targetLine,targetCol) exclusive, same line only.
// Returns 1 if anything deleted (undo already pushed by caller when needed).
static int delete_range_same_line(int targetCol)
{
    int len = line_len(g_CurLine);
    if (targetCol > len)
        targetCol = len;
    if (targetCol <= g_CurCol)
        return 0;
    xmemmove(&g_Lines[g_CurLine][g_CurCol], &g_Lines[g_CurLine][targetCol],
             len - targetCol + 1);
    g_Dirty = 1;
    return 1;
}

static int handle_normal_key(uint8_t key)
{
    // Count prefix: digits 1-9 start/extend a count; 0 extends an existing one.
    if (!g_PendingG && !g_PendingZ && !g_PendingD && !g_PendingC)
    {
        if (key >= '1' && key <= '9')
        {
            g_Count = g_Count * 10 + (key - '0');
            if (g_Count > 999)
                g_Count = 999;
            return 0;
        }
        if (key == '0' && g_Count > 0)
        {
            g_Count *= 10;
            if (g_Count > 999)
                g_Count = 999;
            return 0;
        }
    }
    int count = g_Count > 0 ? g_Count : 1;
    g_Count = 0;

    if (g_PendingG)
    {
        g_PendingG = 0;
        if (key == 'g')
        {
            goto_line(count > 1 ? count - 1 : 0);
            g_CurCol = first_nonblank(g_CurLine);
            g_GoalCol = g_CurCol;
            return 0;
        }
        // fall through: treat as fresh keypress below (simplification)
    }
    if (g_PendingZ)
    {
        g_PendingZ = 0;
        if (key == 'Z')
        {
            if (g_HasName && save_file(g_Filename) == 0)
                return 1;
            return 0;
        }
        if (key == 'Q')
            return 1;
        return 0;
    }
    if (g_PendingD)
    {
        g_PendingD = 0;
        if (key == 'd')
        {
            delete_lines_op(count);
            return 0;
        }
        if (key == 'w')
        {
            int l = g_CurLine, c = g_CurCol;
            for (int i = 0; i < count; i++)
                word_forward_pos(&l, &c);
            if (l == g_CurLine)
            {
                push_undo();
                delete_range_same_line(c);
            }
            else
            {
                push_undo();
                g_Lines[g_CurLine][g_CurCol] = '\0';
                g_Dirty = 1;
            }
            clamp_cursor();
            return 0;
        }
        if (key == '$')
        {
            if (line_len(g_CurLine) > g_CurCol)
            {
                push_undo();
                g_Lines[g_CurLine][g_CurCol] = '\0';
                g_Dirty = 1;
            }
            return 0;
        }
        return 0;
    }
    if (g_PendingC)
    {
        g_PendingC = 0;
        if (key == 'w')
        {
            int l = g_CurLine, c = g_CurCol;
            for (int i = 0; i < count; i++)
                word_forward_pos(&l, &c);
            push_undo();
            if (l == g_CurLine)
                delete_range_same_line(c);
            else
            {
                g_Lines[g_CurLine][g_CurCol] = '\0';
                g_Dirty = 1;
            }
            g_Mode = MODE_INSERT;
            return 0;
        }
        if (key == '$')
        {
            if (line_len(g_CurLine) > g_CurCol)
            {
                push_undo();
                g_Lines[g_CurLine][g_CurCol] = '\0';
                g_Dirty = 1;
            }
            g_Mode = MODE_INSERT;
            return 0;
        }
        if (key == 'c')
        {
            push_undo();
            g_Lines[g_CurLine][0] = '\0';
            g_CurCol = 0;
            g_GoalCol = 0;
            g_Dirty = 1;
            g_Mode = MODE_INSERT;
            return 0;
        }
        return 0;
    }

    switch (key)
    {
        case 'h': case KEY_LEFT:
            for (int i = 0; i < count; i++) move_left();
            break;
        case 'l': case KEY_RIGHT:
            for (int i = 0; i < count; i++) move_right();
            break;
        case 'j': case KEY_DOWN:
            for (int i = 0; i < count; i++) move_down();
            break;
        case 'k': case KEY_UP:
            for (int i = 0; i < count; i++) move_up();
            break;
        case 'w':
            for (int i = 0; i < count; i++) motion_word(0);
            break;
        case 'e':
            for (int i = 0; i < count; i++) motion_word(1);
            break;
        case 'b':
            for (int i = 0; i < count; i++) motion_word(2);
            break;
        case 'c':
            g_PendingC = 1;
            break;
        case KEY_PGUP:
            for (int i = 0; i < g_ViewRows; i++) move_up();
            break;
        case KEY_PGDN:
            for (int i = 0; i < g_ViewRows; i++) move_down();
            break;
        case '0': case KEY_HOME:
            g_CurCol = 0;
            g_GoalCol = 0;
            break;
        case '^':
            g_CurCol = first_nonblank(g_CurLine);
            g_GoalCol = g_CurCol;
            break;
        case '$': case KEY_END: {
            int len = line_len(g_CurLine);
            g_CurCol = len > 0 ? len - 1 : 0;
            g_GoalCol = g_CurCol;
            break;
        }
        case 'g':
            g_PendingG = 1;
            break;
        case 'G':
            if (count > 1)
                goto_line(count - 1);
            else
                goto_line(g_LineCount - 1);
            g_CurCol = first_nonblank(g_CurLine);
            g_GoalCol = g_CurCol;
            break;
        case 'i':
            g_Mode = MODE_INSERT;
            break;
        case 'a':
            move_right();
            g_Mode = MODE_INSERT;
            break;
        case 'A': {
            int len = line_len(g_CurLine);
            g_CurCol = len;
            g_Mode = MODE_INSERT;
            break;
        }
        case 'I':
            g_CurCol = first_nonblank(g_CurLine);
            g_Mode = MODE_INSERT;
            break;
        case 'o':
            open_line(1);
            break;
        case 'O':
            open_line(0);
            break;
        case 'x':
            if (line_len(g_CurLine) > 0)
            {
                push_undo();
                for (int i = 0; i < count; i++)
                {
                    if (g_CurCol < line_len(g_CurLine))
                        delete_char_at(g_CurLine, g_CurCol);
                    else
                        break;
                }
                clamp_cursor();
                g_GoalCol = g_CurCol;
                g_Dirty = 1;
            }
            break;
        case 'd':
            g_PendingD = 1;
            break;
        case 'D': {
            int len = line_len(g_CurLine);
            if (g_CurCol < len)
            {
                push_undo();
                g_Lines[g_CurLine][g_CurCol] = '\0';
                g_Dirty = 1;
            }
            break;
        }
        case 'u':
            do_undo();
            break;
        case KEY_CTRL_R:
            do_redo();
            break;
        case KEY_CTRL_S:
            if (g_HasName)
                save_file(g_Filename);
            else
                set_message("No file name: use :w <file>");
            break;
        case ':':
            g_Mode = MODE_COMMAND;
            g_CmdLen = 0;
            g_CmdBuf[0] = '\0';
            break;
        case '/':
            g_Mode = MODE_SEARCH;
            g_SearchLen = 0;
            g_SearchBuf[0] = '\0';
            break;
        case '?':
            g_ShowHelp = 1;
            break;
        case 'n':
            if (g_LastSearch[0] != '\0')
                do_search(g_LastSearch);
            else
                set_message("No previous search");
            break;
        case 'Z':
            g_PendingZ = 1;
            break;
        case '\n':
        case '\r':
            if (g_CurLine < g_LineCount - 1)
            {
                g_CurLine++;
                g_CurCol = first_nonblank(g_CurLine);
                g_GoalCol = g_CurCol;
            }
            break;
        default:
            break;
    }
    clamp_cursor();
    return 0;
}

static void handle_insert_key(uint8_t key)
{
    if (key == KEY_ESC)
    {
        g_Mode = MODE_NORMAL;
        int len = line_len(g_CurLine);
        if (g_CurCol > 0 && g_CurCol >= len)
            g_CurCol = len > 0 ? len - 1 : 0;
        g_GoalCol = g_CurCol;
        clamp_cursor();
        return;
    }
    if (key == KEY_CTRL_S)
    {
        if (g_HasName)
            save_file(g_Filename);
        else
            set_message("No file name: use :w <file>");
        return;
    }

    switch (key)
    {
        case KEY_LEFT: move_left(); return;
        case KEY_RIGHT: move_right(); return;
        case KEY_UP: move_up(); return;
        case KEY_DOWN: move_down(); return;
        case KEY_PGUP:
            for (int i = 0; i < g_ViewRows; i++) move_up();
            return;
        case KEY_PGDN:
            for (int i = 0; i < g_ViewRows; i++) move_down();
            return;
        case KEY_HOME:
            g_CurCol = 0;
            g_GoalCol = 0;
            return;
        case KEY_END:
            g_CurCol = line_len(g_CurLine);
            g_GoalCol = g_CurCol;
            return;
        case KEY_DELETE:
            if (g_CurCol < line_len(g_CurLine))
            {
                push_undo();
                delete_char_at(g_CurLine, g_CurCol);
                g_Dirty = 1;
            }
            else if (g_CurLine < g_LineCount - 1)
            {
                // Delete joins with next line (via backspace logic at col0 of next).
                g_CurLine++;
                g_CurCol = 0;
                backspace();
            }
            return;
        case '\b':
        case 0x7F:
            backspace();
            return;
        case '\n':
        case '\r':
            insert_newline();
            return;
        case '\t': {
            int spaces = TAB_STOP - (g_CurCol % TAB_STOP);
            for (int i = 0; i < spaces; i++)
            {
                if (insert_char(g_CurLine, g_CurCol, ' ') != 0)
                {
                    if (i == 0)
                        set_message("Line too long (120 max)");
                    break;
                }
                if (i == 0)
                {
                    // one undo snapshot per tab is enough for basics; subsequent
                    // spaces in the same tab reuse it via HasUndo already set:
                    // push once at first space (handled by manual flag below).
                }
                g_CurCol++;
            }
            g_Dirty = 1;
            g_GoalCol = g_CurCol;
            return;
        }
        default:
            break;
    }

    if (key >= 32 && key <= 126)
    {
        if (insert_char(g_CurLine, g_CurCol, (char)key) != 0)
        {
            set_message("Line too long (120 max)");
            return;
        }
        // NOTE: undo snapshot per keystroke (single-level undo).
        g_CurCol++;
        g_GoalCol = g_CurCol;
        g_Dirty = 1;
    }
}

// Returns 1 if editor should exit.
static int handle_command_key(uint8_t key)
{
    if (key == KEY_ESC)
    {
        g_Mode = MODE_NORMAL;
        g_CmdLen = 0;
        g_CmdBuf[0] = '\0';
        set_message("");
        return 0;
    }
    if (key == '\n' || key == '\r')
    {
        g_CmdBuf[g_CmdLen] = '\0';
        g_Mode = MODE_NORMAL;
        int quit = execute_command_line(g_CmdBuf);
        g_CmdLen = 0;
        g_CmdBuf[0] = '\0';
        return quit;
    }
    if (key == '\b' || key == 0x7F)
    {
        if (g_CmdLen > 0)
            g_CmdBuf[--g_CmdLen] = '\0';
        return 0;
    }
    if (key >= 32 && key <= 126 && g_CmdLen < (int)sizeof(g_CmdBuf) - 1)
    {
        g_CmdBuf[g_CmdLen++] = (char)key;
        g_CmdBuf[g_CmdLen] = '\0';
    }
    return 0;
}

static void handle_search_key(uint8_t key)
{
    if (key == KEY_ESC)
    {
        g_Mode = MODE_NORMAL;
        g_SearchLen = 0;
        g_SearchBuf[0] = '\0';
        return;
    }
    if (key == '\n' || key == '\r')
    {
        g_SearchBuf[g_SearchLen] = '\0';
        xstrcpy(g_LastSearch, g_SearchBuf, sizeof(g_LastSearch));
        g_Mode = MODE_NORMAL;
        if (g_SearchLen > 0)
            do_search(g_SearchBuf);
        g_SearchLen = 0;
        g_SearchBuf[0] = '\0';
        return;
    }
    if (key == '\b' || key == 0x7F)
    {
        if (g_SearchLen > 0)
            g_SearchBuf[--g_SearchLen] = '\0';
        return;
    }
    if (key >= 32 && key <= 126 && g_SearchLen < (int)sizeof(g_SearchBuf) - 1)
    {
        g_SearchBuf[g_SearchLen++] = (char)key;
        g_SearchBuf[g_SearchLen] = '\0';
    }
}

int main(int argc, char** argv, char** envp)
{
    (void)envp;

    reset_buffer();
    int quit = 0;

    if (argc >= 2 && argv[1] != 0)
    {
        load_file(argv[1]);
    }
    else
    {
        xstrcpy(g_Filename, "[No Name]", sizeof(g_Filename));
        g_HasName = 0;
        set_message("New file: :w <name> to save, ? for help");
    }

    // Adapt to the terminal session size when running inside the GUI
    // (fd 0 is the PTY-like slave end reporting the viewport size via
    // TIOCGWINSZ). On the bare kernel console the ioctl fails and the
    // 80x23 defaults stand.
    {
        SyscallWinSize ws;
        if (ioctl(FD_STDIN, TIOCGWINSZ, &ws) == 0 && ws.ws_col >= 40 && ws.ws_row >= 8)
        {
            g_ScreenW = ws.ws_col;
            g_ViewRows = ws.ws_row - 2;
            if (g_ViewRows < 5)
                g_ViewRows = 5;
            // Prime the terminal with enough lines for absolute CUP rows:
            // the GUI terminal model clamps cursor rows to existing lines.
            // Exactly ws_row lines total (after the 2J reset to 1 line,
            // g_ViewRows+1 newlines) so the whole editor fits the viewport.
            printf("\x1b[2J\x1b[H");
            for (int i = 0; i < g_ViewRows + 1; i++)
                putchar('\n');
            printf("\x1b[H");
        }
    }

    draw();

    while (!quit)
    {
        uint8_t ch = 0;
        int n = read(FD_STDIN, &ch, 1);
        if (n <= 0)
        {
            yield();
            continue;
        }
        uint8_t key = ch;

        if (g_ShowHelp)
        {
            g_ShowHelp = 0;
            draw();
            continue;
        }

        switch (g_Mode)
        {
            case MODE_NORMAL:
                quit = handle_normal_key(key);
                break;
            case MODE_INSERT:
                // Snapshot before printable/tab insertion, but only when
                // the insertion can actually succeed: rejected keystrokes
                // at the line-length limit must not evict real undo
                // levels or clear redo history.
                if ((key >= 32 && key <= 126) || key == '\t')
                {
                    int len = line_len(g_CurLine);
                    int need = (key == '\t') ? (TAB_STOP - (g_CurCol % TAB_STOP)) : 1;
                    if (len + need <= MAX_COLS)
                        push_undo();
                }
                handle_insert_key(key);
                break;
            case MODE_COMMAND:
                quit = handle_command_key(key);
                break;
            case MODE_SEARCH:
                handle_search_key(key);
                break;
        }
        clamp_cursor();
        if (!quit)
            draw();
    }

    // Leave a clean screen for the shell prompt.
    printf("\x1b[2J\x1b[H");
    return 0;
}
