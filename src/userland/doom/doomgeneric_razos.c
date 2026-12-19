// doomgeneric_razos.c - RazOS backend for doomgeneric.
//
// Presentation: fb_enable() switches to 1280x720x32, then fb_map() maps the
// linear framebuffer into this process so frames are written directly (no
// per-frame SYS_FB_BLIT copies). Doom renders at DOOMGENERIC_RESX x
// DOOMGENERIC_RESY (320x200, its native resolution) and each frame is
// stretched to the full 1280x720 screen.
//
// Input: the GUI forwards keystrokes to the shell terminal session; as the
// foreground child we read raw bytes from stdin. Special keys arrive as
// sentinels >= 0x80 (see keyboard.h). RazOS only delivers key *presses*
// (with hardware auto-repeat), so a held key is synthesized into a release
// once no repeat has arrived for KEY_RELEASE_MS.

#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <syscall.h>

#include "doomkeys.h"
#include "doomgeneric.h"

#define SCALE 4 // horizontal: 320 * 4 = 1280

#define KEYQUEUE_SIZE 32
#define KEY_RELEASE_MS 300

static unsigned short s_KeyQueue[KEYQUEUE_SIZE];
static unsigned int s_KeyQueueWriteIndex = 0;
static unsigned int s_KeyQueueReadIndex = 0;

// Keys currently held down, with the tick of their last press (auto-repeat
// refreshes it); expired entries are turned into key-up events.
#define MAX_DOWN 8
static struct
{
    unsigned char key;
    uint32_t lastSeen;
} s_Down[MAX_DOWN];
static int s_DownCount = 0;

static SyscallFbMap s_Map;
static int s_HaveMap = 0;

static uint32_t s_RowBuf[DOOMGENERIC_RESX * SCALE];

static void addKeyToQueue(int pressed, unsigned char keyCode)
{
    unsigned short keyData = (unsigned short)((pressed << 8) | keyCode);
    s_KeyQueue[s_KeyQueueWriteIndex] = keyData;
    s_KeyQueueWriteIndex = (s_KeyQueueWriteIndex + 1) % KEYQUEUE_SIZE;
}

// Map a RazOS stdin byte to a Doom key.
static unsigned char convertToDoomKey(unsigned char c)
{
    switch (c)
    {
        case 0x81: return KEY_UPARROW;
        case 0x82: return KEY_DOWNARROW;
        case 0x83: return KEY_RIGHTARROW;
        case 0x84: return KEY_LEFTARROW;
        case 0x85: return KEY_HOME;
        case 0x86: return KEY_END;
        case 0x87: return KEY_PGUP;
        case 0x88: return KEY_PGDN;
        case 0x89: return KEY_DEL;
        case 0x1B: return KEY_ESCAPE;
        // Space is the classic "use/open" key. Doom keeps the typed
        // character separately (event data2), so text entry still sees ' '.
        case ' ': return KEY_USE;
        case '\r':
        case '\n': return KEY_ENTER;
        case '\t': return KEY_TAB;
        case 0x7F:
        case 0x08: return KEY_BACKSPACE;
        default:
            if (c >= 'A' && c <= 'Z')
                c = (unsigned char)(c - 'A' + 'a');
            // Printable ASCII is its own Doom key.
            if (c >= 32 && c < 127)
                return c;
            return 0;
    }
}

static int down_index(unsigned char key)
{
    for (int i = 0; i < s_DownCount; i++)
        if (s_Down[i].key == key)
            return i;
    return -1;
}

static void down_remove(int idx)
{
    s_Down[idx] = s_Down[s_DownCount - 1];
    s_DownCount--;
}

