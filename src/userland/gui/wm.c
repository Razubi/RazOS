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
// Context-menu actions.
#define ACT_CTX_OPEN       20
#define ACT_CTX_COPY       21
#define ACT_CTX_PASTE      22
#define ACT_CTX_CUT        23
#define ACT_CTX_RENAME     24
#define ACT_CTX_DELETE     25
#define ACT_CTX_UNDO       26
#define ACT_CTX_MIN        27
#define ACT_CTX_MAX        28
#define ACT_CTX_CLOSE      29
#define ACT_CTX_ABOUT      30
#define ACT_CTX_NEWFOLDER  31
#define ACT_CTX_CLEAR      32
#define ACT_CTX_FOCUS      33
#define ACT_CTX_SHELL      34
#define ACT_CTX_MANTA      35
#define ACT_CTX_MICO       36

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
#define CTX_MAX_ITEMS   12
static const MenuDef* g_MenuDefs = 0;
static int g_MenuTitleCount = 0;
static int g_MenuTitleX[MENU_MAX_TITLES];
static int g_MenuOpen = -1; // index of the open menubar dropdown, -1 = none
static int g_MenuX = 0;     // dropdown left edge
static int g_MenuY = 1;     // dropdown top edge
static int g_MenuSel = 0;   // highlighted item for keyboard / hover
static int g_CtxOpen = 0;
static int g_CtxKind = CTX_NONE;
static int g_CtxPayload = -1;
static MenuItem g_CtxItems[CTX_MAX_ITEMS];
static int g_CtxCount = 0;

static int g_DialogOpen = 0;
static char g_DialogTitle[64];
static char g_DialogL1[80];
static char g_DialogL2[80];
static char g_Tooltip[96];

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

// ---------------------------------------------------------------------------
// Modal info dialog
// ---------------------------------------------------------------------------
int dialog_is_open(void)
{
    return g_DialogOpen;
}

void dialog_close(void)
{
    g_DialogOpen = 0;
}

void dialog_open(const char* title, const char* line1, const char* line2)
{
    snprintf(g_DialogTitle, sizeof(g_DialogTitle), "%s", title ? title : "");
    snprintf(g_DialogL1, sizeof(g_DialogL1), "%s", line1 ? line1 : "");
    snprintf(g_DialogL2, sizeof(g_DialogL2), "%s", line2 ? line2 : "");
    g_DialogOpen = 1;
    g_MenuOpen = -1;
    g_CtxOpen = 0;
}

void compose_dialog(ScreenCell frame[25][80])
{
    if (!g_DialogOpen)
        return;
    int w = 58, h = 8;
    int x = (80 - w) / 2, y = 8;
    // Shadow.
    for (int r = y + 1; r <= y + h; r++)
        for (int c = x + 1; c <= x + w; c++)
            if (r < 25 && c < 80)
                frame_put(frame, r, c, ' ', 0x08);
    for (int r = y; r < y + h; r++)
        frame_fill(frame, r, x, w, ' ', 0x0F);
    // Double-line border.
    frame_put(frame, y, x, (char)0xC9, 0x0F);
    frame_fill(frame, y, x + 1, w - 2, (char)0xCD, 0x0F);
    frame_put(frame, y, x + w - 1, (char)0xBB, 0x0F);
    for (int r = y + 1; r < y + h - 1; r++)
    {
        frame_put(frame, r, x, (char)0xBA, 0x0F);
        frame_put(frame, r, x + w - 1, (char)0xBA, 0x0F);
    }
    frame_put(frame, y + h - 1, x, (char)0xC8, 0x0F);
    frame_fill(frame, y + h - 1, x + 1, w - 2, (char)0xCD, 0x0F);
    frame_put(frame, y + h - 1, x + w - 1, (char)0xBC, 0x0F);

    int tw = (int)strlen(g_DialogTitle);
    int tx = x + (w - tw) / 2;
    if (tx < x + 1) tx = x + 1;
    frame_puts(frame, y, tx, g_DialogTitle, 0x0F);
    frame_puts(frame, y + 2, x + 3, g_DialogL1, 0x0F);
    frame_puts(frame, y + 3, x + 3, g_DialogL2, 0x0F);

    int bx = x + (w - 8) / 2;
    int hover = (g_MouseY == y + h - 2 && g_MouseX >= bx && g_MouseX < bx + 6);
    frame_puts(frame, y + h - 2, bx, "[ OK ]", hover ? 0x2F : 0x0F);
}

