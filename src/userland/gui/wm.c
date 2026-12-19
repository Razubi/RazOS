#include <stdio.h>
#include <unistd.h>
#include <string.h>

#include "wm.h"
#include "term.h"
#include "manta.h"
#include "session.h"
#include "input.h"

// ---------------------------------------------------------------------------
// Window management
// ---------------------------------------------------------------------------
AppWindow g_Win[NUM_APPS];
int g_Focus = -1;   // focused app, -1 = desktop
static int g_NextZ = 1;

void win_init(void)
{
    memset(g_Win, 0, sizeof(g_Win));

    g_Win[APP_MANTA].x = 13; g_Win[APP_MANTA].y = 2;
    g_Win[APP_MANTA].w = MANTA_WIN_W; g_Win[APP_MANTA].h = MANTA_WIN_H;

    g_Win[APP_MICO].x = 10; g_Win[APP_MICO].y = 3;
    g_Win[APP_MICO].w = TERM_WIN_W; g_Win[APP_MICO].h = TERM_WIN_H;

    g_Win[APP_SHELL].x = 12; g_Win[APP_SHELL].y = 2;
    g_Win[APP_SHELL].w = TERM_WIN_W; g_Win[APP_SHELL].h = TERM_WIN_H;
}

const char* app_title(int app)
{
    switch (app)
    {
        case APP_MANTA: return "Manta";
        case APP_MICO:  return "Mico";
        default:        return "RazOS Terminal";
    }
}

int term_view_rows(int app)
{
    int rows = g_Win[app].h - 2;
    return rows > 0 ? rows : 1;
}

int win_top_app(void)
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

int win_z_count(void)
{
    return g_NextZ;
}

void win_focus(int app)
{
    if (app < 0 || !g_Win[app].open)
        return;
    g_Win[app].minimized = 0;
    g_Win[app].z = g_NextZ++;
    g_Focus = app;
}

void win_minimize(int app)
{
    g_Win[app].minimized = 1;
    if (g_Focus == app)
        g_Focus = win_top_app();
}

void win_maximize(int app)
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

void win_close(int app)
{
    if (!g_Win[app].open)
        return;
    g_Win[app].open = 0;
    g_Win[app].minimized = 0;

    if (app == APP_MICO)
        session_mico_terminate();

    if (g_Focus == app)
        g_Focus = win_top_app();
}

void win_open(int app)
{
    AppWindow* w = &g_Win[app];
    w->open = 1;
    w->minimized = 0;
    if (app == APP_MICO && (g_MicoDead || g_MicoPid <= 0))
        session_mico_launch(0);
    win_focus(app);
}

int window_at(int mx, int my)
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

void focus_cycle(int dir)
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
            if (app == APP_MANTA)
                manta_start_prompt(MP_NEWDIR, "");
            break;
        case ACT_RENAME:
            if (app == APP_MANTA)
            {
                MantaEntry* e = manta_selected();
                if (e)
                    manta_start_prompt(MP_RENAME, e->name);
            }
            break;
        case ACT_DELETE:
            if (app == APP_MANTA)
                manta_confirm_delete();
            break;
        case ACT_REFRESH:
            if (app == APP_MANTA) manta_refresh();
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
            if (app == APP_MANTA) manta_next_sort();
            break;
        case ACT_FILTER:
            if (app == APP_MANTA) manta_begin_filter();
            break;
        default:
            break;
    }
}

int menu_is_open(void)
{
    return g_MenuOpen >= 0;
}

void menu_close(void)
{
    g_MenuOpen = -1;
}

int menu_key(unsigned char ch)
{
    if (g_MenuOpen < 0)
        return 0;
    if (ch == 0x1B)
    {
        g_MenuOpen = -1;
        return 1;
    }
    return 0;
}

// ---------------------------------------------------------------------------
// Composition: windows, menubar, taskbar, menus
// ---------------------------------------------------------------------------
static void compose_terminal_content(ScreenCell frame[25][80], int app, int ix, int iy, int iw, int ih)
{
    Term* t = term_for(app);

    for (int y = 0; y < ih; y++)
        frame_fill(frame, iy + y, ix, iw, ' ', TERM_DEFAULT_ATTR);

    int rows = ih;
    term_set_rows(t, rows);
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

void compose_window(ScreenCell frame[25][80], int app)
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

void compose_menubar(ScreenCell frame[25][80])
{
    for (int x = 0; x < 80; x++)
        frame_put(frame, MENUBAR_Y, x, ' ', 0x0F);
    frame_puts(frame, MENUBAR_Y, 1, "RazOS", 0x0A);

    g_MenuDefs = g_Focus >= 0 ? menus_for(g_Focus) : 0;
    if (g_MenuDefs == 0)
        g_MenuTitleCount = 0;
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

void compose_taskbar(ScreenCell frame[25][80])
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

void compose_menu_dropdown(ScreenCell frame[25][80])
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

// ---------------------------------------------------------------------------
// Click handling for menubar, dropdowns and taskbar
// ---------------------------------------------------------------------------
int menubar_click(int x)
{
    if (g_MenuDefs == 0)
        return 0;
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

static int menu_dropdown_width(void)
{
    if (g_MenuOpen < 0 || g_MenuDefs == 0)
        return 0;
    const MenuItem* items = g_MenuDefs[g_MenuOpen].items;
    int width = 0;
    for (int n = 0; items[n].label; n++)
    {
        int len = (int)strlen(items[n].label);
        if (len > width)
            width = len;
    }
    return width + 4;
}

static int menu_dropdown_x(void)
{
    int width = menu_dropdown_width();
    int x = g_MenuX;
    if (x + width > 80)
        x = 80 - width;
    return x;
}

int menu_dropdown_click(int x, int y)
{
    if (g_MenuOpen < 0 || g_MenuDefs == 0)
        return 0;
    const MenuItem* items = g_MenuDefs[g_MenuOpen].items;
    int n = 0;
    for (; items[n].label; n++)
        ;
    int width = menu_dropdown_width();
    int mx = menu_dropdown_x();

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

void taskbar_click(int x)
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
