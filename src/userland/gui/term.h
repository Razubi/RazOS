#pragma once

#include "theme.h"

// ---------------------------------------------------------------------------
// Terminal model: one instance per terminal-hosted app (shell and Mico).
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
    int reversed;       // SGR 7 active (so SGR 27 can turn reverse off again)
    int savedRow, savedCol;
    int savedValid;
    int scrollTop, scrollBot; // DECSTBM margins (0-based, inclusive; -1 = off)
    int viewRows;       // last known viewport height (default DECSTBM bottom)
} Term;

extern Term g_ShellTerm;
extern Term g_MicoTerm;

extern const unsigned char kAnsiToVga[8];

void term_clear(Term* t);
void term_feed(Term* t, const char* data, int len);
void term_set_rows(Term* t, int rows);
Term* term_for(int app);
int term_view_top(Term* t, int rows);
int term_max_scroll(Term* t, int rows);
void term_clamp_scroll(Term* t, int rows);
