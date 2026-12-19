#pragma once

#include "theme.h"

// ---------------------------------------------------------------------------
// Input: mouse pointer state, hit-testing, selection/clipboard, keyboard.
// ---------------------------------------------------------------------------
extern int g_MouseX, g_MouseY;
extern int g_DesktopSel;
extern const char* const g_DesktopLabels[3];

int icon_at(int mx, int my);
void mouse_press(int mx, int my, int button);
void mouse_move(int mx, int my, int buttons);
void mouse_release(void);
void keyboard_input(unsigned char ch, int* pquit);

// Terminal text selection (absolute scrollback line indices).
int selection_contains(int app, int line, int col);
int selection_copy(int app);
int selection_paste(int app);
void selection_clear(void);
