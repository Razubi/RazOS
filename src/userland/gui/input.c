#include <unistd.h>
#include <string.h>

#include "input.h"
#include "wm.h"
#include "term.h"
#include "manta.h"
#include "session.h"
#include "clipboard.h"

// Keyboard sentinels from the kernel keyboard driver.
#define KEY_ALT_TAB   0x90
#define KEY_ALT_STAB  0x91
#define KEY_ALT_F4    0x92
#define KEY_F10       0x93
#define KEY_COPY      0x94
#define KEY_PASTE     0x95

#define KEY_UP        0x81
#define KEY_DOWN      0x82
#define KEY_RIGHT     0x83
#define KEY_LEFT      0x84
#define KEY_HOME      0x85
#define KEY_END       0x86
#define KEY_PGUP      0x87
#define KEY_PGDN      0x88

int g_MouseX = 40;
int g_MouseY = 10;

int g_DesktopSel = -1; // keyboard-selected desktop icon
const char* const g_DesktopLabels[3] = { "Manta", "Mico", "Terminal" };

static int g_DragApp = -1;    // window being dragged
static int g_DragDX = 0;
static int g_DragDY = 0;
static int g_DragScroll = -1; // terminal app whose scrollbar is dragged

// Double-click detection (same cell/button within 0.4s at 100 Hz).
static uint32_t g_LastClickTick = 0;
static int g_LastClickX = 0, g_LastClickY = 0, g_LastClickBtn = 0;

// Terminal text selection: absolute scrollback line + column endpoints.
static int g_SelApp = -1;
static int g_SelAnchorLine = 0, g_SelAnchorCol = 0;
static int g_SelEndLine = 0, g_SelEndCol = 0;
static int g_SelDragging = 0;
static int g_SelMoved = 0;

int icon_at(int mx, int my)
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

// ---------------------------------------------------------------------------
// Selection / clipboard
// ---------------------------------------------------------------------------
void selection_clear(void)
{
    g_SelApp = -1;
    g_SelDragging = 0;
    g_SelMoved = 0;
}

static void selection_normalize(int* l0, int* c0, int* l1, int* c1)
{
    if (*l0 > *l1 || (*l0 == *l1 && *c0 > *c1))
    {
        int tl = *l0, tc = *c0;
        *l0 = *l1; *c0 = *c1;
        *l1 = tl; *c1 = tc;
    }
}

int selection_contains(int app, int line, int col)
{
    if (g_SelApp != app)
        return 0;
    int l0 = g_SelAnchorLine, c0 = g_SelAnchorCol;
    int l1 = g_SelEndLine, c1 = g_SelEndCol;
    selection_normalize(&l0, &c0, &l1, &c1);
    if (line < l0 || line > l1)
        return 0;
    if (line == l0 && col < c0)
        return 0;
    if (line == l1 && col > c1)
        return 0;
    return 1;
}

int selection_copy(int app)
{
    if (g_SelApp != app || app < 0)
        return 0;
    Term* t = term_for(app);
    int l0 = g_SelAnchorLine, c0 = g_SelAnchorCol;
    int l1 = g_SelEndLine, c1 = g_SelEndCol;
    selection_normalize(&l0, &c0, &l1, &c1);

    if (l1 < 0 || l0 >= t->lines)
        return 0;
    if (l0 < 0) l0 = 0;
    if (l1 >= t->lines) l1 = t->lines - 1;
    if (c0 < 0) c0 = 0;
    if (c0 >= TERM_W) c0 = TERM_W - 1;
    if (c1 < 0) c1 = 0;
    if (c1 >= TERM_W) c1 = TERM_W - 1;

    char out[2048];
    int n = 0;
    for (int line = l0; line <= l1; line++)
    {
        int a = (line == l0) ? c0 : 0;
        int b = (line == l1) ? c1 : TERM_W - 1;
        // Trim trailing blanks from the selected span on this line.
        while (b >= a)
        {
            char ch = t->cells[line][b].ch;
            if (ch != ' ' && ch != '\0')
                break;
            b--;
        }
        for (int c = a; c <= b && n < (int)sizeof(out) - 2; c++)
        {
            char ch = t->cells[line][c].ch;
            out[n++] = ch ? ch : ' ';
        }
        if (line < l1 && n < (int)sizeof(out) - 1)
            out[n++] = '\n';
    }
    out[n] = '\0';
    if (n == 0)
        return 0;
    clipboard_set(out, n);
    return 1;
}

