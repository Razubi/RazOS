#include <stdio.h>
#include <unistd.h>
#include <syscall.h>
#include <string.h>

#include "manta.h"
#include "wm.h"
#include "session.h"

static const char* const g_MantaPlaceNames[] = { "Home", "bin", "usr", "boot", "RazOS" };
static const char* const g_MantaPlacePaths[] = { "/", "/bin", "/usr", "/boot", "/" };
#define MANTA_PLACE_COUNT 5

static char g_MantaPath[128] = "/";
static MantaEntry g_MantaEntries[MANTA_MAX_ENTRIES];
static int g_MantaCount = 0;
static int g_MantaSel = 0;
static int g_MantaTop = 0;
static int g_MantaSideSel = 0;
static char g_MantaMsg[96];

static int g_MantaPrompt = MP_NONE;
static char g_MantaInput[64];
static int g_MantaInputLen = 0;

// View options: name filter and sort order (dirs always first).
// 0 = name asc, 1 = name desc, 2 = size asc, 3 = size desc.
static char g_MantaFilter[64];
static int g_MantaSort = 0;

// Clipboard: a copied (or cut) path pasted into the current directory.
static char g_MantaClip[160];
static int g_MantaClipCut = 0;

// One-level trash undo: the last delete moved <from> to <to>.
static char g_MantaTrashFrom[160];
static char g_MantaTrashTo[160];
static int g_MantaTrashValid = 0;