// ---------------------------------------------------------------------------
// Context menus
// ---------------------------------------------------------------------------
static void ctx_add(const char* label, int action)
{
    if (g_CtxCount >= CTX_MAX_ITEMS - 1)
        return;
    g_CtxItems[g_CtxCount].label = label;
    g_CtxItems[g_CtxCount].action = action;
    g_CtxCount++;
}

static void build_context_menu(int kind, int payload)
{
    g_CtxCount = 0;
    switch (kind)
    {
        case CTX_DESKTOP:
            ctx_add("Open Terminal", ACT_CTX_SHELL);
            ctx_add("Open Manta", ACT_CTX_MANTA);
            ctx_add("Open Mico", ACT_CTX_MICO);
            ctx_add("About RazOS", ACT_CTX_ABOUT);
            break;
        case CTX_DESKTOP_ICON:
            ctx_add("Open", ACT_CTX_OPEN);
            if (payload >= 0 && g_Win[payload].open)
                ctx_add("Close Window", ACT_CTX_CLOSE);
            break;
        case CTX_TITLEBAR:
            ctx_add("Minimize", ACT_CTX_MIN);
            ctx_add(g_Win[payload].maximized ? "Restore" : "Maximize", ACT_CTX_MAX);
            ctx_add("Close", ACT_CTX_CLOSE);
            break;
        case CTX_TERMINAL:
            ctx_add("Copy Selection", ACT_CTX_COPY);
            ctx_add("Paste Clipboard", ACT_CTX_PASTE);
            ctx_add("Clear", ACT_CTX_CLEAR);
            ctx_add("Close", ACT_CTX_CLOSE);
            break;
        case CTX_MANTA:
            ctx_add("Open", ACT_CTX_OPEN);
            ctx_add("Rename", ACT_CTX_RENAME);
            ctx_add("Delete (to trash)", ACT_CTX_DELETE);
            ctx_add("Copy", ACT_CTX_COPY);
            ctx_add("Cut", ACT_CTX_CUT);
            ctx_add("Paste", ACT_CTX_PASTE);
            ctx_add("Undo Delete", ACT_CTX_UNDO);
            ctx_add("New Folder", ACT_CTX_NEWFOLDER);
            ctx_add("Close Window", ACT_CTX_CLOSE);
            break;
        case CTX_TASKBAR:
            if (payload >= 0 && g_Win[payload].open)
            {
                ctx_add(g_Win[payload].minimized ? "Restore" : "Focus", ACT_CTX_FOCUS);
                if (!g_Win[payload].minimized)
                    ctx_add("Minimize", ACT_CTX_MIN);
                ctx_add("Close", ACT_CTX_CLOSE);
            }
            else
            {
                ctx_add("Open", ACT_CTX_OPEN);
            }
            break;
        default:
            break;
    }
    g_CtxItems[g_CtxCount].label = 0;
    g_CtxItems[g_CtxCount].action = 0;
}