int selection_paste(int app)
{
    int len = clipboard_len();
    if (len <= 0)
        return 0;
    int fd = app == APP_MICO ? g_MicoIn : app == APP_SHELL ? g_ShellIn : -1;
    if (fd < 0)
        return 0;
    const char* s = clipboard_get();
    int done = 0;
    while (done < len)
    {
        int w = write_raw(fd, s + done, (size_t)(len - done));
        if (w > 0)
            done += w;
        else if (w == -11)
            yield();
        else
            break;
    }
    return done > 0;
}

// ---------------------------------------------------------------------------
// Mouse
// ---------------------------------------------------------------------------
static void context_menu_at(int mx, int my)
{
    if (my == MENUBAR_Y)
        return;
    if (my == TASKBAR_Y)
    {
        int app = taskbar_app_at(mx);
        if (app >= 0)
            menu_open_context(CTX_TASKBAR, app, mx, my);
        return;
    }

    int app = window_at(mx, my);
    if (app >= 0)
    {
        AppWindow* w = &g_Win[app];
        win_focus(app);
        if (my == w->y)
            menu_open_context(CTX_TITLEBAR, app, mx, my);
        else if (app == APP_MANTA)
            manta_right_click(my, mx, mx, my);
        else
            menu_open_context(CTX_TERMINAL, app, mx, my);
        return;
    }

    int icon = icon_at(mx, my);
    if (icon >= 0)
    {
        g_DesktopSel = icon;
        menu_open_context(CTX_DESKTOP_ICON, icon, mx, my);
        return;
    }
    g_DesktopSel = -1;
    menu_open_context(CTX_DESKTOP, -1, mx, my);
}

void mouse_press(int mx, int my, int button)
{
    if (button == 2)
    {
        menu_close_all();
        context_menu_at(mx, my);
        return;
    }

    if (menu_click(mx, my))
        return;

    uint32_t now = get_ticks();
    int isDouble = (g_LastClickBtn == 1 && g_LastClickX == mx && g_LastClickY == my &&
                    (uint32_t)(now - g_LastClickTick) <= 40);
    if (isDouble)
    {
        g_LastClickTick = 0;
        g_LastClickBtn = 0;
    }
    else
    {
        g_LastClickTick = now;
        g_LastClickX = mx;
        g_LastClickY = my;
        g_LastClickBtn = 1;
    }

    selection_clear();

    if (my == MENUBAR_Y)
    {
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
            else if (isDouble)
                win_maximize(app); // double-click title bar toggles maximize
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
        {
            manta_click(my, mx, isDouble);
        }
        else if (mx == w->x + w->w - 2) // scrollbar column
        {
            g_DragScroll = app;
        }
        else if (mx > w->x && mx < w->x + w->w - 2 && my > w->y && my <= w->y + w->h - 2)
        {
            // Start a text selection in this terminal viewport.
            Term* t = term_for(app);
            int rows = term_view_rows(app);
            int viewTop = term_view_top(t, rows);
            int relRow = my - (w->y + 1);
            int col = mx - (w->x + 1);
            if (relRow < 0) relRow = 0;
            if (relRow >= rows) relRow = rows - 1;
            if (col < 0) col = 0;
            if (col >= TERM_W) col = TERM_W - 1;
            g_SelApp = app;
            g_SelAnchorLine = g_SelEndLine = viewTop + relRow;
            g_SelAnchorCol = g_SelEndCol = col;
            g_SelDragging = 1;
            g_SelMoved = 0;
        }
        return;
    }

    // Desktop: single click selects an icon, double-click opens it.
    int icon = icon_at(mx, my);
    if (icon >= 0)
    {
        g_DesktopSel = icon;
        if (isDouble)
            win_open(icon);
        return;
    }
    g_Focus = -1; // click on the wallpaper: unfocus
    g_DesktopSel = -1;
}