static int manta_stricmp(const char* a, const char* b)
{
    while (*a && *b)
    {
        char ca = *a, cb = *b;
        if (ca >= 'A' && ca <= 'Z') ca = (char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (char)(cb - 'A' + 'a');
        if (ca != cb)
            return (unsigned char)ca - (unsigned char)cb;
        a++;
        b++;
    }
    return (unsigned char)*a - (unsigned char)*b;
}

void manta_set_msg(const char* msg)
{
    snprintf(g_MantaMsg, sizeof(g_MantaMsg), "%s", msg ? msg : "");
}

// Case-insensitive substring test (for the name filter).
static int contains_ci(const char* hay, const char* needle)
{
    if (!needle[0])
        return 1;
    for (int i = 0; hay[i]; i++)
    {
        int j = 0;
        while (needle[j] && hay[i + j])
        {
            char a = hay[i + j], b = needle[j];
            if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
            if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
            if (a != b)
                break;
            j++;
        }
        if (!needle[j])
            return 1;
    }
    return 0;
}

// True when `a` sorts before `b` under the current sort order. Directories
// always come first; the size keys only reorder files.
static int manta_before(const MantaEntry* a, const MantaEntry* b)
{
    if (a->isDir != b->isDir)
        return a->isDir;
    int cmp;
    if (g_MantaSort == 0 || g_MantaSort == 1)
        cmp = manta_stricmp(a->name, b->name);
    else
        cmp = (a->size < b->size) ? -1 : (a->size > b->size);
    if (g_MantaSort == 1 || g_MantaSort == 3)
        cmp = -cmp;
    return cmp <= 0;
}

void manta_load(const char* path)
{
    int fd = opendir(path);
    if (fd < 0)
    {
        manta_set_msg("Cannot open directory");
        return;
    }

    g_MantaCount = 0;
    SyscallDirent ent;
    while (g_MantaCount < MANTA_MAX_ENTRIES && readdir_fd(fd, &ent) == 1)
    {
        if (g_MantaFilter[0] && !contains_ci(ent.name, g_MantaFilter))
            continue;
        MantaEntry* e = &g_MantaEntries[g_MantaCount++];
        snprintf(e->name, sizeof(e->name), "%s", ent.name);
        e->isDir = ent.isDir;
        e->size = ent.size;
    }
    close(fd);

    // Insertion sort with the current sort order.
    for (int i = 1; i < g_MantaCount; i++)
    {
        MantaEntry tmp = g_MantaEntries[i];
        int j = i - 1;
        while (j >= 0 && !manta_before(&g_MantaEntries[j], &tmp))
        {
            g_MantaEntries[j + 1] = g_MantaEntries[j];
            j--;
        }
        g_MantaEntries[j + 1] = tmp;
    }

    snprintf(g_MantaPath, sizeof(g_MantaPath), "%s", path);
    g_MantaSel = 0;
    g_MantaTop = 0;
    g_MantaMsg[0] = '\0';
}

void manta_child_path(char* out, unsigned int cap, const char* name)
{
    if (g_MantaPath[0] == '/' && g_MantaPath[1] == '\0')
        snprintf(out, cap, "/%s", name);
    else
        snprintf(out, cap, "%s/%s", g_MantaPath, name);
}

void manta_parent_path(char* out, unsigned int cap)
{
    snprintf(out, cap, "%s", g_MantaPath);
    int len = (int)strlen(out);
    if (len <= 1)
    {
        snprintf(out, cap, "/");
        return;
    }
    // Drop any trailing slash first ("/usr/" -> "/usr") so the parent of
    // "/usr/local/" is "/usr", not "/usr/".
    while (len > 1 && out[len - 1] == '/')
        out[--len] = '\0';
    // Find the last '/' and truncate the path there.
    while (len > 1 && out[len - 1] != '/')
        len--;
    if (len > 1)
        len--; // drop the separating slash
    out[len] = '\0';
    if (out[0] == '\0')
        snprintf(out, cap, "/");
}

MantaEntry* manta_selected(void)
{
    if (g_MantaSel < 0 || g_MantaSel >= g_MantaCount)
        return 0;
    return &g_MantaEntries[g_MantaSel];
}

int manta_rows(void)
{
    int rows = g_Win[APP_MANTA].h - 4; // minus borders, toolbar and status
    return rows > 0 ? rows : 1;
}

void manta_clamp(void)
{
    int rows = manta_rows();
    if (g_MantaSel < 0)
        g_MantaSel = 0;
    if (g_MantaSel >= g_MantaCount)
        g_MantaSel = g_MantaCount > 0 ? g_MantaCount - 1 : 0;
    if (g_MantaSel < g_MantaTop)
        g_MantaTop = g_MantaSel;
    if (g_MantaSel >= g_MantaTop + rows)
        g_MantaTop = g_MantaSel - rows + 1;
    if (g_MantaTop < 0)
        g_MantaTop = 0;
}

static int has_suffix(const char* s, const char* suffix)
{
    int ls = (int)strlen(s), lf = (int)strlen(suffix);
    if (lf > ls)
        return 0;
    return strcmp(s + ls - lf, suffix) == 0;
}

static const char* manta_prompt_label(int kind)
{
    switch (kind)
    {
        case MP_NEWDIR: return "New folder: ";
        case MP_RENAME: return "Rename to: ";
        case MP_GOTO:   return "Go to: ";
        case MP_DELETE: return "Confirm: ";
        case MP_FILTER: return "Filter: ";
        default:        return "";
    }
}

void manta_start_prompt(int kind, const char* initial)
{
    g_MantaPrompt = kind;
    snprintf(g_MantaInput, sizeof(g_MantaInput), "%s", initial ? initial : "");
    g_MantaInputLen = (int)strlen(g_MantaInput);
}

int manta_prompt_kind(void)
{
    return g_MantaPrompt;
}

int manta_prompt_cursor_offset(void)
{
    if (g_MantaPrompt == MP_NONE || g_MantaPrompt == MP_DELETE)
        return -1;
    return 2 + (int)strlen(manta_prompt_label(g_MantaPrompt)) + g_MantaInputLen;
}

void manta_scroll(int wheel)
{
    int rows = manta_rows();
    g_MantaTop -= wheel * 3;
    if (g_MantaTop < 0)
        g_MantaTop = 0;
    int maxTop = g_MantaCount - rows;
    if (maxTop < 0)
        maxTop = 0;
    if (g_MantaTop > maxTop)
        g_MantaTop = maxTop;
}

static void manta_move(int delta)
{
    g_MantaSel += delta;
    manta_clamp();
}

// Copy a regular file (non-blocking reads on the RazOS VFS).
static int copy_file(const char* from, const char* to)
{
    int in = open(from);
    if (in < 0)
        return -1;
    int out = open_flags(to, O_WRONLY | O_CREAT | O_TRUNC);
    if (out < 0)
    {
        close(in);
        return -1;
    }
    char buf[512];
    int n, rc = 0;
    for (;;)
    {
        n = read(in, buf, sizeof(buf));
        if (n == -11) // EAGAIN: non-blocking VFS read, retry later
        {
            yield();
            continue;
        }
        if (n < 0) { rc = -1; break; }
        if (n == 0) break;
        int done = 0;
        while (done < n)
        {
            int w = write(out, buf + done, (size_t)(n - done));
            if (w == -11)
            {
                yield();
                continue;
            }
            if (w <= 0) { rc = -1; break; }
            done += w;
        }
        if (rc != 0)
            break;
    }
    close(in);
    close(out);
    return rc;
}

void manta_copy_selected(int cut)
{
    MantaEntry* e = manta_selected();
    if (!e)
        return;
    manta_child_path(g_MantaClip, sizeof(g_MantaClip), e->name);
    g_MantaClipCut = cut;
    char msg[96];
    snprintf(msg, sizeof(msg), "%s %s (v to paste)", cut ? "Cut" : "Copied", e->name);
    manta_set_msg(msg);
}

void manta_paste(void)
{
    if (!g_MantaClip[0])
    {
        manta_set_msg("Clipboard is empty (c copy / x cut)");
        return;
    }
    const char* base = g_MantaClip;
    for (const char* p = g_MantaClip; *p; p++)
        if (*p == '/')
            base = p + 1;

    char dest[192];
    manta_child_path(dest, sizeof(dest), base);
    if (strcmp(dest, g_MantaClip) == 0)
    {
        manta_set_msg("Source and destination are the same");
        return;
    }

    if (g_MantaClipCut)
    {
        if (rename(g_MantaClip, dest) == 0)
        {
            manta_set_msg("Moved");
            g_MantaClip[0] = '\0';
        }
        else
        {
            manta_set_msg("Move failed");
        }
    }
    else
    {
        manta_set_msg(copy_file(g_MantaClip, dest) == 0 ? "Copied" : "Copy failed");
    }
    manta_load(g_MantaPath);
}

// Delete moves the entry to /.trash so 'u' can restore it. Falls back to a
// permanent delete when the move fails (e.g. the VFS cannot rename it).
void manta_delete_selected(void)
{
    MantaEntry* e = manta_selected();
    if (!e)
        return;
    char path[160];
    manta_child_path(path, sizeof(path), e->name);

    (void)mkdir("/.trash", 0755); // already exists is fine
    char dest[192];
    snprintf(dest, sizeof(dest), "/.trash/%s", e->name);
    for (int i = 1; i < 100; i++)
    {
        SyscallStat st;
        if (stat(dest, &st) != 0)
            break;
        snprintf(dest, sizeof(dest), "/.trash/%s.%d", e->name, i);
    }

    if (rename(path, dest) == 0)
    {
        snprintf(g_MantaTrashFrom, sizeof(g_MantaTrashFrom), "%s", path);
        snprintf(g_MantaTrashTo, sizeof(g_MantaTrashTo), "%s", dest);
        g_MantaTrashValid = 1;
        manta_set_msg("Moved to trash (u to undo)");
    }
    else
    {
        int rc = e->isDir ? rmdir(path) : unlink(path);
        manta_set_msg(rc == 0 ? "Deleted permanently" : "Delete failed");
    }
    manta_load(g_MantaPath);
}

void manta_confirm_delete(void)
{
    MantaEntry* e = manta_selected();
    if (!e)
        return;
    char msg[96];
    snprintf(msg, sizeof(msg), "Delete %s%s? (y/n)", e->name, e->isDir ? "/" : "");
    manta_set_msg(msg);
    g_MantaPrompt = MP_DELETE;
}

void manta_undo_trash(void)
{
    if (!g_MantaTrashValid)
    {
        manta_set_msg("Nothing to undo");
        return;
    }
    if (rename(g_MantaTrashTo, g_MantaTrashFrom) == 0)
    {
        manta_set_msg("Restored from trash");
        g_MantaTrashValid = 0;
    }
    else
    {
        manta_set_msg("Restore failed");
    }
    manta_load(g_MantaPath);
}

static void manta_prompt_commit(void)
{
    int kind = g_MantaPrompt;
    g_MantaPrompt = MP_NONE;

    if (kind == MP_FILTER)
    {
        // An empty filter clears it.
        snprintf(g_MantaFilter, sizeof(g_MantaFilter), "%s", g_MantaInput);
        manta_load(g_MantaPath);
        return;
    }

    if (g_MantaInputLen == 0)
        return;

    if (kind == MP_NEWDIR)
    {
        char path[160];
        manta_child_path(path, sizeof(path), g_MantaInput);
        manta_set_msg(mkdir(path, 0755) == 0 ? "Folder created" : "mkdir failed");
        manta_load(g_MantaPath);
    }
    else if (kind == MP_RENAME)
    {
        MantaEntry* e = manta_selected();
        if (e)
        {
            char from[160], to[160];
            manta_child_path(from, sizeof(from), e->name);
            manta_child_path(to, sizeof(to), g_MantaInput);
            manta_set_msg(rename(from, to) == 0 ? "Renamed" : "Rename failed");
        }
        manta_load(g_MantaPath);
    }
    else if (kind == MP_GOTO)
    {
        if (g_MantaInput[0] == '/')
            manta_load(g_MantaInput);
        else
        {
            char path[192];
            snprintf(path, sizeof(path), "%s/%s", g_MantaPath, g_MantaInput);
            manta_load(path);
        }
    }
}

void manta_open_selected(void)
{
    MantaEntry* e = manta_selected();
    if (!e)
        return;

    char path[160];
    manta_child_path(path, sizeof(path), e->name);

    if (e->isDir)
    {
        manta_load(path);
        return;
    }
    if (has_suffix(path, ".elf"))
    {
        char cmd[192];
        snprintf(cmd, sizeof(cmd), "run %s", path);
        win_focus(APP_SHELL);
        session_shell_write(cmd);
        return;
    }
    // Text files (and anything else) open in the Mico app.
    session_mico_launch(path);
    win_open(APP_MICO);
}

void manta_begin_filter(void)
{
    manta_start_prompt(MP_FILTER, g_MantaFilter);
}

void manta_refresh(void)
{
    manta_load(g_MantaPath);
}

void manta_next_sort(void)
{
    g_MantaSort = (g_MantaSort + 1) % 4;
    manta_load(g_MantaPath);
}

void manta_key(int ch)
{
    if (g_MantaPrompt == MP_DELETE)
    {
        if (ch == 'y' || ch == 'Y')
        {
            g_MantaPrompt = MP_NONE;
            manta_delete_selected();
        }
        else if (ch == 'n' || ch == 'N' || ch == 0x1B)
        {
            g_MantaPrompt = MP_NONE;
            manta_set_msg("Delete cancelled");
        }
        return;
    }
    if (g_MantaPrompt != MP_NONE)
    {
        if (ch == 0x1B)
        {
            g_MantaPrompt = MP_NONE;
            manta_set_msg("Cancelled");
        }
        else if (ch == '\n' || ch == '\r')
        {
            manta_prompt_commit();
        }
        else if (ch == '\b' || ch == 0x7F)
        {
            if (g_MantaInputLen > 0)
                g_MantaInput[--g_MantaInputLen] = '\0';
        }
        else if (ch >= 32 && ch < 127 && g_MantaInputLen < (int)sizeof(g_MantaInput) - 1)
        {
            g_MantaInput[g_MantaInputLen++] = (char)ch;
            g_MantaInput[g_MantaInputLen] = '\0';
        }
        return;
    }

    switch (ch)
    {
        case 0x81: case 'k': manta_move(-1); break;
        case 0x82: case 'j': manta_move(1); break;
        case 0x87: manta_move(-manta_rows()); break;
        case 0x88: manta_move(manta_rows()); break;
        case 0x85: manta_move(-g_MantaSel); break;
        case 0x86: manta_move(g_MantaCount - 1 - g_MantaSel); break;
        case '\n': case '\r': case 'o': case 0x83: manta_open_selected(); break;
        case '\b': case 0x84: case 'h': {
            char parent[160];
            manta_parent_path(parent, sizeof(parent));
            manta_load(parent);
            break;
        }
        case 'g': manta_start_prompt(MP_GOTO, "/"); break;
        case '/': manta_start_prompt(MP_FILTER, g_MantaFilter); break;
        case 's': manta_next_sort(); break;
        case 'c': manta_copy_selected(0); break;
        case 'x': manta_copy_selected(1); break;
        case 'v': manta_paste(); break;
        case 'u': manta_undo_trash(); break;
        case 'n': manta_start_prompt(MP_NEWDIR, ""); break;
        case 'r': {
            MantaEntry* e = manta_selected();
            if (e)
                manta_start_prompt(MP_RENAME, e->name);
            break;
        }
        case 'd': case 0x89: manta_confirm_delete(); break;
        case '\t': focus_cycle(1); break;
        default: break;
    }
}

void manta_click(int row, int col, int isDouble)
{
    AppWindow* w = &g_Win[APP_MANTA];
    int ix = w->x + 1, iy = w->y + 1, iw = w->w - 2, ih = w->h - 2;
    int listTop = iy + 1;
    int rows = ih - 2;
    int sideW = 15;
    int sepX = ix + sideW;
    int listX = sepX + 2;
    int listX1 = ix + iw - 1;

    // Sidebar: row listTop is the " Places" header, the entries follow it.
    if (col >= ix && col < sepX && row >= listTop && row <= listTop + MANTA_PLACE_COUNT)
    {
        int rel = row - listTop;
        if (rel >= 1 && rel <= MANTA_PLACE_COUNT)
        {
            int idx = rel - 1;
            g_MantaSideSel = idx;
            manta_load(g_MantaPlacePaths[idx]);
        }
        return;
    }
    // File list: single click selects, double-click opens (Enter also opens).
    if (col >= listX && col <= listX1 && row >= listTop && row < listTop + rows)
    {
        int idx = g_MantaTop + (row - listTop);
        if (idx >= 0 && idx < g_MantaCount)
        {
            g_MantaSel = idx;
            if (isDouble)
                manta_open_selected();
        }
    }
}

void manta_right_click(int row, int col, int mx, int my)
{
    AppWindow* w = &g_Win[APP_MANTA];
    int ix = w->x + 1, iy = w->y + 1, iw = w->w - 2, ih = w->h - 2;
    int listTop = iy + 1;
    int rows = ih - 2;
    int sideW = 15;
    int sepX = ix + sideW;
    int listX = sepX + 2;
    int listX1 = ix + iw - 1;
    if (rows < 1) rows = 1;

    // Right-clicking a row selects it before opening the context menu.
    if (col >= ix && col < sepX && row >= listTop + 1 && row <= listTop + MANTA_PLACE_COUNT)
    {
        g_MantaSideSel = row - (listTop + 1);
    }
    else if (col >= listX && col <= listX1 && row >= listTop && row < listTop + rows)
    {
        int idx = g_MantaTop + (row - listTop);
        if (idx >= 0 && idx < g_MantaCount)
            g_MantaSel = idx;
    }
    menu_open_context(CTX_MANTA, APP_MANTA, mx, my);
}

void compose_manta_content(ScreenCell frame[25][80], int ix, int iy, int iw, int ih)
{
    int listTop = iy + 1;             // below the toolbar
    int statusY = iy + ih - 1;
    int rows = ih - 2;
    if (rows < 1) rows = 1;
    int sideW = 15;
    int sepX = ix + sideW;
    int listX = sepX + 2;
    int listX1 = ix + iw - 1;
    int sizeX = listX1 - 7;

    manta_clamp();

    // --- toolbar: path on the left, view state on the right ---
    frame_fill(frame, iy, ix, iw, ' ', 0x00);
    frame_put(frame, iy, ix, (char)0x10, 0x0A);
    frame_puts(frame, iy, ix + 2, g_MantaPath, 0x0F);
    {
        static const char* const sortNames[4] = { "name^", "name v", "size^", "size v" };
        char info[64];
        snprintf(info, sizeof(info), "%s%s%s %s%s",
                 g_MantaFilter[0] ? "[" : "", g_MantaFilter,
                 g_MantaFilter[0] ? "] " : "",
                 sortNames[g_MantaSort],
                 g_MantaClip[0] ? (g_MantaClipCut ? " cut" : " copy") : "");
        int infx = ix + iw - (int)strlen(info);
        if (infx > ix + 2 + (int)strlen(g_MantaPath) + 1)
            frame_puts(frame, iy, infx, info, 0x08);
    }

    // --- sidebar ---
    for (int y = listTop; y <= statusY - 1; y++)
    {
        frame_fill(frame, y, ix, sideW, ' ', 0x00);
        frame_put(frame, y, sepX, (char)0xB3, 0x08);
    }
    int sy = listTop;
    frame_puts(frame, sy++, ix, " Places", 0x08);
    for (int i = 0; i < MANTA_PLACE_COUNT && sy < statusY; i++, sy++)
    {
        unsigned char attr = (i == g_MantaSideSel) ? 0x2F : 0x0F;
        frame_fill(frame, sy, ix, sideW, ' ', attr);
        if (i == g_MantaSideSel)
            frame_put(frame, sy, ix, '>', 0x2F); // non-color selection marker
        frame_put(frame, sy, ix + 1, (char)(i == MANTA_PLACE_COUNT - 1 ? 0x02 : 0x10),
                  (i == g_MantaSideSel) ? 0x2F : 0x0A);
        frame_puts(frame, sy, ix + 3, g_MantaPlaceNames[i], attr);
    }

    // --- file list ---
    for (int r = 0; r < rows; r++)
    {
        int idx = g_MantaTop + r;
        int y = listTop + r;
        int selected = (idx == g_MantaSel && idx < g_MantaCount);
        unsigned char base = selected ? 0x2F : 0x00;

        frame_fill(frame, y, listX, listX1 - listX + 1, ' ', base);
        if (selected)
            frame_put(frame, y, listX - 1, '>', 0x2F); // non-color selection marker
        if (idx >= g_MantaCount)
            continue;

        MantaEntry* e = &g_MantaEntries[idx];
        unsigned char nameAttr;
        if (e->isDir)
            nameAttr = selected ? 0x2F : 0x0B;
        else if (has_suffix(e->name, ".elf"))
            nameAttr = selected ? 0x2F : 0x0C;
        else if (has_suffix(e->name, ".c") || has_suffix(e->name, ".h"))
            nameAttr = selected ? 0x2F : 0x0E;
        else if (has_suffix(e->name, ".txt") || has_suffix(e->name, ".md"))
            nameAttr = selected ? 0x2F : 0x0F;
        else
            nameAttr = selected ? 0x2F : 0x07;

        frame_put(frame, y, listX, e->isDir ? (char)0x10 : (char)0xFA,
                  selected ? 0x2F : (e->isDir ? 0x0A : 0x08));
        frame_puts(frame, y, listX + 2, e->name, nameAttr);
        if (e->isDir)
        {
            int nl = (int)strlen(e->name);
            if (listX + 2 + nl < sizeX)
                frame_put(frame, y, listX + 2 + nl, '/', nameAttr);
        }

        char sz[16];
        if (e->isDir)
            snprintf(sz, sizeof(sz), "<DIR>");
        else
            snprintf(sz, sizeof(sz), "%u", e->size);
        int sl = (int)strlen(sz);
        frame_puts(frame, y, sizeX + 8 - sl, sz, selected ? 0x2F : 0x08);
    }

    // --- status / prompt ---
    frame_fill(frame, statusY, ix, iw, ' ', 0x00);
    if (g_MantaPrompt != MP_NONE)
    {
        const char* label = manta_prompt_label(g_MantaPrompt);
        int x = ix + 1;
        frame_puts(frame, statusY, x, label, 0x0A);
        x += (int)strlen(label);
        if (g_MantaPrompt == MP_DELETE)
        {
            frame_puts(frame, statusY, x, g_MantaMsg, 0x0E);
        }
        else
        {
            frame_puts(frame, statusY, x, g_MantaInput, 0x0F);
            frame_put(frame, statusY, x + g_MantaInputLen, '_', 0x0F);
        }
        return;
    }

    char line[96];
    MantaEntry* e = manta_selected();
    if (g_MantaMsg[0])
        snprintf(line, sizeof(line), "%s", g_MantaMsg);
    else if (e)
        snprintf(line, sizeof(line), "%d items   %s%s", g_MantaCount, e->name, e->isDir ? "/" : "");
    else
        snprintf(line, sizeof(line), "%d items", g_MantaCount);
    frame_puts(frame, statusY, ix + 1, line, 0x0A);
}