static void ctx_action(int act)
{
    int kind = g_CtxKind;
    int p = g_CtxPayload;
    switch (act)
    {
        case ACT_CTX_OPEN:
            if (kind == CTX_DESKTOP_ICON || kind == CTX_TASKBAR)
                win_open(p);
            else if (kind == CTX_MANTA)
                manta_open_selected();
            break;
        case ACT_CTX_COPY:
            if (kind == CTX_TERMINAL)
                (void)selection_copy(p);
            else if (kind == CTX_MANTA)
                manta_copy_selected(0);
            break;
        case ACT_CTX_CUT:
            if (kind == CTX_MANTA)
                manta_copy_selected(1);
            break;
        case ACT_CTX_PASTE:
            if (kind == CTX_TERMINAL)
                (void)selection_paste(p);
            else if (kind == CTX_MANTA)
                manta_paste();
            break;
        case ACT_CTX_RENAME:
            if (kind == CTX_MANTA)
            {
                MantaEntry* e = manta_selected();
                if (e)
                    manta_start_prompt(MP_RENAME, e->name);
            }
            break;
        case ACT_CTX_DELETE:
            if (kind == CTX_MANTA)
                manta_confirm_delete();
            break;
        case ACT_CTX_UNDO:
            if (kind == CTX_MANTA)
                manta_undo_trash();
            break;
        case ACT_CTX_NEWFOLDER:
            if (kind == CTX_MANTA)
                manta_start_prompt(MP_NEWDIR, "");
            break;
        case ACT_CTX_MIN:
            if (p >= 0)
                win_minimize(p);
            break;
        case ACT_CTX_MAX:
            if (p >= 0)
                win_maximize(p);
            break;
        case ACT_CTX_FOCUS:
            if (p >= 0)
                win_focus(p);
            break;
        case ACT_CTX_CLOSE:
            if (p >= 0)
                win_close(p);
            break;
        case ACT_CTX_CLEAR:
            if (kind == CTX_TERMINAL)
                term_clear(term_for(p));
            break;
        case ACT_CTX_ABOUT:
            dialog_open("About RazOS", "RazOS desktop: 80x22 cells at 2x (1280x720 VBE).",
                        "CP437 VGA font, 16 colors, 3 apps. Alt+Tab switches.");
            break;
        case ACT_CTX_SHELL:
            win_open(APP_SHELL);
            break;
        case ACT_CTX_MANTA:
            win_open(APP_MANTA);
            break;
        case ACT_CTX_MICO:
            win_open(APP_MICO);
            break;
        default:
            break;
    }
}

static void menu_items_geom(const MenuItem* items, int* count, int* width, int* height)
{
    int n = 0, w = 0;
    for (; items[n].label; n++)
    {
        int len = (int)strlen(items[n].label);
        if (len > w)
            w = len;
    }
    *count = n;
    *width = w + 4;
    *height = n + 2;
}

static void menu_active_items(const MenuItem** items, int* width, int* height)
{
    if (g_MenuOpen >= 0 && g_MenuDefs)
    {
        int n = 0;
        *items = g_MenuDefs[g_MenuOpen].items;
        menu_items_geom(*items, &n, width, height);
        return;
    }
    if (g_CtxOpen)
    {
        int n = 0;
        *items = g_CtxItems;
        menu_items_geom(*items, &n, width, height);
        return;
    }
    *items = 0;
    *width = 0;
    *height = 0;
}

static void menu_active_origin(int width, int height, int* x, int* y)
{
    int ox = g_MenuX;
    int oy = (g_CtxOpen && g_MenuOpen < 0) ? g_MenuY : 1;
    if (ox + width > 80)
        ox = 80 - width;
    if (ox < 0)
        ox = 0;
    if (ox + width > 80)
        width = 80 - ox;
    if (oy + height > 25)
        oy = 25 - height;
    if (oy < 0)
        oy = 0;
    *x = ox;
    *y = oy;
}

void menu_open_context(int kind, int payload, int x, int y)
{
    build_context_menu(kind, payload);
    if (g_CtxCount <= 0)
        return;
    g_CtxOpen = 1;
    g_CtxKind = kind;
    g_CtxPayload = payload;
    g_MenuOpen = -1;
    g_MenuX = x;
    g_MenuY = y;
    g_MenuSel = 0;
}