void mouse_move(int mx, int my, int buttons)
{
    menu_mouse_move(mx, my);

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
        return;
    }
    if (g_SelDragging && g_SelApp >= 0 && (buttons & 1))
    {
        AppWindow* w = &g_Win[g_SelApp];
        if (w->open)
        {
            Term* t = term_for(g_SelApp);
            int rows = term_view_rows(g_SelApp);
            int viewTop = term_view_top(t, rows);
            int relRow = my - (w->y + 1);
            int col = mx - (w->x + 1);
            if (relRow < 0) relRow = 0;
            if (relRow >= rows) relRow = rows - 1;
            if (col < 0) col = 0;
            if (col >= TERM_W) col = TERM_W - 1;
            int line = viewTop + relRow;
            if (line != g_SelEndLine || col != g_SelEndCol)
                g_SelMoved = 1;
            g_SelEndLine = line;
            g_SelEndCol = col;
        }
    }
}

void mouse_release(void)
{
    if (g_DragApp >= 0 || g_DragScroll >= 0)
    {
        g_DragApp = -1;
        g_DragScroll = -1;
        return;
    }
    if (g_SelDragging)
    {
        g_SelDragging = 0;
        if (!g_SelMoved ||
            (g_SelAnchorLine == g_SelEndLine && g_SelAnchorCol == g_SelEndCol))
            selection_clear();
    }
}

// ---------------------------------------------------------------------------
// Keyboard
// ---------------------------------------------------------------------------
void keyboard_input(unsigned char ch, int* pquit)
{
    if (ch == 0x11) // Ctrl+Q quits the desktop
    {
        *pquit = 1;
        return;
    }

    // Alt+Tab / Alt+Shift+Tab app switching (sentinel from the keyboard
    // driver) works everywhere, including inside terminal apps.
    if (ch == KEY_ALT_TAB)
    {
        focus_cycle(1);
        return;
    }
    if (ch == KEY_ALT_STAB)
    {
        focus_cycle(-1);
        return;
    }

    if (menu_key(ch))
        return;

    if (ch == KEY_ALT_F4 || ch == 0x17) // Alt+F4 or Ctrl+W: close window
    {
        if (g_Focus >= 0)
            win_close(g_Focus);
        return;
    }
    if (ch == KEY_COPY)
    {
        if (g_Focus == APP_MICO || g_Focus == APP_SHELL)
            (void)selection_copy(g_Focus);
        return;
    }
    if (ch == KEY_PASTE)
    {
        if (g_Focus == APP_MICO || g_Focus == APP_SHELL)
            (void)selection_paste(g_Focus);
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
            case KEY_UP: case 'k':
                g_DesktopSel = g_DesktopSel <= 0 ? 2 : g_DesktopSel - 1;
                break;
            case KEY_DOWN: case 'j':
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

    if (ch == KEY_PGDN || ch == KEY_PGUP) // scroll the focused terminal
    {
        Term* t = term_for(g_Focus);
        int rows = term_view_rows(g_Focus);
        t->scrollBack += (ch == KEY_PGUP) ? rows : -rows;
        term_clamp_scroll(t, rows);
        return;
    }
    if (ch == 0x8A || ch == 0x8B)
        return; // wheel sentinel: SYS_MOUSE delivers the real delta
    if (ch >= KEY_ALT_TAB && ch <= KEY_PASTE)
        return; // other GUI sentinels are not app input

    int fd = g_Focus == APP_MICO ? g_MicoIn : g_ShellIn;
    if (fd >= 0)
        (void)write_raw(fd, &ch, 1);
}
