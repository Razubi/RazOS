// fbtest - framebuffer demo (SYS_FB_INFO / SYS_FB_ENABLE / SYS_FB_BLIT).
//
// Enables the 1024x768x32 VBE mode, draws a gradient + a fake window +
// shapes + an arrow cursor, then moves the arrow with the mouse until
// Ctrl+Q is pressed on stdin.
//
// NOTE: all printf() diagnostics happen BEFORE fb_enable(). Once the
// graphics mode is set, stdout (VGA text) is invisible/garbled, so the
// demo never prints after enabling the framebuffer.
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <syscall.h>

#define FB_W 1024
#define FB_H 768

#define COL_BLACK   0x000000u
#define COL_WHITE   0xFFFFFFu
#define COL_NAVY    0x000080u
#define COL_DARK    0x101020u
#define COL_RED     0xFF0000u
#define COL_GREEN   0x00C000u
#define COL_BLUE    0x0000FFu
#define COL_YELLOW  0xFFFF00u
#define COL_MAGENTA 0xFF00FFu
#define COL_CYAN    0x00FFFFu

// One row of pixels, reused for every blit (filled per call).
static uint32_t s_row[FB_W];

// Blit one solid-color row segment.
static void blit_row(int x, int y, int w, uint32_t color)
{
    if (w <= 0 || x >= FB_W || y < 0 || y >= FB_H)
        return;
    if (x < 0) { w += x; x = 0; }
    if (x + w > FB_W) w = FB_W - x;
    if (w <= 0)
        return;
    for (int i = 0; i < w; i++)
        s_row[i] = color;
    SyscallFbBlit b;
    b.x = x;
    b.y = y;
    b.w = w;
    b.h = 1;
    b.pixels = s_row;
    (void)fb_blit(&b);
}

static void fill_rect(int x, int y, int w, int h, uint32_t color)
{
    for (int row = 0; row < h; row++)
        blit_row(x, y + row, w, color);
}

static int isqrt_int(int v)
{
    if (v <= 0)
        return 0;
    int r = 0;
    while ((r + 1) * (r + 1) <= v)
        r++;
    return r;
}

// Filled disc approximated with per-row rects (no floating point).
static void fill_disc(int cx, int cy, int radius, uint32_t color)
{
    for (int dy = -radius; dy <= radius; dy++)
    {
        int dx = isqrt_int(radius * radius - dy * dy);
        blit_row(cx - dx, cy + dy, 2 * dx + 1, color);
    }
}

// Arrow cursor sprite ('#' = white pixel, '.' = transparent). 12x16.
static const char* const kArrow[] = {
    "#...........",
    "##..........",
    "#X#.........",
    "#XX#........",
    "#XXX#.......",
    "#XXXX#......",
    "#XXXXX#.....",
    "#XXXXXX#....",
    "#XXXXXXX#...",
    "#XXXX#......",
    "#XX.XX#.....",
    "#X...XX#....",
    "#......XX#..",
    "...........#",
    "............",
    "............",
};
#define ARROW_W 12
#define ARROW_H 16

static void draw_arrow(int x, int y)
{
    for (int row = 0; row < ARROW_H; row++)
    {
        const char* line = kArrow[row];
        int runStart = -1;
        for (int col = 0; col <= ARROW_W; col++)
        {
            int on = (col < ARROW_W && (line[col] == '#' || line[col] == 'X'));
            if (on && runStart < 0)
                runStart = col;
            else if (!on && runStart >= 0)
            {
                fill_rect(x + runStart, y + row, col - runStart, 1, COL_WHITE);
                runStart = -1;
            }
        }
    }
}