int menu_is_open(void)
{
    return g_MenuOpen >= 0 || g_CtxOpen || g_DialogOpen;
}

void menu_close(void)
{
    g_MenuOpen = -1;
    g_CtxOpen = 0;
}

void menu_close_all(void)
{
    g_MenuOpen = -1;
    g_CtxOpen = 0;
    g_DialogOpen = 0;
}

int menu_key(unsigned char ch)
{
    if (g_DialogOpen)
    {
        if (ch == '\n' || ch == '\r' || ch == ' ' || ch == 0x1B)
            dialog_close();
        return 1;
    }

    // F10 toggles the app menubar from anywhere.
    if (ch == 0x93)
    {
        if (g_CtxOpen || g_MenuOpen >= 0)
        {
            menu_close();
        }
        else if (g_Focus >= 0 && g_MenuDefs != 0 && g_MenuTitleCount > 0)
        {
            g_MenuOpen = 0;
            g_MenuX = g_MenuTitleX[0];
            g_MenuY = 1;
            g_MenuSel = 0;
            g_CtxOpen = 0;
        }
        return 1;
    }

    if (g_MenuOpen < 0 && !g_CtxOpen)
        return 0;

    const MenuItem* items = 0;
    int width = 0, height = 0, n = 0;
    menu_active_items(&items, &width, &height);
    if (!items)
        return 1;
    for (n = 0; items[n].label; n++)
        ;

    if (n > 0)
    {
        if (g_MenuSel < 0) g_MenuSel = 0;
        if (g_MenuSel >= n) g_MenuSel = n - 1;
    }

    if (ch == 0x1B)
    {
        menu_close();
        return 1;
    }
    if (ch == 0x81 || ch == 'k') // Up
    {
        if (n > 0)
            g_MenuSel = (g_MenuSel + n - 1) % n;
        return 1;
    }
    if (ch == 0x82 || ch == 'j') // Down
    {
        if (n > 0)
            g_MenuSel = (g_MenuSel + 1) % n;
        return 1;
    }
    if (ch == 0x85) // Home
    {
        g_MenuSel = 0;
        return 1;
    }
    if (ch == 0x86) // End
    {
        if (n > 0)
            g_MenuSel = n - 1;
        return 1;
    }
    if ((ch == 0x84 || ch == 0x83) && g_MenuOpen >= 0 && !g_CtxOpen)
    {
        // Left/Right switch between menubar titles.
        if (g_MenuTitleCount > 0)
        {
            int d = (ch == 0x83) ? 1 : -1;
            g_MenuOpen = (g_MenuOpen + d + g_MenuTitleCount) % g_MenuTitleCount;
            g_MenuX = g_MenuTitleX[g_MenuOpen];
            g_MenuSel = 0;
        }
        return 1;
    }
    if (ch == '\n' || ch == '\r' || ch == ' ')
    {
        if (n > 0)
        {
            int act = items[g_MenuSel].action;
            int isCtx = g_CtxOpen && g_MenuOpen < 0;
            if (isCtx)
            {
                menu_close();
                ctx_action(act);
            }
            else
            {
                menu_close();
                menu_action(act);
            }
        }
        return 1;
    }
    // Menus are modal for the keyboard: swallow other keys.
    return 1;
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
            unsigned char attr = cell->attr;
            if (selection_contains(app, idx, c))
                attr = (unsigned char)(((attr & 0x0F) << 4) | ((attr >> 4) & 0x0F));
            frame_put(frame, iy + r, ix + c, cell->ch ? cell->ch : ' ', attr);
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
    // Focused windows use a double-line frame; unfocused use single-line.
    // This keeps focus visible without relying on the border color.
    char gTL = (char)(focused ? 0xC9 : 0xDA);
    char gTR = (char)(focused ? 0xBB : 0xBF);
    char gV  = (char)(focused ? 0xBA : 0xB3);
    char gBL = (char)(focused ? 0xC8 : 0xC0);
    char gH  = (char)(focused ? 0xCD : 0xC4);
    char gBR = (char)(focused ? 0xBC : 0xD9);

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
    frame_put(frame, w->y, w->x, gTL, border);
    frame_put(frame, w->y, w->x + w->w - 1, gTR, border);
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
        frame_put(frame, y, w->x, gV, border);
        frame_put(frame, y, w->x + w->w - 1, gV, border);
        for (int x = w->x + 1; x < w->x + w->w - 1; x++)
            frame_put(frame, y, x, ' ', 0x00);
    }

    // Bottom border.
    frame_put(frame, w->y + w->h - 1, w->x, gBL, border);
    for (int x = w->x + 1; x < w->x + w->w - 1; x++)
        frame_put(frame, w->y + w->h - 1, x, gH, border);
    frame_put(frame, w->y + w->h - 1, w->x + w->w - 1, gBR, border);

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

    const char* hint = g_Focus == APP_MANTA ? "Enter:open n:new /:filter Tab:apps"
                     : g_Focus == APP_MICO  ? ":q quit  Ctrl+S save  Alt+Tab:apps"
                     : g_Focus == APP_SHELL ? "Tab:complete  Up:history  Alt+Tab:apps"
                                            : "Arrows:select  Enter:open  Tab:switch";
    int hx = 80 - (int)strlen(hint) - 1;
    if (hx > mx)
        frame_puts(frame, MENUBAR_Y, hx, hint, 0x08);
}

