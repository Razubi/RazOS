#pragma once

#include "theme.h"

// ---------------------------------------------------------------------------
// Window manager: window geometry/z-order, menubar, taskbar, dropdowns.
// ---------------------------------------------------------------------------
typedef struct {
    int open;
    int minimized;
    int maximized;
    int x, y, w, h;     // outer rect, border included
    int px, py, pw, ph; // restore rect while maximized
    int z;              // z-order, higher = front
} AppWindow;

extern AppWindow g_Win[NUM_APPS];
extern int g_Focus;   // focused app, -1 = desktop

// Window lifecycle / geometry.
void win_init(void);
int win_top_app(void);
int win_z_count(void); // upper bound for z-order iteration in compose
void win_focus(int app);
void win_minimize(int app);
void win_maximize(int app);
void win_close(int app);
void win_open(int app);
int window_at(int mx, int my);
void focus_cycle(int dir);

// Context menu kinds (menu_open_context).
#define CTX_NONE         0
#define CTX_DESKTOP      1
#define CTX_DESKTOP_ICON 2
#define CTX_TITLEBAR     3
#define CTX_TERMINAL     4
#define CTX_MANTA        5
#define CTX_TASKBAR      6

// Shared view helpers.
const char* app_title(int app);
int term_view_rows(int app);
int taskbar_app_at(int x);

// Composition.
void compose_window(ScreenCell frame[25][80], int app);
void compose_menubar(ScreenCell frame[25][80]);
void compose_taskbar(ScreenCell frame[25][80]);
void compose_menu_dropdown(ScreenCell frame[25][80]);
void compose_tooltip(ScreenCell frame[25][80]);

// Modal info dialog (About etc.).
int dialog_is_open(void);
void dialog_open(const char* title, const char* line1, const char* line2);
void dialog_close(void);
void compose_dialog(ScreenCell frame[25][80]);

// Menu state + interaction (click/keyboard).
int menu_is_open(void);
void menu_close(void);
void menu_close_all(void);
void menu_open_context(int kind, int payload, int x, int y);
int menu_key(unsigned char ch); // 1 = consumed by open menu/dialog
int menu_click(int mx, int my);
void menu_mouse_move(int mx, int my);
int menubar_click(int x);
int menu_dropdown_click(int x, int y);
void taskbar_click(int x);