// Gradient background bands + fake window + colored shapes (no arrow).
static void draw_scene(void)
{
    // Horizontal gradient bands over a black clear.
    fill_rect(0, 0, FB_W, FB_H, COL_BLACK);
    for (int y = 0; y < FB_H; y += 16)
    {
        int t = y * 255 / FB_H;
        uint32_t color = ((uint32_t)(255 - t) << 16) | ((uint32_t)t << 8) | 0x40u;
        fill_rect(0, y, FB_W, 16, color);
    }

    // Fake window: white border, navy title bar, dark inner area.
    fill_rect(200, 120, 624, 420, COL_WHITE);
    fill_rect(208, 128, 608, 404, COL_DARK);
    fill_rect(208, 128, 608, 48, COL_NAVY);
    fill_rect(224, 144, 160, 16, COL_CYAN); // title-bar "text" block

    // Colored rects inside the window.
    fill_rect(232, 208, 144, 96, COL_RED);
    fill_rect(400, 208, 144, 96, COL_GREEN);
    fill_rect(568, 208, 144, 96, COL_BLUE);
    fill_rect(232, 328, 144, 96, COL_YELLOW);
    fill_rect(400, 328, 144, 96, COL_MAGENTA);

    // Discs (row-rect approximations).
    fill_disc(640, 376, 56, COL_CYAN);
    fill_disc(512, 480, 36, COL_WHITE);
    fill_disc(300, 480, 24, COL_RED);
}

int main(int argc, char** argv, char** envp)
{
    (void)argc; (void)argv; (void)envp;

    // --- Diagnostics + mode set happen in text mode (printed now). ---
    SyscallFbInfo info;
    memset(&info, 0, sizeof(info));
    if (fb_info(&info) != 0)
    {
        printf("fbtest: fb_info failed\n");
        return 1;
    }
    printf("fbtest: fb_active=%d mode_set=%d %dx%dx%d pitch=%d\n",
           info.fb_active, info.mode_set, info.width, info.height,
           info.bpp, info.pitch);

    // Always enable ourselves (mode 0 = 1024x768x32): even if the GUI
    // already set a mode, enabling makes this task the pointer owner
    // (SYS_MOUSE is gated to the framebuffer enabler) and maps the LFB
    // into this task's page directory.
    if (fb_enable(0) != 0)
    {
        printf("fbtest: fb_enable failed (no VBE framebuffer?)\n");
        return 1;
    }
    memset(&info, 0, sizeof(info));
    if (fb_info(&info) != 0 || !info.fb_active || !info.mode_set)
    {
        printf("fbtest: framebuffer not active after enable\n");
        return 1;
    }
    printf("fbtest: framebuffer enabled; Ctrl+Q to exit\n");
    // --- From here on the display is graphics: no printf. ---

    int width = info.width > 0 ? info.width : FB_W;
    int height = info.height > 0 ? info.height : FB_H;

    draw_scene();

    int ax = 480;
    int ay = 340;
    int drawnX = ax;
    int drawnY = ay;
    draw_arrow(ax, ay);

    for (;;)
    {
        unsigned char ch = 0;
        int n = read_raw(FD_STDIN, &ch, 1);
        if (n == 1 && ch == 0x11) // Ctrl+Q
            break;

        SyscallMouseEvent ev;
        memset(&ev, 0, sizeof(ev));
        if (mouse_read(&ev) == 1 && (ev.dx != 0 || ev.dy != 0))
        {
            ax += ev.dx * 2;
            ay += ev.dy * 2;
            if (ax < 0) ax = 0;
            if (ay < 0) ay = 0;
            if (ax > width - ARROW_W) ax = width - ARROW_W;
            if (ay > height - ARROW_H) ay = height - ARROW_H;

            if (ax != drawnX || ay != drawnY)
            {
                // Restore the background under the old arrow by overdrawing
                // the whole scene, then stamp the arrow at the new spot.
                draw_scene();
                draw_arrow(ax, ay);
                drawnX = ax;
                drawnY = ay;
            }
        }
        else
        {
            yield();
        }
    }

    (void)fb_enable(-1); // restore text mode for the shell/GUI
    return 0;
}