static const char* taskbar_short_title(int app)
{
    switch (app)
    {
        case APP_MANTA: return "Manta";
        case APP_MICO:  return "Mico";
        default:        return "Terminal";
    }
}

// Shared taskbar button layout: brackets/parens encode state without color:
// [focused] (minimized)  name  (open background / not running).
static void taskbar_button(int app, char* out, int cap, unsigned char* attr)
{
    const char* name = taskbar_short_title(app);
    if (!g_Win[app].open)
    {
        snprintf(out, (size_t)cap, " %s ", name);
        *attr = 0x88;
    }
    else if (g_Win[app].minimized)
    {
        snprintf(out, (size_t)cap, "(%s)", name);
        *attr = 0x87;
    }
    else if (g_Focus == app)
    {
        snprintf(out, (size_t)cap, "[%s]", name);
        *attr = 0x2F;
    }
    else
    {
        snprintf(out, (size_t)cap, " %s ", name);
        *attr = 0x8F;
    }
}

#define TASKBAR_X0 9

int taskbar_app_at(int x)
{
    int cur = TASKBAR_X0;
    for (int a = 0; a < NUM_APPS; a++)
    {
        char buf[32];
        unsigned char attr;
        taskbar_button(a, buf, sizeof(buf), &attr);
        int len = (int)strlen(buf);
        if (x >= cur && x < cur + len)
            return a;
        cur += len + 1;
    }
    return -1;
}

void compose_taskbar(ScreenCell frame[25][80])
{
    for (int x = 0; x < 80; x++)
        frame_put(frame, TASKBAR_Y, x, ' ', 0x80);
    frame_puts(frame, TASKBAR_Y, 1, " RazOS ", 0x2F);

    int cur = TASKBAR_X0;
    for (int a = 0; a < NUM_APPS; a++)
    {
        char buf[32];
        unsigned char attr;
        taskbar_button(a, buf, sizeof(buf), &attr);
        int len = (int)strlen(buf);
        if (g_MouseY == TASKBAR_Y && g_MouseX >= cur && g_MouseX < cur + len)
            attr = 0x2F; // hover
        frame_puts(frame, TASKBAR_Y, cur, buf, attr);
        cur += len + 1;
    }

    frame_puts(frame, TASKBAR_Y, 68, "1280x720", 0x88);
}

