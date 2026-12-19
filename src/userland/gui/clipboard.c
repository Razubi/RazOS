#include <string.h>

#include "clipboard.h"

#define CLIPBOARD_MAX 4096

static char g_Clip[CLIPBOARD_MAX];
static int g_ClipLen = 0;

void clipboard_set(const char* data, int len)
{
    if (!data || len <= 0)
    {
        g_ClipLen = 0;
        g_Clip[0] = '\0';
        return;
    }
    if (len > CLIPBOARD_MAX - 1)
        len = CLIPBOARD_MAX - 1;
    memcpy(g_Clip, data, (size_t)len);
    g_Clip[len] = '\0';
    g_ClipLen = len;
}

const char* clipboard_get(void)
{
    return g_Clip;
}

int clipboard_len(void)
{
    return g_ClipLen;
}
