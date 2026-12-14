#include <stdio.h>
#include <arch/i686/io.h>

#include <stdarg.h>
#include <stdbool.h>

const unsigned SCREEN_WIDTH = 80;
const unsigned SCREEN_HEIGHT = 25;
const uint8_t DEFAULT_COLOR = 0x7;

uint8_t* g_ScreenBuffer = (uint8_t*)0xB8000;
int g_ScreenX = 0, g_ScreenY = 0;

// Current SGR attribute (set by ESC[...m) and ANSI parser state.
static uint8_t g_CurColor = 0x07;
static int g_EscState = 0; // 0=normal, 1=got ESC, 2=in CSI

// Shadow of what VGA_present_frame last wrote to 0xB8000, for diffing.
// Legacy console paths (VGA_putc/clrscr/scrollback/ANSI erase) all funnel
// through VGA_putchr/VGA_putcolor below, so those invalidate the shadow;
// the next present then does a full redraw. Correctness over cleverness:
// a full write after legacy output is rare (boot/shell only) and cheap.
static unsigned short g_ShadowCells[2000];
static int g_ShadowValid = 0;
static int g_FrameOwnerActive = 0;

void VGA_putchr(int x, int y, char c)
{
    g_ShadowValid = 0;
    g_ScreenBuffer[2 * (y * SCREEN_WIDTH + x)] = c;
}

void VGA_putcolor(int x, int y, uint8_t color)
{
    g_ShadowValid = 0;
    g_ScreenBuffer[2 * (y * SCREEN_WIDTH + x) + 1] = color;
}

void VGA_setcursor(int x, int y); // defined below

int VGA_present_frame(const unsigned short* cells, int cursor_x, int cursor_y, int cursor_visible)
{
    if (cells == NULL) return -1;

    for (int i = 0; i < 2000; i++)
    {
        if (!g_ShadowValid || g_ShadowCells[i] != cells[i])
        {
            g_ScreenBuffer[2 * i] = (uint8_t)(cells[i] & 0xFF);       // char
            g_ScreenBuffer[2 * i + 1] = (uint8_t)((cells[i] >> 8) & 0xFF); // VGA attr
            g_ShadowCells[i] = cells[i];
        }
    }
    g_ShadowValid = 1;
    g_FrameOwnerActive = 1;

    if (cursor_visible && cursor_x >= 0 && cursor_x < (int)SCREEN_WIDTH &&
        cursor_y >= 0 && cursor_y < (int)SCREEN_HEIGHT)
    {
        g_ScreenX = cursor_x;
        g_ScreenY = cursor_y;
        VGA_setcursor(cursor_x, cursor_y);
    }
    else
    {
        VGA_setcursor((int)SCREEN_WIDTH - 1, (int)SCREEN_HEIGHT - 1); // park at 24,79
    }
    return 0;
}

void VGA_SetFrameOwnerActive(int active)
{
    g_FrameOwnerActive = active ? 1 : 0;
}

int VGA_FrameOwnerActive(void)
{
    return g_FrameOwnerActive;
}

char VGA_getchr(int x, int y)
{
    return g_ScreenBuffer[2 * (y * SCREEN_WIDTH + x)];
}

uint8_t VGA_getcolor(int x, int y)
{
    return g_ScreenBuffer[2 * (y * SCREEN_WIDTH + x) + 1];
}

void VGA_setcursor(int x, int y)
{
    int pos = y * SCREEN_WIDTH + x;

    i686_outb(0x3D4, 0x0F);
    i686_outb(0x3D5, (uint8_t)(pos & 0xFF));
    i686_outb(0x3D4, 0x0E);
    i686_outb(0x3D5, (uint8_t)((pos >> 8) & 0xFF));
}

void VGA_clrscr()
{
    for (int y = 0; y < SCREEN_HEIGHT; y++)
        for (int x = 0; x < SCREEN_WIDTH; x++)
        {
            VGA_putchr(x, y, '\0');
            VGA_putcolor(x, y, DEFAULT_COLOR);
        }

    g_ScreenX = 0;
    g_ScreenY = 0;
    g_EscState = 0;
    g_CurColor = DEFAULT_COLOR;
    VGA_setcursor(g_ScreenX, g_ScreenY);
}

void VGA_scrollback(int lines)
{
    for (int y = lines; y < SCREEN_HEIGHT; y++)
        for (int x = 0; x < SCREEN_WIDTH; x++)
        {
            VGA_putchr(x, y - lines, VGA_getchr(x, y));
            VGA_putcolor(x, y - lines, VGA_getcolor(x, y));
        }

    for (int y = SCREEN_HEIGHT - lines; y < SCREEN_HEIGHT; y++)
        for (int x = 0; x < SCREEN_WIDTH; x++)
        {
            VGA_putchr(x, y, '\0');
            VGA_putcolor(x, y, DEFAULT_COLOR);
        }

    g_ScreenY -= lines;
}