void compose_menu_dropdown(ScreenCell frame[25][80])
{
    const MenuItem* items = 0;
    int width = 0, height = 0, n = 0;
    menu_active_items(&items, &width, &height);
    if (!items || width <= 0)
        return;
    for (n = 0; items[n].label; n++)
        ;
    int x = 0, y = 0;
    menu_active_origin(width, height, &x, &y);

    int isCtx = (g_CtxOpen && g_MenuOpen < 0);
    char tl = (char)(isCtx ? 0xDA : 0xDA);
    frame_put(frame, y, x, tl, 0x0F);
    frame_fill(frame, y, x + 1, width - 2, (char)0xC4, 0x0F);
    frame_put(frame, y, x + width - 1, (char)0xBF, 0x0F);
    for (int i = 0; i < n; i++)
    {
        int ry = y + 1 + i;
        int sel = (i == g_MenuSel);
        unsigned char ia = sel ? 0x2F : 0x0F;
        frame_put(frame, ry, x, (char)0xB3, ia);
        frame_fill(frame, ry, x + 1, width - 2, ' ', ia);
        if (sel)
            frame_put(frame, ry, x + 1, '>', 0x2F); // non-color selection cue
        frame_puts(frame, ry, x + 2, items[i].label, ia);
        frame_put(frame, ry, x + width - 1, (char)0xB3, ia);
    }
    int by = y + 1 + n;
    frame_put(frame, by, x, (char)0xC0, 0x0F);
    frame_fill(frame, by, x + 1, width - 2, (char)0xC4, 0x0F);
    frame_put(frame, by, x + width - 1, (char)0xD9, 0x0F);
}

void compose_tooltip(ScreenCell frame[25][80])
{
    g_Tooltip[0] = '\0';
    if (g_DialogOpen || g_MenuOpen >= 0 || g_CtxOpen)
        return;

    if (g_MouseY == TASKBAR_Y)
    {
        int app = taskbar_app_at(g_MouseX);
        if (app >= 0)
        {
            if (!g_Win[app].open)
                snprintf(g_Tooltip, sizeof(g_Tooltip), "Click to open %s", app_title(app));
            else if (g_Win[app].minimized)
                snprintf(g_Tooltip, sizeof(g_Tooltip), "Click to restore %s", app_title(app));
            else if (g_Focus == app)
                snprintf(g_Tooltip, sizeof(g_Tooltip), "Click to minimize %s", app_title(app));
            else
                snprintf(g_Tooltip, sizeof(g_Tooltip), "Click to focus %s", app_title(app));
        }
    }
    else
    {
        int app = window_at(g_MouseX, g_MouseY);
        if (app >= 0 && g_MouseY == g_Win[app].y)
        {
            AppWindow* w = &g_Win[app];
            if (g_MouseX == w->x + 2)
                snprintf(g_Tooltip, sizeof(g_Tooltip), "Close %s", app_title(app));
            else if (g_MouseX == w->x + 4)
                snprintf(g_Tooltip, sizeof(g_Tooltip), "Minimize %s", app_title(app));
            else if (g_MouseX == w->x + 6)
                snprintf(g_Tooltip, sizeof(g_Tooltip), "Maximize %s", app_title(app));
            else if (g_MouseX >= w->x + w->w - 4 && g_MouseX <= w->x + w->w - 2)
                snprintf(g_Tooltip, sizeof(g_Tooltip), "Close %s", app_title(app));
            else
                snprintf(g_Tooltip, sizeof(g_Tooltip), "Drag to move; double-click to maximize");
        }
        else if (app < 0)
        {
            int icon = icon_at(g_MouseX, g_MouseY);
            if (icon >= 0)
                snprintf(g_Tooltip, sizeof(g_Tooltip), "Double-click or Enter to open %s",
                         g_DesktopLabels[icon]);
        }
    }

    int len = (int)strlen(g_Tooltip);
    if (len <= 0)
        return;
    int tw = len + 2;
    int tx = g_MouseX + 1;
    if (tx + tw > 80)
        tx = 80 - tw;
    if (tx < 0)
        tx = 0;
    int ty = g_MouseY + 1;
    if (ty > 24)
        ty = g_MouseY - 1;
    if (ty < 0 || ty >= 25)
        return;
    frame_fill(frame, ty, tx, tw, ' ', 0x0E);
    frame_put(frame, ty, tx, ' ', 0x0E);
    frame_puts(frame, ty, tx + 1, g_Tooltip, 0x0E);
    frame_put(frame, ty, tx + tw - 1, ' ', 0x0E);
}

