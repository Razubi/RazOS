#include <string.h>

#include "term.h"

Term g_ShellTerm;
Term g_MicoTerm;

static void term_put_cell(Term* t, int row, int col, char c, unsigned char attr)
{
    if (row < 0 || row >= TERM_MAX_LINES || col < 0 || col >= TERM_W)
        return;
    t->cells[row][col].ch = c;
    t->cells[row][col].attr = attr;
}

static void term_new_line(Term* t)
{
    if (t->lines >= TERM_MAX_LINES)
    {
        // Drop the oldest line.
        memmove(&t->cells[0][0], &t->cells[1][0],
                (size_t)(TERM_MAX_LINES - 1) * TERM_W * sizeof(TermCell));
        t->lines = TERM_MAX_LINES - 1;
        if (t->curRow > 0)
            t->curRow--;
    }
    if (t->curRow + 1 >= t->lines)
        t->lines = t->curRow + 2;
    t->curRow++;
    if (t->curRow >= TERM_MAX_LINES)
        t->curRow = TERM_MAX_LINES - 1;
    for (int i = 0; i < TERM_W; i++)
        term_put_cell(t, t->curRow, i, ' ', TERM_DEFAULT_ATTR);
}

void term_clear(Term* t)
{
    for (int r = 0; r < TERM_MAX_LINES; r++)
        for (int c = 0; c < TERM_W; c++)
            term_put_cell(t, r, c, ' ', TERM_DEFAULT_ATTR);
    t->lines = 1;
    t->curRow = 0;
    t->curCol = 0;
    t->curAttr = TERM_DEFAULT_ATTR;
    t->escState = 0;
    t->csiParams[0] = t->csiParams[1] = t->csiParams[2] = t->csiParams[3] = -1;
    t->csiCount = 0;
    t->csiCur = 0;
    t->csiHave = 0;
    t->scrollBack = 0;
    t->reversed = 0;
    t->savedRow = 0;
    t->savedCol = 0;
    t->savedValid = 0;
}

static void term_putc(Term* t, char c)
{
    if (c == '\n')
    {
        t->curCol = 0;
        term_new_line(t);
        return;
    }
    if (c == '\r')
    {
        t->curCol = 0;
        return;
    }
    if (c == '\b')
    {
        if (t->curCol > 0)
            t->curCol--;
        return;
    }
    if (c == '\t')
    {
        while (t->curCol % 4 != 0)
            term_putc(t, ' ');
        return;
    }
    if (c < 32 || c == 127)
        return;

    if (t->curCol >= TERM_W)
    {
        t->curCol = 0;
        term_new_line(t);
    }
    term_put_cell(t, t->curRow, t->curCol, c, t->curAttr);
    t->curCol++;
}

const unsigned char kAnsiToVga[8] = {0, 4, 2, 6, 1, 5, 3, 7};

static void term_sgr(Term* t)
{
    int n = t->csiCount;
    if (n <= 0 || (n == 1 && t->csiParams[0] < 0))
    {
        t->curAttr = TERM_DEFAULT_ATTR;
        t->reversed = 0;
        return;
    }
    for (int i = 0; i < n && i < 4; i++)
    {
        int p = t->csiParams[i] < 0 ? 0 : t->csiParams[i];
        if (p == 0)
        {
            t->curAttr = TERM_DEFAULT_ATTR;
            t->reversed = 0;
        }
        else if (p == 1)
            t->curAttr |= 0x08;
        else if (p == 7)
        {
            // Reverse video: swap foreground/background once.
            if (!t->reversed)
            {
                t->curAttr = (unsigned char)(((t->curAttr & 0x0F) << 4) | ((t->curAttr >> 4) & 0x0F));
                t->reversed = 1;
            }
        }
        else if (p == 27)
        {
            // SGR 27 turns reverse video OFF (not the same as SGR 7).
            if (t->reversed)
            {
                t->curAttr = (unsigned char)(((t->curAttr & 0x0F) << 4) | ((t->curAttr >> 4) & 0x0F));
                t->reversed = 0;
            }
        }
        else if (p >= 30 && p <= 37)
            t->curAttr = (unsigned char)((t->curAttr & 0xF0) | kAnsiToVga[p - 30]);
        else if (p == 39)
            t->curAttr = (unsigned char)((t->curAttr & 0xF0) | (TERM_DEFAULT_ATTR & 0x0F));
        else if (p >= 40 && p <= 47)
            t->curAttr = (unsigned char)((t->curAttr & 0x0F) | (kAnsiToVga[p - 40] << 4));
        else if (p == 49)
            t->curAttr = (unsigned char)(t->curAttr & 0x0F);
        else if (p >= 90 && p <= 97)
            t->curAttr = (unsigned char)((t->curAttr & 0xF0) | (kAnsiToVga[p - 90] + 8));
        else if (p >= 100 && p <= 107)
            t->curAttr = (unsigned char)((t->curAttr & 0x0F) | (((kAnsiToVga[p - 100] + 8) << 4) & 0xF0));
    }
}

static void term_erase_row(Term* t, int row, int from, int to)
{
    if (from < 0) from = 0;
    if (to >= TERM_W) to = TERM_W - 1;
    for (int c = from; c <= to; c++)
        term_put_cell(t, row, c, ' ', t->curAttr);
}

