#pragma once

// ---------------------------------------------------------------------------
// RazOS GUI: shared layout metrics, theme attributes and app identifiers.
//
// One place for every screen/window metric so composition and hit-testing
// cannot drift apart.
// ---------------------------------------------------------------------------

// Screen grid (80 columns x 22 visible rows at 2x scale in 1280x720).
#define SCREEN_W     80
#define SCREEN_ROWS  22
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

// App identifiers.
#define APP_MANTA 0
#define APP_MICO  1
#define APP_SHELL 2
#define NUM_APPS  3

// A single text cell in the composed 80x25 frame. Attribute byte: high nibble
// = background color index, low nibble = foreground color index (VGA attribute).
typedef struct {
    char ch;
    unsigned char attr;
} ScreenCell;

// Frame composition primitives (bounds-checked against the 80x25 grid).
static inline void frame_put(ScreenCell frame[25][80], int row, int col, char ch, unsigned char attr)
{
    if (row < 0 || row >= 25 || col < 0 || col >= 80)
        return;
    frame[row][col].ch = ch;
    frame[row][col].attr = attr;
}

static inline void frame_fill(ScreenCell frame[25][80], int row, int col, int count, char ch, unsigned char attr)
{
    for (int i = 0; i < count; i++)
        frame_put(frame, row, col + i, ch, attr);
}

static inline void frame_puts(ScreenCell frame[25][80], int row, int col, const char* s, unsigned char attr)
{
    for (int i = 0; s[i] && col + i < 80; i++)
        frame_put(frame, row, col + i, s[i], attr);
}