// ---------------------------------------------------------------------------
// Click handling for menubar, dropdowns, context menus and taskbar
// ---------------------------------------------------------------------------
int menubar_click(int x)
{
    if (g_MenuDefs == 0)
        return 0;
    g_CtxOpen = 0;
    for (int i = 0; i < g_MenuTitleCount; i++)
    {
        int len = (int)strlen(g_MenuDefs[i].title);
        if (x >= g_MenuTitleX[i] && x < g_MenuTitleX[i] + len)
        {
            g_MenuOpen = (g_MenuOpen == i) ? -1 : i;
            g_MenuX = g_MenuTitleX[i];
            g_MenuY = 1;
            g_MenuSel = 0;
            return 1;
        }
    }
    return 0;
}

void menu_mouse_move(int mx, int my)
{
    if (g_DialogOpen)
        return;
    const MenuItem* items = 0;
    int width = 0, height = 0, n = 0;
    menu_active_items(&items, &width, &height);
    if (!items)
        return;
    for (n = 0; items[n].label; n++)
        ;
    int x = 0, y = 0;
    menu_active_origin(width, height, &x, &y);
    if (mx >= x && mx < x + width && my >= y + 1 && my < y + 1 + n)
    {
        int idx = my - (y + 1);
        if (idx >= 0 && idx < n)
            g_MenuSel = idx;
    }
}

int menu_click(int mx, int my)
{
    if (g_DialogOpen)
    {
        dialog_close();
        return 1;
    }
    const MenuItem* items = 0;
    int width = 0, height = 0, n = 0;
    menu_active_items(&items, &width, &height);
    if (!items)
        return 0;
    for (n = 0; items[n].label; n++)
        ;
    int x = 0, y = 0;
    menu_active_origin(width, height, &x, &y);
    int isCtx = (g_CtxOpen && g_MenuOpen < 0);

    if (mx >= x && mx < x + width && my >= y + 1 && my < y + 1 + n)
    {
        int idx = my - (y + 1);
        if (idx >= 0 && idx < n)
        {
            int act = items[idx].action;
            menu_close();
            if (isCtx)
                ctx_action(act);
            else
                menu_action(act);
        }
        return 1;
    }

    // Clicking a menubar title while a dropdown is open switches menus.
    if (g_MenuOpen >= 0 && my == MENUBAR_Y && g_MenuDefs)
    {
        for (int i = 0; i < g_MenuTitleCount; i++)
        {
            int len = (int)strlen(g_MenuDefs[i].title);
            if (mx >= g_MenuTitleX[i] && mx < g_MenuTitleX[i] + len)
            {
                if (g_MenuOpen == i)
                    g_MenuOpen = -1;
                else
                {
                    g_MenuOpen = i;
                    g_MenuX = g_MenuTitleX[i];
                    g_MenuY = 1;
                    g_MenuSel = 0;
                }
                return 1;
            }
        }
    }

    menu_close();
    if (my == MENUBAR_Y)
        return 0; // allow menubar_click to open the clicked menu
    return 1;
}

int menu_dropdown_click(int x, int y)
{
    if (g_MenuOpen < 0)
        return 0;
    return menu_click(x, y);
}

void taskbar_click(int x)
{
    int app = taskbar_app_at(x);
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