// Drain pending stdin bytes, updating the held-key table, then release
// keys that have not repeated recently.
static void poll_keys(uint32_t now)
{
    unsigned char c;
    while (read_raw(FD_STDIN, &c, 1) == 1)
    {
        unsigned char key = convertToDoomKey(c);
        if (key == 0)
            continue;
        int idx = down_index(key);
        if (idx >= 0)
        {
            s_Down[idx].lastSeen = now; // auto-repeat: keep held
            continue;
        }
        if (s_DownCount < MAX_DOWN)
        {
            s_Down[s_DownCount].key = key;
            s_Down[s_DownCount].lastSeen = now;
            s_DownCount++;
        }
        addKeyToQueue(1, key);
    }

    for (int i = s_DownCount - 1; i >= 0; i--)
    {
        if (now - s_Down[i].lastSeen < KEY_RELEASE_MS)
            continue;
        addKeyToQueue(0, s_Down[i].key);
        down_remove(i);
    }
}

void DG_Init()
{
    // Switch to the graphics mode and map the LFB for direct writes.
    if (fb_enable(FB_MODE_1280x720x32) == 0 && fb_map(&s_Map) == 0)
        s_HaveMap = 1;

    // Raw input: no line buffering, no echo, no signal keys. (The kernel
    // rejects a NULL flags pointer, so pass a real zeroed word.)
    uint32_t flags = 0;
    (void)ioctl(FD_STDIN, TCSETS, &flags);
}

void DG_DrawFrame()
{
    if (s_HaveMap)
    {
        // 320x200 -> 1280x720: 4x horizontally, and each destination row picks
        // its source row (3.6x vertically), so the full 16:9 screen is used.
        uint8_t* base = (uint8_t*)(uintptr_t)s_Map.addr;
        int lastSrc = -1;
        for (int dy = 0; dy < 720; dy++)
        {
            int sy = dy * DOOMGENERIC_RESY / 720;
            if (sy != lastSrc)
            {
                const pixel_t* src = DG_ScreenBuffer + sy * DOOMGENERIC_RESX;
                for (int x = 0; x < DOOMGENERIC_RESX; x++)
                {
                    uint32_t c = src[x];
                    for (int sx = 0; sx < SCALE; sx++)
                        s_RowBuf[x * SCALE + sx] = c;
                }
                lastSrc = sy;
            }
            memcpy(base + (uint32_t)dy * s_Map.pitch, s_RowBuf,
                   (size_t)DOOMGENERIC_RESX * SCALE * 4);
        }
    }
    else
    {
        // Fallback: plain blit, centered at 1x.
        SyscallFbBlit blit;
        blit.x = (1280 - DOOMGENERIC_RESX) / 2;
        blit.y = (720 - DOOMGENERIC_RESY) / 2;
        blit.w = DOOMGENERIC_RESX;
        blit.h = DOOMGENERIC_RESY;
        blit.pixels = (const uint32_t*)DG_ScreenBuffer;
        (void)fb_blit(&blit);
    }

    poll_keys(DG_GetTicksMs());
}

void DG_SleepMs(uint32_t ms)
{
    sleep_ticks((ms + 9) / 10); // 100 Hz tick
}

uint32_t DG_GetTicksMs()
{
    return get_ticks() * 10; // 100 Hz tick -> ms
}

int DG_GetKey(int* pressed, unsigned char* doomKey)
{
    if (s_KeyQueueReadIndex == s_KeyQueueWriteIndex)
        return 0; // queue empty
    unsigned short keyData = s_KeyQueue[s_KeyQueueReadIndex];
    s_KeyQueueReadIndex = (s_KeyQueueReadIndex + 1) % KEYQUEUE_SIZE;
    *pressed = keyData >> 8;
    *doomKey = keyData & 0xFF;
    return 1;
}

void DG_SetWindowTitle(const char* title)
{
    (void)title;
}

int main(int argc, char** argv)
{
    // Give Doom a larger zone: the WAD is preloaded into zone memory
    // (~4 MiB for doom1.wad) and the 6 MiB default would be tight.
    static char* args[64];
    int n = 0;
    for (int i = 0; i < argc && n < 60; i++)
        args[n++] = argv[i];
    args[n++] = (char*)"-mb";
    args[n++] = (char*)"16";
    args[n] = 0;

    doomgeneric_Create(n, args);
    for (;;)
        doomgeneric_Tick();
    return 0;
}
