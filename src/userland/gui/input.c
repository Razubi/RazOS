#include <unistd.h>
#include <string.h>

#include "input.h"
#include "wm.h"
#include "term.h"
#include "manta.h"
#include "session.h"

int g_MouseX = 40;
int g_MouseY = 10;

int g_DesktopSel = -1; // keyboard-selected desktop icon
const char* const g_DesktopLabels[3] = { "Manta", "Mico", "Terminal" };

static int g_DragApp = -1;    // window being dragged
static int g_DragDX = 0;
static int g_DragDY = 0;
static int g_DragScroll = -1; // terminal app whose scrollbar is dragged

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

void mouse_press(int mx, int my, int button)
{
    (void)button;
    int hadMenu = menu_is_open();
    if (hadMenu && menu_dropdown_click(mx, my))
        return;

    if (my == MENUBAR_Y)
    {
        if (!hadMenu)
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

void mouse_move(int mx, int my)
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

void mouse_release(void)
{
    g_DragApp = -1;
    g_DragScroll = -1;
}

void keyboard_input(unsigned char ch, int* pquit)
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

    if (menu_key(ch))
        return;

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
