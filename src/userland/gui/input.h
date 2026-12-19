#pragma once

#include "theme.h"

// ---------------------------------------------------------------------------
// Input: mouse pointer state, hit-testing and keyboard dispatch.
// ---------------------------------------------------------------------------
extern int g_MouseX, g_MouseY;
extern int g_DesktopSel;
extern const char* const g_DesktopLabels[3];

int icon_at(int mx, int my);
void mouse_press(int mx, int my, int button);
void mouse_move(int mx, int my);
void mouse_release(void);
void keyboard_input(unsigned char ch, int* pquit);