// --- Minimal ANSI escape handling (subset used by userland programs) ---
// Supports: ESC[{row};{col}H/f (cursor position), ESC[A/B/C/D (move),
// ESC[J / ESC[2J (erase below / whole screen), ESC[K (erase to EOL),
// ESC[...m (SGR colors/reverse/bold). Unknown sequences are consumed silently.
static int g_CsiParams[4];
static int g_CsiCount = 0;
static int g_CsiCur = 0;
static int g_CsiHave = 0;

static int vga_clamp(int v, int lo, int hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static void vga_ansi_final(char fin)
{
    int p0 = g_CsiCount > 0 ? g_CsiParams[0] : -1;
    int p1 = g_CsiCount > 1 ? g_CsiParams[1] : -1;

    switch (fin)
    {
        case 'H':
        case 'f':
            g_ScreenY = vga_clamp((p0 > 0 ? p0 : 1) - 1, 0, (int)SCREEN_HEIGHT - 1);
            g_ScreenX = vga_clamp((p1 > 0 ? p1 : 1) - 1, 0, (int)SCREEN_WIDTH - 1);
            break;
        case 'A':
            g_ScreenY = vga_clamp(g_ScreenY - (p0 > 0 ? p0 : 1), 0, (int)SCREEN_HEIGHT - 1);
            break;
        case 'B':
            g_ScreenY = vga_clamp(g_ScreenY + (p0 > 0 ? p0 : 1), 0, (int)SCREEN_HEIGHT - 1);
            break;
        case 'C':
            g_ScreenX = vga_clamp(g_ScreenX + (p0 > 0 ? p0 : 1), 0, (int)SCREEN_WIDTH - 1);
            break;
        case 'D':
            g_ScreenX = vga_clamp(g_ScreenX - (p0 > 0 ? p0 : 1), 0, (int)SCREEN_WIDTH - 1);
            break;
        case 'J':
            if (p0 == 2)
            {
                for (unsigned y = 0; y < SCREEN_HEIGHT; y++)
                    for (unsigned x = 0; x < SCREEN_WIDTH; x++)
                    {
                        VGA_putchr(x, y, ' ');
                        VGA_putcolor(x, y, g_CurColor);
                    }
            }
            else if (p0 == 1)
            {
                // Erase from screen start through the cursor (inclusive).
                for (unsigned y = 0; y < g_ScreenY; y++)
                    for (unsigned x = 0; x < SCREEN_WIDTH; x++)
                    {
                        VGA_putchr(x, y, ' ');
                        VGA_putcolor(x, y, g_CurColor);
                    }
                for (unsigned x = 0; x <= g_ScreenX; x++)
                {
                    VGA_putchr(x, g_ScreenY, ' ');
                    VGA_putcolor(x, g_ScreenY, g_CurColor);
                }
            }
            else
            {
                for (unsigned x = g_ScreenX; x < SCREEN_WIDTH; x++)
                {
                    VGA_putchr(x, g_ScreenY, ' ');
                    VGA_putcolor(x, g_ScreenY, g_CurColor);
                }
                for (unsigned y = g_ScreenY + 1; y < SCREEN_HEIGHT; y++)
                    for (unsigned x = 0; x < SCREEN_WIDTH; x++)
                    {
                        VGA_putchr(x, y, ' ');
                        VGA_putcolor(x, y, g_CurColor);
                    }
            }
            break;
        case 'K':
            if (p0 == 1)
            {
                for (unsigned x = 0; x <= g_ScreenX; x++)
                {
                    VGA_putchr(x, g_ScreenY, ' ');
                    VGA_putcolor(x, g_ScreenY, g_CurColor);
                }
            }
            else if (p0 == 2)
            {
                for (unsigned x = 0; x < SCREEN_WIDTH; x++)
                {
                    VGA_putchr(x, g_ScreenY, ' ');
                    VGA_putcolor(x, g_ScreenY, g_CurColor);
                }
            }
            else
            {
                for (unsigned x = g_ScreenX; x < SCREEN_WIDTH; x++)
                {
                    VGA_putchr(x, g_ScreenY, ' ');
                    VGA_putcolor(x, g_ScreenY, g_CurColor);
                }
            }
            break;
        case 'm':
        {
            int n = g_CsiCount;
            if (n <= 0 || (n == 1 && g_CsiParams[0] < 0))
            {
                g_CurColor = DEFAULT_COLOR;
                break;
            }
            for (int i = 0; i < n && i < 4; i++)
            {
                int p = g_CsiParams[i] < 0 ? 0 : g_CsiParams[i];
                // ANSI color order (black,red,green,yellow,blue,magenta,cyan,white)
                // maps to VGA palette indices (0,4,2,6,1,5,3,7).
                static const uint8_t kAnsiToVga[8] = {0, 4, 2, 6, 1, 5, 3, 7};
                if (p == 0)
                    g_CurColor = DEFAULT_COLOR;
                else if (p == 1)
                    g_CurColor |= 0x08;
                else if (p == 7)
                    g_CurColor = (uint8_t)(((g_CurColor & 0x0F) << 4) | ((g_CurColor >> 4) & 0x0F));
                else if (p == 22)
                    g_CurColor &= 0xF7;
                else if (p == 27)
                    g_CurColor = (uint8_t)(((g_CurColor & 0x0F) << 4) | ((g_CurColor >> 4) & 0x0F));
                else if (p >= 30 && p <= 37)
                    g_CurColor = (uint8_t)((g_CurColor & 0xF0) | kAnsiToVga[p - 30]);
                else if (p == 39)
                    g_CurColor = (uint8_t)((g_CurColor & 0xF0) | 0x07);
                else if (p >= 40 && p <= 47)
                    g_CurColor = (uint8_t)((g_CurColor & 0x0F) | (kAnsiToVga[p - 40] << 4));
                else if (p == 49)
                    g_CurColor = (uint8_t)(g_CurColor & 0x0F);
                else if (p >= 90 && p <= 97)
                    g_CurColor = (uint8_t)((g_CurColor & 0xF0) | (kAnsiToVga[p - 90] + 8));
                else if (p >= 100 && p <= 107)
                    g_CurColor = (uint8_t)((g_CurColor & 0x0F) | (((kAnsiToVga[p - 100] + 8) << 4) & 0xF0));
            }
            break;
        }
        default:
            break;
    }
    VGA_setcursor(g_ScreenX, g_ScreenY);
}

void VGA_putc(char c)
{
    // ANSI escape parser: consume sequence bytes without printing them.
    if (g_EscState == 1)
    {
        g_EscState = (c == '[') ? 2 : 0;
        if (g_EscState == 2)
        {
            g_CsiParams[0] = g_CsiParams[1] = g_CsiParams[2] = g_CsiParams[3] = -1;
            g_CsiCount = 1;
            g_CsiCur = 0;
            g_CsiHave = 0;
        }
        return;
    }
    if (g_EscState == 2)
    {
        if (c >= '0' && c <= '9')
        {
            g_CsiCur = g_CsiCur * 10 + (c - '0');
            if (g_CsiCur > 10000) g_CsiCur = 10000;
            g_CsiHave = 1;
            return;
        }
        if (c == ';')
        {
            if (g_CsiCount <= 4)
                g_CsiParams[g_CsiCount - 1] = g_CsiHave ? g_CsiCur : -1;
            g_CsiCount++;
            g_CsiCur = 0;
            g_CsiHave = 0;
            return;
        }
        if (c >= 0x3C && c <= 0x3F)
        {
            // Private-mode markers (? < = >): ignore.
            return;
        }
        if (c >= 0x40 && c <= 0x7E)
        {
            if (g_CsiCount >= 1 && g_CsiCount <= 4)
                g_CsiParams[g_CsiCount - 1] = g_CsiHave ? g_CsiCur : -1;
            g_EscState = 0;
            vga_ansi_final(c);
            return;
        }
        // Any other byte aborts the sequence.
        g_EscState = 0;
        return;
    }

    switch (c)
    {
        case 0x1B:
            g_EscState = 1;
            break;

        case '\n':
            g_ScreenX = 0;
            g_ScreenY++;
            break;

        case '\t':
            for (int i = 0; i < 4 - (g_ScreenX % 4); i++)
                VGA_putc(' ');
            break;

        case '\r':
            g_ScreenX = 0;
            break;

        case '\b':
            if (g_ScreenX > 0)
                g_ScreenX--;
            break;

        case '\a':
            break;

        default:
            VGA_putcolor(g_ScreenX, g_ScreenY, g_CurColor);
            VGA_putchr(g_ScreenX, g_ScreenY, c);
            g_ScreenX++;
            break;
    }

    if (g_ScreenX >= (int)SCREEN_WIDTH)
    {
        g_ScreenY++;
        g_ScreenX = 0;
    }
    if (g_ScreenY >= (int)SCREEN_HEIGHT)
        VGA_scrollback(1);

    VGA_setcursor(g_ScreenX, g_ScreenY);
}