static void term_csi_final(Term* t, char fin)
{
    int p0 = t->csiCount > 0 ? t->csiParams[0] : -1;

    switch (fin)
    {
        case 'H':
        case 'f':
            t->curRow = p0 > 0 ? p0 - 1 : 0;
            t->curCol = t->csiCount > 1 && t->csiParams[1] > 0 ? t->csiParams[1] - 1 : 0;
            if (t->curRow >= t->lines)
                t->curRow = t->lines - 1;
            if (t->curRow < 0)
                t->curRow = 0;
            if (t->curCol < 0)
                t->curCol = 0;
            if (t->curCol >= TERM_W)
                t->curCol = TERM_W - 1;
            break;
        case 'A':
            t->curRow -= p0 > 0 ? p0 : 1;
            if (t->curRow < 0) t->curRow = 0;
            break;
        case 'B':
            t->curRow += p0 > 0 ? p0 : 1;
            if (t->curRow >= t->lines)
            {
                t->curRow = t->lines - 1;
                term_new_line(t);
            }
            break;
        case 'C':
            t->curCol += p0 > 0 ? p0 : 1;
            if (t->curCol >= TERM_W) t->curCol = TERM_W - 1;
            break;
        case 'D':
            t->curCol -= p0 > 0 ? p0 : 1;
            if (t->curCol < 0) t->curCol = 0;
            break;
        case 'J':
            if (p0 == 2)
            {
                term_clear(t);
            }
            else if (p0 == 1)
            {
                // Erase from start of screen through the cursor.
                for (int r = 0; r < t->curRow && r < t->lines; r++)
                    term_erase_row(t, r, 0, TERM_W - 1);
                term_erase_row(t, t->curRow, 0, t->curCol);
            }
            else
            {
                // Erase from the cursor through the end of the screen.
                term_erase_row(t, t->curRow, t->curCol, TERM_W - 1);
                t->lines = t->curRow + 1;
            }
            break;
        case 'K':
            if (p0 == 2)
                term_erase_row(t, t->curRow, 0, TERM_W - 1);
            else if (p0 == 1)
                term_erase_row(t, t->curRow, 0, t->curCol);
            else
                term_erase_row(t, t->curRow, t->curCol, TERM_W - 1);
            break;
        case 's':
            t->savedRow = t->curRow;
            t->savedCol = t->curCol;
            t->savedValid = 1;
            break;
        case 'u':
            if (t->savedValid)
            {
                t->curRow = t->savedRow;
                t->curCol = t->savedCol;
                if (t->curRow >= t->lines)
                    t->curRow = t->lines - 1;
                if (t->curRow < 0)
                    t->curRow = 0;
                if (t->curCol >= TERM_W)
                    t->curCol = TERM_W - 1;
            }
            break;
        case 'm':
            term_sgr(t);
            break;
        default:
            break;
    }
}

void term_feed(Term* t, const char* data, int len)
{
    for (int i = 0; i < len; i++)
    {
        char c = data[i];
        if (t->escState == 1)
        {
            if (c == '[')
            {
                t->escState = 2;
                t->csiParams[0] = t->csiParams[1] = t->csiParams[2] = t->csiParams[3] = -1;
                t->csiCount = 1;
                t->csiCur = 0;
                t->csiHave = 0;
            }
            else if (c == '7')
            {
                // DECSC: save cursor position.
                t->savedRow = t->curRow;
                t->savedCol = t->curCol;
                t->savedValid = 1;
                t->escState = 0;
            }
            else if (c == '8')
            {
                // DECRC: restore cursor position.
                if (t->savedValid)
                {
                    t->curRow = t->savedRow;
                    t->curCol = t->savedCol;
                }
                t->escState = 0;
            }
            else
            {
                t->escState = 0;
            }
            continue;
        }
        if (t->escState == 2)
        {
            if (c >= '0' && c <= '9')
            {
                // Clamp while accumulating so long digit runs cannot overflow.
                t->csiCur = t->csiCur * 10 + (c - '0');
                if (t->csiCur > 10000) t->csiCur = 10000;
                t->csiHave = 1;
                continue;
            }
            if (c == ';')
            {
                if (t->csiCount <= 4)
                    t->csiParams[t->csiCount - 1] = t->csiHave ? t->csiCur : -1;
                t->csiCount++;
                t->csiCur = 0;
                t->csiHave = 0;
                continue;
            }
            if (c >= 0x3C && c <= 0x3F)
                continue;
            if (c >= 0x40 && c <= 0x7E)
            {
                if (t->csiCount >= 1 && t->csiCount <= 4)
                    t->csiParams[t->csiCount - 1] = t->csiHave ? t->csiCur : -1;
                t->escState = 0;
                term_csi_final(t, c);
                continue;
            }
            t->escState = 0;
            continue;
        }
        if (c == 0x1B)
        {
            t->escState = 1;
            continue;
        }
        term_putc(t, c);
    }
}

Term* term_for(int app)
{
    return app == APP_MICO ? &g_MicoTerm : &g_ShellTerm;
}

int term_view_top(Term* t, int rows)
{
    int top = t->lines - rows - t->scrollBack;
    return top > 0 ? top : 0;
}

int term_max_scroll(Term* t, int rows)
{
    int m = t->lines - rows;
    return m > 0 ? m : 0;
}

void term_clamp_scroll(Term* t, int rows)
{
    if (t->scrollBack < 0)
        t->scrollBack = 0;
    if (t->scrollBack > term_max_scroll(t, rows))
        t->scrollBack = term_max_scroll(t, rows);
}
